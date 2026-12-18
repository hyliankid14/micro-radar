#include "AircraftManager.h"
#include <Preferences.h>
#include <WiFi.h>
#include <time.h>
#include <algorithm>
#include <atomic>
#include "DisplayLayout.h"
#include "DrawHelpers.h"

#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include "models/Aircraft.h"

namespace {
struct PsramJsonAllocator : ArduinoJson::Allocator {
    void* allocate(size_t size) override {
        void* p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        return p ? p : malloc(size);
    }
    void deallocate(void* ptr) override {
        free(ptr);
    }
    void* reallocate(void* ptr, size_t new_size) override {
        void* p = heap_caps_realloc(ptr, new_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        return p ? p : realloc(ptr, new_size);
    }
};
} // namespace

static int DrawWrappedText(LGFX_Sprite& buf, int x, int y, const String& text, int maxWidth, int lineHeight, int maxLines = 2)
{
    if (text.isEmpty()) return y;

    String remaining = text;
    int linesDrawn = 0;

    while (remaining.length() > 0 && linesDrawn < maxLines) {
        if (linesDrawn > 0) y += lineHeight;
        String line = "";
        unsigned int charIndex = 0;

        while (charIndex < remaining.length()) {
            String testLine = line + remaining.charAt(charIndex);
            if (buf.textWidth(testLine) > maxWidth) {
                int lastSpace = line.lastIndexOf(' ');
                if (lastSpace > 0) {
                    line = line.substring(0, lastSpace);
                    remaining = remaining.substring(lastSpace + 1);
                } else {
                    remaining = remaining.substring(charIndex);
                }
                break;
            }
            line = testLine;
            charIndex++;
        }

        if (charIndex >= remaining.length()) {
            remaining = "";
        } else if (linesDrawn == maxLines - 1 && line.length() > 3) {
            line = line.substring(0, line.length() - 2) + "..";
            remaining = "";
        }

        buf.drawString(line, x, y);
        linesDrawn++;
    }

    y += lineHeight;
    return y;
}

static String FormatCommaInt(long v)
{
    String s = String(v);
    if (v < 1000 && v > -1000) return s;
    bool neg = v < 0;
    if (neg) s = s.substring(1);
    String out;
    int cnt = 0;
    for (int i = s.length() - 1; i >= 0; --i) {
        if (cnt > 0 && cnt % 3 == 0) out = "," + out;
        out = s[i] + out;
        cnt++;
    }
    return neg ? ("-" + out) : out;
}

static String FormatAltCompact(float altMeters, AircraftManager::Units u, bool onGround)
{
    float conv = (u == AircraftManager::IMPERIAL) ? (altMeters * 3.28084f) : altMeters;
    if (onGround || conv < 0.0f) conv = 0.0f;
    if (u == AircraftManager::IMPERIAL) {
        long ft = static_cast<long>(std::lround(conv / 25.0f) * 25.0f);
        return FormatCommaInt(ft) + " ft";
    }
    return FormatCommaInt(static_cast<long>(std::lround(conv))) + " m";
}

static String ShortAirlineName(const String& raw)
{
    if (raw == "Private / Unlisted") return "Private";
    if (raw == "Private / US Registry") return "Private (US)";
    if (raw == "Private / UK Registry") return "Private (UK)";
    if (raw == "General Aviation") return "Private";
    if (raw == "US Air Force" || raw == "United States Air Force") return "USAF";
    if (raw == "Royal Air Force") return "RAF";
    return raw;
}

static String FriendlyTypeName(const AircraftTypeInfo& t)
{
    if (t.fullName.isEmpty() || t.fullName == "Type unknown") return "Aircraft";
    return t.fullName;
}

static uint32_t AltitudeBandColor(float altMeters, const ThemePalette& theme)
{
    float ft = altMeters * 3.28084f;
    if (ft < 4000.0f)  return lgfx::color888(245, 185, 66);  // low / approach: warm amber
    if (ft < 18000.0f) return lgfx::color888(76, 232, 132);  // climb / descent: emerald
    if (ft < 32000.0f) return lgfx::color888(64, 224, 240);  // mid cruise: cyan
    return theme.isLight ? lgfx::color888(40, 96, 200) : lgfx::color888(130, 178, 255); // high cruise: sky blue
}

void AircraftManager::Initialise()
{
    ReloadRuntimeSettings();
    if (!resultMutex) resultMutex = xSemaphoreCreateMutex();
    mediaCache.InitSdCard();
    net.Begin();
    mediaCache.Begin(&net);
}

void AircraftManager::ReloadRuntimeSettings()
{
    lat = configServer.GetStoredString("latitude").toDouble();
    lon = configServer.GetStoredString("longitude").toDouble();
    double storedRad = configServer.GetStoredString("radius").toDouble();
    if (storedRad > 0.0) {
        rad = storedRad;
    } else {
        rad = 1.0;
    }

    const String unitsStr = configServer.GetStoredString("units");
    units = (unitsStr == "metric") ? METRIC : IMPERIAL;

    const String renderText = configServer.GetStoredString("infotext");
    const String renderTris = configServer.GetStoredString("triangle");
    const String renderScan = configServer.GetStoredString("scanline");
    displayInfoText = renderText.isEmpty() || renderText == "true";
    displayTriangles = renderTris.isEmpty() || renderTris == "true";
    displayScanline = renderScan.isEmpty() || renderScan == "true";
    const String altCol = configServer.GetStoredString("altitude-color");
    altitudeColorEnabled = altCol.isEmpty() || altCol == "true";

    const String mediaStr = configServer.GetStoredString("media");
    mediaCache.SetMediaEnabled(mediaStr.isEmpty() || mediaStr == "true");

    const String storedTheme = configServer.GetStoredString("theme");
    themeId = storedTheme.isEmpty() ? THEME_RADAR_CRT : ParseThemeId(storedTheme);

    const String storedView = configServer.GetStoredString("view-mode");
    viewMode = storedView.isEmpty() ? VIEW_RADAR_SPLIT : ParseViewMode(storedView);

    const String storedAutoCycle = configServer.GetStoredString("auto-cycle-views");
    autoCycleViews = (storedAutoCycle == "true");

    giftTitle = configServer.GetStoredString("gift-title");
    giftTitle.trim();
    if (giftTitle.isEmpty()) giftTitle = "SKY FRAME";

    giftSubtitle = configServer.GetStoredString("gift-subtitle");
    giftSubtitle.trim();
    if (giftSubtitle.isEmpty()) giftSubtitle = "Live Aviation Display";

    const String tzStr = configServer.GetStoredString("tz-offset");
    tzOffsetMinutes = tzStr.isEmpty() ? 0 : tzStr.toInt();

    const String brStr = configServer.GetStoredString("brightness");
    const String nbStr = configServer.GetStoredString("night-brightness");
    dayBrightnessPct = brStr.isEmpty() ? 80 : constrain(brStr.toInt(), 5, 100);
    nightBrightnessPct = nbStr.isEmpty() ? 10 : constrain(nbStr.toInt(), 0, 100);

    const String nightDimStr = configServer.GetStoredString("night-dim");
    nightDimEnabled = nightDimStr.isEmpty() || nightDimStr == "true";
    const String nsStr = configServer.GetStoredString("night-start");
    const String neStr = configServer.GetStoredString("night-end");
    nightStartHour = nsStr.isEmpty() ? 23 : constrain(nsStr.toInt(), 0, 23);
    nightEndHour = neStr.isEmpty() ? 7 : constrain(neStr.toInt(), 0, 23);

    const String clk24Str = configServer.GetStoredString("clock-24h");
    use24HourClock = clk24Str.isEmpty() || clk24Str == "true";

    pinnedQuery = configServer.GetStoredString("pinned-flight");
    pinnedQuery.trim();
    pinnedQuery.toUpperCase();
    if (pinnedQuery.isEmpty()) {
        pinnedIcao = "";
    }

    constexpr unsigned long MS_PER_DAY = 24UL * 60UL * 60UL * 1000UL;
    trackingProvider = configServer.GetStoredString("tracking-provider");
    if (trackingProvider.isEmpty()) trackingProvider = "adsblol";

    if (trackingProvider == "opensky") {
        constexpr int ANONYMOUS_TOKENS_PER_DAY = 400;
        constexpr int AUTHED_TOKENS_PER_DAY = 4000;
        constexpr int TOKEN_BUFFER = 3;
        int dailyRequestBudget = ANONYMOUS_TOKENS_PER_DAY - TOKEN_BUFFER;

        const String openskyId = configServer.GetStoredString("opensky-id");
        const String openskySecret = configServer.GetStoredString("opensky-secret");
        if (!openskyId.isEmpty() && !openskySecret.isEmpty()) {
            dailyRequestBudget = AUTHED_TOKENS_PER_DAY - TOKEN_BUFFER;
        }
        fetchInterval = MS_PER_DAY / dailyRequestBudget;
    } else {
        trackingProvider = "adsblol";
        // ~25 second refresh interval (TrackedAircraft interpolates smoothly between polls)
        fetchInterval = 25000;
    }

    Serial.printf("[INIT] View=%s, Theme=%s, Provider=%s, Interval=%lums\n",
        ViewModeToKey(viewMode), ThemeIdToKey(themeId), trackingProvider.c_str(), fetchInterval);
}

void AircraftManager::SetViewMode(DisplayViewMode mode, bool persist)
{
    int idx = static_cast<int>(mode);
    if (idx < 0 || idx >= VIEW_COUNT) idx = 0;
    viewMode = static_cast<DisplayViewMode>(idx);
    lastViewCycleMs = millis();
    if (persist) {
        configServer.SetStoredString("view-mode", ViewModeToKey(viewMode));
    }
    Serial.printf("[VIEW] Switched to %s\n", ViewModeToDisplayName(viewMode));
}

void AircraftManager::CycleViewMode()
{
    int next = (static_cast<int>(viewMode) + 1) % VIEW_COUNT;
    SetViewMode(static_cast<DisplayViewMode>(next), true);
}

void AircraftManager::SetThemeId(ThemeId id, bool persist)
{
    int idx = static_cast<int>(id);
    if (idx < 0 || idx >= THEME_COUNT) idx = 0;
    themeId = static_cast<ThemeId>(idx);
    if (persist) {
        configServer.SetStoredString("theme", ThemeIdToKey(themeId));
    }
    Serial.printf("[THEME] Switched to %s\n", ThemeIdToDisplayName(themeId));
}

void AircraftManager::CycleTheme()
{
    int next = (static_cast<int>(themeId) + 1) % THEME_COUNT;
    SetThemeId(static_cast<ThemeId>(next), true);
}

void AircraftManager::SetPinnedFlightQuery(const String& query, bool persist)
{
    pinnedQuery = query;
    pinnedQuery.trim();
    pinnedQuery.toUpperCase();
    // Remove internal spaces (e.g. "BA 117" -> "BA117")
    pinnedQuery.replace(" ", "");

    if (persist) {
        configServer.SetStoredString("pinned-flight", pinnedQuery);
    }

    if (pinnedQuery.isEmpty()) {
        pinnedIcao = "";
        Serial.println("[PIN] Cleared pinned flight");
    } else {
        lastPinnedFetchMs = 0; // trigger immediate fetch
        Serial.printf("[PIN] Pinned flight set to: %s\n", pinnedQuery.c_str());
    }
}

const AircraftManager::RareCatchEntry* AircraftManager::FindRareCatch(const String& icao) const
{
    if (icao.isEmpty()) return nullptr;
    for (const auto& rc : stats.rareCatches) {
        if (rc.icao24 == icao) return &rc;
    }
    return nullptr;
}

void AircraftManager::TogglePinFlight(const String& icao)
{
    if (icao.isEmpty()) return;
    if (!pinnedIcao.isEmpty() && pinnedIcao == icao) {
        SetPinnedFlightQuery("", true);
    } else {
        String q = icao;
        auto it = trackedAircraft.find(icao);
        if (it != trackedAircraft.end()) {
            String cs = it->second.state.callsign;
            cs.trim();
            if (!cs.isEmpty()) q = cs;
        } else if (const RareCatchEntry* rc = FindRareCatch(icao)) {
            String cs = rc->snapshot.callsign;
            cs.trim();
            if (!cs.isEmpty()) q = cs;
        }
        SetPinnedFlightQuery(q, true);
        pinnedIcao = icao;
        lastPinnedFetchMs = millis(); // already tracked locally; refresh on normal 15s cadence
    }
    ++dataVersion;
}

void AircraftManager::SetBrightness(int pct, bool persist)
{
    dayBrightnessPct = constrain(pct, 5, 100);
    if (persist) configServer.SetStoredString("brightness", String(dayBrightnessPct));
}

bool AircraftManager::IsNightQuietHours() const
{
    if (!nightDimEnabled) return false;
    time_t nowUtc = time(nullptr);
    if (nowUtc < 1700000000) return false;
    time_t localTime = nowUtc + (tzOffsetMinutes * 60);
    struct tm tmbuf;
    gmtime_r(&localTime, &tmbuf);
    int hr = tmbuf.tm_hour;

    if (nightStartHour == nightEndHour) return false;
    if (nightStartHour > nightEndHour) {
        // e.g. 23:00 to 07:00
        return (hr >= nightStartHour || hr < nightEndHour);
    } else {
        // e.g. 01:00 to 06:00
        return (hr >= nightStartHour && hr < nightEndHour);
    }
}

void AircraftManager::adjustRadius(double delta)
{
    setRadius(rad + delta);
}

void AircraftManager::setRadius(double newRad)
{
    rad = newRad;
    if (rad < 0.05) rad = 0.05;
    if (rad > 180.0) rad = 180.0;
    configServer.SetStoredString("radius", String(rad, 4));
    Serial.printf("[RADAR] Radius adjusted to: %.4f deg\n", rad);
}

std::pair<int, int> AircraftManager::ProjectCoordinateToScreen(float predLat, float predLon) const
{
    const float dLon = predLon - lon;
    const float dLat = predLat - lat;

    const float normLon = (dLon + rad) / (2.0f * rad);
    const float normLat = (dLat + rad) / (2.0f * rad);

    const int x = RADAR_X + static_cast<int>(normLon * RADAR_SIZE);
    const int y = RADAR_Y + static_cast<int>(RADAR_SIZE - (normLat * RADAR_SIZE));

    return { x, y };
}

std::vector<AircraftManager::SortedFlightItem> AircraftManager::GetSortedActiveFlights() const
{
    std::vector<SortedFlightItem> list;
    list.reserve(trackedAircraft.size());

    for (const auto& [icao, tracked] : trackedAircraft) {
        bool isPin = (!pinnedIcao.isEmpty() && icao == pinnedIcao);
        if (tracked.state.onGround && !isPin) continue;

        auto [predLat, predLon] = tracked.GetDisplayPosition();
        float distKm = HasLocationConfigured()
            ? AviationCatalog::ComputeDistanceKm(lat, lon, predLat, predLon)
            : 0.0f;
        float brg = HasLocationConfigured()
            ? AviationCatalog::ComputeBearingDeg(lat, lon, predLat, predLon)
            : 0.0f;

        list.push_back({ icao, distKm, brg, isPin });
    }

    std::sort(list.begin(), list.end(), [](const SortedFlightItem& a, const SortedFlightItem& b) {
        if (a.isPinned != b.isPinned) return a.isPinned > b.isPinned;
        return a.distKm < b.distKm;
    });

    return list;
}

void AircraftManager::SelectNextFlight(int direction)
{
    auto all = GetSortedActiveFlights();
    if (all.empty()) return;

    std::vector<SortedFlightItem> list;
#ifdef CROWPANEL_7
    list.reserve(all.size());
    for (const auto& item : all) {
        auto it = trackedAircraft.find(item.icao);
        if (it != trackedAircraft.end() && IsAircraftVisible(it->second)) {
            list.push_back(item);
        }
    }
    if (list.empty()) list = std::move(all);
#else
    list = std::move(all);
#endif

    int curIdx = -1;
    for (size_t i = 0; i < list.size(); ++i) {
        if (list[i].icao == selectedIcao) {
            curIdx = static_cast<int>(i);
            break;
        }
    }

    int nextIdx = 0;
    if (curIdx >= 0) {
        int n = static_cast<int>(list.size());
        nextIdx = (curIdx + direction + n) % n;
    }

    SelectFlight(list[nextIdx].icao);
}

bool AircraftManager::HandleContentTap(int x, int y)
{
    if (wifiModalOpen) {
        const int mx = 110, my = 46, mw = 580, mh = 344;
        const int btnX = mx + 236, btnY = my + mh - 60, btnW = mw - 258, btnH = 40;
        if (x >= btnX && x <= btnX + btnW && y >= btnY && y <= btnY + btnH) {
            unsigned long now = millis();
            if (now < wifiResetConfirmUntilMs) {
                Serial.println("[WIFI] Reset confirmed via modal");
                wifiResetRequested = true;
                wifiModalOpen = false;
            } else {
                wifiResetConfirmUntilMs = now + 4000;
            }
            return true;
        }
        wifiModalOpen = false;
        wifiResetConfirmUntilMs = 0;
        return true;
    }

    if (statsModalOpen) {
        if (!stats.rareCatches.empty()) {
            const int mx = 90, my = 28, mw = 620;
            const int ry = my + 60 + 86 + 16 + 24; // 214
            const int count = static_cast<int>(min((size_t)4, stats.rareCatches.size()));
            const int listTop = ry - 8;
            const int listBottom = ry + count * 36 + 6;
            if (x >= mx && x <= mx + mw && y >= listTop && y < listBottom) {
                int idx = constrain((y - (ry - 2)) / 36, 0, count - 1);
                const String icao = stats.rareCatches[idx].icao24;
                Serial.printf("[STATS] Notable row %d tapped (%d,%d) -> %s\n", idx, x, y, icao.c_str());
                statsModalOpen = false;
                SelectFlight(icao);
                SetViewMode(VIEW_PORTRAIT_POSTER, false);
                return true;
            }
        }
        Serial.printf("[STATS] Modal closed by tap (%d,%d)\n", x, y);
        statsModalOpen = false;
        return true;
    }

    if (viewMode == VIEW_RADAR_SPLIT) {
        // Right card header controls: CLOSE (×) and PIN / PINNED toggle
        if (IsDetailOpen() && y >= 8 && y <= 56) {
            if (x >= 748 && x <= 792) {
                DismissDetail();
                return true;
            }
            if (x >= 712 && x < 748) {
                TogglePinFlight(selectedIcao);
                return true;
            }
        }
        // Right card tap cycles to next flight
        if (x >= 436 && y < 430) {
            SelectNextFlight(1);
            return true;
        }
        // Radar scope tap
        if (x >= RADAR_X && x < RADAR_X + RADAR_SIZE && y >= RADAR_Y && y < RADAR_Y + RADAR_SIZE) {
            String hit = HitTestAircraft(x, y);
            if (!hit.isEmpty()) {
                SelectFlight(hit);
                return true;
            }
        }
        return false;
    }

    if (viewMode == VIEW_DEPARTURE_BOARD) {
        const int rowStartY = 80;
        const int rowH = 46;
        if (y >= rowStartY && y < rowStartY + 7 * rowH) {
            int rowIdx = (y - rowStartY) / rowH;
            auto list = GetSortedActiveFlights();
            if (rowIdx >= 0 && rowIdx < (int)list.size()) {
                SelectFlight(list[rowIdx].icao);
                SetViewMode(VIEW_PORTRAIT_POSTER, false);
                return true;
            }
        }
        return false;
    }

    if (viewMode == VIEW_PORTRAIT_POSTER) {
        // Pin icon button in top-right of aircraft header
        if (x >= 404 && x <= 456 && y >= 16 && y <= 66) {
            TogglePinFlight(selectedIcao);
            return true;
        }
        // Prev / Next buttons in bottom-right of poster card
        if (y >= 374 && y < 430 && x >= 464 && x < 626) {
            SelectNextFlight(-1);
            return true;
        }
        if (y >= 374 && y < 430 && x >= 626 && x < 792) {
            SelectNextFlight(1);
            return true;
        }
        // Tap anywhere else on poster cycles to next flight
        if (y < 430) {
            SelectNextFlight(1);
            return true;
        }
    }

    if (viewMode == VIEW_BOARDING_PASS) {
        if (x >= 492 && x <= 534 && y >= 18 && y <= 60) {
            TogglePinFlight(selectedIcao);
            return true;
        }
        if (y < 430) {
            SelectNextFlight(x < 280 ? -1 : 1);
            return true;
        }
    }

    if (viewMode == VIEW_AMBIENT_CLOCK) {
        if (y >= 312 && y < 426) {
            auto list = GetSortedActiveFlights();
            if (!list.empty()) {
                SelectFlight(list[0].icao);
                SetViewMode(VIEW_PORTRAIT_POSTER, false);
                return true;
            }
        }
        return false;
    }

    return false;
}

void AircraftManager::Draw(LGFX_Sprite& backbuffer, bool radarOnly)
{
    const ThemePalette& theme = GetTheme();
    if (radarOnly && viewMode == VIEW_RADAR_SPLIT) {
        DrawSplitRadarView(backbuffer, theme);
        return;
    }

    backbuffer.fillScreen(theme.bgPrimary);

    if (viewMode == VIEW_DEPARTURE_BOARD) {
        DrawDepartureBoardView(backbuffer, theme);
    } else if (viewMode == VIEW_PORTRAIT_POSTER) {
        DrawPortraitPosterView(backbuffer, theme);
    } else if (viewMode == VIEW_BOARDING_PASS) {
        DrawBoardingPassView(backbuffer, theme);
    } else if (viewMode == VIEW_AMBIENT_CLOCK) {
        DrawAmbientClockView(backbuffer, theme);
    } else {
        DrawSplitRadarView(backbuffer, theme);
#ifdef CROWPANEL_7
        if (IsDetailOpen()) {
            DrawFlightDetail(backbuffer);
        } else {
            DrawIdleWelcomePanel(backbuffer, theme);
        }
#endif
    }

    if (statsModalOpen) {
        DrawStatsModal(backbuffer, theme);
    }
    if (wifiModalOpen) {
        DrawWifiModal(backbuffer, theme);
    }
}

void AircraftManager::DrawRadarCircles(LGFX_Sprite& backbuffer, const ThemePalette& theme) const
{
    backbuffer.fillCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, RADAR_RADIUS, theme.bgPrimary);
    backbuffer.fillCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, (RADAR_RADIUS * 2) / 3, theme.bgSecondary);

    // Subtle crosshairs
    backbuffer.drawFastHLine(RADAR_CENTRE_X - RADAR_RADIUS + 6, RADAR_CENTRE_Y, (RADAR_RADIUS - 6) * 2, theme.gridLine);
    backbuffer.drawFastVLine(RADAR_CENTRE_X, RADAR_CENTRE_Y - RADAR_RADIUS + 6, (RADAR_RADIUS - 6) * 2, theme.gridLine);

    // Concentric range rings
    backbuffer.drawCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, RADAR_RADIUS, theme.radarRingOuter);
    backbuffer.drawCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, (RADAR_RADIUS * 2) / 3, theme.radarRingInner);
    backbuffer.drawCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, RADAR_RADIUS / 3, theme.radarRingInner);

    // Small cardinal ticks on outer ring
    backbuffer.drawFastVLine(RADAR_CENTRE_X, RADAR_CENTRE_Y - RADAR_RADIUS, 6, theme.radarRingOuter);
    backbuffer.drawFastVLine(RADAR_CENTRE_X, RADAR_CENTRE_Y + RADAR_RADIUS - 6, 6, theme.radarRingOuter);
    backbuffer.drawFastHLine(RADAR_CENTRE_X - RADAR_RADIUS, RADAR_CENTRE_Y, 6, theme.radarRingOuter);
    backbuffer.drawFastHLine(RADAR_CENTRE_X + RADAR_RADIUS - 6, RADAR_CENTRE_Y, 6, theme.radarRingOuter);

    // Center home marker
    backbuffer.fillSmoothCircle(RADAR_CENTRE_X, RADAR_CENTRE_Y, 3, theme.textAccent);

    // Cardinal labels
    Ui::SetFont(backbuffer, FONT_XS);
    backbuffer.setTextColor(theme.textMuted);
    backbuffer.drawCentreString("N", RADAR_CENTRE_X, RADAR_CENTRE_Y - RADAR_RADIUS + 8);
    backbuffer.drawCentreString("S", RADAR_CENTRE_X, RADAR_CENTRE_Y + RADAR_RADIUS - 18);
    backbuffer.drawString("W", RADAR_CENTRE_X - RADAR_RADIUS + 9, RADAR_CENTRE_Y - 5);
    backbuffer.drawRightString("E", RADAR_CENTRE_X + RADAR_RADIUS - 9, RADAR_CENTRE_Y - 5);

    // Range ring labels at 45 deg (1/3, 2/3, and outer ring)
    float outerKm = static_cast<float>(rad * 111.32);
    float outerDisp = ConvertDistance(outerKm);
    int dec = (outerDisp < 15.0f) ? 1 : 0;
    String r1Lbl    = String(outerDisp * 0.333f, dec) + " " + DistUnit();
    String r2Lbl    = String(outerDisp * 0.667f, dec) + " " + DistUnit();
    String outerLbl = String(outerDisp, dec) + " " + DistUnit();
    int r1 = RADAR_RADIUS / 3;
    int r2 = (RADAR_RADIUS * 2) / 3;
    backbuffer.drawString(r1Lbl, RADAR_CENTRE_X + static_cast<int>(r1 * 0.707f) + 3, RADAR_CENTRE_Y - static_cast<int>(r1 * 0.707f) - 10);
    backbuffer.drawString(r2Lbl, RADAR_CENTRE_X + static_cast<int>(r2 * 0.707f) + 3, RADAR_CENTRE_Y - static_cast<int>(r2 * 0.707f) - 10);
    backbuffer.drawString(outerLbl, RADAR_CENTRE_X + static_cast<int>(RADAR_RADIUS * 0.707f) + 3, RADAR_CENTRE_Y - static_cast<int>(RADAR_RADIUS * 0.707f) - 10);
}

void AircraftManager::DrawAircraftTrail(LGFX_Sprite& backbuffer, const TrackedAircraft& tracked, const ThemePalette& theme, bool isSelected) const
{
    if (tracked.trailCount < 2) return;
    uint32_t headCol = isSelected ? theme.routeLine
                     : (altitudeColorEnabled ? AltitudeBandColor(tracked.state.baroAltitude, theme) : theme.aircraftTrail);

#ifdef CROWPANEL_7
    const int rMax2 = (RADAR_RADIUS - 2) * (RADAR_RADIUS - 2);
    auto inRadarCircle = [&](int px, int py) {
        int dx = px - RADAR_CENTRE_X;
        int dy = py - RADAR_CENTRE_Y;
        return dx * dx + dy * dy <= rMax2;
    };
#endif

    for (int i = 1; i < tracked.trailCount; ++i) {
        uint8_t alpha = static_cast<uint8_t>(45 + (170 * i) / max(1, tracked.trailCount));
        uint32_t segCol = Ui::Blend(theme.bgPrimary, headCol, alpha);
        auto [x0, y0] = ProjectCoordinateToScreen(tracked.trail[i - 1].lat, tracked.trail[i - 1].lon);
        auto [x1, y1] = ProjectCoordinateToScreen(tracked.trail[i].lat, tracked.trail[i].lon);
#ifdef CROWPANEL_7
        if (!inRadarCircle(x0, y0) || !inRadarCircle(x1, y1)) continue;
#endif
        backbuffer.drawLine(x0, y0, x1, y1, segCol);
    }
    auto [lastX, lastY] = ProjectCoordinateToScreen(tracked.trail[tracked.trailCount - 1].lat, tracked.trail[tracked.trailCount - 1].lon);
    auto [curLat, curLon] = tracked.GetDisplayPosition();
    auto [curX, curY] = ProjectCoordinateToScreen(curLat, curLon);
#ifdef CROWPANEL_7
    if (!inRadarCircle(lastX, lastY) || !inRadarCircle(curX, curY)) return;
#endif
    backbuffer.drawLine(lastX, lastY, curX, curY, headCol);
}

void AircraftManager::DrawAircraftInfo(LGFX_Sprite& backbuffer, int x, int y, const TrackedAircraft& tracked, const ThemePalette& theme, bool isSelected) const
{
    // Kept for small Waveshare target; CrowPanel uses decluttered label placement in DrawSplitRadarView
    const float speed = ConvertSpeed(tracked.state.velocity);
    const float alt = ConvertAltitude(tracked.state.baroAltitude);

    UseFont(backbuffer, 1);
    backbuffer.setTextSize(1);
    backbuffer.setTextColor(isSelected ? theme.textPrimary : theme.textSecondary);

    String label = !tracked.state.callsign.isEmpty() ? tracked.state.callsign : tracked.state.icao24;
    if (!tracked.state.typeCode.isEmpty()) label += " " + tracked.state.typeCode;
    backbuffer.drawString(label, x + 8, y - 6);

    backbuffer.setTextColor(theme.textMuted);
    backbuffer.drawString(String(alt, 0) + AltUnit() + " " + String(speed, 0) + SpeedUnit(), x + 8, y + 4);
}

void AircraftManager::DrawAircraftTriangle(LGFX_Sprite& backbuffer, int x, int y, const TrackedAircraft& tracked, const ThemePalette& theme, bool isSelected, bool isPinned) const
{
    const float dx = std::sin(radians(tracked.state.trueTrack));
    const float dy = -std::cos(radians(tracked.state.trueTrack));
    const float px = -dy;
    const float py = dx;

    const float len = (isSelected || isPinned) ? 8.5f : 6.5f;
    const float wid = (isSelected || isPinned) ? 5.5f : 4.2f;

    uint32_t col = isPinned ? theme.textPinned
                 : (isSelected ? theme.aircraftSelected
                 : (altitudeColorEnabled ? AltitudeBandColor(tracked.state.baroAltitude, theme) : theme.aircraftDot));

    // Crisp swept plane/chevron silhouette
    const float tipX = x + dx * len;
    const float tipY = y + dy * len;
    const float wingLX = x - dx * len * 0.25f + px * wid;
    const float wingLY = y - dy * len * 0.25f + py * wid;
    const float wingRX = x - dx * len * 0.25f - px * wid;
    const float wingRY = y - dy * len * 0.25f - py * wid;
    const float notchX = x - dx * len * 0.55f;
    const float notchY = y - dy * len * 0.55f;

    backbuffer.fillTriangle(tipX, tipY, wingLX, wingLY, notchX, notchY, col);
    backbuffer.fillTriangle(tipX, tipY, wingRX, wingRY, notchX, notchY, col);

    if (isSelected || isPinned) {
        backbuffer.drawCircle(x, y, 12, col);
        if (isPinned) {
            backbuffer.drawCircle(x, y, 15, theme.textWarning);
        }
    }
}

void AircraftManager::DrawSplitRadarView(LGFX_Sprite& backbuffer, const ThemePalette& theme)
{
#ifdef CROWPANEL_7
    // Blit pre-rendered static radar scope (rings, crosshairs, range labels) instead of
    // redrawing filled circles & VLW labels on every 30 FPS sweep tick.
    if (!radarBgValid || radarBgTheme != theme.id || radarBgRad != rad || radarBgUnits != units) {
        if (!radarBgValid) {
            radarBgSpr.setColorDepth(16);
            radarBgSpr.setPsram(true);
            radarBgValid = radarBgSpr.createSprite(RADAR_SIZE, RADAR_SIZE);
        }
        if (radarBgValid) {
            radarBgSpr.fillScreen(theme.bgPrimary);
            radarBgSpr.fillRoundRect(0, 0, RADAR_SIZE, RADAR_SIZE, Ui::RAD_MD, theme.bgPrimary);
            const int cx = RADAR_SIZE / 2 - 1;
            const int cy = RADAR_SIZE / 2 - 1;
            const int r  = RADAR_RADIUS;
            radarBgSpr.fillCircle(cx, cy, r, theme.bgPrimary);
            radarBgSpr.fillCircle(cx, cy, (r * 2) / 3, theme.bgSecondary);
            radarBgSpr.drawFastHLine(cx - r + 6, cy, (r - 6) * 2, theme.gridLine);
            radarBgSpr.drawFastVLine(cx, cy - r + 6, (r - 6) * 2, theme.gridLine);
            radarBgSpr.drawCircle(cx, cy, r, theme.radarRingOuter);
            radarBgSpr.drawCircle(cx, cy, (r * 2) / 3, theme.radarRingInner);
            radarBgSpr.drawCircle(cx, cy, r / 3, theme.radarRingInner);
            radarBgSpr.drawFastVLine(cx, cy - r, 6, theme.radarRingOuter);
            radarBgSpr.drawFastVLine(cx, cy + r - 6, 6, theme.radarRingOuter);
            radarBgSpr.drawFastHLine(cx - r, cy, 6, theme.radarRingOuter);
            radarBgSpr.drawFastHLine(cx + r - 6, cy, 6, theme.radarRingOuter);
            radarBgSpr.fillSmoothCircle(cx, cy, 3, theme.textAccent);

            Ui::SetFont(radarBgSpr, FONT_XS);
            radarBgSpr.setTextColor(theme.textMuted);
            radarBgSpr.drawCentreString("N", cx, cy - r + 8);
            radarBgSpr.drawCentreString("S", cx, cy + r - 18);
            radarBgSpr.drawString("W", cx - r + 9, cy - 5);
            radarBgSpr.drawRightString("E", cx + r - 9, cy - 5);

            float outerKm = static_cast<float>(rad * 111.32);
            float outerDisp = ConvertDistance(outerKm);
            int dec = (outerDisp < 15.0f) ? 1 : 0;
            String r1Lbl    = String(outerDisp * 0.333f, dec) + " " + DistUnit();
            String r2Lbl    = String(outerDisp * 0.667f, dec) + " " + DistUnit();
            String outerLbl = String(outerDisp, dec) + " " + DistUnit();
            int r1 = r / 3;
            int r2 = (r * 2) / 3;
            radarBgSpr.drawString(r1Lbl, cx + static_cast<int>(r1 * 0.707f) + 3, cy - static_cast<int>(r1 * 0.707f) - 10);
            radarBgSpr.drawString(r2Lbl, cx + static_cast<int>(r2 * 0.707f) + 3, cy - static_cast<int>(r2 * 0.707f) - 10);
            radarBgSpr.drawString(outerLbl, cx + static_cast<int>(r * 0.707f) + 3, cy - static_cast<int>(r * 0.707f) - 10);
            radarBgSpr.drawRoundRect(0, 0, RADAR_SIZE, RADAR_SIZE, Ui::RAD_MD, theme.borderSecondary);

            radarBgTheme = theme.id;
            radarBgRad = rad;
            radarBgUnits = units;
        }
    }
    if (radarBgValid) {
        radarBgSpr.pushSprite(&backbuffer, RADAR_X, RADAR_Y);
    } else {
        Ui::DrawCard(backbuffer, RADAR_X, RADAR_Y, RADAR_SIZE, RADAR_SIZE, theme.bgPrimary, theme.borderSecondary, Ui::RAD_MD);
        DrawRadarCircles(backbuffer, theme);
    }
    backbuffer.setClipRect(RADAR_X + 2, RADAR_Y + 2, RADAR_SIZE - 4, RADAR_SIZE - 4);
#else
    DrawRadarCircles(backbuffer, theme);
#endif

    if (displayScanline) {
#ifdef CROWPANEL_7
        // Fast smooth gradient radar sweep wedge using triangle fan (10x faster than fillArc)
        const float angleRad = fmodf(millis() / 3000.0f, 6.2831853f);
        const int slices = 8;
        const float wedgeSpanRad = 0.58f; // ~33 deg
        const float r = static_cast<float>(RADAR_RADIUS - 2);
        for (int s = 0; s < slices; ++s) {
            float a0 = angleRad - wedgeSpanRad + (wedgeSpanRad * s) / slices;
            float a1 = angleRad - wedgeSpanRad + (wedgeSpanRad * (s + 1)) / slices;
            uint8_t alpha = static_cast<uint8_t>(10 + (68 * (s + 1)) / slices);
            uint32_t wedgeCol = Ui::Blend(theme.bgPrimary, theme.radarSweepLead, alpha);
            int x0 = RADAR_CENTRE_X + static_cast<int>(std::cos(a0) * r);
            int y0 = RADAR_CENTRE_Y + static_cast<int>(std::sin(a0) * r);
            int x1 = RADAR_CENTRE_X + static_cast<int>(std::cos(a1) * r);
            int y1 = RADAR_CENTRE_Y + static_cast<int>(std::sin(a1) * r);
            backbuffer.fillTriangle(RADAR_CENTRE_X, RADAR_CENTRE_Y, x0, y0, x1, y1, wedgeCol);
        }
        backbuffer.drawLine(
            RADAR_CENTRE_X, RADAR_CENTRE_Y,
            RADAR_CENTRE_X + static_cast<int>(std::cos(angleRad) * r),
            RADAR_CENTRE_Y + static_cast<int>(std::sin(angleRad) * r),
            theme.radarSweepLead);
#else
        DrawScanLines(
            backbuffer, RADAR_CENTRE_X, RADAR_CENTRE_Y,
            RADAR_CENTRE_X + (std::cos(millis() / 3000.0f) * RADAR_RADIUS),
            RADAR_CENTRE_Y + (std::sin(millis() / 3000.0f) * RADAR_RADIUS),
            20, 140, 5, RADAR_RADIUS,
            theme.radarSweepR, theme.radarSweepG, theme.radarSweepB);
#endif
    }

    struct LabelCandidate {
        String icao;
        int x, y;
        float distKm;
        bool isSelected;
        bool isPinned;
    };
#ifdef CROWPANEL_7
    const unsigned long nowLabelMs = millis();
    const uint32_t labelKey = RenderSignature() ^ (static_cast<uint32_t>(units) << 20);
    const bool recomputeLabels = displayInfoText &&
        (cachedLabelsVer != labelKey || (nowLabelMs - cachedLabelsMs) >= 1000);
#endif
    std::vector<LabelCandidate> candidates;

    for (auto& [icao, tracked] : trackedAircraft) {
        bool isPinned = (!pinnedIcao.isEmpty() && icao == pinnedIcao);
        if (tracked.state.onGround && !isPinned) continue;

        tracked.Tick();
        bool isSelected = (icao == selectedIcao);

        auto [predLat, predLon] = tracked.GetDisplayPosition();
        auto [x, y] = ProjectCoordinateToScreen(predLat, predLon);

#ifdef CROWPANEL_7
        const int dxC = x - RADAR_CENTRE_X;
        const int dyC = y - RADAR_CENTRE_Y;
        if (dxC * dxC + dyC * dyC > RADAR_RADIUS * RADAR_RADIUS) {
            continue;
        }
#endif

        DrawAircraftTrail(backbuffer, tracked, theme, isSelected);

#ifndef CROWPANEL_7
        if (displayInfoText) {
            DrawAircraftInfo(backbuffer, x, y, tracked, theme, isSelected);
        }
#else
        if (recomputeLabels && (isSelected || (selectedIcao.isEmpty() && isPinned))) {
            float dKm = HasLocationConfigured() ? AviationCatalog::ComputeDistanceKm(lat, lon, predLat, predLon) : 0.0f;
            candidates.push_back({icao, x, y, dKm, isSelected, isPinned});
        }
#endif

        if (displayTriangles) {
            DrawAircraftTriangle(backbuffer, x, y, tracked, theme, isSelected, isPinned);
        } else {
            uint32_t col = isPinned ? theme.textPinned
                         : (isSelected ? theme.aircraftSelected
                         : (altitudeColorEnabled ? AltitudeBandColor(tracked.state.baroAltitude, theme) : theme.aircraftDot));
            backbuffer.fillSmoothCircle(x, y, isSelected ? 4 : 3, col);
        }
    }

#ifdef CROWPANEL_7
    // Recompute non-overlapping label layout only when data changes or every 1s (not every 30 FPS tick)
    if (recomputeLabels) {
        cachedRadarLabels.clear();
        cachedLabelsVer = labelKey;
        cachedLabelsMs = nowLabelMs;

        std::sort(candidates.begin(), candidates.end(), [](const LabelCandidate& a, const LabelCandidate& b) {
            if (a.isPinned != b.isPinned) return a.isPinned > b.isPinned;
            if (a.isSelected != b.isSelected) return a.isSelected > b.isSelected;
            return a.distKm < b.distKm;
        });

        struct Box { int x, y, w, h; };
        std::vector<Box> placed;
        placed.push_back({RADAR_X + 6, RADAR_Y + 6, 114, 28});
        if (!pinnedQuery.isEmpty()) placed.push_back({RADAR_X + RADAR_SIZE - 128, RADAR_Y + 6, 122, 28});

        const int maxLabels = 9;
        int drawn = 0;
        const int offsets[8][2] = {
            { 10, -14}, { 10,   4}, {-10, -14}, {-10,   4},
            {  0, -28}, {  0,  12}, { 12, -24}, {-12, -24}
        };

        Ui::SetFont(backbuffer, FONT_XS);
        for (const auto& c : candidates) {
            if (drawn >= maxLabels && !c.isSelected && !c.isPinned) break;
            auto it = trackedAircraft.find(c.icao);
            if (it == trackedAircraft.end()) continue;
            const TrackedAircraft& tr = it->second;

            String l1 = !tr.state.callsign.isEmpty() ? tr.state.callsign : tr.state.icao24;
            if (!tr.state.typeCode.isEmpty()) l1 += " · " + tr.state.typeCode;
            String l2 = FormatAltCompact(tr.state.baroAltitude, units, tr.state.onGround);

            int lw = max(static_cast<int>(backbuffer.textWidth(l1)), static_cast<int>(backbuffer.textWidth(l2))) + 10;
            int lh = 26;

            bool ok = false;
            int bx = 0, by = 0;
            for (int p = 0; p < 8; ++p) {
                int ox = offsets[p][0];
                int oy = offsets[p][1];
                int candX = (ox < 0) ? (c.x + ox - lw) : (ox == 0 ? c.x - lw / 2 : c.x + ox);
                int candY = c.y + oy;

                if (candX < RADAR_X + 6 || candX + lw > RADAR_X + RADAR_SIZE - 6) continue;
                if (candY < RADAR_Y + 6 || candY + lh > RADAR_Y + RADAR_SIZE - 6) continue;
                auto inCircle = [&](int px, int py) {
                    int dx = px - RADAR_CENTRE_X, dy = py - RADAR_CENTRE_Y;
                    return dx * dx + dy * dy <= (RADAR_RADIUS - 4) * (RADAR_RADIUS - 4);
                };
                if (!inCircle(candX, candY) || !inCircle(candX + lw, candY) ||
                    !inCircle(candX, candY + lh) || !inCircle(candX + lw, candY + lh)) continue;

                bool overlaps = false;
                for (const auto& b : placed) {
                    if (candX < b.x + b.w + 3 && candX + lw + 3 > b.x &&
                        candY < b.y + b.h + 3 && candY + lh + 3 > b.y) {
                        overlaps = true;
                        break;
                    }
                }
                if (!overlaps) {
                    bx = candX; by = candY; ok = true;
                    break;
                }
            }

            if (!ok && (c.isSelected || c.isPinned)) {
                bx = constrain(c.x + 10, RADAR_X + 8, RADAR_X + RADAR_SIZE - lw - 8);
                by = constrain(c.y - 12, RADAR_Y + 36, RADAR_Y + RADAR_SIZE - lh - 8);
                ok = true;
            }
            if (!ok) continue;

            placed.push_back({bx, by, lw, lh});
            cachedRadarLabels.push_back({bx, by, lw, lh, l1, l2, c.isSelected || c.isPinned, c.isPinned});
            drawn++;
        }
    }

    if (displayInfoText && !cachedRadarLabels.empty()) {
        Ui::SetFont(backbuffer, FONT_XS);
        for (const auto& lbl : cachedRadarLabels) {
            uint32_t pillBg = lbl.highlight
                ? Ui::Blend(theme.bgPrimary, theme.bgHeader, 220)
                : Ui::Blend(theme.bgPrimary, theme.bgSecondary, 200);
            backbuffer.fillRoundRect(lbl.bx, lbl.by, lbl.lw, lbl.lh, 4, pillBg);
            if (lbl.highlight) {
                backbuffer.drawRoundRect(lbl.bx, lbl.by, lbl.lw, lbl.lh, 4, lbl.pinned ? theme.textPinned : theme.aircraftSelected);
            }
            backbuffer.setTextColor(lbl.highlight ? theme.textPrimary : theme.textSecondary);
            backbuffer.drawString(lbl.l1, lbl.bx + 5, lbl.by + 2);
            backbuffer.setTextColor(theme.textMuted);
            backbuffer.drawString(lbl.l2, lbl.bx + 5, lbl.by + 13);
        }
    }

    backbuffer.clearClipRect();

    // Outer frame border around radar box
    backbuffer.drawRoundRect(RADAR_X, RADAR_Y, RADAR_SIZE, RADAR_SIZE, Ui::RAD_MD, theme.borderSecondary);

    // Top-left AIRBORNE badge (drawn above everything)
    Ui::DrawPill(backbuffer, RADAR_X + 8, RADAR_Y + 8, 22,
                 String(GetSortedActiveFlights().size()) + " AIRBORNE",
                 theme.bgHeader, theme.borderSecondary, Ui::HeaderTextPrimary(theme), 120);

    if (!pinnedQuery.isEmpty()) {
        Ui::SetFont(backbuffer, FONT_XS);
        String pinLbl = "PIN " + pinnedQuery;
        int pw = min(130, static_cast<int>(backbuffer.textWidth(pinLbl)) + 16);
        Ui::DrawPill(backbuffer, RADAR_X + RADAR_SIZE - pw - 8, RADAR_Y + 8, 22,
                     pinLbl, theme.bgHeader, theme.textPinned, theme.textPinned, 130);
    }
#endif
}

void AircraftManager::DrawIdleWelcomePanel(LGFX_Sprite& buf, const ThemePalette& theme) const
{
    const int px = 436, py = 8, pw = 356, ph = 418;

    Ui::DrawCard(buf, px, py, pw, ph, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    // Header banner (54px)
    buf.fillRoundRect(px + 2, py + 2, pw - 4, 54, Ui::RAD_MD - 2, theme.bgHeader);
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    buf.drawString(Ui::Ellipsize(buf, giftTitle, pw - 28, "welcome-title"), px + 14, py + 8);

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawString(Ui::Ellipsize(buf, giftSubtitle, pw - 28, "welcome-sub"), px + 14, py + 34);

    int y = py + 66;
    const int x = px + 14;
    const int innerW = pw - 28;

    // Status message
    Ui::SetFont(buf, FONT_SM);
    if (!HasLocationConfigured()) {
        buf.setTextColor(theme.textWarning);
        buf.drawString("Setup Required: Scan QR Below", x, y);
        y += 19;
        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        buf.drawString("Set home coordinates with 1 tap on your phone", x, y);
        y += 16;
    } else {
        buf.setTextColor(theme.textAccent);
        size_t activeCount = GetSortedActiveFlights().size();
        if (activeCount == 0) {
            buf.drawString("Scanning local airspace...", x, y);
        } else {
            buf.drawString(String(activeCount) + " aircraft in range - tap to inspect", x, y);
        }
        y += 19;
        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        char coordBuf[64];
        float rangeDist = ConvertDistance(static_cast<float>(rad * 111.32));
        snprintf(coordBuf, sizeof(coordBuf), "Home: %.3f, %.3f | Range: %.0f %s",
            lat, lon, rangeDist, DistUnit().c_str());
        buf.drawString(Ui::Ellipsize(buf, coordBuf, innerW, "welcome-coord"), x, y);
        y += 16;
    }

    buf.drawFastHLine(x, y, innerW, theme.borderSecondary);
    y += 10;

    // Mini Spotter Stats summary card (74px)
    Ui::DrawCard(buf, x, y, innerW, 74, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textAccent);
    buf.drawString("SESSION SPOTTER SUMMARY", x + 10, y + 8);

    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textPrimary);
    buf.drawString("Spotted: " + String(stats.totalUniqueSeen), x + 10, y + 24);
    Ui::SetFont(buf, FONT_SM);
    if (stats.closestDistKm < 99999.0f) {
        String closeStr = "Closest: " + String(ConvertDistance(stats.closestDistKm), 1) + " " + DistUnit() + " (" + stats.closestCallsign + ")";
        buf.drawString(Ui::Ellipsize(buf, closeStr, innerW - 20, "welcome-close"), x + 10, y + 48);
    } else {
        buf.setTextColor(theme.textMuted);
        buf.drawString("Waiting for first flyover...", x + 10, y + 48);
    }
    y += 84;

    // Phone Setup & Live Remote Control QR Code box (166px)
    Ui::DrawCard(buf, x, y, innerW, 166, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);

    String ipStr = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : "microradar.local";
    String qrUrl = "http://" + ipStr + "/";

    const int qrBoxSize = 128;
    const int qrX = x + 14;
    const int qrY = y + 19;
    buf.fillRoundRect(qrX - 6, qrY - 6, qrBoxSize + 12, qrBoxSize + 12, 4, lgfx::color888(255, 255, 255));
    buf.qrcode(qrUrl, qrX, qrY, qrBoxSize, 3);

    int infoX = qrX + qrBoxSize + 16;
    int infoW = (px + pw - 18) - infoX;
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textPrimary);
    buf.drawString("Phone Remote", infoX, y + 16);
    buf.drawString("& Easy Setup", infoX, y + 36);

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textSecondary);
    DrawWrappedText(buf, infoX, y + 62, "Scan QR to switch themes, pin a flight, or set GPS.", infoW, 14, 4);

    buf.setTextColor(theme.textAccent);
    buf.drawString("microradar.local", infoX, y + 124);
    buf.setTextColor(theme.textMuted);
    buf.drawString(Ui::Ellipsize(buf, ipStr, infoW, "welcome-ip"), infoX, y + 140);
}

void AircraftManager::DrawFlightDetail(LGFX_Sprite& buf)
{
    if (selectedIcao.isEmpty()) return;

    auto it = trackedAircraft.find(selectedIcao);
    const RareCatchEntry* rareFallback = (it == trackedAircraft.end()) ? FindRareCatch(selectedIcao) : nullptr;
    if (it == trackedAircraft.end() && (!rareFallback || rareFallback->snapshot.icao24.isEmpty())) return;

    TrackedAircraft snapshotTracked(rareFallback ? rareFallback->snapshot : it->second.state, millis());
    const TrackedAircraft& tracked = (it != trackedAircraft.end()) ? it->second : snapshotTracked;
    const ThemePalette& theme = GetTheme();

    const int px = 436, py = 8, pw = 356, ph = 418;
    const int x = px + 12;
    const int innerW = pw - 24; // 332px

    Ui::DrawCard(buf, px, py, pw, ph, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    AirlineInfo airline = AviationCatalog::LookupAirlineInfo(tracked.state.callsign, tracked.state.operatorName);
    AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(
        tracked.state.typeCode,
        tracked.state.typeDescription,
        tracked.state.emitterCategory
    );
    bool isPinned = (!pinnedIcao.isEmpty() && selectedIcao == pinnedIcao);

    // 1. Top Header Strip (54px): Logo Plate + Callsign + Short Airline + Close/Badge
    buf.fillRoundRect(px + 2, py + 2, pw - 4, 54, Ui::RAD_MD - 2, theme.bgHeader);
    mediaCache.DrawCarrierBadge(buf, x, py + 12, 66, 32, airline, theme);

    int titleX = x + 74;
    String mainCall = !tracked.state.callsign.isEmpty() ? tracked.state.callsign : selectedIcao;

    // Pin icon button + Close button (×) on top right
    Ui::DrawPinButton(buf, px + pw - 74, py + 12, 28, 28, isPinned, theme);
    buf.fillRoundRect(px + pw - 40, py + 12, 28, 28, 6, Ui::Blend(theme.bgHeader, theme.bgSecondary, 140));
    buf.drawRoundRect(px + pw - 40, py + 12, 28, 28, 6, theme.borderSecondary);
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawCentreString("×", px + pw - 26, py + 16);
    int rightReserve = 82;

    const Ui::FontRole callRoles[2] = { FONT_LG, FONT_MD };
    String fitCall = Ui::FitText(buf, mainCall, innerW - 74 - rightReserve, callRoles, 2, "card-call");
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    buf.drawString(fitCall, titleX, py + 8);

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    String shortCarrier = ShortAirlineName(airline.name);
    buf.drawString(Ui::Ellipsize(buf, shortCarrier, innerW - 74 - rightReserve, "card-airline"), titleX, py + 33);

    int y = py + 64;

    // 2. Hero Aircraft Photo / Shimmer Silhouette Box (332 x 142)
    const int heroH = 142;
    mediaCache.DrawAircraftVisual(
        buf, x, y, innerW, heroH,
        selectedIcao, tracked.state.registration,
        typeInfo, theme, true
    );

    // Rare catch or emergency squawk badge on top-left of hero image
    const bool isEmergency = (tracked.state.squawk == "7700" || tracked.state.squawk == "7600" || tracked.state.squawk == "7500");
    if (isEmergency) {
        Ui::DrawPill(buf, x + 6, y + 8, 20, "EMERG " + tracked.state.squawk, theme.textWarning, theme.textWarning, lgfx::color888(15, 15, 20), 100);
    } else if (typeInfo.isRareCatch && !typeInfo.rareBadge.isEmpty()) {
        Ui::DrawPill(buf, x + 6, y + 8, 20, typeInfo.rareBadge, theme.textWarning, theme.textWarning, lgfx::color888(15, 15, 20), 86);
    }

    // Distance & Bearing pill on top-right of hero image
    if (HasLocationConfigured()) {
        auto [predLat, predLon] = tracked.GetDisplayPosition();
        float distKm = AviationCatalog::ComputeDistanceKm(lat, lon, predLat, predLon);
        float brg = AviationCatalog::ComputeBearingDeg(lat, lon, predLat, predLon);
        String distText = String(ConvertDistance(distKm), distKm < 10.0f ? 1 : 0) + " " + DistUnit() + " " + AviationCatalog::BearingToCardinal(brg);
        Ui::SetFont(buf, FONT_XS);
        int pwPill = max(56, static_cast<int>(buf.textWidth(distText)) + 16);
        Ui::DrawPill(buf, x + innerW - pwPill - 6, y + 8, 20, distText, theme.bgHeader, theme.borderSecondary, Ui::HeaderTextPrimary(theme), 120);
    }

    y += heroH + 8;

    // 3. Route Block (332 x 84) — zero overlap between progress bar, time left, and single city line
    const int routeH = 84;
    Ui::DrawCard(buf, x, y, innerW, routeH, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);

    String depCode = !selectedDetail.departureAirport.isEmpty() ? selectedDetail.departureAirport : "---";
    String arrCode = !selectedDetail.arrivalAirport.isEmpty() ? selectedDetail.arrivalAirport : "---";

    Ui::SetFont(buf, FONT_XL);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(depCode, x + 12, y + 6);
    buf.drawRightString(arrCode, x + innerW - 12, y + 6);
    const int depW = static_cast<int>(buf.textWidth(depCode));
    const int arrW = static_cast<int>(buf.textWidth(arrCode));
    const int barX = x + 12 + depW + 10;
    const int barW = (x + innerW - 12 - arrW - 10) - barX;

    auto [curLat, curLon] = tracked.GetDisplayPosition();
    float totalKm = 0.0f, remKm = 0.0f;
    float progressPct = AviationCatalog::ComputeRouteProgressPct(
        selectedDetail.depLat, selectedDetail.depLon,
        selectedDetail.arrLat, selectedDetail.arrLon,
        curLat, curLon, totalKm, remKm
    );

    if (barW >= 24) {
        VectorArt::DrawRouteProgressBar(buf, barX, y + 16, barW, progressPct, theme);
    }

    Ui::SetFont(buf, FONT_XS);
    if (progressPct >= 0.0f && remKm > 0.0f) {
        String remText = String(ConvertDistance(remKm), 0) + " " + DistUnit() + " left";
        if (tracked.state.velocity > 25.0f) {
            int remMins = static_cast<int>((remKm * 1000.0f) / (tracked.state.velocity * 60.0f));
            if (remMins >= 60) {
                remText += " · " + String(remMins / 60) + "h " + String(remMins % 60) + "m";
            } else if (remMins > 0) {
                remText += " · " + String(remMins) + "m";
            }
        }
        buf.setTextColor(theme.textAccent);
        buf.drawCentreString(remText, x + innerW / 2, y + 36);
    } else {
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString(
            selectedDetail.loaded ? "Direct route" : (selectedDetail.attempted ? "Local flight" : "Looking up route..."),
            x + innerW / 2, y + 36);
    }

    // Single clean city-to-city line (no duplicate airport lines)
    String depCity = !selectedDetail.departureCity.isEmpty() ? selectedDetail.departureCity : selectedDetail.departureAirportFull;
    String arrCity = !selectedDetail.arrivalCity.isEmpty()   ? selectedDetail.arrivalCity   : selectedDetail.arrivalAirportFull;
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textSecondary);
    if (!depCity.isEmpty() || !arrCity.isEmpty()) {
        String pair = (depCity.isEmpty() ? String("Origin") : depCity) + " -> " + (arrCity.isEmpty() ? String("Destination") : arrCity);
        buf.drawCentreString(Ui::Ellipsize(buf, pair, innerW - 20, "card-cities"), x + innerW / 2, y + 58);
    } else {
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString("Live ADS-B track", x + innerW / 2, y + 58);
    }

    y += routeH + 8;

    // 4. 2x3 StatTile Grid (3 cols x 2 rows = 6 tiles, 106x52 each)
    const int gap = 6;
    const int cellW = (innerW - gap * 2) / 3; // 106px
    const int cellH = 52;

    String altStr = FormatAltCompact(tracked.state.baroAltitude, units, tracked.state.onGround);
    String spdStr = String(ConvertSpeed(tracked.state.velocity), 0) + " " + SpeedUnit();

    String vrStr = "LEVEL";
    int vrDir = 0;
    if (std::abs(tracked.state.verticalRate) >= 0.5f && std::abs(tracked.state.verticalRate) <= 60.0f) {
        float vr = ConvertAltitude(tracked.state.verticalRate) * 60.0f;
        vrStr = String(vr > 0 ? "+" : "") + String(vr, 0) + "/m";
        vrDir = (tracked.state.verticalRate > 0) ? 1 : -1;
    }

    String hdgCard = AviationCatalog::BearingToCardinal(tracked.state.trueTrack);
    String hdgStr  = String(tracked.state.trueTrack, 0) + "°";

    String regOrHex = !tracked.state.registration.isEmpty() ? tracked.state.registration : selectedIcao;
    regOrHex.toUpperCase();
    String sqkStr = !tracked.state.squawk.isEmpty() ? tracked.state.squawk : selectedIcao;

    Ui::DrawStatTile(buf, x,                   y, cellW, cellH, "ALT",     altStr,   "", theme, FONT_MD);
    Ui::DrawStatTile(buf, x + (cellW + gap),   y, cellW, cellH, "SPEED",   spdStr,   "", theme, FONT_MD);
    Ui::DrawStatTile(buf, x + (cellW + gap)*2, y, cellW, cellH, "V/S",     vrStr,    "", theme, FONT_MD);
    uint32_t vrCol = (vrDir > 0) ? theme.textAccent : ((vrDir < 0) ? theme.textWarning : theme.textMuted);
    Ui::DrawVerticalArrow(buf, x + (cellW + gap) * 2 + cellW - 13, y + 12, vrDir, vrCol);

    y += cellH + gap;
    Ui::DrawStatTile(buf, x,                   y, cellW, cellH, "HDG",     hdgStr,   hdgCard, theme, FONT_MD);
    Ui::DrawStatTile(buf, x + (cellW + gap),   y, cellW, cellH, "REG",     regOrHex, "", theme, FONT_MD);
    Ui::DrawStatTile(buf, x + (cellW + gap)*2, y, cellW, cellH, !tracked.state.squawk.isEmpty() ? "SQUAWK" : "HEX", sqkStr, "", theme, FONT_MD);
}

void AircraftManager::DrawDepartureBoardView(LGFX_Sprite& buf, const ThemePalette& theme)
{
    const int bx = 8, by = 8, bw = 784, bh = 418;

    Ui::DrawCard(buf, bx, by, bw, bh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    // Top Terminal Header Banner (44px)
    buf.fillRoundRect(bx + 2, by + 2, bw - 4, 44, Ui::RAD_MD - 2, theme.bgHeader);
    Ui::DrawPlaneGlyph(buf, bx + 24, by + 24, theme.textAccent, 11);

    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    String hdrTitle = Ui::Ellipsize(buf, giftTitle, 280, "board-title");
    buf.drawString(hdrTitle, bx + 44, by + 13);
    int titleEndX = bx + 44 + static_cast<int>(buf.textWidth(hdrTitle)) + 12;

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawString("LIVE OVERHEAD", titleEndX, by + 18);

    // Live UTC / Local clock on right of header
    time_t nowUtc = time(nullptr);
    char clockText[32] = "LIVE";
    if (nowUtc > 1700000000) {
        time_t localT = nowUtc + (tzOffsetMinutes * 60);
        struct tm tmbuf;
        gmtime_r(&localT, &tmbuf);
        strftime(clockText, sizeof(clockText), use24HourClock ? "%H:%M:%S" : "%I:%M:%S %p", &tmbuf);
    }
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(theme.textAccent);
    buf.drawRightString(clockText, bx + bw - 14, by + 13);

    // Column Header Bar (22px)
    const int colY = by + 48;
    buf.fillRect(bx + 2, colY, bw - 4, 22, theme.bgSecondary);
    buf.drawFastHLine(bx + 2, colY + 22, bw - 4, theme.borderSecondary);

    const int cCarrier = bx + 14;
    const int cFlight  = bx + 184;
    const int cRoute   = bx + 274;
    const int cType    = bx + 438;
    const int cAlt     = bx + 556;
    const int cSpeed   = bx + 644;
    const int cDist    = bx + 718;

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("CARRIER",       cCarrier, colY + 6);
    buf.drawString("FLIGHT",        cFlight,  colY + 6);
    buf.drawString("ROUTE",         cRoute,   colY + 6);
    buf.drawString("AIRCRAFT",      cType,    colY + 6);
    buf.drawString("ALTITUDE",      cAlt,     colY + 6);
    buf.drawString("SPEED",         cSpeed,   colY + 6);
    buf.drawString("DIST",          cDist,    colY + 6);

    auto list = GetSortedActiveFlights();
    const int rowStartY = by + 72;
    const int rowH = 46;
    const int maxRows = 7;

    if (list.empty()) {
        Ui::SetFont(buf, FONT_LG);
        if (!HasLocationConfigured()) {
            buf.setTextColor(theme.textWarning);
            buf.drawCentreString("SETUP REQUIRED — SET HOME LOCATION", bx + bw / 2, by + bh / 2 - 22);
            Ui::SetFont(buf, FONT_SM);
            buf.setTextColor(theme.textSecondary);
            buf.drawCentreString("Tap the IP chip below for QR code, or open http://microradar.local", bx + bw / 2, by + bh / 2 + 12);
        } else {
            buf.setTextColor(theme.textMuted);
            buf.drawCentreString("NO AIRCRAFT IN RANGE", bx + bw / 2, by + bh / 2 - 18);
            Ui::SetFont(buf, FONT_SM);
            buf.setTextColor(theme.textSecondary);
            buf.drawCentreString("Increase zoom radius or pin a flight at http://microradar.local", bx + bw / 2, by + bh / 2 + 14);
        }
        return;
    }

    // Passively queue route lookup for the top un-attempted row every cooldown interval
    unsigned long now = millis();
    if (now - lastRouteLookupMs >= ROUTE_LOOKUP_COOLDOWN_MS) {
        for (size_t i = 0; i < min((size_t)maxRows, list.size()); ++i) {
            const String& icao = list[i].icao;
            auto cached = flightDetailCache.find(icao);
            if (cached == flightDetailCache.end() && !net.IsInflight("detail:" + icao)) {
                lastRouteLookupMs = now;
                RequestFlightDetail(icao, false, NetWorker::PRIO_PREFETCH);
                break;
            }
        }
    }

    const Ui::FontRole cellRoles[2] = { FONT_SM, FONT_XS };
    const Ui::FontRole numRoles[2]  = { FONT_MONO, FONT_XS };

    for (int i = 0; i < maxRows && i < (int)list.size(); ++i) {
        const auto& item = list[i];
        auto it = trackedAircraft.find(item.icao);
        if (it == trackedAircraft.end()) continue;
        const TrackedAircraft& tracked = it->second;

        int ry = rowStartY + i * rowH;
        bool isSel = (item.icao == selectedIcao);

        // Clean alternating surface rows + thin bottom separator (no hinge line)
        uint32_t rowBg = isSel ? Ui::Blend(theme.bgCard, theme.bgHeader, 190)
                               : ((i % 2 == 0) ? theme.bgCard : theme.bgRowAlt);
        buf.fillRect(bx + 4, ry, bw - 8, rowH - 1, rowBg);
        buf.drawFastHLine(bx + 12, ry + rowH - 1, bw - 24, theme.gridLine);
        if (isSel || item.isPinned) {
            buf.fillRect(bx + 4, ry + 4, 3, rowH - 9, item.isPinned ? theme.textPinned : theme.textAccent);
        }

        AirlineInfo airline = AviationCatalog::LookupAirlineInfo(tracked.state.callsign, tracked.state.operatorName);
        AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(
            tracked.state.typeCode,
            tracked.state.typeDescription,
            tracked.state.emitterCategory
        );

        uint32_t rowTextPrim = (isSel && theme.isLight) ? Ui::HeaderTextPrimary(theme) : theme.textPrimary;
        uint32_t rowTextSec  = (isSel && theme.isLight) ? Ui::HeaderTextSecondary(theme) : theme.textSecondary;

        // 1. Carrier Logo Plate + Short Name + Reg
        mediaCache.DrawCarrierBadge(buf, cCarrier, ry + 7, 62, 30, airline, theme);
        String carrierName = ShortAirlineName(airline.name);
        String fitCarrier = Ui::FitText(buf, carrierName, 96, cellRoles, 2, "board-carrier");
        buf.setTextColor(rowTextPrim);
        buf.drawString(fitCarrier, cCarrier + 68, ry + 8);

        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        String regOrHex = !tracked.state.registration.isEmpty() ? tracked.state.registration : item.icao;
        regOrHex.toUpperCase();
        buf.drawString(Ui::Ellipsize(buf, regOrHex, 96, "board-reg"), cCarrier + 68, ry + 26);

        // 2. Flight / Callsign Chip
        String callStr = !tracked.state.callsign.isEmpty() ? tracked.state.callsign : regOrHex;
        buf.fillRoundRect(cFlight, ry + 8, 82, 28, 4, theme.bgSecondary);
        buf.drawRoundRect(cFlight, ry + 8, 82, 28, 4, theme.borderSecondary);
        String fitCall = Ui::FitText(buf, callStr, 72, numRoles, 2, "board-flight");
        buf.setTextColor(item.isPinned ? theme.textPinned : theme.textAccent);
        buf.drawCentreString(fitCall, cFlight + 41, ry + 22 - buf.fontHeight() / 2);

        // 3. Route (DEP -> ARR + City pair)
        auto routeIt = flightDetailCache.find(item.icao);
        if (routeIt != flightDetailCache.end() && routeIt->second.loaded) {
            String dep = !routeIt->second.departureAirport.isEmpty() ? routeIt->second.departureAirport : "---";
            String arr = !routeIt->second.arrivalAirport.isEmpty() ? routeIt->second.arrivalAirport : "---";
            Ui::SetFont(buf, FONT_MONO);
            buf.setTextColor(rowTextPrim);
            buf.drawString(dep + " -> " + arr, cRoute, ry + 7);

            Ui::SetFont(buf, FONT_XS);
            buf.setTextColor(theme.textMuted);
            String cityPair = (!routeIt->second.departureCity.isEmpty() ? routeIt->second.departureCity : dep)
                            + " to "
                            + (!routeIt->second.arrivalCity.isEmpty() ? routeIt->second.arrivalCity : arr);
            buf.drawString(Ui::Ellipsize(buf, cityPair, 154, "board-city"), cRoute, ry + 26);
        } else if (routeIt == flightDetailCache.end()) {
            Ui::SetFont(buf, FONT_XS);
            buf.setTextColor(theme.textMuted);
            buf.drawString("Looking up route...", cRoute, ry + 17);
        } else {
            Ui::SetFont(buf, FONT_XS);
            buf.setTextColor(theme.textMuted);
            buf.drawString("Local flight", cRoute, ry + 17);
        }

        // 4. Aircraft Type
        String modelShort = !tracked.state.typeCode.isEmpty() ? tracked.state.typeCode : "----";
        Ui::SetFont(buf, FONT_MONO);
        buf.setTextColor(rowTextSec);
        buf.drawString(Ui::Ellipsize(buf, modelShort, 108, "board-typecode"), cType, ry + 7);

        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(typeInfo.isRareCatch ? theme.textWarning : theme.textMuted);
        buf.drawString(Ui::Ellipsize(buf, FriendlyTypeName(typeInfo), 110, "board-typename"), cType, ry + 26);

        // 5. Altitude
        String altStr = FormatAltCompact(tracked.state.baroAltitude, units, tracked.state.onGround);
        String fitAlt = Ui::FitText(buf, altStr, 80, numRoles, 2, "board-alt");
        buf.setTextColor(rowTextPrim);
        buf.drawString(fitAlt, cAlt, ry + 7);

        Ui::SetFont(buf, FONT_XS);
        if (std::abs(tracked.state.verticalRate) > 0.6f) {
            bool climb = tracked.state.verticalRate > 0;
            uint32_t vCol = climb ? theme.textAccent : theme.textWarning;
            Ui::DrawVerticalArrow(buf, cAlt + 5, ry + 32, climb ? 1 : -1, vCol);
            buf.setTextColor(vCol);
            buf.drawString(climb ? "CLIMB" : "DESC", cAlt + 14, ry + 26);
        } else {
            Ui::DrawVerticalArrow(buf, cAlt + 5, ry + 32, 0, theme.textMuted);
            buf.setTextColor(theme.textMuted);
            buf.drawString("LEVEL", cAlt + 14, ry + 26);
        }

        // 6. Ground Speed
        float spd = ConvertSpeed(tracked.state.velocity);
        String spdStr = String(spd, 0) + " " + SpeedUnit();
        String fitSpd = Ui::FitText(buf, spdStr, 66, numRoles, 2, "board-spd");
        buf.setTextColor(rowTextPrim);
        buf.drawString(fitSpd, cSpeed, ry + 7);

        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        buf.drawString(String(tracked.state.trueTrack, 0) + " deg", cSpeed, ry + 26);

        // 7. Distance & Compass Bearing
        float dVal = ConvertDistance(item.distKm);
        String distStr = String(dVal, dVal < 10.0f ? 1 : 0) + " " + DistUnit();
        String fitDist = Ui::FitText(buf, distStr, 60, numRoles, 2, "board-dist");
        buf.setTextColor(theme.textAccent);
        buf.drawString(fitDist, cDist, ry + 7);

        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(rowTextSec);
        String brgStr = String(AviationCatalog::BearingToCardinal(item.bearingDeg)) + (item.isPinned ? " PIN" : "");
        buf.drawString(brgStr, cDist, ry + 26);
    }

    // Single quiet footer line
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("Tap any flight for full poster", bx + 14, by + bh - 18);
    String rightStat = "Session: " + String(stats.totalUniqueSeen) + " spotted";
    if (stats.closestDistKm < 99999.0f) {
        rightStat += " | Closest: " + String(ConvertDistance(stats.closestDistKm), 1) + " " + DistUnit() + " (" + stats.closestCallsign + ")";
    }
    buf.drawRightString(Ui::Ellipsize(buf, rightStat, 440, "board-footer"), bx + bw - 14, by + bh - 18);
}

void AircraftManager::DrawPortraitPosterView(LGFX_Sprite& buf, const ThemePalette& theme)
{
    const int bx = 8, by = 8, bw = 784, bh = 418;

    Ui::DrawCard(buf, bx, by, bw, bh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    const RareCatchEntry* rareFallback = nullptr;
    if (selectedIcao.isEmpty() ||
        (trackedAircraft.find(selectedIcao) == trackedAircraft.end() && !(rareFallback = FindRareCatch(selectedIcao)))) {
        auto list = GetSortedActiveFlights();
        if (!list.empty()) {
            selectedIcao = list[0].icao;
            auto cached = flightDetailCache.find(selectedIcao);
            if (cached != flightDetailCache.end() && cached->second.attempted) {
                selectedDetail = cached->second;
            } else if (millis() - lastRouteLookupMs >= ROUTE_LOOKUP_COOLDOWN_MS) {
                PopulateFlightDetail(selectedIcao, false);
            }
        }
    }

    auto it = trackedAircraft.find(selectedIcao);
    if (it == trackedAircraft.end() && !rareFallback) {
        rareFallback = FindRareCatch(selectedIcao);
    }
    if (it == trackedAircraft.end() && (!rareFallback || rareFallback->snapshot.icao24.isEmpty())) {
        DrawIdleWelcomePanel(buf, theme);
        VectorArt::DrawAircraftSilhouette(buf, 16, 16, 408, 402, SIL_WIDEBODY_TWIN, theme, "A35K", giftTitle + " | " + giftSubtitle, "SCANNING SKIES", true);
        return;
    }

    TrackedAircraft snapshotTracked(rareFallback ? rareFallback->snapshot : it->second.state, millis());
    const TrackedAircraft& tracked = (it != trackedAircraft.end()) ? it->second : snapshotTracked;
    AirlineInfo airline = AviationCatalog::LookupAirlineInfo(tracked.state.callsign, tracked.state.operatorName);
    AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(
        tracked.state.typeCode,
        tracked.state.typeDescription,
        tracked.state.emitterCategory
    );
    bool isPinned = (!pinnedIcao.isEmpty() && selectedIcao == pinnedIcao);

    // LEFT COLUMN (434px): Carrier Header + Hero Photo + Route Card
    const int lx = bx + 12;
    const int lw = 434;

    // 1. Carrier & Callsign Banner (62px)
    buf.fillRoundRect(lx, by + 10, lw, 62, Ui::RAD_SM, theme.bgHeader);
    mediaCache.DrawCarrierBadge(buf, lx + 10, by + 18, 90, 46, airline, theme);

    int hTextX = lx + 110;
    String mainCall = !tracked.state.callsign.isEmpty() ? tracked.state.callsign : selectedIcao;
    bool hasChip = (!airline.formattedFlight.isEmpty() && airline.formattedFlight != mainCall);
    int cw = 0;
    if (hasChip) {
        Ui::SetFont(buf, FONT_XS);
        cw = min(80, static_cast<int>(buf.textWidth(airline.formattedFlight)) + 14);
    }
    int chipReserve = hasChip ? (cw + 54) : 48;

    const Ui::FontRole pCallRoles[2] = { FONT_LG, FONT_MD };
    String fitCall = Ui::FitText(buf, mainCall, lw - 110 - chipReserve, pCallRoles, 2, "poster-call");
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    buf.drawString(fitCall, hTextX, by + 16);

    if (hasChip) {
        Ui::DrawPill(buf, lx + lw - cw - 46, by + 22, 22, airline.formattedFlight,
                     Ui::Blend(theme.bgHeader, theme.bgSecondary, 140), theme.borderSecondary, theme.textAccent, 80);
    }

    Ui::DrawPinButton(buf, lx + lw - 40, by + 18, 30, 30, isPinned, theme);

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawString(Ui::Ellipsize(buf, ShortAirlineName(airline.name), lw - 110 - 48, "poster-airline"), hTextX, by + 44);

    // 2. Hero Aircraft Visual (434 x 214)
    const int heroY = by + 80;
    const int heroH = 214;
    mediaCache.DrawAircraftVisual(
        buf, lx, heroY, lw, heroH,
        selectedIcao, tracked.state.registration,
        typeInfo, theme, true
    );

    const bool isEmergency = (tracked.state.squawk == "7700" || tracked.state.squawk == "7600" || tracked.state.squawk == "7500");
    if (isEmergency) {
        Ui::DrawPill(buf, lx + 10, heroY + 10, 22, "EMERGENCY SQK " + tracked.state.squawk, theme.textWarning, theme.textWarning, lgfx::color888(15, 15, 20), 160);
    } else if (isPinned) {
        Ui::DrawPill(buf, lx + 10, heroY + 10, 22, "PINNED FLIGHT", theme.textPinned, theme.textPinned, lgfx::color888(15, 15, 20), 130);
    } else if (typeInfo.isRareCatch && !typeInfo.rareBadge.isEmpty()) {
        Ui::DrawPill(buf, lx + 10, heroY + 10, 22, typeInfo.rareBadge, theme.textWarning, theme.textWarning, lgfx::color888(15, 15, 20), 130);
    }

    // 3. Route Poster Card (434 x 106)
    const int routeY = heroY + heroH + 8;
    const int routeH = 106;
    Ui::DrawCard(buf, lx, routeY, lw, routeH, theme.bgSecondary, theme.borderPrimary, Ui::RAD_SM);

    String depCode = !selectedDetail.departureAirport.isEmpty() ? selectedDetail.departureAirport : "---";
    String arrCode = !selectedDetail.arrivalAirport.isEmpty() ? selectedDetail.arrivalAirport : "---";

    Ui::SetFont(buf, FONT_XL);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(depCode, lx + 14, routeY + 10);
    buf.drawRightString(arrCode, lx + lw - 14, routeY + 10);
    const int depW = static_cast<int>(buf.textWidth(depCode));
    const int arrW = static_cast<int>(buf.textWidth(arrCode));
    const int barX = lx + 14 + depW + 12;
    const int barW = (lx + lw - 14 - arrW - 12) - barX;

    auto [curLat, curLon] = tracked.GetDisplayPosition();
    float totalKm = 0.0f, remKm = 0.0f;
    float progressPct = AviationCatalog::ComputeRouteProgressPct(
        selectedDetail.depLat, selectedDetail.depLon,
        selectedDetail.arrLat, selectedDetail.arrLon,
        curLat, curLon, totalKm, remKm
    );

    if (barW >= 24) {
        VectorArt::DrawRouteProgressBar(buf, barX, routeY + 22, barW, progressPct, theme);
    }

    Ui::SetFont(buf, FONT_XS);
    if (progressPct >= 0.0f) {
        String pctStr = String(progressPct, 0) + "% complete";
        if (remKm > 0.0f) {
            pctStr += " · " + String(ConvertDistance(remKm), 0) + " " + DistUnit() + " left";
        }
        buf.setTextColor(theme.textAccent);
        buf.drawCentreString(pctStr, lx + lw / 2, routeY + 42);
    } else {
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString(selectedDetail.loaded ? "En route" : (selectedDetail.attempted ? "Local flight" : "Looking up route..."), lx + lw / 2, routeY + 42);
    }

    // Clean single airport-to-airport line (no duplicate From/To clutter)
    String depLabel = !selectedDetail.departureAirportFull.isEmpty() ? selectedDetail.departureAirportFull
                    : (!selectedDetail.departureCity.isEmpty() ? selectedDetail.departureCity : "Origin");
    String arrLabel = !selectedDetail.arrivalAirportFull.isEmpty() ? selectedDetail.arrivalAirportFull
                    : (!selectedDetail.arrivalCity.isEmpty() ? selectedDetail.arrivalCity : "Destination");
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textSecondary);
    buf.drawString(Ui::Ellipsize(buf, depLabel + " -> " + arrLabel, lw - 28, "poster-route"), lx + 14, routeY + 72);

    // RIGHT COLUMN (316px wide): Aircraft Specs + 2x2 StatTiles + Mini Compass + Prev/Next Buttons
    const int rx = lx + lw + 12;
    const int rw = (bx + bw - 12) - rx;

    // Aircraft Model & Registration Banner (54px)
    Ui::DrawCard(buf, rx, by + 10, rw, 54, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("AIRCRAFT", rx + 10, by + 16);
    String regBadge = !tracked.state.registration.isEmpty() ? tracked.state.registration : selectedIcao;
    regBadge.toUpperCase();
    buf.setTextColor(theme.textAccent);
    buf.drawRightString(regBadge, rx + rw - 10, by + 16);

    const Ui::FontRole modelRoles[2] = { FONT_MD, FONT_SM };
    String fitModel = Ui::FitText(buf, FriendlyTypeName(typeInfo), rw - 20, modelRoles, 2, "poster-model");
    buf.setTextColor(theme.textPrimary);
    buf.drawString(fitModel, rx + 10, by + 33);

    // 2x2 StatTile Grid (54px tall each)
    const int tCellW = (rw - 8) / 2;
    const int tCellH = 54;
    int ty = by + 72;

    String altStr = FormatAltCompact(tracked.state.baroAltitude, units, tracked.state.onGround);
    String spdStr = String(ConvertSpeed(tracked.state.velocity), 0);
    float vrMin = ConvertAltitude(tracked.state.verticalRate) * 60.0f;
    int vrDir = 0;
    String vrStr = "LEVEL";
    if (std::abs(tracked.state.verticalRate) >= 0.5f && std::abs(tracked.state.verticalRate) <= 60.0f) {
        vrStr = String(vrMin > 0 ? "+" : "") + String(vrMin, 0);
        vrDir = (tracked.state.verticalRate > 0) ? 1 : -1;
    }

    float distKm = HasLocationConfigured() ? AviationCatalog::ComputeDistanceKm(lat, lon, curLat, curLon) : 0.0f;
    float brgDeg = HasLocationConfigured() ? AviationCatalog::ComputeBearingDeg(lat, lon, curLat, curLon) : 0.0f;

    Ui::DrawStatTile(buf, rx,              ty, tCellW, tCellH, "ALTITUDE",      altStr, "", theme, FONT_LG);
    Ui::DrawStatTile(buf, rx + tCellW + 8, ty, tCellW, tCellH, "GROUND SPEED",  spdStr, SpeedUnit(), theme, FONT_LG);
    ty += tCellH + 8;

    Ui::DrawStatTile(buf, rx,              ty, tCellW, tCellH, "VERT RATE",     vrStr,  AltUnit() + "/m", theme, FONT_LG);
    {
        uint32_t vrCol = (vrDir > 0) ? theme.textAccent : ((vrDir < 0) ? theme.textWarning : theme.textMuted);
        Ui::DrawVerticalArrow(buf, rx + tCellW - 14, ty + tCellH - 16, vrDir, vrCol);
    }
    Ui::DrawStatTile(buf, rx + tCellW + 8, ty, tCellW, tCellH, "HEADING",       String(tracked.state.trueTrack, 0) + "°",
                     AviationCatalog::BearingToCardinal(tracked.state.trueTrack), theme, FONT_LG);
    ty += tCellH + 8;

    // Mini Compass Radar Widget + Distance Card (112px)
    const int locH = 112;
    Ui::DrawCard(buf, rx, ty, rw, locH, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);

    float maxRangeKm = static_cast<float>(rad * 111.32);
    VectorArt::DrawMiniCompassRadar(buf, rx + 56, ty + locH / 2, 42, brgDeg, distKm, maxRangeKm, tracked.state.trueTrack, theme);

    int locTextX = rx + 110;
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("DISTANCE FROM HOME", locTextX, ty + 12);

    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(theme.textAccent);
    float dConv = ConvertDistance(distKm);
    buf.drawString(String(dConv, dConv < 10.0f ? 1 : 0) + " " + DistUnit(), locTextX, ty + 28);

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textPrimary);
    buf.drawString("Bearing: " + String(brgDeg, 0) + "° " + AviationCatalog::BearingToCardinal(brgDeg), locTextX, ty + 58);

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    String sqkInfo = "ICAO " + selectedIcao + (!tracked.state.squawk.isEmpty() ? (" · SQK " + tracked.state.squawk) : "");
    buf.drawString(Ui::Ellipsize(buf, sqkInfo, rw - 120, "poster-icao"), locTextX, ty + 84);

    ty += locH + 8;

    // < PREV FLIGHT and NEXT FLIGHT > buttons (40px touch target)
    const int btnW = (rw - 8) / 2;
    const int btnH = 40;
    const Ui::FontRole pBtnRoles[2] = { FONT_MD, FONT_SM };

    Ui::DrawCard(buf, rx, ty, btnW, btnH, theme.buttonBg, theme.buttonBorder, Ui::RAD_SM);
    Ui::DrawCard(buf, rx + btnW + 8, ty, btnW, btnH, theme.buttonBg, theme.buttonBorder, Ui::RAD_SM);

    buf.setTextColor(theme.buttonText);
    String prevLbl = Ui::FitText(buf, "← PREV", btnW - 12, pBtnRoles, 2, "poster-prev");
    buf.drawCentreString(prevLbl, rx + btnW / 2, ty + (btnH - buf.fontHeight()) / 2);
    String nextLbl = Ui::FitText(buf, "NEXT →", btnW - 12, pBtnRoles, 2, "poster-next");
    buf.drawCentreString(nextLbl, rx + btnW + 8 + btnW / 2, ty + (btnH - buf.fontHeight()) / 2);
}

void AircraftManager::DrawBoardingPassView(LGFX_Sprite& buf, const ThemePalette& theme)
{
    const int bx = 8, by = 8, bw = 784, bh = 418;
    Ui::DrawCard(buf, bx, by, bw, bh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    const RareCatchEntry* rareFallback = nullptr;
    if (selectedIcao.isEmpty() ||
        (trackedAircraft.find(selectedIcao) == trackedAircraft.end() && !(rareFallback = FindRareCatch(selectedIcao)))) {
        auto list = GetSortedActiveFlights();
        if (!list.empty()) {
            selectedIcao = list[0].icao;
            auto cached = flightDetailCache.find(selectedIcao);
            if (cached != flightDetailCache.end() && cached->second.attempted) {
                selectedDetail = cached->second;
            } else if (millis() - lastRouteLookupMs >= ROUTE_LOOKUP_COOLDOWN_MS) {
                PopulateFlightDetail(selectedIcao, false);
            }
        }
    }

    auto it = trackedAircraft.find(selectedIcao);
    if (it == trackedAircraft.end() && !rareFallback) rareFallback = FindRareCatch(selectedIcao);
    if (it == trackedAircraft.end() && (!rareFallback || rareFallback->snapshot.icao24.isEmpty())) {
        DrawIdleWelcomePanel(buf, theme);
        VectorArt::DrawAircraftSilhouette(buf, 16, 16, 408, 402, SIL_WIDEBODY_TWIN, theme, "A35K", giftTitle + " | BOARDING PASS", "SCANNING SKIES", true);
        return;
    }

    TrackedAircraft snapshotTracked(rareFallback ? rareFallback->snapshot : it->second.state, millis());
    const TrackedAircraft& tracked = (it != trackedAircraft.end()) ? it->second : snapshotTracked;
    AirlineInfo airline = AviationCatalog::LookupAirlineInfo(tracked.state.callsign, tracked.state.operatorName);
    AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(tracked.state.typeCode, tracked.state.typeDescription, tracked.state.emitterCategory);
    bool isPinned = (!pinnedIcao.isEmpty() && selectedIcao == pinnedIcao);

    const int stubX = bx + 542;
    const uint32_t hdrColor = airline.matched ? airline.primaryColor : theme.bgHeader;

    // Top airline-colored boarding pass header
    buf.fillRoundRect(bx + 2, by + 2, bw - 4, 62, Ui::RAD_MD - 2, hdrColor);
    mediaCache.DrawCarrierBadge(buf, bx + 16, by + 13, 84, 40, airline, theme);

    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(lgfx::color888(255, 255, 255));
    buf.drawString(Ui::Ellipsize(buf, ShortAirlineName(airline.name), 310, "ticket-airline"), bx + 112, by + 12);
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(lgfx::color888(220, 232, 245));
    buf.drawString("BOARDING PASS · LIVE ADS-B", bx + 112, by + 40);

    Ui::DrawPinButton(buf, stubX - 48, by + 18, 30, 30, isPinned, theme);

    // Stub header
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(lgfx::color888(255, 255, 255));
    String callStr = !tracked.state.callsign.isEmpty() ? tracked.state.callsign : selectedIcao;
    buf.drawString(Ui::Ellipsize(buf, callStr, 150, "ticket-stub-call"), stubX + 18, by + 14);
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(lgfx::color888(220, 232, 245));
    buf.drawString("BOARDING PASS", stubX + 18, by + 38);

    // Perforated vertical tear-off line + notches
    for (int py = by + 72; py < by + bh - 14; py += 12) {
        buf.drawFastVLine(stubX, py, 6, theme.borderPrimary);
    }
    buf.fillCircle(stubX, by, 10, theme.bgPrimary);
    buf.fillCircle(stubX, by + bh, 10, theme.bgPrimary);

    // Left main ticket: Giant DEP -> ARR
    const int lx = bx + 20;
    const int lw = stubX - lx - 20;
    String depCode = !selectedDetail.departureAirport.isEmpty() ? selectedDetail.departureAirport : "---";
    String arrCode = !selectedDetail.arrivalAirport.isEmpty() ? selectedDetail.arrivalAirport : "---";

    Ui::SetFont(buf, FONT_XL);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(depCode, lx, by + 84);
    buf.drawRightString(arrCode, lx + lw, by + 84);

    const int depW = static_cast<int>(buf.textWidth(depCode));
    const int arrW = static_cast<int>(buf.textWidth(arrCode));
    const int barX = lx + depW + 18;
    const int barW = (lx + lw - arrW - 18) - barX;

    auto [curLat, curLon] = tracked.GetDisplayPosition();
    float totalKm = 0.0f, remKm = 0.0f;
    float progressPct = AviationCatalog::ComputeRouteProgressPct(
        selectedDetail.depLat, selectedDetail.depLon,
        selectedDetail.arrLat, selectedDetail.arrLon,
        curLat, curLon, totalKm, remKm);
    if (barW >= 24) {
        VectorArt::DrawRouteProgressBar(buf, barX, by + 98, barW, progressPct, theme);
    }

    // City / airport names
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textSecondary);
    String depCity = !selectedDetail.departureCity.isEmpty() ? selectedDetail.departureCity
                   : (!selectedDetail.departureAirportFull.isEmpty() ? selectedDetail.departureAirportFull : "Origin");
    String arrCity = !selectedDetail.arrivalCity.isEmpty() ? selectedDetail.arrivalCity
                   : (!selectedDetail.arrivalAirportFull.isEmpty() ? selectedDetail.arrivalAirportFull : "Destination");
    buf.drawString(Ui::Ellipsize(buf, depCity, lw / 2 - 8, "ticket-dep"), lx, by + 130);
    buf.drawRightString(Ui::Ellipsize(buf, arrCity, lw / 2 - 8, "ticket-arr"), lx + lw, by + 130);

    // Ticket info grid (2 rows x 3 cols)
    int gy = by + 168;
    const int gW = (lw - 16) / 3;
    const int gH = 68;
    String regStr = !tracked.state.registration.isEmpty() ? tracked.state.registration : selectedIcao;
    regStr.toUpperCase();
    String altStr = FormatAltCompact(tracked.state.baroAltitude, units, tracked.state.onGround);
    String spdStr = String(ConvertSpeed(tracked.state.velocity), 0) + " " + SpeedUnit();
    float distKm = HasLocationConfigured() ? AviationCatalog::ComputeDistanceKm(lat, lon, curLat, curLon) : 0.0f;
    float brgDeg = HasLocationConfigured() ? AviationCatalog::ComputeBearingDeg(lat, lon, curLat, curLon) : 0.0f;
    String distStr = String(ConvertDistance(distKm), distKm < 10.0f ? 1 : 0) + " " + DistUnit();

    Ui::DrawStatTile(buf, lx,               gy, gW, gH, "FLIGHT",   callStr, airline.formattedFlight, theme, FONT_LG);
    Ui::DrawStatTile(buf, lx + gW + 8,      gy, gW, gH, "AIRCRAFT", FriendlyTypeName(typeInfo), typeInfo.code, theme, FONT_MD);
    Ui::DrawStatTile(buf, lx + (gW + 8)*2,  gy, gW, gH, "TAIL REG", regStr, !tracked.state.squawk.isEmpty() ? ("SQK " + tracked.state.squawk) : "", theme, FONT_MD);

    gy += gH + 10;
    Ui::DrawStatTile(buf, lx,               gy, gW, gH, "ALTITUDE", altStr, "", theme, FONT_LG);
    int vrDir = (std::abs(tracked.state.verticalRate) > 0.6f) ? (tracked.state.verticalRate > 0 ? 1 : -1) : 0;
    uint32_t vrCol = (vrDir > 0) ? theme.textAccent : ((vrDir < 0) ? theme.textWarning : theme.textMuted);
    Ui::DrawVerticalArrow(buf, lx + gW - 14, gy + 12, vrDir, vrCol);

    Ui::DrawStatTile(buf, lx + gW + 8,      gy, gW, gH, "SPEED",    spdStr, String(tracked.state.trueTrack, 0) + "° " + AviationCatalog::BearingToCardinal(tracked.state.trueTrack), theme, FONT_LG);
    Ui::DrawStatTile(buf, lx + (gW + 8)*2,  gy, gW, gH, "DISTANCE", distStr, AviationCatalog::BearingToCardinal(brgDeg), theme, FONT_LG);

    // Bottom status bar on main ticket
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    String remInfo = (progressPct >= 0.0f && remKm > 0.0f)
                   ? (String(progressPct, 0) + "% complete · " + String(ConvertDistance(remKm), 0) + " " + DistUnit() + " remaining")
                   : "Tap left/right to browse overhead flights";
    buf.drawString(remInfo, lx, by + bh - 26);

    // Right tear-off stub details + barcode
    const int sx = stubX + 18;
    const int sw = (bx + bw - 16) - sx;
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("ROUTE", sx, by + 80);
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(theme.textAccent);
    buf.drawString(depCode + " → " + arrCode, sx, by + 96);

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("GATE / ZONE", sx, by + 136);
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(distStr + " " + AviationCatalog::BearingToCardinal(brgDeg), sx, by + 152);

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawString("ALT / SPD", sx, by + 188);
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(altStr + " · " + spdStr, sx, by + 204);

    // Decorative vector barcode along bottom of stub
    const int barTop = by + 248;
    const int barH = bh - (barTop - by) - 24;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < selectedIcao.length(); ++i) hash = (hash ^ (uint8_t)selectedIcao[i]) * 16777619u;
    int cx = sx;
    while (cx < sx + sw - 4) {
        int w = 1 + (hash & 3);
        int gap = 2 + ((hash >> 2) & 2);
        if ((hash >> 4) & 1) {
            buf.fillRect(cx, barTop, w, barH, theme.textPrimary);
        }
        cx += w + gap;
        hash = hash * 1664525u + 1013904223u;
    }
}

void AircraftManager::DrawAmbientClockView(LGFX_Sprite& buf, const ThemePalette& theme)
{
    const int bx = 8, by = 8, bw = 784, bh = 418;
    Ui::DrawCard(buf, bx, by, bw, bh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    // Top subtle header strip
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textSecondary);
    buf.drawString(Ui::Ellipsize(buf, giftTitle, 320, "clock-title"), bx + 20, by + 18);

    auto list = GetSortedActiveFlights();
    String statPill = String(list.size()) + " AIRBORNE · " + String(stats.totalUniqueSeen) + " SPOTTED";
    Ui::DrawPill(buf, bx + bw - 210, by + 14, 24, statPill, theme.bgSecondary, theme.borderSecondary, theme.textAccent, 194);

    time_t nowUtc = time(nullptr);
    char timeBuf[24] = "--:--";
    char ampmBuf[8] = "";
    char dateBuf[48] = "Syncing clock...";

    if (nowUtc > 1700000000) {
        time_t localT = nowUtc + (tzOffsetMinutes * 60);
        struct tm tmbuf;
        gmtime_r(&localT, &tmbuf);
        if (use24HourClock) {
            strftime(timeBuf, sizeof(timeBuf), "%H:%M", &tmbuf);
        } else {
            strftime(timeBuf, sizeof(timeBuf), "%I:%M", &tmbuf);
            strftime(ampmBuf, sizeof(ampmBuf), "%p", &tmbuf);
        }
        strftime(dateBuf, sizeof(dateBuf), "%A, %d %B %Y", &tmbuf);
    }

    // Smooth anti-aliased 96px B612 typography
    Ui::SetFont(buf, FONT_CLOCK);
    buf.setTextSize(1);
    buf.setTextColor(theme.textPrimary);
    const int clockY = by + 84;
    const int clockCenterX = bx + bw / 2 - (ampmBuf[0] ? 26 : 0);
    const int timeW = static_cast<int>(buf.textWidth(timeBuf));
    buf.drawCentreString(timeBuf, clockCenterX, clockY);
    if (ampmBuf[0]) {
        Ui::SetFont(buf, FONT_LG);
        buf.setTextColor(theme.textAccent);
        buf.drawString(ampmBuf, clockCenterX + timeW / 2 + 10, clockY + 18);
    }

    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textSecondary);
    buf.drawCentreString(dateBuf, bx + bw / 2, by + 208);

    // Bottom Nearest Overhead Flight Strip (y = 302 .. 410)
    const int sy = by + 294;
    const int sh = 108;
    Ui::DrawCard(buf, bx + 18, sy, bw - 36, sh, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);

    if (!HasLocationConfigured()) {
        Ui::SetFont(buf, FONT_MD);
        buf.setTextColor(theme.textWarning);
        buf.drawCentreString("Set home location to show nearest flights overhead", bx + bw / 2, sy + 42);
        return;
    }

    if (list.empty()) {
        Ui::SetFont(buf, FONT_MD);
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString("Quiet skies — no aircraft currently in range", bx + bw / 2, sy + 42);
        return;
    }

    const auto& topItem = list[0];
    auto tIt = trackedAircraft.find(topItem.icao);
    if (tIt == trackedAircraft.end()) return;
    const TrackedAircraft& tr = tIt->second;

    AirlineInfo airline = AviationCatalog::LookupAirlineInfo(tr.state.callsign, tr.state.operatorName);
    AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(tr.state.typeCode, tr.state.typeDescription, tr.state.emitterCategory);
    mediaCache.DrawCarrierBadge(buf, bx + 34, sy + 24, 84, 42, airline, theme);

    String callStr = !tr.state.callsign.isEmpty() ? tr.state.callsign : topItem.icao;
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(theme.textPrimary);
    buf.drawString(callStr, bx + 134, sy + 16);

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textSecondary);
    buf.drawString(Ui::Ellipsize(buf, ShortAirlineName(airline.name) + " · " + FriendlyTypeName(typeInfo), 300, "clock-ac"), bx + 134, sy + 46);

    String routeStr = "Nearest overhead (tap for poster)";
    auto rIt = flightDetailCache.find(topItem.icao);
    if (rIt != flightDetailCache.end() && rIt->second.loaded) {
        String dep = !rIt->second.departureAirport.isEmpty() ? rIt->second.departureAirport : "---";
        String arr = !rIt->second.arrivalAirport.isEmpty() ? rIt->second.arrivalAirport : "---";
        routeStr = dep + " → " + arr;
        if (!rIt->second.departureCity.isEmpty() || !rIt->second.arrivalCity.isEmpty()) {
            routeStr += "  (" + rIt->second.departureCity + " to " + rIt->second.arrivalCity + ")";
        }
    }
    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textAccent);
    buf.drawString(Ui::Ellipsize(buf, routeStr, 350, "clock-route"), bx + 134, sy + 74);

    // Right side telemetry
    String altStr = FormatAltCompact(tr.state.baroAltitude, units, tr.state.onGround);
    String distStr = String(ConvertDistance(topItem.distKm), topItem.distKm < 10.0f ? 1 : 0) + " " + DistUnit() + " " + AviationCatalog::BearingToCardinal(topItem.bearingDeg);
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(theme.textAccent);
    buf.drawRightString(distStr, bx + bw - 34, sy + 18);

    int vrDir = (std::abs(tr.state.verticalRate) > 0.6f) ? (tr.state.verticalRate > 0 ? 1 : -1) : 0;
    uint32_t vrCol = (vrDir > 0) ? theme.textAccent : ((vrDir < 0) ? theme.textWarning : theme.textMuted);
    Ui::DrawVerticalArrow(buf, bx + bw - 42, sy + 56, vrDir, vrCol);
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textPrimary);
    buf.drawRightString(altStr, bx + bw - 56, sy + 48);
}

void AircraftManager::DrawStatsModal(LGFX_Sprite& buf, const ThemePalette& theme) const
{
    const int mx = 90, my = 28, mw = 620, mh = 376;

    // Shadow & card background
    buf.fillRoundRect(mx + 4, my + 4, mw, mh, Ui::RAD_MD, lgfx::color888(0, 0, 0));
    Ui::DrawCard(buf, mx, my, mw, mh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    buf.fillRoundRect(mx + 2, my + 2, mw - 4, 46, Ui::RAD_MD - 2, theme.bgHeader);
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    buf.drawString("SKY SPOTTER LOG & RECORDS", mx + 18, my + 12);

    buf.fillRoundRect(mx + mw - 40, my + 11, 28, 28, 6, Ui::Blend(theme.bgHeader, theme.bgSecondary, 140));
    buf.drawRoundRect(mx + mw - 40, my + 11, 28, 28, 6, theme.borderSecondary);
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawCentreString("×", mx + mw - 26, my + 15);

    // 4 Record Cards across the top
    const int cardY = my + 60;
    const int cardW = (mw - 36 - 24) / 4;
    const int cardH = 86;

    auto drawRecordCard = [&](int idx, const char* title, const String& bigVal, const String& sub) {
        int cx = mx + 18 + idx * (cardW + 8);
        Ui::DrawCard(buf, cx, cardY, cardW, cardH, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);
        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        buf.drawString(title, cx + 8, cardY + 8);
        const Ui::FontRole valRoles[3] = { FONT_LG, FONT_MONO, FONT_MD };
        String fitVal = Ui::FitText(buf, bigVal, cardW - 16, valRoles, 3, "stats-val");
        buf.setTextColor(theme.textAccent);
        buf.drawString(fitVal, cx + 8, cardY + 26);
        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textPrimary);
        buf.drawString(Ui::Ellipsize(buf, sub, cardW - 16, "stats-sub"), cx + 8, cardY + 58);
    };

    drawRecordCard(0, "TOTAL SPOTTED", String(stats.totalUniqueSeen), String(GetSortedActiveFlights().size()) + " active now");

    String closeVal = (stats.closestDistKm < 99999.0f)
        ? (String(ConvertDistance(stats.closestDistKm), 1) + " " + DistUnit())
        : "---";
    drawRecordCard(1, "CLOSEST FLYOVER", closeVal, stats.closestCallsign.isEmpty() ? "None yet" : (stats.closestCallsign + " " + stats.closestType));

    String highVal = (stats.highestAltM > 0.0f)
        ? (String(ConvertAltitude(stats.highestAltM), 0) + " " + AltUnit())
        : "---";
    drawRecordCard(2, "HIGHEST ALT", highVal, stats.highestCallsign.isEmpty() ? "None yet" : (stats.highestCallsign + " " + stats.highestType));

    String fastVal = (stats.fastestSpeedMps > 0.0f)
        ? (String(ConvertSpeed(stats.fastestSpeedMps), 0) + " " + SpeedUnit())
        : "---";
    drawRecordCard(3, "FASTEST SPEED", fastVal, stats.fastestCallsign.isEmpty() ? "None yet" : (stats.fastestCallsign + " " + stats.fastestType));

    // Rare Catches & Notable Aircraft section
    int ry = cardY + cardH + 16;
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textPrimary);
    buf.drawString("NOTABLE & RARE CATCHES (SUPERJUMBOS, HELICOPTERS, MILITARY)", mx + 18, ry);
    ry += 24;

    if (stats.rareCatches.empty()) {
        Ui::DrawCard(buf, mx + 18, ry, mw - 36, 130, theme.bgSecondary, theme.borderSecondary, Ui::RAD_SM);
        Ui::SetFont(buf, FONT_MD);
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString("No rare catches logged yet this session.", mx + mw / 2, ry + 40);
        Ui::SetFont(buf, FONT_XS);
        buf.drawCentreString("Watch for Airbus A380s, Boeing 747s, Helicopters & Military flights!", mx + mw / 2, ry + 72);
    } else {
        for (size_t i = 0; i < min((size_t)4, stats.rareCatches.size()); ++i) {
            const auto& rc = stats.rareCatches[i];
            int itemY = ry + i * 36;
            Ui::DrawCard(buf, mx + 18, itemY, mw - 36, 32, theme.bgSecondary, theme.borderSecondary, 4);

            buf.fillRoundRect(mx + 24, itemY + 6, 92, 20, 3, theme.textWarning);
            Ui::SetFont(buf, FONT_XS);
            buf.setTextColor(lgfx::color888(15, 15, 20));
            buf.drawCentreString(Ui::Ellipsize(buf, rc.badge, 86, "stats-badge"), mx + 70, itemY + 10);

            Ui::SetFont(buf, FONT_SM);
            buf.setTextColor(theme.textPrimary);
            buf.drawString(Ui::Ellipsize(buf, rc.callsign, 92, "stats-call"), mx + 126, itemY + 8);

            buf.setTextColor(theme.textSecondary);
            buf.drawString(Ui::Ellipsize(buf, rc.typeName, 210, "stats-type"), mx + 225, itemY + 8);

            buf.setTextColor(theme.textAccent);
            buf.drawRightString(String(ConvertDistance(rc.distKm), 1) + " " + DistUnit(), mx + mw - 46, itemY + 8);
            buf.drawRightString("›", mx + mw - 26, itemY + 8);
        }

        Ui::SetFont(buf, FONT_XS);
        buf.setTextColor(theme.textMuted);
        buf.drawCentreString("Tap any notable flight for poster", mx + mw / 2, my + mh - 20);
    }
}

void AircraftManager::DrawWifiModal(LGFX_Sprite& buf, const ThemePalette& theme) const
{
    const int mx = 110, my = 46, mw = 580, mh = 344;

    buf.fillRoundRect(mx + 4, my + 4, mw, mh, Ui::RAD_MD, lgfx::color888(0, 0, 0));
    Ui::DrawCard(buf, mx, my, mw, mh, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

    buf.fillRoundRect(mx + 2, my + 2, mw - 4, 46, Ui::RAD_MD - 2, theme.bgHeader);
    Ui::SetFont(buf, FONT_LG);
    buf.setTextColor(Ui::HeaderTextPrimary(theme));
    buf.drawString("PHONE REMOTE & WI-FI", mx + 18, my + 12);

    buf.fillRoundRect(mx + mw - 40, my + 11, 28, 28, 6, Ui::Blend(theme.bgHeader, theme.bgSecondary, 140));
    buf.drawRoundRect(mx + mw - 40, my + 11, 28, 28, 6, theme.borderSecondary);
    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(Ui::HeaderTextSecondary(theme));
    buf.drawCentreString("×", mx + mw - 26, my + 15);

    const bool connected = (WiFi.status() == WL_CONNECTED);
    String ipStr = connected ? WiFi.localIP().toString() : "microradar.local";
    String qrUrl = "http://" + ipStr + "/";

    // Left: Scannable QR code
    const int qrSize = 180;
    const int qrX = mx + 26;
    const int qrY = my + 74;
    buf.fillRoundRect(qrX - 10, qrY - 10, qrSize + 20, qrSize + 20, 8, lgfx::color888(255, 255, 255));
    buf.qrcode(qrUrl, qrX, qrY, qrSize, 3);

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    buf.drawCentreString("Scan with phone camera", qrX + qrSize / 2, qrY + qrSize + 18);

    // Right: Connection details & two-tap Wi-Fi reset
    const int tx = mx + 236;
    const int tw = mw - 258;
    int ty = my + 66;

    Ui::SetFont(buf, FONT_MD);
    buf.setTextColor(theme.textAccent);
    buf.drawString("http://microradar.local", tx, ty);
    ty += 24;

    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(theme.textPrimary);
    buf.drawString("IP Address: " + ipStr, tx, ty);
    ty += 22;

    String ssid = connected ? WiFi.SSID() : "Disconnected";
    int32_t rssi = WiFi.RSSI();
    String sigStr = !connected ? "Reconnecting..."
                  : (rssi >= -60) ? "Excellent"
                  : (rssi >= -70) ? "Good"
                  : (rssi >= -80) ? "Fair" : "Weak";
    buf.setTextColor(theme.textSecondary);
    buf.drawString(Ui::Ellipsize(buf, "Wi-Fi: " + ssid + " (" + sigStr + ")", tw, "wifi-ssid"), tx, ty);
    ty += 28;

    Ui::SetFont(buf, FONT_XS);
    buf.setTextColor(theme.textMuted);
    DrawWrappedText(buf, tx, ty, "Use your phone on the same Wi-Fi to change location, switch themes, pin flights, or set night hours.", tw, 15, 4);

    // Safe two-tap Reset Wi-Fi button
    const int btnY = my + mh - 60;
    const int btnH = 40;
    const bool confirming = (millis() < wifiResetConfirmUntilMs);
    uint32_t btnBg = confirming ? theme.textWarning : theme.buttonBg;
    uint32_t btnBd = confirming ? theme.textWarning : theme.buttonBorder;
    uint32_t btnFg = confirming ? lgfx::color888(15, 15, 20) : theme.buttonText;
    Ui::DrawCard(buf, tx, btnY, tw, btnH, btnBg, btnBd, Ui::RAD_SM);
    Ui::SetFont(buf, FONT_SM);
    buf.setTextColor(btnFg);
    buf.drawCentreString(confirming ? "TAP AGAIN TO CONFIRM WI-FI RESET" : "RESET WI-FI SETUP", tx + tw / 2, btnY + 12);
}

String AircraftManager::HitTestAircraft(int tapX, int tapY) const
{
#ifdef CROWPANEL_7
    if (tapX < RADAR_X || tapX >= RADAR_X + RADAR_SIZE ||
        tapY < RADAR_Y || tapY >= RADAR_Y + RADAR_SIZE) return "";
#endif
    String nearestIcao;
    float nearestDist = 1e9f;

    for (auto& [icao, tracked] : trackedAircraft) {
        bool isPinned = (!pinnedIcao.isEmpty() && icao == pinnedIcao);
        if (tracked.state.onGround && !isPinned) continue;
        auto [predLat, predLon] = tracked.GetDisplayPosition();
        auto [sx, sy] = ProjectCoordinateToScreen(predLat, predLon);

        const int textPadX = 75;
        const int textPadY = 32;
        const int bubblePad = 16;

        int left   = min(sx, sx + 5) - bubblePad;
        int right  = max(sx, sx + textPadX) + bubblePad;
        int top    = min(sy, sy + 5) - bubblePad;
        int bottom = max(sy, sy + textPadY) + bubblePad;

        if (tapX >= left && tapX <= right && tapY >= top && tapY <= bottom) {
            float ddx = sx - tapX;
            float ddy = sy - tapY;
            float dist = ddx * ddx + ddy * ddy;
            if (dist < nearestDist) {
                nearestDist = dist;
                nearestIcao = icao;
            }
        }
    }
    return nearestIcao;
}

bool AircraftManager::FetchFlightDetailAirlabs(const String& icao, const String& callsign, FlightDetail& detail)
{
    // Runs on the NetWorker task. Must not touch UI-thread state.
    if (!airlabsManager.updateSingle(icao)) {
        Serial.println("[DETAIL] Airlabs hex lookup failed, trying callsign...");
    }

    String lookupIcao = icao;
    lookupIcao.toLowerCase();

    const auto& airlabsAircraft = airlabsManager.getAircraft();
    auto it = airlabsAircraft.find(lookupIcao);
    if (it != airlabsAircraft.end()) {
        const AirLabsAircraft& ac = it->second;
        detail.departureAirport = ac.dep_iata;
        detail.arrivalAirport = ac.arr_iata;
        ResolveAirportNames(detail);
        detail.departureTime = ac.dep_time;
        detail.arrivalTime = ac.arr_time;
        return true;
    }

    if (callsign.isEmpty()) return false;

    AirLabsAircraft flightData;
    if (!airlabsManager.lookupByCallsign(callsign, flightData)) {
        return false;
    }

    detail.departureAirport = flightData.dep_iata;
    detail.arrivalAirport = flightData.arr_iata;
    ResolveAirportNames(detail);
    detail.departureTime = flightData.dep_time;
    detail.arrivalTime = flightData.arr_time;
    return true;
}

void AircraftManager::ResolveAirportNames(FlightDetail& detail) const
{
    if (!airportDb) return;
    if (detail.departureAirportFull.isEmpty() && !detail.departureAirport.isEmpty()) {
        String name = airportDb->getAirportName(detail.departureAirport);
        if (!name.isEmpty()) detail.departureAirportFull = name;
    }
    if (detail.arrivalAirportFull.isEmpty() && !detail.arrivalAirport.isEmpty()) {
        String name = airportDb->getAirportName(detail.arrivalAirport);
        if (!name.isEmpty()) detail.arrivalAirportFull = name;
    }
}

bool AircraftManager::FetchFlightDetailAdsbdb(const String& callsign, const String& icao, bool needAirframe, FlightDetail& detail)
{
    // Runs on the NetWorker task. Airframe metadata is returned inside `detail`
    // and applied to the tracked aircraft later on the UI thread.

    String cs = callsign;
    cs.trim();
    if (cs.isEmpty() && !needAirframe) return false;

    char url[220];
    if (!cs.isEmpty()) {
        snprintf(url, sizeof(url), "https://api.adsbdb.com/v0/aircraft/%s?callsign=%s", icao.c_str(), cs.c_str());
    } else {
        snprintf(url, sizeof(url), "https://api.adsbdb.com/v0/aircraft/%s", icao.c_str());
    }

    HttpResult result = http.Get(url);
    if (!result.success || result.statusCode != 200) {
        if (!cs.isEmpty()) {
            snprintf(url, sizeof(url), "https://api.adsbdb.com/v0/callsign/%s", cs.c_str());
            result = http.Get(url);
            if (!result.success || result.statusCode != 200) return false;
        } else {
            return false;
        }
    }

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, result.response);
    if (error) return false;

    // Extract airframe metadata if present
    JsonObject acObj = doc["response"]["aircraft"];
    if (!acObj.isNull()) {
        detail.afReg = acObj["registration"] | "";
        detail.afType = acObj["icao_type"] | "";
        detail.afTypeDesc = acObj["type"] | "";
        detail.afOwner = acObj["registered_owner"] | "";
    }

    JsonObject route = doc["response"]["flightroute"];
    if (route.isNull()) return false;

    JsonObject origin = route["origin"];
    JsonObject dest = route["destination"];
    if (origin.isNull() && dest.isNull()) return false;

    String depIata = origin["iata_code"] | "";
    String depIcao = origin["icao_code"] | "";
    String depName = origin["name"] | "";
    String depCity = origin["municipality"] | "";
    double depLat  = origin["latitude"] | 0.0;
    double depLon  = origin["longitude"] | 0.0;

    String arrIata = dest["iata_code"] | "";
    String arrIcao = dest["icao_code"] | "";
    String arrName = dest["name"] | "";
    String arrCity = dest["municipality"] | "";
    double arrLat  = dest["latitude"] | 0.0;
    double arrLon  = dest["longitude"] | 0.0;

    detail.departureAirport = !depIata.isEmpty() ? depIata : depIcao;
    detail.departureAirportFull = depName;
    detail.departureCity = depCity;
    detail.depLat = depLat;
    detail.depLon = depLon;

    detail.arrivalAirport = !arrIata.isEmpty() ? arrIata : arrIcao;
    detail.arrivalAirportFull = arrName;
    detail.arrivalCity = arrCity;
    detail.arrLat = arrLat;
    detail.arrLon = arrLon;

    if (detail.departureAirport.isEmpty() && detail.arrivalAirport.isEmpty()) {
        return false;
    }

    ResolveAirportNames(detail);
    detail.loaded = true;
    detail.fetchedMs = millis();
    Serial.printf("[ROUTE] adsbdb %s: %s (%s) -> %s (%s)\n",
        cs.c_str(),
        detail.departureAirport.c_str(), detail.departureCity.c_str(),
        detail.arrivalAirport.c_str(), detail.arrivalCity.c_str());
    return true;
}

bool AircraftManager::FetchFlightDetailHexdb(const String& callsign, FlightDetail& detail)
{
    String cs = callsign;
    cs.trim();
    if (cs.isEmpty()) return false;

    char url[192];
    snprintf(url, sizeof(url), "https://hexdb.io/api/v2/routes/%s", cs.c_str());
    HttpResult result = http.Get(url);
    if (!result.success || result.statusCode != 200) {
        return false;
    }

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, result.response);
    if (error) return false;

    JsonObject origin = doc["origin"];
    JsonObject dest = doc["destination"];
    if (origin.isNull() && dest.isNull()) return false;

    String depIata = origin["iata"] | "";
    String depIcao = origin["icao"] | "";
    String depName = origin["name"] | "";
    double depLat  = origin["latitude"] | (origin["lat"] | 0.0);
    double depLon  = origin["longitude"] | (origin["lon"] | 0.0);
    String arrIata = dest["iata"] | "";
    String arrIcao = dest["icao"] | "";
    String arrName = dest["name"] | "";
    double arrLat  = dest["latitude"] | (dest["lat"] | 0.0);
    double arrLon  = dest["longitude"] | (dest["lon"] | 0.0);

    detail.departureAirport = !depIata.isEmpty() ? depIata : depIcao;
    detail.departureAirportFull = depName;
    detail.depLat = depLat;
    detail.depLon = depLon;
    detail.arrivalAirport = !arrIata.isEmpty() ? arrIata : arrIcao;
    detail.arrivalAirportFull = arrName;
    detail.arrLat = arrLat;
    detail.arrLon = arrLon;

    if (detail.departureAirport.isEmpty() && detail.arrivalAirport.isEmpty()) {
        return false;
    }

    ResolveAirportNames(detail);
    detail.loaded = true;
    detail.fetchedMs = millis();
    return true;
}

static bool IsRoutePlausibleForPosition(
    const AircraftManager::FlightDetail& d,
    float curLat, float curLon,
    float trueTrack, float velocityMps,
    float altM, float vRateMps)
{
    if (!d.loaded) return true;
    if ((d.depLat == 0.0f && d.depLon == 0.0f) || (d.arrLat == 0.0f && d.arrLon == 0.0f)) return true;
    if (curLat == 0.0f && curLon == 0.0f) return true;

    const float routeKm = AviationCatalog::ComputeDistanceKm(d.depLat, d.depLon, d.arrLat, d.arrLon);
    const float fromDep = AviationCatalog::ComputeDistanceKm(d.depLat, d.depLon, curLat, curLon);
    const float toArr   = AviationCatalog::ComputeDistanceKm(curLat, curLon, d.arrLat, d.arrLon);
    const float maxDetourKm = max(routeKm * 1.25f + 150.0f, 350.0f);
    if ((fromDep + toArr) > maxDetourKm) return false;

    // Low-altitude climb/approach (< 6,500 ft) > 65 km from both endpoints belongs to a local airport
    if (altM > 0.0f && altM < 2000.0f && fabsf(vRateMps) > 1.5f && fromDep > 65.0f && toArr > 65.0f) {
        return false;
    }

    // Reversed-route guard: climbing out near supposed destination, or descending near supposed origin
    if (toArr < 45.0f && altM > 0.0f && altM < 4500.0f && vRateMps > 1.5f && fromDep > 80.0f) {
        return false;
    }
    if (fromDep < 45.0f && altM > 0.0f && altM < 4500.0f && vRateMps < -1.5f && toArr > 80.0f) {
        return false;
    }
    if (toArr > 8.0f && toArr < 65.0f && vRateMps > 1.0f && velocityMps > 40.0f) {
        const float brgToArr = AviationCatalog::ComputeBearingDeg(curLat, curLon, d.arrLat, d.arrLon);
        float diff = fabsf(fmodf(trueTrack - brgToArr + 540.0f, 360.0f) - 180.0f);
        if (diff > 100.0f) return false;
    }

    // If well clear of departure and destination, reject routes flying >95 deg away from destination
    if (fromDep > 35.0f && toArr > 60.0f && velocityMps > 40.0f) {
        const float brgToArr = AviationCatalog::ComputeBearingDeg(curLat, curLon, d.arrLat, d.arrLon);
        float diff = fabsf(fmodf(trueTrack - brgToArr + 540.0f, 360.0f) - 180.0f);
        if (diff > 95.0f) return false;
    }
    return true;
}

static void ClearRouteFields(AircraftManager::FlightDetail& d)
{
    d.departureAirport = "";
    d.arrivalAirport = "";
    d.departureAirportFull = "";
    d.arrivalAirportFull = "";
    d.departureCity = "";
    d.arrivalCity = "";
    d.depLat = 0.0f;
    d.depLon = 0.0f;
    d.arrLat = 0.0f;
    d.arrLon = 0.0f;
    d.loaded = false;
}

static void SwapRouteEndpoints(AircraftManager::FlightDetail& d)
{
    std::swap(d.departureAirport, d.arrivalAirport);
    std::swap(d.departureAirportFull, d.arrivalAirportFull);
    std::swap(d.departureCity, d.arrivalCity);
    std::swap(d.depLat, d.arrLat);
    std::swap(d.depLon, d.arrLon);
}

static bool TryAcceptOrFlipRoute(
    AircraftManager::FlightDetail& d,
    float curLat, float curLon,
    float curTrack, float curVel,
    float curAlt, float curVRate,
    const String& callsign, const char* sourceTag)
{
    if (!d.loaded) return false;
    if (IsRoutePlausibleForPosition(d, curLat, curLon, curTrack, curVel, curAlt, curVRate)) {
        return true;
    }

    // Check if the route is simply the reversed return leg (e.g. HER->MAN while climbing out of MAN)
    if ((d.depLat != 0.0f || d.depLon != 0.0f) && (d.arrLat != 0.0f || d.arrLon != 0.0f) &&
        (curLat != 0.0f || curLon != 0.0f)) {
        AircraftManager::FlightDetail flipped = d;
        SwapRouteEndpoints(flipped);
        if (IsRoutePlausibleForPosition(flipped, curLat, curLon, curTrack, curVel, curAlt, curVRate)) {
            const float fromDep = AviationCatalog::ComputeDistanceKm(flipped.depLat, flipped.depLon, curLat, curLon);
            const float toArr   = AviationCatalog::ComputeDistanceKm(curLat, curLon, flipped.arrLat, flipped.arrLon);
            const float routeKm = AviationCatalog::ComputeDistanceKm(flipped.depLat, flipped.depLon, flipped.arrLat, flipped.arrLon);
            if (fromDep < 65.0f || toArr < 65.0f || (fromDep + toArr) <= (routeKm * 1.15f + 100.0f)) {
                d = flipped;
                Serial.printf("[ROUTE] Flipped reversed %s route %s -> %s -> %s\n",
                    sourceTag, callsign.c_str(), d.departureAirport.c_str(), d.arrivalAirport.c_str());
                return true;
            }
        }
    }

    Serial.printf("[ROUTE] Rejected implausible %s route %s: %s -> %s\n",
        sourceTag, callsign.c_str(), d.departureAirport.c_str(), d.arrivalAirport.c_str());
    ClearRouteFields(d);
    return false;
}

void AircraftManager::RequestFlightDetail(const String& icao, bool allowAirlabs, int prio)
{
    auto trackedIt = trackedAircraft.find(icao);
    if (trackedIt == trackedAircraft.end()) return;

    String callsign = trackedIt->second.state.callsign;
    callsign.trim();
    const bool needAirframe = trackedIt->second.state.typeCode.isEmpty() || trackedIt->second.state.registration.isEmpty();
    const float curLat = trackedIt->second.state.latitude;
    const float curLon = trackedIt->second.state.longitude;
    const float curTrack = trackedIt->second.state.trueTrack;
    const float curVel = trackedIt->second.state.velocity;
    const float curAlt = trackedIt->second.state.baroAltitude;
    const float curVRate = trackedIt->second.state.verticalRate;
    const String airlabsKey = allowAirlabs ? configServer.GetStoredString("airlabs-key") : String("");

    net.Submit("detail:" + icao, [this, icao, callsign, needAirframe, curLat, curLon, curTrack, curVel, curAlt, curVRate, airlabsKey]() {
        FlightDetail d;
        bool adsbdbRejected = false;
        if (!callsign.isEmpty() || needAirframe) {
            FetchFlightDetailAdsbdb(callsign, icao, needAirframe, d);
            if (d.loaded && !TryAcceptOrFlipRoute(d, curLat, curLon, curTrack, curVel, curAlt, curVRate, callsign, "adsbdb")) {
                adsbdbRejected = true;
            }
            if (!d.loaded && !adsbdbRejected && !callsign.isEmpty()) {
                FetchFlightDetailHexdb(callsign, d);
                if (d.loaded) {
                    TryAcceptOrFlipRoute(d, curLat, curLon, curTrack, curVel, curAlt, curVRate, callsign, "hexdb");
                }
            }
        }
        if (!d.loaded && !airlabsKey.isEmpty()) {
            if (FetchFlightDetailAirlabs(icao, callsign, d)) {
                d.loaded = !d.departureAirport.isEmpty() || !d.arrivalAirport.isEmpty();
                if (d.loaded) {
                    TryAcceptOrFlipRoute(d, curLat, curLon, curTrack, curVel, curAlt, curVRate, callsign, "airlabs");
                }
            }
        }
        d.attempted = true;
        d.fetchedMs = millis();

        xSemaphoreTake(resultMutex, portMAX_DELAY);
        detailResults[icao] = d;
        xSemaphoreGive(resultMutex);
    }, prio);
}

void AircraftManager::PopulateFlightDetail(const String& icao, bool allowAirlabs)
{
    auto cached = flightDetailCache.find(icao);
    if (cached != flightDetailCache.end() && cached->second.attempted) {
        if (cached->second.loaded) {
            auto tIt = trackedAircraft.find(icao);
            if (tIt != trackedAircraft.end()) {
                const auto& st = tIt->second.state;
                TryAcceptOrFlipRoute(cached->second, st.latitude, st.longitude, st.trueTrack, st.velocity, st.baroAltitude, st.verticalRate, st.callsign, "cache");
            }
        }
        selectedDetail = cached->second;
        return;
    }

    // Show the card immediately; route fills in when the background lookup lands
    selectedDetail = FlightDetail{};
    lastRouteLookupMs = millis();
    RequestFlightDetail(icao, allowAirlabs, NetWorker::PRIO_URGENT);
}

void AircraftManager::ApplyNetworkResults()
{
    if (!resultMutex) return;

    std::map<String, FlightDetail> details;
    std::vector<Aircraft> area;
    bool haveArea = false, areaSucceeded = false;
    Aircraft pinned, single;
    bool havePinned = false, haveSingle = false;
    String singleIcao;

    xSemaphoreTake(resultMutex, portMAX_DELAY);
    details.swap(detailResults);
    if (areaReady) { area.swap(areaResult); haveArea = true; areaSucceeded = areaOk; areaReady = false; }
    if (pinnedReady) { pinned = pinnedResult; havePinned = true; pinnedReady = false; }
    if (singleReady) { single = singleResult; singleIcao = singleResultIcao; haveSingle = true; singleReady = false; }
    xSemaphoreGive(resultMutex);

    unsigned long now = millis();

    if (haveArea && areaSucceeded) {
        for (auto& ac : area) {
            auto it = trackedAircraft.find(ac.icao24);
            if (it == trackedAircraft.end())
                trackedAircraft.emplace(ac.icao24, TrackedAircraft{ac, now});
            else
                it->second.Update(ac, now);
            UpdateSpotterStats(ac);
        }

        constexpr unsigned long AIRCRAFT_EXPIRY_MS = 180000;
        for (auto it = trackedAircraft.begin(); it != trackedAircraft.end(); ) {
            if (now - it->second.lastSeen > AIRCRAFT_EXPIRY_MS) {
                flightDetailCache.erase(it->first);
                it = trackedAircraft.erase(it);
            } else {
                ++it;
            }
        }
        dataVersion++;
        Serial.printf("[RADAR] %d aircraft tracked\n", (int)trackedAircraft.size());
    }

    // Re-validate cached routes as aircraft climb/descend away from or toward airports
    for (auto& [icao, cached] : flightDetailCache) {
        if (!cached.loaded) continue;
        auto tIt = trackedAircraft.find(icao);
        if (tIt == trackedAircraft.end()) continue;
        const auto& st = tIt->second.state;
        TryAcceptOrFlipRoute(cached, st.latitude, st.longitude, st.trueTrack, st.velocity, st.baroAltitude, st.verticalRate, st.callsign, "recheck");
        if (icao == selectedIcao) {
            selectedDetail = cached;
        }
    }

    if (havePinned) ApplyPinnedAircraft(pinned);

    if (haveSingle) {
        auto it = trackedAircraft.find(singleIcao);
        if (it != trackedAircraft.end()) it->second.Update(single, now);
    }

    for (auto& [icao, d] : details) {
        auto tIt = trackedAircraft.find(icao);
        if (tIt == trackedAircraft.end()) continue; // aircraft left while we were looking it up
        auto& st = tIt->second.state;
        const bool gotNewReg = st.registration.isEmpty() && !d.afReg.isEmpty();
        if (gotNewReg) st.registration = d.afReg;
        if (st.typeCode.isEmpty() && !d.afType.isEmpty()) st.typeCode = d.afType;
        if (st.typeDescription.isEmpty() && !d.afTypeDesc.isEmpty()) st.typeDescription = d.afTypeDesc;
        if (st.operatorName.isEmpty() && !d.afOwner.isEmpty()) st.operatorName = d.afOwner;

        flightDetailCache[icao] = d;
        if (icao == selectedIcao) {
            selectedDetail = d;
            if (gotNewReg) {
                AircraftTypeInfo ti = AviationCatalog::LookupAircraftType(st.typeCode, st.typeDescription, st.emitterCategory);
                mediaCache.RequestAircraftPhoto(icao, st.registration, NetWorker::PRIO_VISIBLE, ti.code, ti.fullName);
            }
        }
        dataVersion++;
    }
}

void AircraftManager::SelectFlight(const String& icao24)
{
#ifdef CROWPANEL_7
    automaticSelection = false;
#endif
    selectedIcao = icao24;
    Serial.printf("[FLIGHT] Selected %s\n", icao24.c_str());
    PopulateFlightDetail(icao24, true);

    // Pre-request aircraft photo and carrier logo into PSRAM queue
    auto it = trackedAircraft.find(icao24);
    const Aircraft* acPtr = (it != trackedAircraft.end()) ? &it->second.state : nullptr;
    if (!acPtr) {
        if (const RareCatchEntry* rc = FindRareCatch(icao24)) {
            if (!rc->snapshot.icao24.isEmpty()) acPtr = &rc->snapshot;
        }
    }
    if (acPtr) {
        AircraftTypeInfo ti = AviationCatalog::LookupAircraftType(acPtr->typeCode, acPtr->typeDescription, acPtr->emitterCategory);
        mediaCache.RequestAircraftPhoto(icao24, acPtr->registration, NetWorker::PRIO_URGENT, ti.code, ti.fullName);
        AirlineInfo airline = AviationCatalog::LookupAirlineInfo(acPtr->callsign, acPtr->operatorName);
        if (airline.matched) {
            mediaCache.RequestCarrierLogo(airline.iata, NetWorker::PRIO_URGENT);
        }
    }
}

bool AircraftManager::FetchSingleAircraftOpenSky(const String& icao, Aircraft& out)
{
    const String token = authHandler.GetValidToken(
        configServer.GetStoredString("opensky-id"),
        configServer.GetStoredString("opensky-secret")
    );
    if (token.isEmpty()) return false;

    String icaoLower = icao;
    icaoLower.toLowerCase();

    char url[256];
    snprintf(url, sizeof(url),
        "https://opensky-network.org/api/states/all?icao24=%s",
        icaoLower.c_str());

    HttpResult result = http.Get(url, {}, {{"Authorization", "Bearer " + token}});
    if (!result.success) return false;

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, result.response);
    if (error) return false;

    JsonArray states = doc["states"];
    if (states.isNull() || states.size() == 0) return false;

    out = JsonParser::Parse<Aircraft>(states[0]);
    return true;
}

bool AircraftManager::ParseAdsbLolAircraftObj(JsonVariant v, Aircraft& ac) const
{
    if (v["lat"].isNull() || v["lon"].isNull()) return false;

    ac = Aircraft{};
    ac.icao24 = v["hex"] | "";
    ac.icao24.trim();
    ac.icao24.toLowerCase();
    if (ac.icao24.isEmpty()) return false;

    ac.callsign = v["flight"] | "";
    ac.callsign.trim();
    ac.registration = v["r"] | "";
    ac.registration.trim();
    ac.typeCode = v["t"] | "";
    ac.typeCode.trim();
    ac.typeDescription = v["desc"] | "";
    ac.typeDescription.trim();
    ac.operatorName = v["ownOp"] | "";
    ac.operatorName.trim();
    ac.emitterCategory = v["category"] | "";
    ac.emitterCategory.trim();

    ac.latitude = v["lat"].as<float>();
    ac.longitude = v["lon"].as<float>();

    JsonVariant altVar = v["alt_baro"];
    if (altVar.is<const char*>() && String(altVar.as<const char*>()) == "ground") {
        ac.onGround = true;
        ac.baroAltitude = 0.0f;
    } else {
        ac.onGround = false;
        ac.baroAltitude = (altVar | 0.0f) * 0.3048f;
    }

    ac.velocity = (v["gs"] | 0.0f) * 0.514444f;
    ac.trueTrack = v["track"].isNull() ? (v["true_heading"] | 0.0f) : v["track"].as<float>();
    ac.verticalRate = (v["baro_rate"] | 0.0f) * 0.00508f;
    ac.squawk = v["squawk"] | "";
    return true;
}

static std::atomic<unsigned long> s_adsbLolCooldownUntilMs{0};
static std::atomic<unsigned long> s_adsbFiCooldownUntilMs{0};

bool AircraftManager::FetchAreaAdsbLol(std::vector<Aircraft>& out)
{
    if (!HasLocationConfigured()) return false;

    int distNm = std::max(1, std::min(250, static_cast<int>(std::ceil(rad * 60.0 * 1.42))));
    char url[160];
    HttpResult result;
    const unsigned long now = millis();
    const bool lolInCooldown = (long)(now - s_adsbLolCooldownUntilMs.load()) < 0;
    const bool fiInCooldown  = (long)(now - s_adsbFiCooldownUntilMs.load()) < 0;

    if (!lolInCooldown) {
        snprintf(url, sizeof(url), "https://api.adsb.lol/v2/lat/%.6f/lon/%.6f/dist/%d", lat, lon, distNm);
        result = http.Get(url);
        if (!result.success || result.statusCode != 200) {
            s_adsbLolCooldownUntilMs.store(now + 60000UL);
            Serial.printf("[WARN] adsb.lol HTTP %d (%s); cooling down 60s\n", result.statusCode, result.errorMessage.c_str());
        }
    }

    if ((lolInCooldown || !result.success || result.statusCode != 200) && !fiInCooldown) {
        snprintf(url, sizeof(url), "https://opendata.adsb.fi/api/v2/lat/%.6f/lon/%.6f/dist/%d", lat, lon, distNm);
        result = http.Get(url);
        if (!result.success || result.statusCode != 200) {
            s_adsbFiCooldownUntilMs.store(now + 60000UL);
            Serial.printf("[WARN] adsb.fi HTTP %d (%s); cooling down 60s\n", result.statusCode, result.errorMessage.c_str());
        }
    }

    if (!result.success || result.statusCode != 200) {
        snprintf(url, sizeof(url), "https://api.airplanes.live/v2/point/%.6f/%.6f/%d", lat, lon, distNm);
        result = http.Get(url);
        if (!result.success || result.statusCode != 200) {
            Serial.printf("[WARN] airplanes.live HTTP %d: %s\n", result.statusCode, result.errorMessage.c_str());
            return false;
        }
    }

    PsramJsonAllocator psramAlloc;
    JsonDocument doc(&psramAlloc);
    DeserializationError parseError = deserializeJson(doc, result.response);
    if (parseError) {
        Serial.printf("[WARN] ADS-B JSON parse failed: %s\n", parseError.c_str());
        return false;
    }

    JsonArray acArray = doc["ac"];
    if (acArray.isNull()) acArray = doc["aircraft"];
    if (acArray.isNull()) return false;

    out.reserve(acArray.size());
    for (JsonVariant v : acArray) {
        Aircraft ac{};
        if (ParseAdsbLolAircraftObj(v, ac)) {
            out.push_back(ac);
        }
    }
    return true;
}

bool AircraftManager::FetchPinnedFlightAdsbLol(const String& pinnedQuery, Aircraft& pinnedAc)
{
    // Runs on the NetWorker task
    if (pinnedQuery.isEmpty()) return false;

    const bool useAdsbFi = (long)(millis() - s_adsbLolCooldownUntilMs.load()) < 0;
    const String base = useAdsbFi ? "https://opendata.adsb.fi/api/v2" : "https://api.adsb.lol/v2";

    auto tryEndpoint = [&](const String& path, Aircraft& outAc) -> bool {
        HttpResult res = http.Get(base + path);
        if (res.statusCode == 429 && !useAdsbFi) {
            s_adsbLolCooldownUntilMs.store(millis() + 60000UL);
            res = http.Get("https://opendata.adsb.fi/api/v2" + path);
        }
        if (!res.success || res.statusCode != 200) return false;
        JsonDocument doc;
        if (deserializeJson(doc, res.response)) return false;
        JsonArray arr = doc["ac"];
        if (arr.isNull()) arr = doc["aircraft"];
        if (arr.isNull() || arr.size() == 0) return false;
        return ParseAdsbLolAircraftObj(arr[0], outAc);
    };

    pinnedAc = Aircraft{};
    bool found = false;

    // 1. Try direct callsign lookup
    found = tryEndpoint("/callsign/" + pinnedQuery, pinnedAc);

    // 2. If user typed 2-letter IATA flight number (e.g. "BA117"), convert to 3-letter ICAO ("BAW117")
    if (!found && pinnedQuery.length() >= 3 && isAlpha(pinnedQuery.charAt(0)) && isAlpha(pinnedQuery.charAt(1)) && isDigit(pinnedQuery.charAt(2))) {
        String iata2 = pinnedQuery.substring(0, 2);
        String digits = pinnedQuery.substring(2);
        const int count = sizeof(AviationCatalog::AIRLINES) / sizeof(AviationCatalog::AIRLINES[0]);
        for (int i = 0; i < count; ++i) {
            if (iata2 == AviationCatalog::AIRLINES[i].iata) {
                String icaoCall = String(AviationCatalog::AIRLINES[i].icao) + digits;
                if (tryEndpoint("/callsign/" + icaoCall, pinnedAc)) {
                    found = true;
                    break;
                }
            }
        }
    }

    // 3. Try registration lookup (e.g. "G-XWBA" or "N12345")
    if (!found) {
        found = tryEndpoint("/reg/" + pinnedQuery, pinnedAc);
    }

    // 4. Try 6-char ICAO hex lookup
    if (!found && pinnedQuery.length() == 6) {
        String hexLower = pinnedQuery;
        hexLower.toLowerCase();
        found = tryEndpoint("/hex/" + hexLower, pinnedAc);
    }

    if (!found) {
        Serial.printf("[PIN] Pinned flight %s not currently transmitting on ADS-B\n", pinnedQuery.c_str());
        return false;
    }

    Serial.printf("[PIN] Tracking pinned flight %s (%s) at %.3f, %.3f\n",
        pinnedAc.callsign.c_str(), pinnedAc.icao24.c_str(), pinnedAc.latitude, pinnedAc.longitude);
    return true;
}

void AircraftManager::ApplyPinnedAircraft(const Aircraft& pinnedAc)
{
    unsigned long now = millis();
    auto it = trackedAircraft.find(pinnedAc.icao24);
    if (it == trackedAircraft.end()) {
        trackedAircraft.emplace(pinnedAc.icao24, TrackedAircraft{pinnedAc, now});
    } else {
        it->second.Update(pinnedAc, now);
    }
    UpdateSpotterStats(pinnedAc);

    bool newlyPinned = (pinnedIcao != pinnedAc.icao24);
    pinnedIcao = pinnedAc.icao24;
    if (newlyPinned || selectedIcao.isEmpty()) {
        SelectFlight(pinnedIcao);
    }
}

void AircraftManager::UpdateSpotterStats(const Aircraft& ac)
{
    if (ac.onGround) return;

    if (seenIcaosSession.find(ac.icao24) == seenIcaosSession.end()) {
        if (seenIcaosSession.size() > 800) {
            seenIcaosSession.clear();
        }
        seenIcaosSession.insert(ac.icao24);
        stats.totalUniqueSeen++;
    }

    String label = !ac.callsign.isEmpty() ? ac.callsign : (!ac.registration.isEmpty() ? ac.registration : ac.icao24);
    float distKm = HasLocationConfigured() ? AviationCatalog::ComputeDistanceKm(lat, lon, ac.latitude, ac.longitude) : 999999.0f;

    if (HasLocationConfigured() && distKm > 0.01f && distKm < stats.closestDistKm) {
        stats.closestDistKm = distKm;
        stats.closestCallsign = label;
        stats.closestType = ac.typeCode;
    }

    if (ac.baroAltitude > stats.highestAltM && ac.baroAltitude < 30000.0f) {
        stats.highestAltM = ac.baroAltitude;
        stats.highestCallsign = label;
        stats.highestType = ac.typeCode;
    }

    if (ac.velocity > stats.fastestSpeedMps && ac.velocity < 900.0f) {
        stats.fastestSpeedMps = ac.velocity;
        stats.fastestCallsign = label;
        stats.fastestType = ac.typeCode;
    }

    AircraftTypeInfo typeInfo = AviationCatalog::LookupAircraftType(ac.typeCode, ac.typeDescription, ac.emitterCategory);
    bool isEmergency = (ac.squawk == "7700" || ac.squawk == "7600" || ac.squawk == "7500");

    if (typeInfo.isRareCatch || isEmergency) {
        bool alreadyLogged = false;
        for (auto& existing : stats.rareCatches) {
            if (existing.icao24 == ac.icao24) {
                existing.snapshot = ac;
                if (distKm < 99999.0f) existing.distKm = distKm;
                alreadyLogged = true;
                break;
            }
        }
        if (!alreadyLogged) {
            RareCatchEntry entry;
            entry.icao24 = ac.icao24;
            entry.callsign = label;
            entry.typeCode = ac.typeCode;
            entry.typeName = typeInfo.fullName;
            entry.badge = isEmergency ? ("SQK " + ac.squawk) : typeInfo.rareBadge;
            entry.distKm = (distKm < 99999.0f) ? distKm : 0.0f;
            entry.snapshot = ac;
            stats.rareCatches.insert(stats.rareCatches.begin(), entry);
            if (stats.rareCatches.size() > 8) {
                stats.rareCatches.pop_back();
            }
        }
    }
}

bool AircraftManager::FetchAreaOpenSky(std::vector<Aircraft>& out)
{
    if (!HasLocationConfigured()) return false;

    const String token = authHandler.GetValidToken(
        configServer.GetStoredString("opensky-id"),
        configServer.GetStoredString("opensky-secret")
    );

    std::vector<std::pair<String, String>> headers = {};
    if (!token.isEmpty()) headers.push_back({"Authorization", "Bearer " + token});

    HttpResult result = http.Get(
        "https://opensky-network.org/api/states/all",
        {
            {"lamin", String(lat - rad, 6)},
            {"lamax", String(lat + rad, 6)},
            {"lomin", String(lon - rad, 6)},
            {"lomax", String(lon + rad, 6)}
        },
        headers
    );

    if (!result.success || result.statusCode != 200) {
        return false;
    }

    PsramJsonAllocator psramAlloc;
    JsonDocument doc(&psramAlloc);
    DeserializationError parseError = deserializeJson(doc, result.response);
    if (parseError) return false;

    JsonArray states = doc["states"];
    if (states.isNull()) return false;

    out = JsonParser::ParseArray<Aircraft>(states);
    return true;
}

void AircraftManager::Update()
{
    unsigned long now = millis();

    // Auto-cycle display views if enabled (rotates flight-focused views, skips CLOCK)
    if (autoCycleViews && !statsModalOpen && !wifiModalOpen && (now - lastViewCycleMs >= 25000)) {
        lastViewCycleMs = now;
        int next = (static_cast<int>(viewMode) + 1) % VIEW_COUNT;
        if (static_cast<DisplayViewMode>(next) == VIEW_AMBIENT_CLOCK) {
            next = (next + 1) % VIEW_COUNT;
        }
        viewMode = static_cast<DisplayViewMode>(next);
        dataVersion++;
    }

    // Pick up anything the background worker has finished (cheap; never blocks on network)
    ApplyNetworkResults();

    // Pinned flight polling (every 15s) -- runs on the worker
    if (!pinnedQuery.isEmpty() && (lastPinnedFetchMs == 0 || now - lastPinnedFetchMs >= 15000)) {
        lastPinnedFetchMs = now;
        const String query = pinnedQuery;
        net.Submit("pinned", [this, query]() {
            Aircraft ac{};
            if (FetchPinnedFlightAdsbLol(query, ac)) {
                xSemaphoreTake(resultMutex, portMAX_DELAY);
                pinnedResult = ac;
                pinnedReady = true;
                xSemaphoreGive(resultMutex);
            }
        }, NetWorker::PRIO_VISIBLE);
    }

    // Area poll -- runs on the worker; results merged by ApplyNetworkResults()
    if (now - lastFetch >= fetchInterval && !net.IsInflight("area")) {
        lastFetch = now;
        const bool useOpenSky = (trackingProvider == "opensky");
        net.Submit("area", [this, useOpenSky]() {
            std::vector<Aircraft> aircraft;
            bool ok = useOpenSky ? FetchAreaOpenSky(aircraft) : FetchAreaAdsbLol(aircraft);
            xSemaphoreTake(resultMutex, portMAX_DELAY);
            areaResult.swap(aircraft);
            areaOk = ok;
            areaReady = true;
            xSemaphoreGive(resultMutex);
        }, NetWorker::PRIO_VISIBLE);
    }

    if (IsDetailOpen()
#ifdef CROWPANEL_7
        && !automaticSelection
#endif
        && selectedIcao != lastSingleFetchHex) {
        lastSingleFetch = 0;
        lastSingleFetchHex = selectedIcao;
    }

    unsigned long nowSingle = millis();
    if (IsDetailOpen()
#ifdef CROWPANEL_7
        && !automaticSelection
#endif
        && (nowSingle - lastSingleFetch >= SINGLE_FETCH_INTERVAL)) {
        lastSingleFetch = nowSingle;

        const String icao = selectedIcao;
        const bool useOpenSky = (trackingProvider == "opensky");
        const String airlabsKey = configServer.GetStoredString("airlabs-key");
        net.Submit("single:" + icao, [this, icao, useOpenSky, airlabsKey]() {
            if (useOpenSky) {
                Aircraft ac{};
                if (FetchSingleAircraftOpenSky(icao, ac)) {
                    xSemaphoreTake(resultMutex, portMAX_DELAY);
                    singleResult = ac;
                    singleResultIcao = icao;
                    singleReady = true;
                    xSemaphoreGive(resultMutex);
                }
            }
            if (!airlabsKey.isEmpty()) {
                airlabsManager.updateSingle(icao);
            }
        }, NetWorker::PRIO_BACKGROUND);
    }
}

void AircraftManager::DismissDetail()
{
    selectedIcao = "";
    selectedDetail = FlightDetail{};
}

#ifdef CROWPANEL_7
bool AircraftManager::IsAircraftVisible(const TrackedAircraft& tracked) const
{
    if (!pinnedIcao.isEmpty() && tracked.state.icao24 == pinnedIcao) return true;
    if (tracked.state.onGround) return false;
    auto [predLat, predLon] = tracked.GetDisplayPosition();
    auto [x, y] = ProjectCoordinateToScreen(predLat, predLon);
    const int dx = x - RADAR_CENTRE_X;
    const int dy = y - RADAR_CENTRE_Y;
    return dx * dx + dy * dy <= RADAR_RADIUS * RADAR_RADIUS;
}

void AircraftManager::NoteInteraction(unsigned long now)
{
    lastInteractionMs = now;
    lastRotationMs = now;
    interactionPaused = true;
}

void AircraftManager::PrefetchNextInRotation(unsigned long now)
{
    (void)now;
    auto next = trackedAircraft.upper_bound(selectedIcao);
    for (size_t i = 0; i < trackedAircraft.size(); ++i) {
        if (next == trackedAircraft.end()) next = trackedAircraft.begin();
        if (IsAircraftVisible(next->second)) {
            if (next->first == selectedIcao) return;
            auto cached = flightDetailCache.find(next->first);
            if (cached == flightDetailCache.end() || !cached->second.attempted) {
                RequestFlightDetail(next->first, false, NetWorker::PRIO_PREFETCH);
            }
            AircraftTypeInfo ti = AviationCatalog::LookupAircraftType(
                next->second.state.typeCode, next->second.state.typeDescription, next->second.state.emitterCategory);
            mediaCache.RequestAircraftPhoto(next->first, next->second.state.registration, NetWorker::PRIO_PREFETCH,
                                            ti.code, ti.fullName);
            AirlineInfo airline = AviationCatalog::LookupAirlineInfo(next->second.state.callsign, next->second.state.operatorName);
            if (airline.matched) mediaCache.RequestCarrierLogo(airline.iata, NetWorker::PRIO_PREFETCH);
            return;
        }
        ++next;
    }
}

void AircraftManager::UpdateIdleSelection(unsigned long now)
{
    // If a flight is pinned and valid, keep it featured when idle
    if (!pinnedIcao.isEmpty() && trackedAircraft.find(pinnedIcao) != trackedAircraft.end()) {
        if (!interactionPaused || (now - lastInteractionMs >= 20000)) {
            if (selectedIcao != pinnedIcao) {
                selectedIcao = pinnedIcao;
                PopulateFlightDetail(selectedIcao, false);
            }
            return;
        }
    }

    constexpr unsigned long IDLE_DELAY_MS = 30000;
    constexpr unsigned long ROTATION_INTERVAL_MS = 20000;
    auto selected = trackedAircraft.find(selectedIcao);
    const bool missing = !selectedIcao.isEmpty() && selected == trackedAircraft.end() && !FindRareCatch(selectedIcao);
    if (interactionPaused && !missing && now - lastInteractionMs < IDLE_DELAY_MS) return;
    interactionPaused = false;

    if (selected != trackedAircraft.end() && IsAircraftVisible(selected->second) &&
        now - lastRotationMs < ROTATION_INTERVAL_MS) {
        // Warm route + photo + logo for the next plane 10s early so the switch is instant
        if (now - lastRotationMs >= ROTATION_INTERVAL_MS - 10000) PrefetchNextInRotation(now);
        return;
    }

    auto next = trackedAircraft.upper_bound(selectedIcao);
    for (size_t i = 0; i < trackedAircraft.size(); ++i) {
        if (next == trackedAircraft.end()) next = trackedAircraft.begin();
        if (IsAircraftVisible(next->second)) {
            if (next->first != selectedIcao) {
                selectedIcao = next->first;
                auto cached = flightDetailCache.find(selectedIcao);
                if (cached != flightDetailCache.end() && cached->second.attempted) {
                    selectedDetail = cached->second;
                } else {
                    PopulateFlightDetail(selectedIcao, false); // non-blocking: queued on the worker
                }
                // Queue photo & logo in background
                AircraftTypeInfo ti = AviationCatalog::LookupAircraftType(
                    next->second.state.typeCode, next->second.state.typeDescription, next->second.state.emitterCategory);
                mediaCache.RequestAircraftPhoto(selectedIcao, next->second.state.registration, NetWorker::PRIO_VISIBLE, ti.code, ti.fullName);
                AirlineInfo airline = AviationCatalog::LookupAirlineInfo(next->second.state.callsign, next->second.state.operatorName);
                if (airline.matched) {
                    mediaCache.RequestCarrierLogo(airline.iata);
                }
            } else if (!selectedDetail.attempted && now - lastRouteLookupMs >= ROUTE_LOOKUP_COOLDOWN_MS) {
                PopulateFlightDetail(selectedIcao, false);
            }
            automaticSelection = true;
            lastRotationMs = now;
            return;
        }
        ++next;
    }

    if (!selectedIcao.isEmpty()) {
        selectedIcao = "";
        selectedDetail = FlightDetail{};
    }
    automaticSelection = true;
}
#endif

String AircraftManager::BuildStatusJson() const
{
    JsonDocument doc;
    doc["view"] = ViewModeToKey(viewMode);
    doc["viewName"] = ViewModeToDisplayName(viewMode);
    doc["theme"] = ThemeIdToKey(themeId);
    doc["themeName"] = ThemeIdToDisplayName(themeId);
    doc["radius"] = rad;
    doc["pinnedQuery"] = pinnedQuery;
    doc["pinnedIcao"] = pinnedIcao;
    doc["pinTracked"] = (!pinnedIcao.isEmpty() && trackedAircraft.find(pinnedIcao) != trackedAircraft.end());
    doc["selectedIcao"] = selectedIcao;
    doc["giftTitle"] = giftTitle;
    doc["giftSubtitle"] = giftSubtitle;
    doc["locationConfigured"] = HasLocationConfigured();
    doc["brightness"] = dayBrightnessPct;
    doc["sleeping"] = displaySleepRequested;
    doc["units"] = (units == IMPERIAL) ? "imperial" : "metric";
    doc["trackedCount"] = GetSortedActiveFlights().size();
    doc["totalSpotted"] = stats.totalUniqueSeen;
    doc["closestDist"] = (stats.closestDistKm < 99999.0f) ? ConvertDistance(stats.closestDistKm) : 0.0f;
    doc["closestCallsign"] = stats.closestCallsign;
    doc["distUnit"] = DistUnit();
    doc["altUnit"] = AltUnit();
    doc["speedUnit"] = SpeedUnit();
    doc["freeHeap"] = ESP.getFreeHeap();
    doc["minFreeHeap"] = ESP.getMinFreeHeap();

    JsonArray arr = doc["flights"].to<JsonArray>();
    auto sorted = GetSortedActiveFlights();
    for (size_t i = 0; i < min((size_t)12, sorted.size()); ++i) {
        auto it = trackedAircraft.find(sorted[i].icao);
        if (it == trackedAircraft.end()) continue;
        const TrackedAircraft& t = it->second;
        AirlineInfo al = AviationCatalog::LookupAirlineInfo(t.state.callsign, t.state.operatorName);
        AircraftTypeInfo ti = AviationCatalog::LookupAircraftType(t.state.typeCode, t.state.typeDescription, t.state.emitterCategory);

        JsonObject f = arr.add<JsonObject>();
        f["icao"] = sorted[i].icao;
        f["callsign"] = !t.state.callsign.isEmpty() ? t.state.callsign : sorted[i].icao;
        f["airline"] = al.name;
        f["iata"] = al.iata;
        f["reg"] = t.state.registration;
        f["type"] = !t.state.typeCode.isEmpty() ? t.state.typeCode : "AIR";
        f["typeName"] = ti.fullName;
        f["alt"] = static_cast<int>(ConvertAltitude(t.state.baroAltitude));
        f["speed"] = static_cast<int>(ConvertSpeed(t.state.velocity));
        f["dist"] = serialized(String(ConvertDistance(sorted[i].distKm), 1));
        f["dir"] = AviationCatalog::BearingToCardinal(sorted[i].bearingDeg);
        f["pinned"] = sorted[i].isPinned;
        f["selected"] = (sorted[i].icao == selectedIcao);

        auto routeIt = flightDetailCache.find(sorted[i].icao);
        if (routeIt != flightDetailCache.end() && routeIt->second.loaded) {
            f["dep"] = routeIt->second.departureAirport;
            f["arr"] = routeIt->second.arrivalAirport;
        }
    }

    String out;
    serializeJson(doc, out);
    return out;
}
