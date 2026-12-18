#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFiManager.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include <Wire.h>
#ifdef CROWPANEL_7
#include "Backlight.h"
#include <soc/gpio_reg.h>
#include <soc/io_mux_reg.h>
#endif

#include "LGFX.h"
#include "Ui.h"
#include "WiFiManagerHelpers.h"
#include "ConfigurationWebServer.h"
#include "AirportDatabase.h"
#include "AirLabsManager.h"
#include "HttpRequestManager.h"
#include "OpenSkyAuthTokenHandler.h"
#include "AircraftManager.h"
#include "DrawHelpers.h"
#include "TouchManager.h"
#include "DisplayLayout.h"
#include "ThemePalette.h"

#ifndef CROWPANEL_7
constexpr int SCREEN_SIZE_DIV_2 = DISPLAY_WIDTH / 2;
constexpr int BACKLIGHT_PIN = 46;
constexpr int PWR_LATCH_PIN = 2;
constexpr int I2C_SDA_PIN = 42;
constexpr int I2C_SCL_PIN = 41;

constexpr int BTN_BOOT = 0;
constexpr int BTN_PLUS = 4;
constexpr int BTN_PWR = 5;

constexpr unsigned long DEBOUNCE_MS = 30;
constexpr unsigned long LONG_PRESS_MS = 2000;
constexpr unsigned long RESET_HOLD_MS = 3000;

enum DeviceState {
  STATE_ON,
  STATE_DISPLAY_OFF,
};

DeviceState deviceState = STATE_ON;
#else
unsigned long lastWakeInteractionMs = 0;
bool g_uiEvent = false;                     // touch press/release this loop -> force a redraw
bool g_displayUserOff = false;              // toggled by physical BOOT button (GPIO 0)
unsigned long brightnessPanelUntilMs = 0;   // brightness slider overlay visible until
bool brightnessDragging = false;
int g_pressedToolbarSlot = -1;
unsigned long g_pressedToolbarUntilMs = 0;
#endif

float zoomRadius = 0.5;
constexpr float ZOOM_STEP = 0.15;
constexpr float ZOOM_MIN = 0.05;
constexpr float ZOOM_MAX = 180.0;

constexpr unsigned long ZOOM_DISPLAY_MS = 2000;
unsigned long zoomDisplayUntil = 0;

#ifndef CROWPANEL_7
constexpr int BATTERY_PIN = 1;
constexpr float BATTERY_MULTIPLIER = 3.0f;

struct ButtonState {
  int pin;
  bool lastRaw;
  bool lastStable;
  unsigned long lastChangeMs;
  unsigned long pressStartMs;
  bool longPressTriggered;
};

ButtonState btnBoot  = { BTN_BOOT, HIGH, HIGH, 0, 0, false };
ButtonState btnPlus  = { BTN_PLUS, HIGH, HIGH, 0, 0, false };
ButtonState btnPwr   = { BTN_PWR,  HIGH, HIGH, 0, 0, false };
#endif

LGFX tft;
LGFX_Sprite backbuffer(&tft);

WiFiManager wm;
ConfigurationWebServer configServer;
AirportDatabase airportDb;
HttpRequestManager httpManager;
AirLabsManager airlabsManager(configServer, httpManager);
OpenSkyAuthTokenHandler authHandler(httpManager);

AircraftManager aircraftManager(configServer, airlabsManager, authHandler, httpManager, &airportDb, tft);

#ifndef CROWPANEL_7
bool debounceButton(ButtonState& b)
{
  bool raw = digitalRead(b.pin);
  unsigned long now = millis();

  if (raw != b.lastRaw) {
    b.lastChangeMs = now;
    b.lastRaw = raw;
  }

  if (now - b.lastChangeMs < DEBOUNCE_MS) return false;
  if (raw == b.lastStable) return false;

  b.lastStable = raw;
  return true;
}

void enterDeepSleep()
{
  Serial.println("[PWR] Entering deep sleep...");
  Serial.flush();

  digitalWrite(BACKLIGHT_PIN, LOW);
  tft.sleep();

  rtc_gpio_init((gpio_num_t)PWR_LATCH_PIN);
  rtc_gpio_set_direction((gpio_num_t)PWR_LATCH_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level((gpio_num_t)PWR_LATCH_PIN, 1);
  gpio_hold_en((gpio_num_t)PWR_LATCH_PIN);

  rtc_gpio_init((gpio_num_t)BACKLIGHT_PIN);
  rtc_gpio_set_direction((gpio_num_t)BACKLIGHT_PIN, RTC_GPIO_MODE_OUTPUT_ONLY);
  rtc_gpio_set_level((gpio_num_t)BACKLIGHT_PIN, 0);
  gpio_hold_en((gpio_num_t)BACKLIGHT_PIN);

  uint64_t wakeupMask = (1ULL << BTN_PWR);
  esp_sleep_enable_ext1_wakeup(wakeupMask, ESP_EXT1_WAKEUP_ANY_LOW);

  esp_deep_sleep_start();
}

void checkLongPress()
{
  if (btnPwr.pressStartMs == 0) return;
  bool currentState = digitalRead(BTN_PWR);
  if (currentState == LOW) {
    unsigned long now = millis();
    if (!btnPwr.longPressTriggered && (now - btnPwr.pressStartMs) >= LONG_PRESS_MS) {
      btnPwr.longPressTriggered = true;
      Serial.println("[PWR] Holding 2s - powering off");

      backbuffer.fillScreen(lgfx::color888(0, 0, 0));
      backbuffer.setTextColor(lgfx::color888(0, 255, 0));
      backbuffer.setTextSize(2);
      backbuffer.drawCentreString("Powering Off", SCREEN_SIZE_DIV_2, SCREEN_SIZE_DIV_2);
      backbuffer.pushSprite(0, 0);

      delay(800);
      enterDeepSleep();
    }
  }
}

void handlePwrButton()
{
  if (!debounceButton(btnPwr)) return;

  if (btnPwr.lastStable == LOW) {
    btnPwr.pressStartMs = millis();
    btnPwr.longPressTriggered = false;
    Serial.println("[PWR] Button pressed");
  } else {
    unsigned long pressDuration = millis() - btnPwr.pressStartMs;
    Serial.print("[PWR] Button released, duration="); Serial.print(pressDuration); Serial.println("ms");

    if (pressDuration < 500 && !btnPwr.longPressTriggered) {
      if (deviceState == STATE_ON) {
        deviceState = STATE_DISPLAY_OFF;
        digitalWrite(BACKLIGHT_PIN, LOW);
        tft.sleep();
        Serial.println("[PWR] Display OFF");
      } else {
        deviceState = STATE_ON;
        tft.wakeup();
        digitalWrite(BACKLIGHT_PIN, HIGH);
        Serial.println("[PWR] Display ON");
      }
    }
    btnPwr.pressStartMs = 0;
  }
}

unsigned long resetHoldStartMs = 0;

void checkResetHold()
{
  bool plusHeld = (btnPlus.lastStable == LOW);
  bool bootHeld = (btnBoot.lastStable == LOW);

  if (plusHeld && bootHeld) {
    unsigned long now = millis();
    if (resetHoldStartMs == 0) {
      resetHoldStartMs = now;
    } else if (now - resetHoldStartMs >= RESET_HOLD_MS) {
      Serial.println("[RESET] + and - held 3s - clearing WiFi and restarting");

      backbuffer.fillScreen(lgfx::color888(0, 0, 0));
      backbuffer.setTextColor(lgfx::color888(0, 255, 0));
      backbuffer.setTextSize(2);
      backbuffer.drawCentreString("Resetting WiFi...", SCREEN_SIZE_DIV_2, SCREEN_SIZE_DIV_2);
      backbuffer.pushSprite(0, 0);

      delay(1000);
      wm.resetSettings();
      ESP.restart();
    }
  } else {
    resetHoldStartMs = 0;
  }
}

void handleZoomButtons()
{
  if (debounceButton(btnPlus) && btnPlus.lastStable == LOW) {
    aircraftManager.adjustRadius(-ZOOM_STEP);
    zoomRadius = aircraftManager.getRadius();
    zoomDisplayUntil = millis() + ZOOM_DISPLAY_MS;
    Serial.print("[ZOOM+] Radius: "); Serial.println(zoomRadius, 2);
  }

  if (debounceButton(btnBoot) && btnBoot.lastStable == LOW) {
    aircraftManager.adjustRadius(+ZOOM_STEP);
    zoomRadius = aircraftManager.getRadius();
    zoomDisplayUntil = millis() + ZOOM_DISPLAY_MS;
    Serial.print("[ZOOM-] Radius: "); Serial.println(zoomRadius, 2);
  }
}

float readBatteryVoltage()
{
  long sum = 0;
  const int SAMPLES = 32;
  for (int i = 0; i < SAMPLES; i++) {
    sum += analogReadMilliVolts(BATTERY_PIN);
  }
  float mv = (float)sum / SAMPLES;
  return (mv / 1000.0f) * BATTERY_MULTIPLIER;
}

int getBatteryLevel(float voltage)
{
  if (voltage < 3.52f) return 1;
  if (voltage < 3.64f) return 20;
  if (voltage < 3.76f) return 40;
  if (voltage < 3.88f) return 60;
  if (voltage < 4.00f) return 80;
  return 100;
}

void drawBatteryIndicator(LGFX_Sprite& buf, int level)
{
  constexpr int X = 212;
  constexpr int Y = 4;
  constexpr int W = 22;
  constexpr int H = 10;
  constexpr int TIP_W = 3;
  constexpr int TIP_H = 4;
  constexpr int PAD = 2;
  constexpr int SEGMENTS = 4;

  buf.drawRect(X, Y, W, H, lgfx::color888(0, 200, 0));
  buf.fillRect(X + W, Y + (H - TIP_H) / 2, TIP_W, TIP_H, lgfx::color888(0, 200, 0));

  int innerW = W - PAD * 2;
  int innerH = H - PAD * 2;

  buf.fillRect(X + PAD, Y + PAD, innerW, innerH, lgfx::color888(10, 10, 0));

  int filledSegments = (level * SEGMENTS + 50) / 100;
  if (filledSegments < 0) filledSegments = 0;
  if (filledSegments > SEGMENTS) filledSegments = SEGMENTS;

  int segGap = 1;
  int segW = (innerW - (SEGMENTS - 1) * segGap) / SEGMENTS;

  uint32_t color = lgfx::color888(0, 220, 0);
  if (level < 20) color = lgfx::color888(220, 50, 0);
  else if (level < 40) color = lgfx::color888(220, 180, 0);

  for (int i = 0; i < filledSegments; i++) {
    int sx = X + PAD + i * (segW + segGap);
    buf.fillRect(sx, Y + PAD, segW, innerH, color);
  }
}

void drawZoomLevel(LGFX_Sprite& buf)
{
  if (millis() < zoomDisplayUntil) {
    buf.setTextSize(1);
    buf.setTextColor(lgfx::color888(0, 255, 0));
    char text[24];
    snprintf(text, sizeof(text), "%.1f%c", zoomRadius, (char)247);
    buf.drawString(text, 4, 4);
  }
}
#endif

#ifdef CROWPANEL_7
static void DrawBootSplash(LGFX_Sprite& buf, const String& title, const String& subtitle, const String& statusLine)
{
  buf.fillScreen(lgfx::color888(11, 17, 28));
  buf.drawRoundRect(36, 28, 728, 424, 12, lgfx::color888(0, 195, 255));
  buf.fillRoundRect(38, 30, 724, 72, 10, lgfx::color888(24, 38, 64));

  UseFont(buf, 4);
  buf.setTextSize(1);
  buf.setTextColor(lgfx::color888(235, 245, 255));
  buf.drawCentreString(title.isEmpty() ? "SKY FRAME" : title, 400, 42);

  UseFont(buf, 2);
  buf.setTextColor(lgfx::color888(0, 229, 255));
  buf.drawCentreString(subtitle.isEmpty() ? "Live Aviation Display" : subtitle, 400, 74);

  ThemePalette bootTheme = GetThemePalette(THEME_COCKPIT);
  VectorArt::DrawAircraftSilhouette(buf, 180, 124, 440, 210, SIL_WIDEBODY_TWIN, bootTheme, "A35K", "SKY FRAME", "LIVE ADS-B", true);

  UseFont(buf, 4);
  buf.setTextColor(lgfx::color888(255, 206, 72));
  buf.drawCentreString(statusLine, 400, 366);

  UseFont(buf, 2);
  buf.setTextColor(lgfx::color888(110, 145, 180));
  buf.drawCentreString("http://microradar.local", 400, 404);
  UseFont(buf, 1);
  buf.pushSprite(0, 0);
}

static void DrawSunIcon(LGFX_Sprite& buf, int cx, int cy, uint32_t color)
{
  buf.fillCircle(cx, cy, 4, color);
  for (int i = 0; i < 8; ++i) {
    float a = i * 0.785398f;
    int x0 = cx + (int)lroundf(cosf(a) * 7.0f), y0 = cy + (int)lroundf(sinf(a) * 7.0f);
    int x1 = cx + (int)lroundf(cosf(a) * 10.0f), y1 = cy + (int)lroundf(sinf(a) * 10.0f);
    buf.drawLine(x0, y0, x1, y1, color);
  }
}

static void DrawMagnifierIcon(LGFX_Sprite& buf, int cx, int cy, bool plusSign, uint32_t color)
{
  buf.drawCircle(cx - 2, cy - 2, 5, color);
  buf.drawLine(cx + 2, cy + 2, cx + 6, cy + 6, color);
  buf.drawFastHLine(cx - 4, cy - 2, 5, color);
  if (plusSign) buf.drawFastVLine(cx - 2, cy - 4, 5, color);
}

static void DrawViewIcon(LGFX_Sprite& buf, int cx, int cy, uint32_t color)
{
  buf.drawRoundRect(cx - 6, cy - 5, 12, 10, 2, color);
  buf.drawFastVLine(cx - 1, cy - 4, 8, color);
  buf.drawFastHLine(cx, cy, 5, color);
}

static void DrawChartIcon(LGFX_Sprite& buf, int cx, int cy, uint32_t color)
{
  buf.fillRect(cx - 5, cy, 2, 5, color);
  buf.fillRect(cx - 1, cy - 3, 2, 8, color);
  buf.fillRect(cx + 3, cy - 5, 2, 10, color);
}

static void DrawWifiBars(LGFX_Sprite& buf, int x, int bottomY, int32_t rssi, uint32_t activeCol, uint32_t dimCol)
{
  int bars = (rssi >= -60) ? 4 : (rssi >= -70) ? 3 : (rssi >= -80) ? 2 : (WiFi.status() == WL_CONNECTED ? 1 : 0);
  for (int i = 0; i < 4; ++i) {
    int h = 4 + i * 3;
    buf.fillRect(x + i * 5, bottomY - h, 3, h, (i < bars) ? activeCol : dimCol);
  }
}

static int ToolbarSlotFromX(int x)
{
  if (x < 93)  return 0; // ZOOM + (8..90)
  if (x < 181) return 1; // ZOOM - (96..178)
  if (x < 291) return 2; // VIEW (184..288)
  if (x < 449) return 3; // THEME (294..446)
  if (x < 497) return 4; // BRIGHTNESS (452..494)
  if (x < 603) return 5; // STATS (500..600)
  return -1;
}

// Brightness slider overlay (above the 40px toolbar). Auto-dismisses a few seconds after last touch.
constexpr int BR_PANEL_X = 196, BR_PANEL_Y = 364, BR_PANEL_W = 408, BR_PANEL_H = 60;
constexpr int BR_TRACK_X = 252, BR_TRACK_W = 296;

static int BrightnessFromX(int x)
{
  float t = (float)(x - BR_TRACK_X) / (float)BR_TRACK_W;
  t = constrain(t, 0.0f, 1.0f);
  return 5 + (int)lroundf(t * 95.0f);
}

static void DrawBrightnessPanel(LGFX_Sprite& buf, const ThemePalette& theme)
{
  if (millis() >= brightnessPanelUntilMs) return;
  const int pct = aircraftManager.GetBrightness();

  Ui::DrawCard(buf, BR_PANEL_X, BR_PANEL_Y, BR_PANEL_W, BR_PANEL_H, theme.bgCard, theme.borderPrimary, Ui::RAD_MD);

  const int cy = BR_PANEL_Y + BR_PANEL_H / 2;
  DrawSunIcon(buf, BR_PANEL_X + 28, cy, theme.textAccent);

  // Track + fill + knob
  buf.fillRoundRect(BR_TRACK_X, cy - 3, BR_TRACK_W, 6, 3, theme.bgProgressTrack);
  const int fillW = (int)((pct - 5) / 95.0f * BR_TRACK_W);
  buf.fillRoundRect(BR_TRACK_X, cy - 3, max(fillW, 6), 6, 3, theme.textAccent);
  buf.fillSmoothCircle(BR_TRACK_X + fillW, cy, 11, theme.textAccent);
  buf.fillSmoothCircle(BR_TRACK_X + fillW, cy, 5, theme.bgCard);

  Ui::SetFont(buf, FONT_MD);
  buf.setTextColor(theme.textPrimary);
  buf.drawRightString(String(pct) + "%", BR_PANEL_X + BR_PANEL_W - 14, cy - buf.fontHeight() / 2);
}

static void DrawBottomToolbar(LGFX_Sprite& buf, const ThemePalette& theme)
{
  const int y = 434;
  const int h = 40;
  const int cy = y + h / 2;
  const unsigned long nowMs = millis();
  const int activeSlot = (nowMs < g_pressedToolbarUntilMs) ? g_pressedToolbarSlot : -1;

  auto slotColor = [&](int slot, bool highlighted = false) -> uint32_t {
    return (highlighted || slot == activeSlot) ? theme.textAccent : theme.buttonText;
  };

  // Draws button shell and returns content start X when icon+label are centred together
  auto drawShell = [&](int slot, int x, int w, bool highlighted = false) {
    const bool pressed = (slot == activeSlot);
    const bool lit = highlighted || pressed;
    buf.fillRoundRect(x, y, w, h, Ui::RAD_SM, lit ? theme.bgHeader : theme.buttonBg);
    buf.drawRoundRect(x, y, w, h, Ui::RAD_SM, lit ? theme.textAccent : theme.buttonBorder);
    if (pressed) {
      buf.drawRoundRect(x + 1, y + 1, w - 2, h - 2, Ui::RAD_SM - 1, theme.textAccent);
    }
  };

  const Ui::FontRole btnRoles[3] = { FONT_MD, FONT_SM, FONT_XS };

  auto drawIconLabelBtn = [&](int slot, int x, int w, const String& label, int iconW, std::function<void(int, int, uint32_t)> drawIcon, bool highlighted = false) {
    drawShell(slot, x, w, highlighted);
    uint32_t fg = slotColor(slot, highlighted);
    const int pad = 8;
    const int gap = iconW > 0 ? 6 : 0;
    String fit = Ui::FitText(buf, label, w - pad * 2 - iconW - gap, btnRoles, 3, "toolbar");
    int labelW = fit.isEmpty() ? 0 : static_cast<int>(buf.textWidth(fit));
    int totalW = iconW + (labelW > 0 ? gap + labelW : 0);
    int startX = x + (w - totalW) / 2;
    if (iconW > 0) drawIcon(startX + iconW / 2, cy, fg);
    if (!fit.isEmpty()) {
      buf.setTextColor(fg);
      buf.drawString(fit, startX + iconW + gap, cy - buf.fontHeight() / 2);
    }
  };

  drawIconLabelBtn(0, 8, 82, "ZOOM +", 14, [&](int ix, int iy, uint32_t c) { DrawMagnifierIcon(buf, ix, iy, true, c); });
  drawIconLabelBtn(1, 96, 82, "ZOOM -", 14, [&](int ix, int iy, uint32_t c) { DrawMagnifierIcon(buf, ix, iy, false, c); });
  drawIconLabelBtn(2, 184, 104, ViewModeToShortName(aircraftManager.GetViewMode()), 14, [&](int ix, int iy, uint32_t c) { DrawViewIcon(buf, ix, iy, c); });
  drawIconLabelBtn(3, 294, 152, ThemeIdToDisplayName(aircraftManager.GetThemeId()), 12, [&](int ix, int iy, uint32_t c) {
    buf.fillSmoothCircle(ix, iy, 5, theme.textAccent);
    buf.drawCircle(ix, iy, 5, c);
  });

  const bool brightOpen = nowMs < brightnessPanelUntilMs;
  drawShell(4, 452, 42, brightOpen);
  DrawSunIcon(buf, 473, cy, slotColor(4, brightOpen));

  const bool statsOpen = aircraftManager.IsStatsModalOpen();
  drawIconLabelBtn(5, 500, 100, String("STATS ") + String(aircraftManager.GetSpotterStats().totalUniqueSeen), 12, [&](int ix, int iy, uint32_t c) {
    DrawChartIcon(buf, ix, iy, c);
  }, statsOpen);

  // Right status chip: Range + IP + Wi-Fi RSSI bars (tap to open Phone Remote & Wi-Fi modal)
  const bool wifiOpen = aircraftManager.IsWifiModalOpen();
  Ui::DrawCard(buf, 606, y, 186, h, wifiOpen ? theme.bgHeader : theme.bgSecondary, wifiOpen ? theme.textAccent : theme.borderSecondary, Ui::RAD_SM);

  Ui::SetFont(buf, FONT_XS);
  buf.setTextColor(theme.textPrimary);
  float rangeDist = aircraftManager.ConvertDistance(static_cast<float>(aircraftManager.getRadius() * 111.32));
  String rangeStr = "Range " + String(rangeDist, rangeDist < 15.0f ? 1 : 0) + " " + aircraftManager.DistUnit();
  buf.drawString(rangeStr, 614, y + 6);

  const bool wifiOk = (WiFi.status() == WL_CONNECTED);
  buf.setTextColor(wifiOk ? theme.textAccent : theme.textWarning);
  String hostStr = wifiOk ? WiFi.localIP().toString() : "Reconnecting...";
  buf.drawString(Ui::Ellipsize(buf, hostStr, 140, "toolbar-ip"), 614, y + 21);

  DrawWifiBars(buf, 764, y + h - 8, WiFi.RSSI(), theme.textAccent, theme.borderSecondary);

  DrawBrightnessPanel(buf, theme);
}
#endif

void setup()
{
  esp_sleep_wakeup_cause_t wakeupCause = esp_sleep_get_wakeup_cause();

  Serial.begin(115200);
  delay(300);

  if (wakeupCause != ESP_SLEEP_WAKEUP_UNDEFINED) {
    Serial.println("[BOOT] Woke from deep sleep");
  } else {
    Serial.println("[BOOT] Micro Radar starting...");
  }

#ifndef CROWPANEL_7
  pinMode(PWR_LATCH_PIN, OUTPUT);
  digitalWrite(PWR_LATCH_PIN, HIGH);
  gpio_hold_dis((gpio_num_t)PWR_LATCH_PIN);

  pinMode(BACKLIGHT_PIN, OUTPUT);
  digitalWrite(BACKLIGHT_PIN, HIGH);
  gpio_hold_dis((gpio_num_t)BACKLIGHT_PIN);

  pinMode(BTN_BOOT, INPUT_PULLUP);
  pinMode(BTN_PLUS, INPUT_PULLUP);
  pinMode(BTN_PWR, INPUT_PULLUP);
  delay(50);
  btnBoot.lastRaw = btnBoot.lastStable = digitalRead(BTN_BOOT);
  btnPlus.lastRaw = btnPlus.lastStable = digitalRead(BTN_PLUS);
  btnPwr.lastRaw  = btnPwr.lastStable  = digitalRead(BTN_PWR);

  deviceState = STATE_ON;
#else
  TouchManager::Initialise();
  {
    // Start at the saved brightness (default 80%) so boot is never blinding
    String savedBr = configServer.GetStoredString("brightness");
    Backlight::Begin(savedBr.isEmpty() ? 80 : constrain(savedBr.toInt(), 5, 100));
  }
  lastWakeInteractionMs = millis();
  Serial.printf("[BOOT] PSRAM: %lu bytes\n", static_cast<unsigned long>(ESP.getPsramSize()));
#endif

  if (tft.init()) {
    Serial.println("[BOOT] Display initialised");
  } else {
    Serial.println("[BOOT] Display init FAILED");
    while (true) delay(1000);
  }
#ifdef CROWPANEL_7
  // Enable input buffer on GPIO 0 (shared with LCD_PCLK) without disconnecting PCLK
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[0]);
#endif
  InitB612Fonts();
#ifndef CROWPANEL_7
  tft.invertDisplay(true);
#endif

#ifdef CROWPANEL_7
  // 16-bit RGB565 backbuffer in 8 MB PSRAM for real aircraft photos, carrier logos & rich themes
  backbuffer.setColorDepth(16);
#else
  backbuffer.setColorDepth(8);
#endif
  backbuffer.setPsram(true);
  if (!backbuffer.createSprite(DISPLAY_WIDTH, DISPLAY_HEIGHT)) {
    Serial.println("[BOOT] Framebuffer allocation FAILED");
    while (true) delay(1000);
  }

  String bootTitle = configServer.GetStoredString("gift-title");
  String bootSub = configServer.GetStoredString("gift-subtitle");
#ifdef CROWPANEL_7
  DrawBootSplash(backbuffer, bootTitle, bootSub, "Connecting to Wi-Fi...");
#else
  backbuffer.fillScreen(lgfx::color888(0, 0, 0));
  backbuffer.setTextColor(lgfx::color888(0, 255, 0));
  backbuffer.drawCentreString("Connecting to WiFi...", DISPLAY_WIDTH / 2, DISPLAY_HEIGHT / 2);
  backbuffer.pushSprite(0, 0);
#endif

  WiFiManagerHelpers::ConfigureWiFiManager(wm, tft);
  wm.autoConnect(WiFiManagerHelpers::WiFiManagerName);
  WiFi.setAutoReconnect(true);
  Serial.println("[BOOT] WiFi connected");

  configTime(0, 0, "pool.ntp.org", "time.nist.gov");
  Serial.println("[BOOT] NTP sync requested (UTC)");

#ifndef CROWPANEL_7
  TouchManager::Initialise();
#endif

  if (airportDb.begin()) {
    Serial.printf("[BOOT] Airport database ready: %d airports loaded\n", airportDb.getAirportCount());
  }

  configServer.SetAirportDatabase(&airportDb);
  configServer.SetAircraftManager(&aircraftManager);
  configServer.SetFramebuffer(&backbuffer);
  configServer.Initialise();
  airlabsManager.Initialise();

  Serial.println("[BOOT] Config web server ready - http://microradar.local");
  aircraftManager.Initialise();
  zoomRadius = aircraftManager.getRadius();

#ifndef CROWPANEL_7
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
#endif

#ifdef CROWPANEL_7
  DrawBootSplash(backbuffer, aircraftManager.GetGiftTitle(), aircraftManager.GetGiftSubtitle(), "Syncing Live Aviation Clock...");
#else
  backbuffer.fillScreen(lgfx::color888(0, 0, 0));
  backbuffer.setTextColor(lgfx::color888(0, 255, 0));
  backbuffer.drawCentreString("Syncing UTC...", DISPLAY_WIDTH / 2, DISPLAY_HEIGHT / 2);
  backbuffer.pushSprite(0, 0);
#endif

  unsigned long ntpStart = millis();
  while ((long)time(nullptr) < 1700000000 && millis() - ntpStart < 4000) {
    delay(200);
  }
  Serial.printf("[NTP] UTC synced to: %ld\n", (long)time(nullptr));
}

#ifdef CROWPANEL_7
static bool IsBootButtonPressed()
{
  // GPIO 0 is shared with 14 MHz LCD_PCLK. Sampling for ~200 us (~2,800 PCLK cycles)
  // sees HIGH pulses whenever PCLK is free-running, and stays all-LOW only when BOOT is pressed.
  uint32_t anyHigh = 0;
  for (int i = 0; i < 100; ++i) {
    anyHigh |= (REG_READ(GPIO_IN_REG) & 1u);
    esp_rom_delay_us(2);
  }
  return anyHigh == 0;
}

static void HandleCrowpanelBootButton(unsigned long now)
{
  static bool armed = true;
  static bool wakeOnRelease = false;
  static unsigned long highSinceMs = 0;
  static unsigned long lastToggleMs = 0;

  if (IsBootButtonPressed()) {
    highSinceMs = now;
    if (armed && (now - lastToggleMs >= 300)) {
      armed = false;
      lastToggleMs = now;
      if (!g_displayUserOff) {
        // Turn OFF immediately on press so LCD_PCLK short isn't visible
        g_displayUserOff = true;
        Backlight::SetImmediate(0);
        Serial.println("[PWR] Display OFF via BOOT button");
      } else {
        // Defer turning backlight ON until BOOT is released so LCD_PCLK is clean
        wakeOnRelease = true;
      }
    }
  } else {
    if (wakeOnRelease && (now - highSinceMs >= 15)) {
      wakeOnRelease = false;
      g_displayUserOff = false;
      lastWakeInteractionMs = now;
      g_uiEvent = true;
      int level = aircraftManager.GetBrightness();
      if (aircraftManager.IsNightQuietHours() && (now - lastWakeInteractionMs > 60000)) {
        level = aircraftManager.GetNightBrightness();
      }
      Backlight::SetImmediate(level);
      Serial.println("[PWR] Display ON via BOOT button");
    }
    if (!armed && (now - highSinceMs >= 40)) {
      armed = true;
    }
  }
}
#endif

void loop()
{
#ifdef CROWPANEL_7
  HandleCrowpanelBootButton(millis());
  if (g_displayUserOff) {
    Backlight::SetImmediate(0);
    delay(20);
    return;
  }
  if (aircraftManager.ConsumeWifiResetRequest()) {
    wm.resetSettings();
    ESP.restart();
  }
#endif
#ifndef CROWPANEL_7
  handlePwrButton();
  handleZoomButtons();
  checkLongPress();
  checkResetHold();

  if (deviceState != STATE_ON) {
    delay(20);
    return;
  }
#endif

  aircraftManager.Update();
  zoomRadius = aircraftManager.getRadius();

  {
    static unsigned long wifiLostSinceMs = 0;
    static unsigned long lastReconnectAttemptMs = 0;
    const unsigned long wNow = millis();
    if (WiFi.status() == WL_CONNECTED) {
      wifiLostSinceMs = 0;
    } else {
      if (wifiLostSinceMs == 0) wifiLostSinceMs = wNow;
      if (wNow - wifiLostSinceMs >= 30000UL && wNow - lastReconnectAttemptMs >= 30000UL) {
        lastReconnectAttemptMs = wNow;
        Serial.println("[WIFI] Connection lost >30s; forcing reconnect");
        WiFi.disconnect(false);
        WiFi.reconnect();
      }
    }
  }

  {
    static unsigned long touchDownMs = 0;
    static int lastTouchX = 0, lastTouchY = 0;
    static bool wasTouching = false;
    static bool wakeTapConsumed = false;
    static const unsigned long TAP_MAX_MS = 550;

    auto touch = TouchManager::ConsumeTouch();
    unsigned long now = millis();

    if (touch.valid
#ifdef CROWPANEL_7
        && !g_displayUserOff
#endif
    ) {
#ifdef CROWPANEL_7
      const bool wasDimmedOrSleeping = aircraftManager.IsDisplaySleeping() ||
                                       (Backlight::Target() < static_cast<float>(aircraftManager.GetBrightness() - 2));
      lastWakeInteractionMs = now;
      aircraftManager.NoteInteraction(now);
      if (!wasTouching && wasDimmedOrSleeping) {
        wakeTapConsumed = true;
        aircraftManager.SetDisplaySleep(false);
        Backlight::SetTarget(aircraftManager.GetBrightness());
        Serial.println("[PWR] Woke display on first touch (tap consumed)");
      }
#endif
      if (!wasTouching) {
        touchDownMs = now;
        Serial.printf("[TOUCH] Press at %d,%d\n", touch.x, touch.y);
      }
      wasTouching = true;
      lastTouchX = touch.x;
      lastTouchY = touch.y;
#ifdef CROWPANEL_7
      if (!wakeTapConsumed) {
        if (touch.y >= 430) {
          g_pressedToolbarSlot = ToolbarSlotFromX(touch.x);
          g_pressedToolbarUntilMs = now + 180;
        }
        if (now < brightnessPanelUntilMs) {
          const bool inPanel = touch.x >= BR_PANEL_X && touch.x < BR_PANEL_X + BR_PANEL_W &&
                               touch.y >= BR_PANEL_Y && touch.y < BR_PANEL_Y + BR_PANEL_H;
          if (brightnessDragging || (inPanel && touchDownMs == now)) brightnessDragging = true;
          if (brightnessDragging) {
            g_uiEvent = true;
            aircraftManager.SetBrightness(BrightnessFromX(touch.x), false);
            brightnessPanelUntilMs = now + 3000;
          }
        }
      }
#endif
    } else if (wasTouching) {
#ifdef CROWPANEL_7
      g_uiEvent = true;
#endif
      unsigned long duration = now - touchDownMs;
      wasTouching = false;
      const bool skipTap = wakeTapConsumed;
      wakeTapConsumed = false;
#ifdef CROWPANEL_7
      if (skipTap) {
        // First tap only woke the screen; do not trigger UI actions underneath
      } else if (brightnessDragging) {
        brightnessDragging = false;
        aircraftManager.SetBrightness(aircraftManager.GetBrightness(), true); // persist final value
        brightnessPanelUntilMs = now + 3000;
      } else
#endif
      if (!skipTap && duration < TAP_MAX_MS) {
        Serial.printf("[TOUCH] Tap at %d,%d (hold=%lums)\n", lastTouchX, lastTouchY, duration);
#ifdef CROWPANEL_7
        if (lastTouchY >= 430) {
          // Bottom Toolbar Touch Zones
          if (lastTouchX < 93) {
            aircraftManager.adjustRadius(-ZOOM_STEP);
          } else if (lastTouchX < 181) {
            aircraftManager.adjustRadius(+ZOOM_STEP);
          } else if (lastTouchX < 291) {
            aircraftManager.CycleViewMode();
          } else if (lastTouchX < 449) {
            aircraftManager.CycleTheme();
          } else if (lastTouchX < 497) {
            brightnessPanelUntilMs = (millis() < brightnessPanelUntilMs) ? 0 : millis() + 3000;
          } else if (lastTouchX < 603) {
            aircraftManager.ToggleStatsModal();
          } else {
            aircraftManager.ToggleWifiModal();
          }
          zoomRadius = aircraftManager.getRadius();
        } else {
          aircraftManager.HandleContentTap(lastTouchX, lastTouchY);
        }
#else
        if (aircraftManager.IsDetailOpen()) {
          aircraftManager.DismissDetail();
        } else {
          String hit = aircraftManager.HitTestAircraft(lastTouchX, lastTouchY);
          if (!hit.isEmpty()) {
            aircraftManager.SelectFlight(hit);
          }
        }
#endif
      }
#ifdef CROWPANEL_7
      aircraftManager.NoteInteraction(millis());
#endif
    }
  }

#ifdef CROWPANEL_7
  {
    int level = aircraftManager.GetBrightness();
    if (aircraftManager.IsDisplaySleeping()) {
      level = 0;
    } else if (aircraftManager.IsNightQuietHours() && (millis() - lastWakeInteractionMs > 60000)) {
      level = aircraftManager.GetNightBrightness();
    }
    Backlight::SetTarget(level);
    Backlight::Tick();
  }

  aircraftManager.UpdateIdleSelection(millis());
#endif

#ifdef CROWPANEL_7
  // Only redraw when something visible changed. In radar view, sweep-only ticks
  // lock to 30 FPS (33 ms cadence) and push only the 416x416 radar scope.
  bool radarOnlyTick = false;
  bool toolbarOnlyTick = false;
  {
    static uint32_t lastSig = 0xFFFFFFFFu;
    static uint32_t lastBaseSig = 0xFFFFFFFFu;
    static unsigned long nextSweepMs = 0;
    static unsigned long lastFullDrawMs = 0;
    const unsigned long nowMs = millis();
    const bool panelOpen = nowMs < brightnessPanelUntilMs;
    const bool pressFeedback = nowMs < g_pressedToolbarUntilMs;
    const uint32_t baseSig = aircraftManager.RenderSignature()
                           ^ (panelOpen ? 0x9E3779B9u : 0u);
    const uint32_t sig = baseSig
                       ^ (pressFeedback ? (0x517CC1B7u ^ static_cast<uint32_t>(g_pressedToolbarSlot + 1)) : 0u);
    const unsigned long fullHeartbeatMs = aircraftManager.IsAnimatedView() ? 5000UL : 1000UL;
    const bool heartbeatDue = (nowMs - lastFullDrawMs) >= fullHeartbeatMs;
    const bool fullDue = g_uiEvent || sig != lastSig || heartbeatDue;
    const bool sweepDue = aircraftManager.IsAnimatedView() && !aircraftManager.IsStatsModalOpen() &&
                          (long)(nowMs - nextSweepMs) >= 0;
    g_uiEvent = false;
    if (!fullDue && !sweepDue) {
      delay(2);
      return;
    }
    radarOnlyTick = !fullDue && sweepDue;
    toolbarOnlyTick = fullDue && (baseSig == lastBaseSig) && !heartbeatDue && (sig != lastSig);
    lastSig = sig;
    if (!toolbarOnlyTick) lastBaseSig = baseSig;
    if (sweepDue || (fullDue && !toolbarOnlyTick)) {
      if (nextSweepMs == 0 || (long)(nowMs - nextSweepMs) > 66) {
        nextSweepMs = nowMs + 33;
      } else {
        nextSweepMs += 33;
      }
    }
    if (fullDue && !toolbarOnlyTick) lastFullDrawMs = nowMs;
  }

  if (!toolbarOnlyTick) {
    aircraftManager.Draw(backbuffer, radarOnlyTick);
  }
  if (!radarOnlyTick) {
    DrawBottomToolbar(backbuffer, aircraftManager.GetTheme());
    if (!toolbarOnlyTick) configServer.ServiceScreenshot();
  }

  if (radarOnlyTick) {
    tft.setClipRect(RADAR_X, RADAR_Y, RADAR_SIZE, RADAR_SIZE);
    backbuffer.pushSprite(0, 0);
    tft.clearClipRect();
  } else if (toolbarOnlyTick) {
    tft.setClipRect(0, 430, DISPLAY_WIDTH, DISPLAY_HEIGHT - 430);
    backbuffer.pushSprite(0, 0);
    tft.clearClipRect();
  } else {
    backbuffer.pushSprite(0, 0);
  }
  delay(1);
#else
  aircraftManager.Draw(backbuffer);
  drawZoomLevel(backbuffer);
  {
    float v = readBatteryVoltage();
    int level = getBatteryLevel(v);
    drawBatteryIndicator(backbuffer, level);
  }
  backbuffer.pushSprite(0, 0);
#endif
}
