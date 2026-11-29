#include <climits>
// Guition deck: daily wallpapers. See deck_daily.h.
#include "deck_daily.h"
#include "deck_mqtt.h"
#include "deck_companion_crypto.h"
#include "deck_panel.h"
#include "debug_log.h"
#include "deck_wall.h"
#include "deck_config.h"
#include "deck_touch.h"
#include "psram_json.h"
#include "tactula_settings.h"
#include "config.h"
#include "tls_psram.h"
#include "firmware_mirror_ca.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <math.h>
#include <time.h>
#include <algorithm>
#include <vector>
#if !defined(BOARD_IS_JC8012P4A1C)
#include "img_converters.h"
#include "esp32s3/rom/tjpgd.h"
#endif

namespace deck {
namespace {

#if !defined(BOARD_IS_JC8012P4A1C)
// ROM TJpgDec can scale while it decodes (LVGL's copy is built without that).
// Called by address (esp32s3.rom.ld) because LVGL defines the same names.
using PrepareFn = JRESULT (*)(JDEC*, UINT (*)(JDEC*, BYTE*, UINT), void*, UINT, void*);
using DecompFn = JRESULT (*)(JDEC*, UINT (*)(JDEC*, void*, JRECT*), BYTE);
const PrepareFn romPrepare = (PrepareFn)0x40000858;
const DecompFn romDecomp = (DecompFn)0x40000864;

#endif

constexpr const char* API_URL =
    "https://fd.api.iris.microsoft.com/v4/api/selection?placement=88000820&bcnt=4&country=US&locale=en-US&fmt=json";
constexpr char MIRROR_BASE[] = "https://firmware.mrsleeps.uk/tactula/spotlight/";
constexpr size_t MAX_MIRROR_FEED = 4096;
constexpr size_t MAX_CURATED_FEED = 32768;
constexpr size_t MAX_MIRROR_PICTURES = 48;
const char* tempPath() { return wallTemp(true); }
constexpr int MAX_API_CALLS = 12;  // 4 candidates each; some are progressive JPEGs
constexpr int MAX_LOG = 2 * DAILY_MAX_COUNT;
constexpr int MAX_TRIES = 3;       // failed runs per day
constexpr uint32_t RETRY_MS = 30 * 60 * 1000;

// The API (RSA chain) and the picture CDN (ECC chain) end in these roots.
constexpr const char* ROOT_CA =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh\n"
    "MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3\n"
    "d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH\n"
    "MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT\n"
    "MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j\n"
    "b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG\n"
    "9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI\n"
    "2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx\n"
    "1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ\n"
    "q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz\n"
    "tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ\n"
    "vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP\n"
    "BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV\n"
    "5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY\n"
    "1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4\n"
    "NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG\n"
    "Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91\n"
    "8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe\n"
    "pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl\n"
    "MrY=\n"
    "-----END CERTIFICATE-----\n"
    "-----BEGIN CERTIFICATE-----\n"
    "MIICPzCCAcWgAwIBAgIQBVVWvPJepDU1w6QP1atFcjAKBggqhkjOPQQDAzBhMQsw\n"
    "CQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3d3cu\n"
    "ZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBHMzAe\n"
    "Fw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVTMRUw\n"
    "EwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5jb20x\n"
    "IDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEczMHYwEAYHKoZIzj0CAQYF\n"
    "K4EEACIDYgAE3afZu4q4C/sLfyHS8L6+c/MzXRq8NOrexpu80JX28MzQC7phW1FG\n"
    "fp4tn+6OYwwX7Adw9c+ELkCDnOg/QW07rdOkFFk2eJ0DQ+4QE2xy3q6Ip6FrtUPO\n"
    "Z9wj/wMco+I+o0IwQDAPBgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAd\n"
    "BgNVHQ4EFgQUs9tIpPmhxdiuNkHMEWNpYim8S8YwCgYIKoZIzj0EAwMDaAAwZQIx\n"
    "AK288mw/EkrRLTnDCgmXc/SINoyIJ7vmiI1Qhadj+Z4y3maTD/HMsQmP3Wyr+mt/\n"
    "oAIwOWZbwmSNuJ5Q3KjVSaLtx9zRSX8XAbjIho9OjIgrqJqpisXRAL34VOKa5Vt8\n"
    "sycX\n"
    "-----END CERTIFICATE-----\n";

struct LogEntry {
  char name[13];
  bool portrait, ok;
  uint32_t bytesIn, bytesOut, ms;
  char error[24];
};

struct Status {
  bool running, mirror, curated;
  int want[2], got[2], apiCalls, removed, archiveMax;
  uint32_t startMs, totalMs, minInternal;
  char step[40], error[64];
  LogEntry log[MAX_LOG];
  int logCount;
};

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
Status* s_status = nullptr;  // PSRAM, allocated by the first run
volatile bool s_changed[2] = {}, s_finished = false;
// Scheduler state, loop task only.
bool s_replan = false, s_lastLoaded = false;
uint32_t s_lastRun = 0;  // epoch of the last run that stored a picture (NVS "dlast")
uint32_t s_checkMs = 0, s_retryAtMs = 0, s_triesDay = 0;
int s_tries = 0;
TaskHandle_t s_task = nullptr;
bool s_taskCaps = false;  // Only SD-backed download tasks may use PSRAM stacks.
// The loop snapshots these before launch; the worker only reads them.
String s_galleryHost, s_galleryDevice, s_galleryKey;
String s_syncedGeneration, s_runGeneration;  // loop-owned after worker completion
uint32_t s_syncRetryAt = 0;
int s_galleryWidth = 0, s_galleryHeight = 0;

template <typename F>
void update(F f) {
  portENTER_CRITICAL(&s_mux);
  f(*s_status);
  portEXIT_CRITICAL(&s_mux);
}

void sampleRam() {
  const uint32_t free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  update([&](Status& s) { if (!s.minInternal || free < s.minInternal) s.minInternal = free; });
}

void setStep(const char* text) {
  update([&](Status& s) { strlcpy(s.step, text, sizeof(s.step)); });
}

void setError(const char* text) {
  update([&](Status& s) { strlcpy(s.error, text, sizeof(s.error)); });
}
void setErrorIfEmpty(const char* text) {
  update([&](Status& s) { if (!s.error[0]) strlcpy(s.error, text, sizeof(s.error)); });
}

// HTTPClient reports a generic negative code for some socket and TLS errors.
int logSpotlightRequestFailure(const char* stage, int httpCode, WiFiClientSecure& tls) {
  if (httpCode > 0) {
    debugSerial.printf("[Spotlight] %s returned HTTP %d\n", stage, httpCode);
    return 0;
  }
  char reason[96] = {};
  const int tlsCode = tls.lastError(reason, sizeof(reason));
  constexpr auto internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr auto psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  debugSerial.printf("[Spotlight] %s failed: HTTP %d, TLS %d (%s), RSSI %ld dBm, "
                     "internal free/largest %u/%u B, PSRAM free/largest %u/%u B\n",
                     stage, httpCode, tlsCode, reason, static_cast<long>(WiFi.RSSI()),
                     static_cast<unsigned>(heap_caps_get_free_size(internal)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(internal)),
                     static_cast<unsigned>(heap_caps_get_free_size(psram)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(psram)));
  return tlsCode;
}

struct Pick {
  String url;
  bool portrait;
  String revision;
  uint8_t usage = 3;
};

// One API call: up to 4 pictures, each in both orientations.
bool fetchApi(std::vector<Pick>& picks) {
  WiFiClientSecure tls;
  tls.setCACert(ROOT_CA);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  if (!http.begin(tls, API_URL)) {
    setError("Could not initialise Spotlight request");
    return false;
  }
  const int code = http.GET();
  sampleRam();
  if (code != 200) {
    const int tlsCode = logSpotlightRequestFailure("Feed request", code, tls);
    http.end();
    char text[64];
    if (tlsCode < 0)
      snprintf(text, sizeof(text), "Spotlight HTTPS failed (HTTP %d, TLS %d)", code, tlsCode);
    else
      snprintf(text, sizeof(text), code < 0 ? "Spotlight unreachable (%d)" : "Spotlight HTTP %d", code);
    setError(text);
    return false;
  }
  JsonDocument filter;
  filter["batchrsp"]["items"][0]["item"] = true;
  JsonDocument doc(psramJson());
  const DeserializationError err =
      deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter));
  http.end();
  if (err) {
    setError("Spotlight sent an unexpected reply");
    return false;
  }
  for (JsonVariant item : doc["batchrsp"]["items"].as<JsonArray>()) {
    // Each item is a JSON document stored as a string.
    JsonDocument ad(psramJson());
    if (deserializeJson(ad, item["item"].as<const char*>())) continue;
    const char* urls[2] = {ad["ad"]["landscapeImage"]["asset"], ad["ad"]["portraitImage"]["asset"]};
    for (int p = 0; p < 2; p++)
      if (urls[p] && !strncmp(urls[p], "https://", 8)) picks.push_back({urls[p], p == 1});
  }
  return true;
}

bool mirrorPictureName(const char* name, bool portrait) {
  if (!name || strlen(name) != 30 || name[0] != (portrait ? 'p' : 'l') ||
      name[1] != '-' || strcmp(name + 26, ".jpg") != 0) return false;
  for (int i = 2; i < 26; ++i)
    if (!((name[i] >= '0' && name[i] <= '9') || (name[i] >= 'a' && name[i] <= 'f')))
      return false;
  return true;
}

bool fetchMirrorFeed(std::vector<Pick>& picks, const String& base) {
  WiFiClientSecure tls;
  tls.setCACert(FIRMWARE_MIRROR_CA);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  const bool begun = http.begin(tls, base + "current.json");
  const int code = begun ? http.GET() : -1;
  sampleRam();
#if defined(BOARD_IS_JC8012P4A1C)
  if (code == 404 && base != MIRROR_BASE) {
    http.end();
    return fetchMirrorFeed(picks, MIRROR_BASE);
  }
#endif
  if (code != 200) {
    char reason[64];
    if (code < 0) {
      char detail[48];
      const int tlsCode = tls.lastError(detail, sizeof(detail));
      snprintf(reason, sizeof(reason), "Tactula mirror HTTPS failed (HTTP %d, TLS %d)", code, tlsCode);
    } else {
      snprintf(reason, sizeof(reason), "Tactula mirror HTTP %d", code);
    }
    http.end();
    setError(reason);
    return false;
  }
  const int bytes = http.getSize();
  if (bytes < 1 || static_cast<size_t>(bytes) > MAX_MIRROR_FEED) {
    http.end();
    setError("Tactula mirror feed size missing or too large");
    return false;
  }
  JsonDocument doc(psramJson());
  const auto error = deserializeJson(doc, http.getStream(), DeserializationOption::NestingLimit(4));
  http.end();
  if (error || (doc["schema"] | 0) != 1) {
    setError("Invalid Tactula mirror feed");
    return false;
  }
  for (const bool portrait : {false, true}) {
    const auto names = doc[portrait ? "p" : "l"].as<JsonArrayConst>();
    if (names.size() > MAX_MIRROR_PICTURES) {
      setError("Too many pictures in Tactula mirror feed");
      return false;
    }
    for (const JsonVariantConst value : names) {
      const char* name = value.as<const char*>();
      if (mirrorPictureName(name, portrait)) picks.push_back({base + name, portrait});
    }
  }
  if (!picks.empty()) return true;
  setError("Tactula mirror feed has no usable pictures");
  return false;
}

// Signed LAN responses are checked before parsing or saving any data.
bool galleryGet(const String& path, size_t limit, String& body) {
  uint8_t random[16]; esp_fill_random(random, sizeof(random));
  const String nonce = companionCrypto::hex(random, sizeof(random));
  const String stamp = String((unsigned long)time(nullptr));
  const String label = "gallery-v1:" + s_galleryDevice + ":" + stamp + ":" + nonce + ":GET:" + path;
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  if (!http.begin(client, "http://" + s_galleryHost + ":9274" + path)) { setError("Companion HTTP setup failed"); return false; }
  const char* headers[] = {"X-Tactula-Digest", "X-Tactula-Proof"};
  http.collectHeaders(headers, 2);
  http.addHeader("X-Tactula-Device", s_galleryDevice);
  http.addHeader("X-Tactula-Nonce", nonce);
  http.addHeader("X-Tactula-Time", stamp);
  http.addHeader("X-Tactula-Proof", companionCrypto::proof(s_galleryKey,label.c_str()));
  const int code = http.GET();
  const int bytes = http.getSize();
  if (code != 200 || bytes <= 0 || (size_t)bytes > limit) {
    char reason[64];
    if (code != 200) snprintf(reason,sizeof(reason),"Companion HTTP %d",code);
    else snprintf(reason,sizeof(reason),"Companion invalid response size: %d",bytes);
    setError(reason); debugSerial.printf("[Companion] %s: %s\n",path.c_str(),reason);
    http.end(); return false;
  }
  const String digest = http.header("X-Tactula-Digest");
  const String proof = http.header("X-Tactula-Proof");
  const String responseLabel = "gallery-response-v1:" + nonce + ":" + path + ":" + digest;
  if (!companionCrypto::verify(s_galleryKey,responseLabel.c_str(),proof)) { setError("Companion response signature invalid"); http.end(); return false; }
  body = "";
  if (!body.reserve(bytes)) { setError("Companion response allocation failed"); http.end(); return false; }
  auto* stream = http.getStreamPtr();
  uint8_t buf[1024];
  size_t left = bytes;
  uint32_t last = millis();
  while (left && millis()-last < 15000) {
    const int available = stream->available();
    if (available <= 0) { if (!http.connected()) break; delay(5); continue; }
    const size_t take = std::min(left,std::min(sizeof(buf),(size_t)available));
    const int n = stream->read(buf,take);
    if (n <= 0 || !body.concat((const char*)buf,(unsigned)n)) break;
    left -= n; last = millis();
  }
  http.end();
  uint8_t hash[32];
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (left || body.length() != (unsigned)bytes) { setError("Companion response incomplete"); return false; }
  if (!md || mbedtls_md(md,(const uint8_t*)body.c_str(),body.length(),hash) || companionCrypto::hex(hash,sizeof(hash)) != digest) { setError("Companion response digest invalid"); return false; }
  return true;
}

bool fetchCompanionGallery(std::vector<Pick>& picks, int page = -1, int* total = nullptr, bool* more = nullptr) {
  String body;
  const String path = page < 0 ? String("/api/v1/delivery/manifest") : String("/api/v1/delivery/manifest/") + page;
  if (!galleryGet(path, 65536, body)) {
    setErrorIfEmpty("Companion manifest unavailable"); return false;
  }
  JsonDocument doc(psramJson());
  const auto jsonError = deserializeJson(doc,body);
  if (jsonError) { char reason[64]; snprintf(reason,sizeof(reason),"Companion manifest JSON: %s",jsonError.c_str()); setError(reason); return false; }
  if ((doc["version"] | 0) != 1) { setError("Unsupported Companion manifest version"); return false; }
  if ((doc["width"] | 0) != s_galleryWidth || (doc["height"] | 0) != s_galleryHeight) {
    char reason[64]; snprintf(reason,sizeof(reason),"Companion geometry %dx%d expected %dx%d",doc["width"] | 0,doc["height"] | 0,s_galleryWidth,s_galleryHeight); setError(reason); return false;
  }
  if (page >= 0) {
    if ((doc["page"] | -1) != page || !doc["total"].is<int>() || !doc["more"].is<bool>()) {
      setError("Invalid Companion manifest page"); return false;
    }
    *total = doc["total"].as<int>(); *more = doc["more"].as<bool>();
    if (*total < 0 || doc["images"].as<JsonArrayConst>().size() > 64 || (*more && doc["images"].as<JsonArrayConst>().size() != 64)) {
      setError("Invalid Companion page size"); return false;
    }
  }
  const String generation = doc["generation"] | "";
  if (generation.length() != 64) { setError("Manifest missing generation: update Companion to v0.8+"); return false; }
  if (s_runGeneration.length() && s_runGeneration != generation) {
    setError("Gallery changed during sync"); return false;
  }
  s_runGeneration = generation;
  const bool p = s_galleryWidth < s_galleryHeight;
  for (JsonObjectConst entry : doc["images"].as<JsonArrayConst>()) {
    const String id = entry["id"] | "";
    const String path = entry["path"] | "";
    if (id.length() != 32 || path != "/api/v1/delivery/images/" + id + ".jpg") { setError("Invalid Companion image path"); return false; }
    bool valid = true;
    for (unsigned i=0;i<id.length();++i) if (companionCrypto::nibble(id[i]) < 0) valid=false;
    const String revision = entry["revision"] | "";
    if (revision.length() != 16) valid = false;
    for (unsigned i=0;i<revision.length();++i) if (companionCrypto::nibble(revision[i]) < 0) valid=false;
    if (!valid) { setError("Invalid Companion image"); return false; }
    const int usage = entry["usage"] | 3;
    if (usage < 1 || usage > 3) { setError("Invalid Companion gallery usage"); return false; }
    if (usage != 3 && !wallOnSd()) { setError("Separate galleries require a microSD card"); return false; }
    picks.push_back({path,p,revision,(uint8_t)usage});
  }
  if (picks.empty() && page < 0) setError("No assigned Companion images");
  return page >= 0 || !picks.empty();
}

String dailyPath(bool portrait, const String& name);

bool fetchCompanionImage(const Pick& pick, const String& name, LogEntry& log, bool* offline) {
  String body;
  if (!galleryGet(pick.url,WALL_MAX_JPEG,body)) {
    *offline=true; strlcpy(log.error,"Companion download failed",sizeof(log.error)); return false;
  }
  // Do not install an image received after the pairing was revoked/replaced.
  String host,device,key;
  if (!mqttCompanionGallery(host,device,key) || key != s_galleryKey) return false;
  File out = wallFs().open(tempPath(),"w");
  const size_t written = out ? out.write((const uint8_t*)body.c_str(),body.length()) : 0;
  out.close();
  log.bytesIn=body.length(); log.bytesOut=written;
  bool ok = written == body.length() && wallValidateJpeg(tempPath(),pick.portrait);
  if (ok) ok = wallFs().rename(tempPath(),dailyPath(pick.portrait,name));
  wallFs().remove(tempPath());
  if (ok) wallIndexChanged(pick.portrait,true,name);
  else strlcpy(log.error,"Invalid Companion JPEG",sizeof(log.error));
  return ok;
}

#if !defined(BOARD_IS_JC8012P4A1C)
struct Decode {
  NetworkClient* stream;
  uint8_t* px;  // RGB888 at the decoded scale
  int w, h;
  uint32_t bytes, blocks;
};

UINT readInput(JDEC* jd, BYTE* buf, UINT n) {
  Decode& d = *(Decode*)jd->device;
  if (!d.stream) return 0;  // HTTP connection already closed
  uint8_t skip[64];
  UINT got = 0;
  uint32_t last = millis();
  while (got < n) {
    const size_t want = buf ? n - got : std::min<size_t>(n - got, sizeof(skip));
    // The TLS client returns -1 while no record has arrived yet, not 0.
    const int r = d.stream->read(buf ? buf + got : skip, want);
    if (r > 0) {
      got += r;
      last = millis();
    } else if ((!d.stream->connected() && !d.stream->available()) || millis() - last > 15000) {
      break;
    } else {
      vTaskDelay(1);
    }
  }
  d.bytes += got;
  return got;
}

UINT writeOutput(JDEC* jd, void* bitmap, JRECT* rect) {
  Decode& d = *(Decode*)jd->device;
  const uint8_t* src = (const uint8_t*)bitmap;
  const int rw = rect->right - rect->left + 1;
  for (int y = rect->top; y <= rect->bottom; y++, src += rw * 3) {
    if (y >= d.h) continue;
    const int n = std::min(rw, d.w - (int)rect->left);
    if (n > 0) memcpy(d.px + ((size_t)y * d.w + rect->left) * 3, src, n * 3);
  }
  // Let the core 0 idle task feed its watchdog during long decodes.
  if ((++d.blocks & 255) == 0) {
    sampleRam();
    vTaskDelay(1);
  }
  return 1;
}

// Area average of one source row into tw pixels, starting at x0 with step fx.
void areaRow(const uint8_t* row, int sw, float x0, float fx, int tw, float* out) {
  for (int x = 0; x < tw; x++) {
    const float a = x0 + x * fx, b = a + fx;
    float r = 0, g = 0, bl = 0;
    for (int sx = (int)a; sx < (int)ceilf(b) && sx < sw; sx++) {
      const float w = fminf(b, sx + 1) - fmaxf(a, sx);
      const uint8_t* p = row + sx * 3;
      r += w * p[0];
      g += w * p[1];
      bl += w * p[2];
    }
    out[x * 3] = r / fx;
    out[x * 3 + 1] = g / fx;
    out[x * 3 + 2] = bl / fx;
  }
}

// Centre crop to the target aspect, then box-filter down to tw x th.
bool resample(const uint8_t* src, int sw, int sh, uint8_t* dst, int tw, int th) {
  float cw = sw, ch = sh;
  if ((float)sw / sh > (float)tw / th) cw = sh * (float)tw / th;
  else ch = sw * (float)th / tw;
  const float cx = (sw - cw) / 2, cy = (sh - ch) / 2, fx = cw / tw, fy = ch / th;
  float* acc = (float*)heap_caps_malloc(tw * 3 * sizeof(float) * 2, MALLOC_CAP_SPIRAM);
  if (!acc) return false;
  float* row = acc + tw * 3;
  for (int y = 0; y < th; y++) {
    const float a = cy + y * fy, b = a + fy;
    memset(acc, 0, tw * 3 * sizeof(float));
    for (int sy = (int)a; sy < (int)ceilf(b) && sy < sh; sy++) {
      const float w = fminf(b, sy + 1) - fmaxf(a, sy);
      areaRow(src + (size_t)sy * sw * 3, sw, cx, fx, tw, row);
      for (int i = 0; i < tw * 3; i++) acc[i] += w * row[i];
    }
    // ROM TJpgDec emits R, G, B; the esp32-camera encoder reads B, G, R.
    uint8_t* out = dst + (size_t)y * tw * 3;
    for (int i = 0; i < tw * 3; i++) {
      const float v = acc[i - i % 3 + 2 - i % 3] / fy;
      out[i] = v <= 0 ? 0 : v >= 255 ? 255 : (uint8_t)(v + 0.5f);
    }
    if ((y & 15) == 15) vTaskDelay(1);
  }
  free(acc);
  return true;
}

size_t writeJpeg(void* arg, size_t, const void* data, size_t len) {
  return ((File*)arg)->write((const uint8_t*)data, len);
}

#endif

uint64_t fsFree() { return wallFreeBytes(); }

String dailyPath(bool portrait, const String& name) { return String(wallDir(portrait, true)) + "/" + name; }

// Make room for one more picture by dropping daily files that are not kept.
bool makeRoom(bool portrait, const WallVector<uint64_t>& keep) {
  while (fsFree() < WALL_RESERVE + WALL_MAX_JPEG) {
    bool removed = false;
    auto files = wallListDir(wallDir(portrait, true));
    if (wallOnSd()) std::sort(files.begin(), files.end(), [](const WallFile& a, const WallFile& b) {
      return a.date == b.date ? a.id < b.id : a.date < b.date;
    });
    for (const WallFile& f : files) {
      if (std::find(keep.begin(), keep.end(), (uint64_t)(uint32_t)f.id) != keep.end()) continue;
      if (!wallRemoveFile(portrait, true, f.name(), wallOnSd())) continue;
      update([](Status& s) { s.removed++; });
      s_changed[portrait] = true;
      removed = true;
      break;
    }
    if (!removed) return false;
  }
  return true;
}

// Drop the oldest daily pictures above max; -1 when protected ones keep it above.
int trimArchive(bool portrait, int max) {
  auto files = wallListDir(wallDir(portrait, true));
  std::sort(files.begin(), files.end(), [](const WallFile& a, const WallFile& b) {
    return a.date == b.date ? a.id < b.id : a.date < b.date;
  });
  size_t count = files.size();
  int removed = 0;
  for (const auto& f : files) {
    if (count <= (size_t)max) break;
    if (!wallRemoveFile(portrait, true, f.name(), true)) continue;
    --count;
    ++removed;
  }
  return count > (size_t)max ? -1 : removed;
}

void clearDaily(bool portrait) {
  for (const WallFile& f : wallListDir(wallDir(portrait, true))) {
    if (!wallRemoveFile(portrait, true, f.name())) continue;
    update([](Status& s) { s.removed++; });
    s_changed[portrait] = true;
  }
}

#if !defined(BOARD_IS_JC8012P4A1C)
// Download, decode at 1/2^n scale, crop, resample, encode and store one picture.
// False with log.error set; a network failure also sets *offline.
bool fetchImage(const Pick& pick, const String& name, LogEntry& log, bool* offline) {
  const bool p = pick.portrait;
  const int tw = p ? 320 : 480, th = p ? 480 : 320;
  WiFiClientSecure tls;
  tls.setCACert(ROOT_CA);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  if (!http.begin(tls, pick.url)) {
    strlcpy(log.error, "bad address", sizeof(log.error));
    return false;
  }
  const int code = http.GET();
  sampleRam();
  if (code != 200) {
    const int tlsCode = logSpotlightRequestFailure("Picture request", code, tls);
    http.end();
    *offline = code < 0;
    if (tlsCode < 0)
      snprintf(log.error, sizeof(log.error), "TLS %d", tlsCode);
    else
      snprintf(log.error, sizeof(log.error), "HTTP %d", code);
    return false;
  }
  Decode d = {http.getStreamPtr(), nullptr, 0, 0, 0, 0};
  void* pool = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
  JDEC jd;
  JRESULT r = pool ? romPrepare(&jd, readInput, pool, 4096, &d) : JDR_MEM1;
  uint8_t scale = 0;
  if (r == JDR_OK) {
    while (scale < 3 && (int)(jd.width >> (scale + 1)) >= tw && (int)(jd.height >> (scale + 1)) >= th) scale++;
    d.w = (jd.width + (1 << scale) - 1) >> scale;
    d.h = (jd.height + (1 << scale) - 1) >> scale;
    if (d.w < tw || d.h < th) r = JDR_FMT2;
    else {
      d.px = (uint8_t*)heap_caps_malloc((size_t)d.w * d.h * 3, MALLOC_CAP_SPIRAM);
      r = d.px ? romDecomp(&jd, writeOutput, scale) : JDR_MEM1;
    }
  }
  http.end();
  free(pool);
  log.bytesIn = d.bytes;
  if (r != JDR_OK) {
    free(d.px);
    strlcpy(log.error,
            r == JDR_FMT3 ? "progressive JPEG" : r == JDR_FMT2 ? "picture too small"
            : r == JDR_MEM1 ? "no PSRAM" : r == JDR_INP ? "download cut" : "bad JPEG",
            sizeof(log.error));
    return false;
  }
  uint8_t* out = (uint8_t*)heap_caps_malloc(tw * th * 3, MALLOC_CAP_SPIRAM);
  const bool scaled = out && resample(d.px, d.w, d.h, out, tw, th);
  free(d.px);
  if (!scaled) {
    free(out);
    strlcpy(log.error, "no PSRAM", sizeof(log.error));
    return false;
  }
  bool ok = false;
  for (int quality = 85; quality >= 60 && !ok; quality -= 10) {
    File f = wallFs().open(tempPath(), "w");
    ok = f && fmt2jpg_cb(out, tw * th * 3, tw, th, PIXFORMAT_RGB888, quality, writeJpeg, &f);
    log.bytesOut = f ? f.position() : 0;
    f.close();
    ok = ok && log.bytesOut <= WALL_MAX_JPEG;
  }
  free(out);
  ok = ok && wallValidateJpeg(tempPath(), p);
  if (ok) {
    wallFs().remove(dailyPath(p, name));
    ok = wallFs().rename(tempPath(), dailyPath(p, name));
  }
  wallFs().remove(tempPath());
  if (ok) wallIndexChanged(p, true, name);
  if (!ok) strlcpy(log.error, "could not store", sizeof(log.error));
  return ok;
}

#endif

bool fetchMirroredImage(const Pick& pick, const String& name, LogEntry& log, bool* offline) {
  WiFiClientSecure tls;
  tls.setCACert(FIRMWARE_MIRROR_CA);
  HTTPClient http;
  http.useHTTP10(true);
  http.setTimeout(15000);
  const bool begun = http.begin(tls, pick.url);
  const int code = begun ? http.GET() : -1;
  sampleRam();
  if (code != 200) {
    *offline = code < 0;
    snprintf(log.error, sizeof(log.error), "Mirror HTTP %d", code);
    http.end();
    return false;
  }
  const int bytes = http.getSize();
  if (bytes < 1 || static_cast<size_t>(bytes) > WALL_MAX_JPEG) {
    strlcpy(log.error, "bad mirror JPEG length", sizeof(log.error));
    http.end();
    return false;
  }

  File out = wallFs().open(tempPath(), "w");
  const bool opened = static_cast<bool>(out);
  const int copied = opened ? http.writeToStream(&out) : -1;
  log.bytesOut = opened ? out.position() : 0;
  log.bytesIn = copied > 0 ? copied : 0;
  out.close();
  http.end();
  bool ok = opened && copied == bytes && log.bytesOut == static_cast<uint32_t>(bytes);
  if (!ok) {
    *offline = opened && copied < 0;
    strlcpy(log.error, opened ? "mirror download cut" : "could not open file", sizeof(log.error));
  } else if (!wallValidateJpeg(tempPath(), pick.portrait)) {
    strlcpy(log.error, "invalid mirror JPEG", sizeof(log.error));
    ok = false;
  } else if (!wallFs().rename(tempPath(), dailyPath(pick.portrait, name))) {
    strlcpy(log.error, "could not store", sizeof(log.error));
    ok = false;
  }
  wallFs().remove(tempPath());
  if (ok) wallIndexChanged(pick.portrait, true, name);
  return ok;
}

void runTask(void*) {
  int want[2], archiveMax;
  bool mirror, curated;
  portENTER_CRITICAL(&s_mux);
  want[0] = s_status->want[0];
  want[1] = s_status->want[1];
  archiveMax = s_status->archiveMax;
  mirror = s_status->mirror;
  curated = s_status->curated;
  portEXIT_CRITICAL(&s_mux);
  if (!curated && !tlsPsramInstall()) setError("TLS setup failed");
  else {
    wallFs().remove(tempPath());
    wallFs().mkdir(wallRoot());
    wallFs().mkdir(wallDir(false, true));
    wallFs().mkdir(wallDir(true, true));
    for (int p = 0; p < 2; p++)
      if (!wallOnSd() && !want[p]) clearDaily(p);  // orientation no longer wanted: free its flash first
    WallVector<uint64_t> keep[2], seen;
    if (wallOnSd())
      for (int p = 0; p < 2; p++)
        for (const auto& f : wallListDir(wallDir(p, true)))
          seen.push_back((uint64_t)(uint32_t)f.id | (uint64_t)p << 32);
    bool stop = false;
    int got[2] = {}, offlineRun = 0;
    const bool fullGallery = curated && wallOnSd();
    const int feedRequests = curated ? INT_MAX : mirror ? 1 : MAX_API_CALLS;
    bool more = true;
    bool manifestOk = true;
    WallVector<uint64_t> assignedIds, assignedRoles;
#if defined(BOARD_IS_JC8012P4A1C)
    constexpr bool nativeP4 = true;
    const String mirrorBase = String(MIRROR_BASE) + "p4/";
#else
    constexpr bool nativeP4 = false;
    const String mirrorBase = MIRROR_BASE;
#endif
    for (int call = 0; call < feedRequests && !stop && (fullGallery ? more : ((!curated || more) && (got[0] < want[0] || got[1] < want[1]))); call++) {
      setStep(curated ? "Reading Companion gallery" : mirror ? "Reading Tactula mirror" : "Asking Spotlight");
      update([](Status& s) { s.apiCalls++; });
      std::vector<Pick> picks;
      int total = 0;
      const bool fetched = curated ? fetchCompanionGallery(picks, call, &total, &more)
                                   : mirror ? fetchMirrorFeed(picks, mirrorBase) : fetchApi(picks);
      if (!fetched) { manifestOk = false; break; }
      if (fullGallery) {
        const int p = s_galleryWidth < s_galleryHeight;
        want[p] = total;
        update([&](Status& s) { s.want[p] = total; });
      }
      for (const Pick& pick : picks) {
        const bool p = pick.portrait;
        if (!fullGallery && got[p] >= want[p]) continue;
        char name[13];
        String cacheKey = pick.url;
        // Preserve the original cache filename for uncropped images.
        if (curated && pick.revision != "44136fa355b3678a") cacheKey += ":" + pick.revision;
        snprintf(name, sizeof(name), "%08lx.jpg",
                 (unsigned long)esp_rom_crc32_le(0, (const uint8_t*)cacheKey.c_str(), cacheKey.length()));
        const uint64_t id = wallId(name) | (uint64_t)(wallOnSd() && p) << 32;
        if (fullGallery) {
          if (std::find(assignedIds.begin(), assignedIds.end(), (uint64_t)wallId(name)) != assignedIds.end()) {
            manifestOk = false; stop = true; setError("Duplicate gallery cache ID"); break;
          }
          assignedIds.push_back(wallId(name));
          assignedRoles.push_back((wallId(name) << 2) | pick.usage);
        }
        if (fullGallery && wallFs().exists(dailyPath(p, name))) {
          ++got[p]; update([&](Status& s) { s.got[p] = got[p]; }); continue;
        }
        if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
        seen.push_back(id);
        if (wallOnSd() && wallFs().exists(dailyPath(p, name))) continue;
        LogEntry log = {};
        strlcpy(log.name, name, sizeof(log.name));
        log.portrait = p;
        char step[40];
        snprintf(step, sizeof(step), "Picture %d of %d", got[0] + got[1] + 1, want[0] + want[1]);
        setStep(step);
        const uint32_t start = millis();
        bool offline = false;
        if (wallFs().exists(dailyPath(p, name))) log.ok = true;
        else if (fullGallery ? fsFree() < WALL_RESERVE + WALL_MAX_JPEG : !makeRoom(p, keep[p])) strlcpy(log.error, "flash full", sizeof(log.error));
        else {
#if defined(BOARD_IS_JC8012P4A1C)
          log.ok = curated ? fetchCompanionImage(pick,name,log,&offline) : fetchMirroredImage(pick, name, log, &offline);
#else
          log.ok = curated ? fetchCompanionImage(pick,name,log,&offline) : mirror ? fetchMirroredImage(pick, name, log, &offline)
                          : fetchImage(pick, name, log, &offline);
#endif
        }
        log.ms = millis() - start;
        if (log.ok) {
          keep[p].push_back(wallId(name));
          got[p]++;
          s_changed[p] = true;
        }
        offlineRun = offline ? offlineRun + 1 : 0;
        update([&](Status& s) {
          s.got[p] = got[p];
          if (s.logCount == MAX_LOG) memmove(s.log, s.log + 1, sizeof(LogEntry) * --s.logCount);
          s.log[s.logCount++] = log;
        });
        if (offlineRun >= 3 || !strcmp(log.error, "flash full")) {
          if (offlineRun >= 3) setError("Picture server unreachable");
          else setError(fullGallery ? "SD card full: gallery sync stopped" : "Flash full: delete some of your own pictures");
          stop = true;
          break;
        }
      }
    }
    // Reconcile only after every signed page and JPEG is present, then recheck the generation.
    if (fullGallery && manifestOk && !stop && !more && got[0]+got[1] == want[0]+want[1]) {
      std::vector<Pick> verify;
      int total = 0; bool unused = false;
      String host, device, key;
      if (fetchCompanionGallery(verify, 0, &total, &unused) && total == got[0]+got[1] &&
          mqttCompanionGallery(host,device,key) && key == s_galleryKey &&
          logicalW() == s_galleryWidth && logicalH() == s_galleryHeight) {
        const bool p = s_galleryWidth < s_galleryHeight;
        if (!wallCommitCompanionRoles(p, assignedRoles)) {
          setError("Could not save gallery usage index");
        } else {
        s_changed[p] = true;  // usage changes do not require a new JPEG
        for (const auto& f : wallListDir(wallDir(p,true))) {
          if (std::find(assignedIds.begin(),assignedIds.end(),(uint64_t)(uint32_t)f.id) != assignedIds.end()) continue;
          if (wallRemoveFile(p,true,f.name(),false)) {
            update([](Status& s){ ++s.removed; }); s_changed[p] = true;
          } else { setError("Could not remove stale wallpaper"); }
        }
        }
      } else setErrorIfEmpty("Gallery changed before reconciliation");
    } else if (fullGallery) setErrorIfEmpty("Gallery sync incomplete; previous cache retained");
    // A full set replaces the previous pictures; a short one keeps them.
    for (int p = 0; p < 2; p++) {
      if (wallOnSd()) {
        if (fullGallery) continue;
        const int removed = trimArchive(p, archiveMax);
        update([removed](Status& s) { s.removed += removed < 0 ? 0 : removed; });
        if (removed != 0) s_changed[p] = true;
        if (removed < 0) setError("Could not trim daily archive");
        continue;
      }
      if (!want[p] || got[p] < want[p]) continue;
      for (const WallFile& f : wallListDir(wallDir(p, true)))
        if (std::find(keep[p].begin(), keep[p].end(), (uint64_t)(uint32_t)f.id) == keep[p].end()) {
          if (!wallRemoveFile(p, true, f.name())) continue;
          update([](Status& s) { s.removed++; });
          s_changed[p] = true;
        }
    }
  }
  wallRebuildIndex();
  update([&](Status& s) {
    s.running = false;
    s.totalMs = millis() - s.startMs;
    strlcpy(s.step, "Done", sizeof(s.step));
  });
  const bool caps = s_taskCaps;
  s_finished = true;
  if (caps) vTaskSuspend(nullptr);  // loop deletes caps-allocated stacks safely
  vTaskDelete(nullptr);
}

uint32_t dayKey(time_t t) {
  struct tm tm;
  localtime_r(&t, &tm);
  return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

void loadLastRun() {
  if (s_lastLoaded) return;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, true)) {
    s_lastRun = prefs.getUInt("dlast", 0);
    prefs.end();
  }
  s_lastLoaded = true;
}

void saveLastRun(uint32_t t) {
  s_lastRun = t;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    prefs.putUInt("dlast", t);
    prefs.end();
  }
}

bool wants(int p) { return dispSettings.dailyOrient == 2 || dispSettings.dailyOrient == p; }

}  // namespace

bool dailyStart() {
  if (!s_status) s_status = (Status*)heap_caps_calloc(1, sizeof(Status), MALLOC_CAP_SPIRAM);
  if (!s_status || s_task || s_finished || (!wallOnSd() && !deckFsReady()) || !WiFi.isConnected() ||
      (wallOnSd() && time(nullptr) < 1700000000)) return false;
  bool busy;
  const bool curated = dispSettings.wallSource == WALL_SOURCE_FEED;
  if (curated && !mqttCompanionGallery(s_galleryHost,s_galleryDevice,s_galleryKey)) return false;
  s_galleryWidth = logicalW(); s_galleryHeight = logicalH();
  s_runGeneration = "";
  portENTER_CRITICAL(&s_mux);
  busy = s_status->running;
  if (!busy) {
    memset(s_status, 0, sizeof(Status));
    s_status->running = true;
    s_status->curated = curated;
#if defined(BOARD_IS_JC8012P4A1C)
    // The Tactula feeds already provide resized JPEGs. Direct Spotlight
    // relies on the S3 ROM decoder and esp32-camera's JPEG encoder.
    s_status->mirror = true;
#else
    s_status->mirror = curated || dispSettings.dailyMirror != 0;
#endif
    const int count = curated && wallOnSd() ? 0 : std::min<int>(dispSettings.dailyCount, wallOnSd() ? 32 : 16);
    s_status->want[0] = (curated ? s_galleryWidth > s_galleryHeight : wants(0)) ? count : 0;
    s_status->want[1] = (curated ? s_galleryWidth < s_galleryHeight : wants(1)) ? count : 0;
    s_status->archiveMax = dispSettings.dailyMax;
    s_status->startMs = millis();
    strlcpy(s_status->step, "Starting", sizeof(s_status->step));
  }
  portEXIT_CRITICAL(&s_mux);
  if (busy) return false;

  // LittleFS temporarily disables the PSRAM cache: use an internal stack
  // for flash storage, but a PSRAM stack when downloading to the SD card.
  s_taskCaps = wallOnSd();
  const BaseType_t started = s_taskCaps
      ? xTaskCreatePinnedToCoreWithCaps(runTask, "deck_daily", 8192, nullptr, 1,
                                        &s_task, 0, MALLOC_CAP_SPIRAM)
      : xTaskCreatePinnedToCore(runTask, "deck_daily", 8192, nullptr, 1, &s_task, 0);
  if (started != pdPASS) {
    s_taskCaps = false;
    update([](Status& s) {
      s.running = false;
      strlcpy(s.step, "Not started", sizeof(s.step));
      strlcpy(s.error, "Not enough memory to start", sizeof(s.error));
    });
    // Without a retry delay the scheduler attempts again every 10 seconds.
    s_tries++;
    s_retryAtMs = millis() + RETRY_MS;
    return false;
  }
  s_replan = false;
  return true;
}

void dailyTrim(bool portrait) {
  if (wallOnSd() && dispSettings.wallSource != WALL_SOURCE_FEED && !dailyRunning()) trimArchive(portrait, dispSettings.dailyMax);
}

bool dailyRunning() {
  if (!s_status) return false;
  portENTER_CRITICAL(&s_mux);
  const bool running = s_status->running;
  portEXIT_CRITICAL(&s_mux);
  return running;
}

bool dailyProgress(int& done, int& total) {
  if (!s_status) return false;
  portENTER_CRITICAL(&s_mux);
  const bool running = s_status->running;
  done = s_status->got[0] + s_status->got[1];
  total = s_status->want[0] + s_status->want[1];
  portEXIT_CRITICAL(&s_mux);
  return running;
}

void dailyReplan() {
  s_replan = true;
  s_syncedGeneration = ""; s_syncRetryAt = 0;
  s_tries = 0;
  s_retryAtMs = 0;
}

void dailyStatus(JsonObject out) {
  loadLastRun();
  out["active"] = wallDaily();
  out["source"] = dispSettings.wallSource;
  if (dispSettings.wallSource == WALL_SOURCE_FEED) {
    String host, device, key;
    const bool ready = mqttCompanionGallery(host, device, key);
    out["companionReady"] = ready;
    if (ready) out["companionHost"] = host;
    const String generation = mqttCompanionGeneration();
    out["syncCurrent"] = generation.length() && generation == s_syncedGeneration;
  }
  out["archiveMax"] = wallOnSd() && dispSettings.wallSource != WALL_SOURCE_FEED ? dispSettings.dailyMax : 0;
  out["fullGallery"] = wallOnSd() && dispSettings.wallSource == WALL_SOURCE_FEED;
  out["sdMounted"] = wallOnSd();
  out["running"] = false;
  out["lastRun"] = s_lastRun;
  out["files"][0] = wallListDir(wallDir(false, true)).size();
  out["files"][1] = wallListDir(wallDir(true, true)).size();
  out["fsFree"] = fsFree();
  Status* s = s_status ? (Status*)heap_caps_calloc(1, sizeof(Status), MALLOC_CAP_SPIRAM) : nullptr;
  if (!s) return;
  portENTER_CRITICAL(&s_mux);
  *s = *s_status;
  portEXIT_CRITICAL(&s_mux);
  // char arrays would be stored by pointer (as literals); s is freed below.
  out["running"] = s->running;
  out["step"] = (const char*)s->step;
  out["error"] = (const char*)s->error;
  out["want"][0] = s->want[0];
  out["want"][1] = s->want[1];
  out["got"][0] = s->got[0];
  out["got"][1] = s->got[1];
  out["removed"] = s->removed;
  out["ms"] = s->running ? millis() - s->startMs : s->totalMs;
  out["minInternal"] = s->minInternal;
  JsonArray log = out["log"].to<JsonArray>();
  for (int i = 0; i < s->logCount; i++) {
    const LogEntry& e = s->log[i];
    JsonObject o = log.add<JsonObject>();
    o["n"] = (const char*)e.name;
    o["o"] = e.portrait ? "p" : "l";
    o["ok"] = e.ok;
    if (e.error[0]) o["err"] = (const char*)e.error;
    o["in"] = e.bytesIn;
    o["out"] = e.bytesOut;
    o["ms"] = e.ms;
  }
  free(s);
}

bool dailyDue();

void dailyPoll() {
  for (int p = 0; p < 2; p++)
    if (s_changed[p]) {
      s_changed[p] = false;
      if (wallDaily()) wallGalleryChanged(p);
    }
  if (s_finished) {
    if (s_taskCaps) {
      if (eTaskGetState(s_task) != eSuspended) return;
      vTaskDeleteWithCaps(s_task);
      s_taskCaps = false;
    }
    s_task = nullptr;
    s_finished = false;
    s_galleryHost = ""; s_galleryDevice = ""; s_galleryKey = "";
    portENTER_CRITICAL(&s_mux);
    const bool stored = s_status->curated && wallOnSd() ? !s_status->error[0] &&
        s_status->got[0] + s_status->got[1] == s_status->want[0] + s_status->want[1] : s_status->got[0] + s_status->got[1] > 0;
    portEXIT_CRITICAL(&s_mux);
    if (stored) {
      if (s_status->curated && wallOnSd()) s_syncedGeneration = s_runGeneration;
      saveLastRun(time(nullptr));
    } else {
      s_retryAtMs = millis() + RETRY_MS;
      s_syncRetryAt = millis() + 60000;
    }
  }
  if (dailyRunning() || millis() - s_checkMs < 10000) return;
  s_checkMs = millis();
  if (!dailyDue()) {
    return;
  }
  if (dailyStart()) {
    s_tries++;
    s_retryAtMs = 0;
  } else {
  }
}

bool dailyDue() {
  if (!wallDaily()) return false;
  if (dispSettings.wallSource == WALL_SOURCE_FEED) {
    String host,device,key;
    if (!mqttCompanionGallery(host,device,key)) return false;
  }
  const time_t now = time(nullptr);
  if (now < 1700000000 || !WiFi.isConnected()) return false;  // clock not set yet
  if (dispSettings.wallSource == WALL_SOURCE_FEED && wallOnSd()) {
    const String generation = mqttCompanionGeneration();
    if (s_syncRetryAt && (int32_t)(millis() - s_syncRetryAt) < 0) return false;
    return generation.length() && (s_replan || generation != s_syncedGeneration) &&
        millis() - touchLastActivity() >= WALL_IDLE_MS;
  }
  loadLastRun();
  struct tm tm;
  localtime_r(&now, &tm);
  const uint32_t today = dayKey(now);
  if (s_triesDay != today) {
    s_triesDay = today;
    s_tries = 0;
  }
  bool empty = false;
  for (int p = 0; p < 2; p++) empty |= (dispSettings.wallSource == WALL_SOURCE_FEED ? p == (logicalW() < logicalH()) : wants(p)) && wallListDir(wallDir(p, true)).empty();
  const bool due = s_replan || empty ||
                   ((!s_lastRun || dayKey(s_lastRun) != today) && tm.tm_hour >= dispSettings.dailyHour);
  if (!due || s_tries >= MAX_TRIES) return false;
  if (s_retryAtMs && (int32_t)(millis() - s_retryAtMs) < 0) return false;
  // Not while someone is using the screen: decoding slows page swipes.
  return millis() - touchLastActivity() >= WALL_IDLE_MS;
}

}  // namespace deck
