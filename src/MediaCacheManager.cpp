#include "MediaCacheManager.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#include <esp_heap_caps.h>
#include <atomic>
#ifdef CROWPANEL_7
#include <SPI.h>
#include <SD.h>
#endif

// Decode baseline/progressive JPEGs and PNGs with temporary decoder allocations routed to PSRAM.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_BMP
#define STBI_NO_TGA
#define STBI_NO_GIF
#define STBI_NO_PSD
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MALLOC(sz)        heap_caps_malloc((sz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_REALLOC(p, newsz) heap_caps_realloc((p), (newsz), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define STBI_FREE(p)           heap_caps_free((p))
#include "stb_image.h"

namespace {

// Stream sink that collects an HTTP body straight into PSRAM. Using
// HTTPClient::writeToStream (with HTTP/1.0) avoids the chunked-transfer framing
// bytes that previously corrupted PNG/JPEG data read via the raw socket.
class PsramSink : public Stream
{
public:
    uint8_t* buf = nullptr;
    size_t cap = 0;
    size_t len = 0;
    bool overflow = false;

    explicit PsramSink(size_t capacity) : cap(capacity)
    {
        buf = static_cast<uint8_t*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    ~PsramSink() { if (buf) heap_caps_free(buf); }

    uint8_t* Release() { uint8_t* b = buf; buf = nullptr; return b; }

    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* d, size_t n) override
    {
        if (!buf || len + n > cap) { overflow = true; return 0; }
        memcpy(buf + len, d, n);
        len += n;
        return n;
    }
    int available() override { return 0; }
    int read() override { return -1; }
    int peek() override { return -1; }
    void flush() override {}
};

} // namespace

MediaCacheManager::MediaCacheManager()
{
    mutex = xSemaphoreCreateMutex();
}

MediaCacheManager::~MediaCacheManager()
{
    for (auto& [k, v] : photoCache) {
        if (v.pixels565) heap_caps_free(v.pixels565);
    }
    for (auto& [k, v] : typePhotoCache) {
        if (v.pixels565) heap_caps_free(v.pixels565);
    }
    for (auto& [k, v] : logoCache) {
        if (v.pixels565) heap_caps_free(v.pixels565);
    }
}

bool MediaCacheManager::DownloadBytesToPsram(const String& url, uint8_t*& outBuf, size_t& outLen, size_t maxBytes)
{
    outBuf = nullptr;
    outLen = 0;
    if (WiFi.status() != WL_CONNECTED) return false;

    HTTPClient http;
    http.setConnectTimeout(3500);
    http.setTimeout(7000);
    http.setReuse(false);
    http.useHTTP10(true); // no chunked encoding
    http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
    if (!http.begin(url)) return false;
    http.addHeader("User-Agent", "MicroRadar-AvioFrame/2.0 (+https://github.com/shaivure/MicroRadar)");

    const uint32_t t0 = millis();
    int code = http.GET();
    if (code != HTTP_CODE_OK) {
        Serial.printf("[MEDIA] GET %s -> HTTP %d\n", url.c_str(), code);
        http.end();
        return false;
    }

    int contentLen = http.getSize();
    if (contentLen > static_cast<int>(maxBytes)) {
        Serial.printf("[MEDIA] %s too large (%d bytes)\n", url.c_str(), contentLen);
        http.end();
        return false;
    }

    PsramSink sink(contentLen > 0 ? static_cast<size_t>(contentLen) : maxBytes);
    if (!sink.buf) {
        http.end();
        return false;
    }
    http.writeToStream(&sink);
    http.end();

    if (sink.overflow || sink.len < 64 || (contentLen > 0 && sink.len != static_cast<size_t>(contentLen))) {
        Serial.printf("[MEDIA] %s incomplete (%u of %d bytes)\n", url.c_str(), static_cast<unsigned>(sink.len), contentLen);
        return false;
    }

    outLen = sink.len;
    outBuf = sink.Release();
    Serial.printf("[MEDIA] %s %u bytes in %lu ms\n", url.c_str(), static_cast<unsigned>(outLen), static_cast<unsigned long>(millis() - t0));
    return true;
}

bool MediaCacheManager::GetJpegDimensions(const uint8_t* data, size_t len, int& outW, int& outH)
{
    outW = 0;
    outH = 0;
    if (!data || len < 16 || data[0] != 0xFF || data[1] != 0xD8) return false;

    size_t i = 2;
    while (i + 9 < len) {
        if (data[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t marker = data[i + 1];
        while (marker == 0xFF && i + 2 < len) {
            i++;
            marker = data[i + 1];
        }
        if (marker == 0xD8 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) {
            i += 2;
            continue;
        }
        if (i + 4 >= len) break;
        uint16_t segLen = (uint16_t(data[i + 2]) << 8) | data[i + 3];
        if (segLen < 2) break;

        // SOF0 / SOF1 / SOF2 markers
        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
            if (i + 8 < len) {
                outH = (int(data[i + 5]) << 8) | data[i + 6];
                outW = (int(data[i + 7]) << 8) | data[i + 8];
                return (outW > 0 && outH > 0);
            }
            break;
        }
        i += 2 + segLen;
    }
    return false;
}

bool MediaCacheManager::GetPngDimensions(const uint8_t* data, size_t len, int& outW, int& outH)
{
    outW = 0;
    outH = 0;
    if (!data || len < 24) return false;
    if (data[0] != 0x89 || data[1] != 0x50 || data[2] != 0x4E || data[3] != 0x47) return false;
    outW = (int(data[16]) << 24) | (int(data[17]) << 16) | (int(data[18]) << 8) | data[19];
    outH = (int(data[20]) << 24) | (int(data[21]) << 16) | (int(data[22]) << 8) | data[23];
    return (outW > 0 && outH > 0);
}

void MediaCacheManager::EvictOldestPhotoIfNeeded()
{
    // Caller holds the lock
    size_t valid = 0;
    for (auto& kv : photoCache) if (kv.second.pixels565) ++valid;
    if (valid < MAX_CACHED_PHOTOS) return;

    auto oldest = photoCache.end();
    for (auto it = photoCache.begin(); it != photoCache.end(); ++it) {
        if (!it->second.pixels565) continue;
        if (oldest == photoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
    }
    if (oldest != photoCache.end()) {
        heap_caps_free(oldest->second.pixels565);
        photoCache.erase(oldest);
    }
}

void MediaCacheManager::EvictOldestTypePhotoIfNeeded()
{
    // Caller holds the lock
    size_t valid = 0;
    for (auto& kv : typePhotoCache) if (kv.second.pixels565) ++valid;
    if (valid < MAX_CACHED_TYPE_PHOTOS) return;

    auto oldest = typePhotoCache.end();
    for (auto it = typePhotoCache.begin(); it != typePhotoCache.end(); ++it) {
        if (!it->second.pixels565) continue;
        if (oldest == typePhotoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
    }
    if (oldest != typePhotoCache.end()) {
        heap_caps_free(oldest->second.pixels565);
        typePhotoCache.erase(oldest);
    }
}

void MediaCacheManager::EnsurePsramHeadroom(size_t minFreeBytes)
{
    Lock();
    while (heap_caps_get_free_size(MALLOC_CAP_SPIRAM) < minFreeBytes) {
        auto oldestP = photoCache.end();
        for (auto it = photoCache.begin(); it != photoCache.end(); ++it) {
            if (!it->second.pixels565) continue;
            if (oldestP == photoCache.end() || it->second.lastUsedMs < oldestP->second.lastUsedMs) oldestP = it;
        }
        auto oldestT = typePhotoCache.end();
        for (auto it = typePhotoCache.begin(); it != typePhotoCache.end(); ++it) {
            if (!it->second.pixels565) continue;
            if (oldestT == typePhotoCache.end() || it->second.lastUsedMs < oldestT->second.lastUsedMs) oldestT = it;
        }
        if (oldestP == photoCache.end() && oldestT == typePhotoCache.end()) break;
        bool evictPhoto = (oldestT == typePhotoCache.end()) ||
                          (oldestP != photoCache.end() && oldestP->second.lastUsedMs <= oldestT->second.lastUsedMs);
        if (evictPhoto) {
            heap_caps_free(oldestP->second.pixels565);
            photoCache.erase(oldestP);
        } else {
            heap_caps_free(oldestT->second.pixels565);
            typePhotoCache.erase(oldestT);
        }
    }
    Unlock();
}

#ifdef CROWPANEL_7
static SPIClass s_sdSpi(HSPI);
constexpr int SD_CS_PIN   = 10;
constexpr int SD_MOSI_PIN = 11;
constexpr int SD_SCK_PIN  = 12;
constexpr int SD_MISO_PIN = 13;

struct __attribute__((packed)) SdCacheHeader {
    char magic[4];      // "MR60"
    uint16_t width;
    uint16_t height;
    char credit[56];    // null-terminated photographer/credit
};
static_assert(sizeof(SdCacheHeader) == 64, "SdCacheHeader must be 64 bytes");
#endif

bool MediaCacheManager::InitSdCard()
{
#ifdef CROWPANEL_7
    s_sdSpi.begin(SD_SCK_PIN, SD_MISO_PIN, SD_MOSI_PIN, SD_CS_PIN);
    if (!SD.begin(SD_CS_PIN, s_sdSpi, 20000000)) {
        Serial.println("[SD] No microSD card detected (using PSRAM-only cache)");
        sdAvailable = false;
        return false;
    }
    if (!SD.exists("/cache"))        SD.mkdir("/cache");
    if (!SD.exists("/cache/photos")) SD.mkdir("/cache/photos");
    if (!SD.exists("/cache/types"))  SD.mkdir("/cache/types");
    if (!SD.exists("/cache/logos"))  SD.mkdir("/cache/logos");
    sdAvailable = true;
    uint64_t totalMb = SD.totalBytes() / (1024ULL * 1024ULL);
    uint64_t usedMb  = SD.usedBytes() / (1024ULL * 1024ULL);
    Serial.printf("[SD] Mounted (%llu MB total, %llu MB used)\n",
                  static_cast<unsigned long long>(totalMb),
                  static_cast<unsigned long long>(usedMb));
    return true;
#else
    return false;
#endif
}

bool MediaCacheManager::LoadBinFromSd(const String& path, uint16_t*& outPixels565, int expectedW, int expectedH, String& outCredit)
{
    outPixels565 = nullptr;
    outCredit = "";
#ifdef CROWPANEL_7
    if (!sdAvailable || !SD.exists(path)) return false;

    File f = SD.open(path, FILE_READ);
    if (!f) return false;

    SdCacheHeader hdr{};
    const size_t pixelBytes = static_cast<size_t>(expectedW) * expectedH * sizeof(uint16_t);
    if (f.size() != sizeof(SdCacheHeader) + pixelBytes ||
        f.read(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr)) != sizeof(hdr) ||
        memcmp(hdr.magic, "MR60", 4) != 0 ||
        hdr.width != static_cast<uint16_t>(expectedW) ||
        hdr.height != static_cast<uint16_t>(expectedH)) {
        f.close();
        return false;
    }

    uint16_t* buf = static_cast<uint16_t*>(heap_caps_malloc(pixelBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf) {
        f.close();
        return false;
    }

    size_t totalRead = 0;
    uint8_t* dst = reinterpret_cast<uint8_t*>(buf);
    while (totalRead < pixelBytes) {
        int n = f.read(dst + totalRead, min(static_cast<size_t>(16384), pixelBytes - totalRead));
        if (n <= 0) break;
        totalRead += static_cast<size_t>(n);
    }
    f.close();

    if (totalRead != pixelBytes) {
        heap_caps_free(buf);
        return false;
    }

    hdr.credit[sizeof(hdr.credit) - 1] = '\0';
    outCredit = String(hdr.credit);
    outPixels565 = buf;
    return true;
#else
    (void)path; (void)expectedW; (void)expectedH;
    return false;
#endif
}

bool MediaCacheManager::SaveBinToSd(const String& path, const uint16_t* pixels565, int w, int h, const String& credit)
{
#ifdef CROWPANEL_7
    if (!sdAvailable || !pixels565) return false;
    if (SD.totalBytes() > SD.usedBytes() && (SD.totalBytes() - SD.usedBytes()) < 4ULL * 1024ULL * 1024ULL) {
        return false; // keep at least 4 MB free
    }

    File f = SD.open(path, FILE_WRITE);
    if (!f) return false;

    SdCacheHeader hdr{};
    memcpy(hdr.magic, "MR60", 4);
    hdr.width = static_cast<uint16_t>(w);
    hdr.height = static_cast<uint16_t>(h);
    snprintf(hdr.credit, sizeof(hdr.credit), "%s", credit.c_str());

    const size_t pixelBytes = static_cast<size_t>(w) * h * sizeof(uint16_t);
    bool ok = (f.write(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr)) == sizeof(hdr));
    if (ok) {
        size_t totalWritten = 0;
        const uint8_t* src = reinterpret_cast<const uint8_t*>(pixels565);
        while (totalWritten < pixelBytes) {
            size_t chunk = min(static_cast<size_t>(16384), pixelBytes - totalWritten);
            size_t n = f.write(src + totalWritten, chunk);
            if (n != chunk) { ok = false; break; }
            totalWritten += n;
        }
    }
    f.close();
    if (!ok) SD.remove(path);
    return ok;
#else
    (void)path; (void)pixels565; (void)w; (void)h; (void)credit;
    return false;
#endif
}

void MediaCacheManager::EvictOldestLogoIfNeeded()
{
    // Caller holds the lock
    size_t valid = 0;
    for (auto& kv : logoCache) if (kv.second.pixels565) ++valid;
    if (valid < MAX_CACHED_LOGOS) return;

    auto oldest = logoCache.end();
    for (auto it = logoCache.begin(); it != logoCache.end(); ++it) {
        if (!it->second.pixels565) continue;
        if (oldest == logoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
    }
    if (oldest != logoCache.end()) {
        heap_caps_free(oldest->second.pixels565);
        logoCache.erase(oldest);
    }
}

void MediaCacheManager::RecordPhotoFailure(const String& key, bool permanent, bool hadReg)
{
    Lock();
    if (photoCache.find(key) == photoCache.end() && photoCache.size() >= 128) {
        auto oldest = photoCache.end();
        for (auto it = photoCache.begin(); it != photoCache.end(); ++it) {
            if (it->second.pixels565) continue;
            if (oldest == photoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
        }
        if (oldest != photoCache.end()) photoCache.erase(oldest);
    }
    CachedPhoto& e = photoCache[key];
    e.valid = false;
    e.triedWithReg = e.triedWithReg || hadReg;
    e.failCount = permanent ? MAX_TRIES : static_cast<uint8_t>(e.failCount + 1);
    e.retryAtMs = millis() + 30000UL * e.failCount;
    e.lastUsedMs = millis();
    Unlock();
}

void MediaCacheManager::RecordTypePhotoFailure(const String& key, bool permanent)
{
    Lock();
    if (typePhotoCache.find(key) == typePhotoCache.end() && typePhotoCache.size() >= 64) {
        auto oldest = typePhotoCache.end();
        for (auto it = typePhotoCache.begin(); it != typePhotoCache.end(); ++it) {
            if (it->second.pixels565) continue;
            if (oldest == typePhotoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
        }
        if (oldest != typePhotoCache.end()) typePhotoCache.erase(oldest);
    }
    CachedPhoto& e = typePhotoCache[key];
    e.valid = false;
    e.isRepresentative = true;
    e.failCount = permanent ? MAX_TRIES : static_cast<uint8_t>(e.failCount + 1);
    e.retryAtMs = millis() + 60000UL * e.failCount;
    e.lastUsedMs = millis();
    Unlock();
}

void MediaCacheManager::RecordLogoFailure(const String& key, bool permanent)
{
    Lock();
    if (logoCache.find(key) == logoCache.end() && logoCache.size() >= 128) {
        auto oldest = logoCache.end();
        for (auto it = logoCache.begin(); it != logoCache.end(); ++it) {
            if (it->second.pixels565) continue;
            if (oldest == logoCache.end() || it->second.lastUsedMs < oldest->second.lastUsedMs) oldest = it;
        }
        if (oldest != logoCache.end()) logoCache.erase(oldest);
    }
    CachedLogo& e = logoCache[key];
    e.valid = false;
    e.failCount = permanent ? MAX_TRIES : static_cast<uint8_t>(e.failCount + 1);
    e.retryAtMs = millis() + 30000UL * e.failCount;
    e.lastUsedMs = millis();
    Unlock();
}

void MediaCacheManager::RequestAircraftPhoto(const String& icao24, const String& reg, int prio, const String& typeCode, const String& typeFullName)
{
    if (!mediaEnabled || !worker || icao24.isEmpty()) return;
    String key = icao24;
    key.toLowerCase();
    String regCopy = reg;
    regCopy.trim();
    String typeCopy = typeCode;
    typeCopy.toUpperCase();

    Lock();
    auto it = photoCache.find(key);
    if (it != photoCache.end()) {
        it->second.lastUsedMs = millis();
        if (it->second.valid) {
            Unlock();
            return;
        }
        // If we previously failed without a registration and now have one, retry immediately
        if (!regCopy.isEmpty() && !it->second.triedWithReg) {
            it->second.failCount = 0;
            it->second.retryAtMs = 0;
        } else if (it->second.failCount >= MAX_TRIES || millis() < it->second.retryAtMs) {
            Unlock();
            if (!typeCopy.isEmpty() && !typeFullName.isEmpty()) {
                RequestTypePhoto(typeCopy, typeFullName, prio);
            }
            return;
        }
    }
    Unlock();

    String nameCopy = typeFullName;
    worker->Submit("photo:" + key, [this, key, regCopy, typeCopy, nameCopy]() {
        FetchAircraftPhotoNow(key, regCopy, typeCopy, nameCopy);
    }, prio);
}

void MediaCacheManager::RequestTypePhoto(const String& typeCode, const String& typeFullName, int prio)
{
    if (!mediaEnabled || !worker || typeCode.isEmpty() || typeFullName.isEmpty() || typeFullName == "Type unknown") return;
    String key = typeCode;
    key.toUpperCase();

    Lock();
    auto it = typePhotoCache.find(key);
    if (it != typePhotoCache.end()) {
        it->second.lastUsedMs = millis();
        if (it->second.valid || it->second.failCount >= MAX_TRIES || millis() < it->second.retryAtMs) {
            Unlock();
            return;
        }
    }
    Unlock();

    String nameCopy = typeFullName;
    worker->Submit("typephoto:" + key, [this, key, nameCopy]() {
        FetchTypePhotoNow(key, nameCopy);
    }, prio);
}

void MediaCacheManager::RequestCarrierLogo(const String& iata, int prio)
{
    if (!mediaEnabled || !worker || iata.length() != 2 || iata == "GA") return;
    String key = iata;
    key.toUpperCase();

    Lock();
    auto it = logoCache.find(key);
    if (it != logoCache.end()) {
        it->second.lastUsedMs = millis();
        if (it->second.valid || it->second.failCount >= MAX_TRIES || millis() < it->second.retryAtMs) {
            Unlock();
            return;
        }
    }
    Unlock();

    worker->Submit("logo:" + key, [this, key]() { FetchCarrierLogoNow(key); }, prio);
}

static std::atomic<unsigned long> s_planespottersCooldownUntilMs{0};
static std::atomic<unsigned long> s_planespottersLastReqMs{0};

static String UrlEncodeTitle(const String& title)
{
    String out;
    out.reserve(title.length() + 16);
    for (size_t i = 0; i < title.length(); ++i) {
        char c = title.charAt(i);
        if (isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '~') {
            out += c;
        } else if (c == ' ') {
            out += "%20";
        } else {
            char hex[4];
            snprintf(hex, sizeof(hex), "%%%02X", static_cast<unsigned char>(c));
            out += hex;
        }
    }
    return out;
}

static uint16_t* DecodeAndScalePhoto565(const uint8_t* imgBytes, size_t imgLen, int targetW, int targetH, int minSrcWidth = 0, bool* outTooSmall = nullptr)
{
    if (outTooSmall) *outTooSmall = false;
    int decW = 0, decH = 0, comp = 0;
    uint8_t* rgb = stbi_load_from_memory(imgBytes, static_cast<int>(imgLen), &decW, &decH, &comp, 3);
    if (!rgb || decW <= 0 || decH <= 0) {
        Serial.printf("[MEDIA] stbi fail: %s (len=%u, hdr=%02x %02x %02x %02x)\n",
            stbi_failure_reason() ? stbi_failure_reason() : "unknown",
            static_cast<unsigned>(imgLen),
            imgLen > 0 ? imgBytes[0] : 0, imgLen > 1 ? imgBytes[1] : 0,
            imgLen > 2 ? imgBytes[2] : 0, imgLen > 3 ? imgBytes[3] : 0);
        if (rgb) stbi_image_free(rgb);
        return nullptr;
    }
    if (minSrcWidth > 0 && decW < minSrcWidth) {
        Serial.printf("[MEDIA] skipping low-res %dx%d thumbnail (< %dpx)\n", decW, decH, minSrcWidth);
        stbi_image_free(rgb);
        if (outTooSmall) *outTooSmall = true;
        return nullptr;
    }

    const size_t pixelBytes = static_cast<size_t>(targetW) * targetH * sizeof(uint16_t);
    uint16_t* buf565 = static_cast<uint16_t*>(heap_caps_malloc(pixelBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!buf565) {
        stbi_image_free(rgb);
        return nullptr;
    }

    const float coverScale = max((float)targetW / decW, (float)targetH / decH);
    const float srcVisW = targetW / coverScale;
    const float srcVisH = targetH / coverScale;
    const float srcX0 = (decW - srcVisW) * 0.5f;
    const float srcY0 = (decH - srcVisH) * 0.5f;

    // 4x4 ordered Bayer dithering matrix (scaled to +/-3..4 LSBs) to eliminate RGB565 sky banding
    static constexpr int8_t kBayer4x4[4][4] = {
        { -4,  2, -3,  3 },
        {  4, -2,  3, -1 },
        { -2,  4, -4,  2 },
        {  2, -4,  1, -3 }
    };

    for (int dy = 0; dy < targetH; ++dy) {
        float syf = srcY0 + (dy + 0.5f) / coverScale - 0.5f;
        if (syf < 0.0f) syf = 0.0f;
        if (syf > decH - 1.001f) syf = decH - 1.001f;
        int sy0 = static_cast<int>(syf);
        int sy1 = min(sy0 + 1, decH - 1);
        float fy = syf - sy0;
        const uint8_t* row0 = rgb + (sy0 * decW) * 3;
        const uint8_t* row1 = rgb + (sy1 * decW) * 3;
        uint16_t* dstRow = buf565 + dy * targetW;
        const int8_t* bayerRow = kBayer4x4[dy & 3];
        for (int dx = 0; dx < targetW; ++dx) {
            float sxf = srcX0 + (dx + 0.5f) / coverScale - 0.5f;
            if (sxf < 0.0f) sxf = 0.0f;
            if (sxf > decW - 1.001f) sxf = decW - 1.001f;
            int sx0 = static_cast<int>(sxf);
            int sx1 = min(sx0 + 1, decW - 1);
            float fx = sxf - sx0;
            const uint8_t* p00 = row0 + sx0 * 3;
            const uint8_t* p10 = row0 + sx1 * 3;
            const uint8_t* p01 = row1 + sx0 * 3;
            const uint8_t* p11 = row1 + sx1 * 3;
            float w00 = (1.0f - fx) * (1.0f - fy);
            float w10 = fx * (1.0f - fy);
            float w01 = (1.0f - fx) * fy;
            float w11 = fx * fy;
            int d = bayerRow[dx & 3];
            int ri = static_cast<int>(p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11 + 0.5f) + d;
            int gi = static_cast<int>(p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11 + 0.5f) + (d >> 1);
            int bi = static_cast<int>(p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11 + 0.5f) + d;
            uint8_t r = static_cast<uint8_t>(ri < 0 ? 0 : (ri > 255 ? 255 : ri));
            uint8_t g = static_cast<uint8_t>(gi < 0 ? 0 : (gi > 255 ? 255 : gi));
            uint8_t b = static_cast<uint8_t>(bi < 0 ? 0 : (bi > 255 ? 255 : bi));
            uint16_t c = static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            dstRow[dx] = __builtin_bswap16(c);
        }
    }
    stbi_image_free(rgb);
    return buf565;
}

void MediaCacheManager::FetchTypePhotoNow(const String& typeCode, const String& typeFullName)
{
    if (typeCode.isEmpty() || typeFullName.isEmpty()) return;

    Lock();
    auto existing = typePhotoCache.find(typeCode);
    if (existing != typePhotoCache.end() && existing->second.valid && existing->second.pixels565) {
        Unlock();
        return;
    }
    Unlock();

    const String sdPath = "/cache/types/" + typeCode + ".bin";
    {
        uint16_t* sdBuf = nullptr;
        String sdCredit;
        EnsurePsramHeadroom(500000);
        if (LoadBinFromSd(sdPath, sdBuf, PHOTO_CACHE_W, PHOTO_CACHE_H, sdCredit)) {
            Lock();
            EvictOldestTypePhotoIfNeeded();
            CachedPhoto& e = typePhotoCache[typeCode];
            if (e.pixels565) heap_caps_free(e.pixels565);
            e.valid = true;
            e.isRepresentative = true;
            e.pixels565 = sdBuf;
            e.photographer = sdCredit.isEmpty() ? String("Type photo") : sdCredit;
            e.failCount = 0;
            e.lastUsedMs = millis();
            version = version + 1;
            Unlock();
            Serial.printf("[SD] loaded type photo %s\n", typeCode.c_str());
            return;
        }
    }

    if (WiFi.status() != WL_CONNECTED) return;

    String thumbUrl;
    {
        auto queryWiki = [&](const String& apiUrl) {
            HTTPClient http;
            http.setConnectTimeout(3500);
            http.setTimeout(5000);
            http.setReuse(false);
            if (!http.begin(apiUrl)) return false;
            http.addHeader("User-Agent", "MicroRadar-AvioFrame/2.0 (+https://github.com/shaivure/MicroRadar)");
            int code = http.GET();
            if (code != HTTP_CODE_OK) {
                http.end();
                return false;
            }
            String payload = http.getString();
            http.end();

            JsonDocument doc;
            if (deserializeJson(doc, payload)) return false;

            JsonObject pages = doc["query"]["pages"];
            for (JsonPair kv : pages) {
                JsonVariant src = kv.value()["thumbnail"]["source"];
                if (src.is<const char*>()) {
                    thumbUrl = src.as<const char*>();
                    if (!thumbUrl.isEmpty()) break;
                }
            }
            return true;
        };

        const String encoded = UrlEncodeTitle(typeFullName);
        if (!queryWiki("https://en.wikipedia.org/w/api.php?action=query&titles=" +
                       encoded + "&prop=pageimages&pithumbsize=600&format=json&redirects=1")) {
            RecordTypePhotoFailure(typeCode, false);
            return;
        }

        // If exact title missed (e.g. adsbdb/adsb.lol typeDesc like "PIPER PA-28-161 Warrior II"),
        // fall back to Wikipedia search unless typeFullName is a synthetic placeholder.
        if (thumbUrl.isEmpty() && typeFullName.indexOf('(') < 0 && !typeFullName.startsWith("Aircraft ")) {
            queryWiki("https://en.wikipedia.org/w/api.php?action=query&generator=search&gsrsearch=" +
                      encoded + "&gsrlimit=1&prop=pageimages&pithumbsize=600&format=json");
        }
    }

    if (thumbUrl.isEmpty()) {
        RecordTypePhotoFailure(typeCode, true);
        Serial.printf("[MEDIA] no representative type photo for %s (%s)\n", typeCode.c_str(), typeFullName.c_str());
        return;
    }

    uint8_t* imgBytes = nullptr;
    size_t imgLen = 0;
    if (!DownloadBytesToPsram(thumbUrl, imgBytes, imgLen, 300000)) {
        RecordTypePhotoFailure(typeCode, false);
        return;
    }

    EnsurePsramHeadroom(1200000);
    uint16_t* buf565 = DecodeAndScalePhoto565(imgBytes, imgLen, PHOTO_CACHE_W, PHOTO_CACHE_H);
    heap_caps_free(imgBytes);
    if (!buf565) {
        RecordTypePhotoFailure(typeCode, false);
        return;
    }

    SaveBinToSd(sdPath, buf565, PHOTO_CACHE_W, PHOTO_CACHE_H, "Type photo");

    Lock();
    EvictOldestTypePhotoIfNeeded();
    CachedPhoto& e = typePhotoCache[typeCode];
    if (e.pixels565) heap_caps_free(e.pixels565);
    e.valid = true;
    e.isRepresentative = true;
    e.pixels565 = buf565;
    e.photographer = "Type photo";
    e.failCount = 0;
    e.lastUsedMs = millis();
    version = version + 1;
    Unlock();

    Serial.printf("[MEDIA] cached representative type photo for %s (%s)\n", typeCode.c_str(), typeFullName.c_str());
}

void MediaCacheManager::FetchAircraftPhotoNow(const String& icao24, const String& reg, const String& typeCode, const String& typeFullName)
{
    const String sdPath = "/cache/photos/" + icao24 + ".bin";
    {
        uint16_t* sdBuf = nullptr;
        String sdCredit;
        EnsurePsramHeadroom(500000);
        if (LoadBinFromSd(sdPath, sdBuf, PHOTO_CACHE_W, PHOTO_CACHE_H, sdCredit)) {
            Lock();
            EvictOldestPhotoIfNeeded();
            CachedPhoto& e = photoCache[icao24];
            if (e.pixels565) heap_caps_free(e.pixels565);
            e.valid = true;
            e.triedWithReg = true;
            e.isRepresentative = false;
            e.pixels565 = sdBuf;
            e.photographer = sdCredit;
            e.failCount = 0;
            e.lastUsedMs = millis();
            version = version + 1;
            Unlock();
            Serial.printf("[SD] loaded photo %s (by %s)\n", icao24.c_str(), sdCredit.c_str());
            return;
        }
    }

    if (WiFi.status() != WL_CONNECTED) return; // try again later without penalty

    String thumbUrl;
    String photographer;
    bool psAttempted = false;
    bool psReachable = false;
    bool adReachable = false;

    auto tryPlanespotters = [&](const String& url) -> bool {
        if ((long)(millis() - s_planespottersCooldownUntilMs.load()) < 0) return false;
        const unsigned long elapsed = millis() - s_planespottersLastReqMs.load();
        if (elapsed < 1500UL) {
            vTaskDelay(pdMS_TO_TICKS(1500UL - elapsed));
        }
        s_planespottersLastReqMs.store(millis());
        psAttempted = true;
        HTTPClient http;
        http.setConnectTimeout(3500);
        http.setTimeout(5000);
        http.setReuse(false);
        if (!http.begin(url)) return false;
        http.addHeader("User-Agent", "MicroRadar-AvioFrame/2.0 (+https://github.com/shaivure/MicroRadar)");
        http.addHeader("Accept", "application/json");
        int code = http.GET();
        if (code == 429 || code == 403) {
            s_planespottersCooldownUntilMs.store(millis() + (code == 429 ? 45000UL : 30000UL));
            Serial.printf("[MEDIA] planespotters HTTP %d; cooling down\n", code);
            http.end();
            return false;
        }
        if (code != HTTP_CODE_OK && code != HTTP_CODE_NOT_FOUND) {
            Serial.printf("[MEDIA] planespotters %s -> HTTP %d\n", url.c_str(), code);
            http.end();
            return false;
        }
        psReachable = true;
        if (code != HTTP_CODE_OK) { http.end(); return false; }
        String payload = http.getString();
        http.end();

        JsonDocument doc;
        if (deserializeJson(doc, payload)) return false;
        JsonArray photos = doc["photos"];
        if (photos.isNull() || photos.size() == 0) return false;
        JsonObject first = photos[0];
        thumbUrl = first["thumbnail_large"]["src"] | "";
        if (thumbUrl.isEmpty()) thumbUrl = first["thumbnail"]["src"] | "";
        photographer = first["photographer"] | "";
        return !thumbUrl.isEmpty();
    };

    if ((long)(millis() - s_planespottersCooldownUntilMs.load()) >= 0) {
        if (!tryPlanespotters("https://api.planespotters.net/pub/photos/hex/" + icao24) && !reg.isEmpty()) {
            tryPlanespotters("https://api.planespotters.net/pub/photos/reg/" + reg);
        }
    }

    auto tryAirportData = [&](const String& adUrl) -> bool {
        HTTPClient http;
        http.setConnectTimeout(3500);
        http.setTimeout(5000);
        if (!http.begin(adUrl)) return false;
        http.addHeader("User-Agent", "MicroRadar-AvioFrame/2.0 (+https://github.com/shaivure/MicroRadar)");
        int code = http.GET();
        if (code == HTTP_CODE_OK || code == HTTP_CODE_NOT_FOUND) {
            adReachable = true;
        }
        if (code == HTTP_CODE_OK) {
            String payload = http.getString();
            http.end();
            JsonDocument doc;
            if (!deserializeJson(doc, payload)) {
                JsonArray data = doc["data"];
                if (!data.isNull() && data.size() > 0) {
                    thumbUrl = data[0]["image"] | "";
                    photographer = data[0]["photographer"] | "";
                    return !thumbUrl.isEmpty();
                }
            }
            return false;
        }
        http.end();
        return false;
    };

    const bool haveTypeFallback = !typeCode.isEmpty() && !typeFullName.isEmpty() && typeFullName != "Type unknown";
    bool usedTypeFallback = false;

    if (thumbUrl.isEmpty()) {
        // Prefer 600px Wikipedia representative type photo over 200px airport-data thumbnails when available
        if (haveTypeFallback) {
            FetchTypePhotoNow(typeCode, typeFullName);
            Lock();
            auto tIt = typePhotoCache.find(typeCode);
            usedTypeFallback = (tIt != typePhotoCache.end() && tIt->second.valid && tIt->second.pixels565 != nullptr);
            Unlock();
        }

        // For obscure GA/private planes without a Wikipedia type photo, fall back to airport-data.com
        if (!usedTypeFallback) {
            if (!tryAirportData("https://airport-data.com/api/ac_thumb.json?m=" + icao24 + "&n=1") && !reg.isEmpty()) {
                tryAirportData("https://airport-data.com/api/ac_thumb.json?r=" + UrlEncodeTitle(reg) + "&n=1");
            }
        }
    }

    if (thumbUrl.isEmpty()) {
        if (!psAttempted) {
            // Planespotters was in cooldown; retry right after cooldown without counting a failure
            Lock();
            CachedPhoto& e = photoCache[icao24];
            e.valid = false;
            e.retryAtMs = s_planespottersCooldownUntilMs.load() + 500UL;
            e.lastUsedMs = millis();
            Unlock();
        } else {
            const bool allReachable = psReachable && (usedTypeFallback || adReachable);
            RecordPhotoFailure(icao24, allReachable, !reg.isEmpty());
            Serial.printf("[MEDIA] no exact photo for %s (%s)\n", icao24.c_str(), allReachable ? "none exists" : "api unreachable");
        }
        return;
    }

    uint8_t* jpgBytes = nullptr;
    size_t jpgLen = 0;
    if (!DownloadBytesToPsram(thumbUrl, jpgBytes, jpgLen, 300000)) {
        RecordPhotoFailure(icao24, false, !reg.isEmpty());
        if (haveTypeFallback && !usedTypeFallback) {
            FetchTypePhotoNow(typeCode, typeFullName);
        }
        return;
    }

    EnsurePsramHeadroom(1200000);
    bool tooSmall = false;
    uint16_t* buf565 = DecodeAndScalePhoto565(jpgBytes, jpgLen, PHOTO_CACHE_W, PHOTO_CACHE_H, usedTypeFallback ? 300 : 0, &tooSmall);
    heap_caps_free(jpgBytes);

    if (!buf565) {
        if (!tooSmall) Serial.printf("[MEDIA] Image decode failed for %s\n", icao24.c_str());
        RecordPhotoFailure(icao24, false, !reg.isEmpty());
        if (haveTypeFallback) {
            FetchTypePhotoNow(typeCode, typeFullName);
        }
        return;
    }

    SaveBinToSd(sdPath, buf565, PHOTO_CACHE_W, PHOTO_CACHE_H, photographer);

    Lock();
    EvictOldestPhotoIfNeeded();
    CachedPhoto& e = photoCache[icao24];
    if (e.pixels565) heap_caps_free(e.pixels565);
    e.valid = true;
    e.triedWithReg = !reg.isEmpty();
    e.isRepresentative = false;
    e.pixels565 = buf565;
    e.photographer = photographer;
    e.failCount = 0;
    e.lastUsedMs = millis();
    version = version + 1;
    Unlock();

    Serial.printf("[MEDIA] cached photo for %s (by %s)\n", icao24.c_str(), photographer.c_str());
}

void MediaCacheManager::FetchCarrierLogoNow(const String& iata)
{
    const String sdPath = "/cache/logos/" + iata + ".bin";
    {
        uint16_t* sdBuf = nullptr;
        String sdCredit;
        if (LoadBinFromSd(sdPath, sdBuf, LOGO_CACHE_W, LOGO_CACHE_H, sdCredit)) {
            Lock();
            EvictOldestLogoIfNeeded();
            CachedLogo& e = logoCache[iata];
            if (e.pixels565) heap_caps_free(e.pixels565);
            e.valid = true;
            e.pixels565 = sdBuf;
            e.failCount = 0;
            e.lastUsedMs = millis();
            version = version + 1;
            Unlock();
            Serial.printf("[SD] loaded logo %s\n", iata.c_str());
            return;
        }
    }

    if (WiFi.status() != WL_CONNECTED) return;

    // Source chain: Aviasales CDN (exact 160x64 server-AA) first, Kiwi as fallback
    const String urls[] = {
        "https://pics.avs.io/160/64/" + iata + ".png",
        "https://images.kiwi.com/airlines/128x128/" + iata + ".png",
    };

    for (const String& url : urls) {
        uint8_t* pngBytes = nullptr;
        size_t pngLen = 0;
        if (!DownloadBytesToPsram(url, pngBytes, pngLen, 90000)) continue;

        int srcW = 0, srcH = 0, comp = 0;
        uint8_t* rgba = stbi_load_from_memory(pngBytes, static_cast<int>(pngLen), &srcW, &srcH, &comp, 4);
        heap_caps_free(pngBytes);

        if (!rgba || srcW <= 0 || srcH <= 0) {
            if (rgba) stbi_image_free(rgba);
            Serial.printf("[MEDIA] PNG decode failed for %s\n", url.c_str());
            continue;
        }

        const size_t pixelBytes = LOGO_CACHE_W * LOGO_CACHE_H * sizeof(uint16_t);
        uint16_t* buf565 = static_cast<uint16_t*>(heap_caps_malloc(pixelBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!buf565) {
            stbi_image_free(rgba);
            continue;
        }

        // Area-box downsample RGBA onto clean light plate (#F8F8FA) so thin strokes stay crisp
        const int padX = 6, padY = 4;
        const int boxW = LOGO_CACHE_W - padX * 2;
        const int boxH = LOGO_CACHE_H - padY * 2;
        const float scale = min((float)boxW / srcW, (float)boxH / srcH);
        const float drawW = srcW * scale;
        const float drawH = srcH * scale;
        const float offX = (LOGO_CACHE_W - drawW) * 0.5f;
        const float offY = (LOGO_CACHE_H - drawH) * 0.5f;
        const uint16_t plate565 = __builtin_bswap16(static_cast<uint16_t>(((248 & 0xF8) << 8) | ((248 & 0xFC) << 3) | (250 >> 3)));

        for (int dy = 0; dy < LOGO_CACHE_H; ++dy) {
            uint16_t* dstRow = buf565 + dy * LOGO_CACHE_W;
            float sy0f = (dy - offY) / scale;
            float sy1f = (dy + 1.0f - offY) / scale;
            if (sy1f <= 0.0f || sy0f >= srcH) {
                for (int dx = 0; dx < LOGO_CACHE_W; ++dx) dstRow[dx] = plate565;
                continue;
            }
            int sy0 = max(0, static_cast<int>(floorf(sy0f)));
            int sy1 = min(srcH - 1, static_cast<int>(floorf(sy1f)));
            for (int dx = 0; dx < LOGO_CACHE_W; ++dx) {
                float sx0f = (dx - offX) / scale;
                float sx1f = (dx + 1.0f - offX) / scale;
                if (sx1f <= 0.0f || sx0f >= srcW) {
                    dstRow[dx] = plate565;
                    continue;
                }
                int sx0 = max(0, static_cast<int>(floorf(sx0f)));
                int sx1 = min(srcW - 1, static_cast<int>(floorf(sx1f)));
                uint32_t accR = 0, accG = 0, accB = 0, count = 0;
                for (int sy = sy0; sy <= sy1; ++sy) {
                    const uint8_t* row = rgba + (sy * srcW) * 4;
                    for (int sx = sx0; sx <= sx1; ++sx) {
                        const uint8_t* p = row + sx * 4;
                        uint32_t a = p[3];
                        uint32_t inv = 255 - a;
                        accR += (p[0] * a + 248 * inv) / 255;
                        accG += (p[1] * a + 248 * inv) / 255;
                        accB += (p[2] * a + 250 * inv) / 255;
                        count++;
                    }
                }
                uint8_t r = static_cast<uint8_t>(accR / count);
                uint8_t g = static_cast<uint8_t>(accG / count);
                uint8_t b = static_cast<uint8_t>(accB / count);
                uint16_t c = static_cast<uint16_t>(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
                dstRow[dx] = __builtin_bswap16(c);
            }
        }
        stbi_image_free(rgba);

        SaveBinToSd(sdPath, buf565, LOGO_CACHE_W, LOGO_CACHE_H, iata);

        Lock();
        EvictOldestLogoIfNeeded();
        CachedLogo& e = logoCache[iata];
        if (e.pixels565) heap_caps_free(e.pixels565);
        e.valid = true;
        e.pixels565 = buf565;
        e.failCount = 0;
        e.lastUsedMs = millis();
        version = version + 1;
        Unlock();

        Serial.printf("[MEDIA] cached logo %s\n", iata.c_str());
        return;
    }

    RecordLogoFailure(iata, false);
}

bool MediaCacheManager::HasAircraftPhoto(const String& icao24) const
{
    String key = icao24;
    key.toLowerCase();
    Lock();
    auto it = photoCache.find(key);
    bool r = (it != photoCache.end() && it->second.valid && it->second.pixels565 != nullptr);
    Unlock();
    return r;
}

static void BlitCachedPhoto(
    LGFX_Sprite& dst,
    int x, int y, int w, int h,
    const MediaCacheManager::CachedPhoto& photo,
    const String& reg,
    const AircraftTypeInfo& typeInfo,
    const ThemePalette& theme,
    bool showAnnotations)
{
    dst.fillRoundRect(x, y, w, h, 6, theme.bgSecondary);

    const int innerW = w - 4;
    const int innerH = h - 4;
    dst.setClipRect(x + 2, y + 2, innerW, innerH);

    LGFX_Sprite srcSpr;
    srcSpr.setColorDepth(16);
    srcSpr.setBuffer(photo.pixels565, MediaCacheManager::PHOTO_CACHE_W, MediaCacheManager::PHOTO_CACHE_H, 16);

    const float scale = max((float)innerW / MediaCacheManager::PHOTO_CACHE_W, (float)innerH / MediaCacheManager::PHOTO_CACHE_H);
    srcSpr.pushRotateZoomWithAA(&dst, x + w / 2, y + h / 2, 0.0f, scale, scale);

    if (showAnnotations) {
        const int barH = 20;
        dst.fillRect(x + 2, y + h - 2 - barH, innerW, barH, lgfx::color888(10, 14, 22));
        SetUiFont(dst, FONT_XS);
        dst.setTextSize(1);

        String credit = "";
        int creditW = 0;
        if (!photo.photographer.isEmpty()) {
            credit = photo.photographer;
            if (credit.length() > 20) credit = credit.substring(0, 19) + "...";
            creditW = static_cast<int>(dst.textWidth(credit)) + 10;
        }

        String leftLabel = !typeInfo.fullName.isEmpty() ? typeInfo.fullName : typeInfo.code;
        if (!reg.isEmpty()) leftLabel += " · " + reg;
        int maxLeftW = innerW - creditW - 12;
        while (leftLabel.length() > 4 && dst.textWidth(leftLabel) > maxLeftW) {
            leftLabel.remove(leftLabel.length() - 1);
        }

        const int textY = y + h - 2 - barH + (barH - dst.fontHeight()) / 2;
        dst.setTextColor(lgfx::color888(232, 238, 246));
        dst.drawString(leftLabel, x + 8, textY);

        if (!credit.isEmpty()) {
            dst.setTextColor(lgfx::color888(158, 172, 190));
            dst.drawRightString(credit, x + w - 8, textY);
        }
    }

    dst.clearClipRect();
    dst.drawRoundRect(x, y, w, h, 6, theme.borderSecondary);
}

void MediaCacheManager::DrawAircraftVisual(
    LGFX_Sprite& dst,
    int x, int y, int w, int h,
    const String& icao24,
    const String& reg,
    const AircraftTypeInfo& typeInfo,
    const ThemePalette& theme,
    bool showAnnotations)
{
    String key = icao24;
    key.toLowerCase();

    RequestAircraftPhoto(key, reg, NetWorker::PRIO_VISIBLE, typeInfo.code, typeInfo.fullName);

    bool drewPhoto = false;
    bool needTypePrefetch = false;
    Lock();
    auto it = photoCache.find(key);
    if (mediaEnabled && it != photoCache.end() && it->second.valid && it->second.pixels565) {
        it->second.lastUsedMs = millis();
        drewPhoto = true;
        BlitCachedPhoto(dst, x, y, w, h, it->second, reg, typeInfo, theme, showAnnotations);
    } else if (mediaEnabled && !typeInfo.code.isEmpty()) {
        String tKey = typeInfo.code;
        tKey.toUpperCase();
        auto tIt = typePhotoCache.find(tKey);
        if (tIt != typePhotoCache.end() && tIt->second.valid && tIt->second.pixels565) {
            tIt->second.lastUsedMs = millis();
            drewPhoto = true;
            BlitCachedPhoto(dst, x, y, w, h, tIt->second, reg, typeInfo, theme, showAnnotations);
        } else {
            needTypePrefetch = true;
        }
    }
    Unlock();
    if (needTypePrefetch && !typeInfo.fullName.isEmpty() && typeInfo.fullName != "Type unknown") {
        RequestTypePhoto(typeInfo.code, typeInfo.fullName, NetWorker::PRIO_VISIBLE);
    }
    if (drewPhoto) return;

    // Instant vector silhouette fallback while loading / when no photo exists
    VectorArt::DrawAircraftSilhouette(
        dst, x, y, w, h,
        typeInfo.category, theme,
        typeInfo.code, typeInfo.fullName, reg,
        showAnnotations);
}

void MediaCacheManager::DrawCarrierBadge(
    LGFX_Sprite& dst,
    int x, int y, int w, int h,
    const AirlineInfo& airline,
    const ThemePalette& theme)
{
    if (mediaEnabled && airline.matched && airline.iata.length() == 2) {
        String key = airline.iata;
        key.toUpperCase();
        RequestCarrierLogo(key);

        bool drew = false;
        Lock();
        auto it = logoCache.find(key);
        if (it != logoCache.end() && it->second.valid && it->second.pixels565) {
            it->second.lastUsedMs = millis();
            drew = true;

            dst.fillRoundRect(x, y, w, h, 5, lgfx::color888(246, 248, 250));
            dst.setClipRect(x + 2, y + 2, w - 4, h - 4);

            LGFX_Sprite srcSpr;
            srcSpr.setColorDepth(16);
            srcSpr.setBuffer(it->second.pixels565, LOGO_CACHE_W, LOGO_CACHE_H, 16);

            const float scale = min((float)(w - 4) / LOGO_CACHE_W, (float)(h - 4) / LOGO_CACHE_H);
            srcSpr.pushRotateZoomWithAA(&dst, x + w / 2, y + h / 2, 0.0f, scale, scale);

            dst.clearClipRect();
            dst.drawRoundRect(x, y, w, h, 5, theme.borderSecondary);
        }
        Unlock();
        if (drew) return;
    }

    VectorArt::DrawCarrierLogoBadge(dst, x, y, w, h, airline, theme);
}
