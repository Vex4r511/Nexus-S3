#include <Arduino.h>
#include <esp_heap_caps.h>

// Big buffers live in PSRAM so internal RAM stays free for Wi-Fi, TLS, BLE and scripts.
// A reference to an array keeps sizeof() and memset() working exactly as with a normal array.
#define NX_PSRAM_ARRAY(T, name, N) \
  static T (&name)[N] = *reinterpret_cast<T (*)[N]>(heap_caps_calloc_prefer((N), sizeof(T), 2, \
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT))
/*
 * NEXUS-S3 SMOOTH  |  ESP32-S3 N16R8 + 2.8" ILI9341 touch TFT
 * Kode Dot-style app launcher + AI chat you type into (on-screen keyboard)
 *
 * Rendering: every screen is drawn into a full-frame buffer in PSRAM and sent to the
 * panel in one go, so the display never shows a half-drawn or cleared frame (no flicker).
 * Animations are time-based (smooth on any frame rate): page slide, drawer wipe,
 * pulsing caret, wave typing dots, radar sweep, smooth seconds bar.
 *
 * Arduino IDE (Tools menu)
 *   Board          : "ESP32S3 Dev Module" (target: Arduino-ESP32 core 4.0.0)
 *   PSRAM          : "OPI PSRAM"        <- REQUIRED for the frame buffer (N16R8 = 8 MB octal)
 *   Flash Size     : 16MB (128Mb)
 *   Partition      : 16M Flash (e.g. "16M Flash (3MB APP/9.9MB FATFS)")
 *   Libraries: LovyanGFX  and  ArduinoJson (v7)   -> install from Library Manager
 *              No library file needs editing. All pins live in this sketch.
 *
 * SD card (optional)
 *   /nexus/config.txt   settings (see config.txt next to this sketch). Used only for values not yet saved on the device.
 *   /nexus/chatlog.txt  chat history is appended here.
 *
 * SECURITY
 *   HTTPS validates server certificates using the embedded Mozilla root CA bundle.
 *   Secrets stored in NVS or /nexus/config.txt are not encrypted by this sketch.
 *   For production, enable platform flash/NVS encryption or use a trusted API relay.
 *
 * SCOPE
 *   Everything wireless here is PASSIVE. Nothing is injected, no deauth, no handshake capture, no BLE spam or spoofing.
 *   - WIFI app : scan (SSID, channel, RSSI) with a live radar, and the PKT tab = packet monitor v2
 *                (channel hopping 1-13, optional 14, spectrum, live frame feed, counters). START drops the Wi-Fi link,
 *                STOP / leaving the tab reconnects automatically.  -> nx_pktmon.h
 *   - PWN app  : passive engine fed by the monitor: AP inventory, client counting (salted hashes only),
 *                evil-twin hints, deauth-flood alerts, mood, optional AUTO sniff, ESP-NOW friends,
 *                CSV and PCAP (beacons + deauth only) on the SD card.            -> nx_pwn.h
 *   - BLE app  : passive scanner, radar and tracker hint.   -> nx_ble.h
 *   - SYSTEM app: diagnostics, RF summary, bounded event log, power profiles and SD backup/report. -> nx_system.h
 *
 * FILES   Keep nx_pktmon.h, nx_pwn.h and nx_ble.h in the same folder as this .ino (folder name = "Nexus-S3").
 *         BLE uses <BLE.h> from the ESP32 Arduino core 4.x. ArduinoJson v7 is also required.
 *
 * LOOK
 *   Two looks only: Mono (dark ink on light paper) and Dark (Settings > Appearance). The home screen is a character with six
 *   moods (idle, active, warning, update, sleep, happy) that blinks, looks around and talks, next to the time, date and weather.
 *   The mood follows what the device is doing (scanning, sniffing, alerts, new APs ...). The start-up screen shows the
 *   NEXUS logo with a progress bar. All of this lives in nx_ui.h (code) and nx_art.h (generated sprites and logo).
 */

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <SPI.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sys/time.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <SD.h>
#include <Preferences.h>
#include <esp_now.h>
#include <BLE.h>                    // ESP32 Arduino core 4.x BLE (the old BLEDevice.h API is gone)
#include <ArduinoJson.h>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <new>
#include <esp_system.h>
#include <esp_heap_caps.h>

// ============================ TYPES (declared before any function) ============================
// Arduino IDE inserts auto-generated prototypes before the first function in the sketch.
// Any struct or enum used in a function signature must therefore be declared above it.
struct ChatMsg { bool user; String text; };
struct Line    { String s; bool user; };
struct Key     { int x, y, w, h; char code; };
// A theme is a full palette. bg = screen, surf = cards and keys, line = hairlines,
// acc = primary, acc2 = secondary highlight, txt = text, dim = hints and labels.
struct Theme   { const char* name; uint32_t bg, surf, line, acc, acc2, txt, dim; bool mono; const uint32_t* icons; };   // icons: one colour per app, or nullptr = fade from acc to acc2
// city records (types must be declared before the auto-generated prototypes)
struct WorldCity { const char* name; int stdMin; uint8_t dst; };
struct WxFetchResult {
  bool ok;
  float temperature;
  float wind;
  int humidity;
  int code;
  char status[72];
  char updated[8];
};
enum WifiScanState { WSCAN_IDLE, WSCAN_RUNNING, WSCAN_DONE, WSCAN_FAILED };
enum ScreenId  { SCR_HOME, SCR_CHAT, SCR_INPUT, SCR_WIFI, SCR_SETTINGS, SCR_ABOUT, SCR_CLOCK, SCR_SDVIEW, SCR_WEATHER, SCR_BLE, SCR_PWN, SCR_SYSTEM, SCR_HID,
                 SCR_FWUPDATE, SCR_LOCK, SCR_SECURITY, SCR_DETECT, SCR_UTIL, SCR_RUNBIN };
enum InTarget  { IN_CHAT, IN_WIFIPASS, IN_CLOCKCITY, IN_WXCITY, IN_HID_SCRIPT, IN_TOTP };
enum ScrollTarget { SCROLL_NONE, SCROLL_HOME, SCROLL_WIFI, SCROLL_SD };
enum NavFx { FX_NONE, FX_WIPE_OPEN, FX_WIPE_CLOSE };
// Moods the engines can ask for (nx_ui.h turns them into the six character moods)
enum FaceId { FACE_LOOK_R, FACE_LOOK_L, FACE_AWAKE, FACE_BORED, FACE_INTENSE, FACE_COOL, FACE_HAPPY, FACE_EXCITED, FACE_SLEEP, FACE_SAD, FACE_SMART, FACE_DEMOTIVATED };
// ---- forward declarations (the Arduino IDE generated these automatically) ----
void drawClock();
void drawListBar(ScrollTarget t, int top);
void drawSdRows();
void drawWeather();
void drawWifiBody();
void drawWifiList();
void nextApp();
void ntpSync();
void prevApp();
void sdDraw();
void sdLoadDir();
int sdVisibleRows();
int wifiVisibleRows();
String wxText(int c);
void drawWifiPacketMonitor();   // defined in nx_pktmon.h
void uiButton(int x, int y, int w, int h, const char* label, bool active);
void tabsDraw(const char* const* labels, int n, int active, int y);
int  tabsHit(int x, int y);
void redraw();
void radioRestore();  void detBgStop();   void detBgTick();
extern bool detBg;
static uint32_t wxOkAt = 0;                              // last successful weather reply
static uint32_t homeOffsetAt = 0, homeWeatherAt = 0;   // last clock-offset and forecast requests
void redraw();
void startWifiConnect();
namespace ArpScanner { void arpScannerSetup(); void arpScannerLoop(); bool arpScannerTap(int, int); void drawScreen(); }
namespace FirmwareUpdate { void firmwareupdateSetup(); void firmwareupdateLoop(); bool firmwareupdateTap(int, int); void firmwareupdateLeave(); void drawScreen(); }
// ---- defined in nx_pwn.h / nx_ble.h (headers are not auto-prototyped by the Arduino IDE) ----
bool timeIsSet();
struct tm localNow();
bool nxMoodOverride(FaceId* face, char* msg, int n);
void nxNetRow(char* out, int n, int maxPx);
int  nxTopChannel();
int  nxApCountNow();
void nxPwnInit();
void nxPwnTick();
void drawPwnScreen();
void onTap(int, int);
void uiButton(int x, int y, int w, int h, const char* label, bool active);
// password lock (nx_lock.h)
void lockInit();      void lockActivity();  void lockIdleCheck();  void lockCancel();
bool lockIsSet();     bool lockGate(int app);
void openApp(int i);  void goBack();
void screenOff();     void screenWake();     bool screenIsOff();
void applyBrightness();
// passive detectors (nx_detect.h)
void detTick();       void drawDetect();     void detectTap(int x, int y);
void detFeedBle(const uint8_t* addr, int rssi, const uint8_t* pl, int plen);
void detFeedRid(const uint8_t* p, int len, int rssi);
void detFeedFrame(const uint8_t* p, int len, int rssi);
void detEnter();      void detLeave();
// tools (nx_tools.h) and SD program launcher (nx_runbin.h)
void pingTick();      void pingDraw();       bool pingTap(int x, int y);
void utilTick();      void drawUtil();       void utilTap(int x, int y);   void totpAdd(const String& text);
void openInput(InTarget target);
void vaultUnlock(const String& pw, const uint8_t* salt);   bool vaultSave();   void vaultRemove();   void vaultRekey(const String& pw, const uint8_t* salt);
void runOffer(const String& path);  void runPromoteSelf();  void runInstall();
void drawRunBin();    void runBinTap(int x, int y);
String detSummary();  bool detAlarm();
void drawLock();      void lockTap(int x, int y);
void drawSecurity();  void securityTap(int x, int y);
static inline void nxHIDInit();
static inline void nxHIDTick();
static inline void nxHIDDraw();
static inline void nxHIDTap(int, int);
static inline void nxHIDStop();
static inline void nxHIDTouchMove(int, int);
static inline void nxHIDTouchEnd();
static inline String nxHIDGetEditor();
static inline void nxHIDSetEditor(const String&);
void nxHIDOpenEditorKeyboard();
void nxKey(char k);                // D-pad / OK / ESC from the live screen (nx_stream.h)
void pktLogStep(int d);
void pwDrawFace(FaceId, int, int, int, uint16_t, uint16_t);
bool pwnTap(int x, int y);
void drawBleScreen();
bool bleTap(int x, int y);
void bleTick();
void bleEnter();
void bleLeave();
void bleShutdown();
bool bleActive();
// ---- local AI (nx_ai.h) ----
String   nxAiAnswer(const String& q, bool remote);
uint32_t nxAiThinkMs(const String& q);
bool     nxAiReplyWasSecret();
void     nxAiMarkSecret(size_t idx);
void     nxAiInit();
void     nxAiTick();
void     nxAiAmbientAbort();
bool     nxBrainMood(FaceId* face, char* msg, int n);
void     aiOnSniffEnd(int aps, int clients, int deauth, uint32_t secs, uint32_t avgPps);
void     aiOnBleLeave(int devices, int trackers);
const char* nxAiPersonaName();
void     nxAiPersonaNext();
bool     nxAiNight();
void     nxAiNightToggle();
bool     nxAiLearnOn();
void     nxAiLearnToggle();
int      nxAiMemCount();
String   nxAiMemText();
bool     nxAiMemClear();
void     pushAi(const String& text);
void     nxSystemInit();
void     nxSystemTick();
void     nxSystemLog(const char* message);
bool     nxSystemSafeModeOn();
bool     nxSystemSelfTest();
void     nxSystemSetProfile(uint8_t profile);
void     wxPoll();
void     nxSystemDraw();
bool     nxSystemTap(int x, int y);


// Mozilla-derived public root CA bundle is embedded below. This works in Arduino-ESP32
// core 2.x and 3.x, unlike the ESP-IDF-only built-in bundle callback.
static const char NEXUS_ROOT_CA_BUNDLE[] PROGMEM = R"NEXUSCA(
-----BEGIN CERTIFICATE-----
MIIFVzCCAz+gAwIBAgINAgPlk28xsBNJiGuiFzANBgkqhkiG9w0BAQwFADBHMQsw
CQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEU
MBIGA1UEAxMLR1RTIFJvb3QgUjEwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAw
MDAwWjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZp
Y2VzIExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjEwggIiMA0GCSqGSIb3DQEBAQUA
A4ICDwAwggIKAoICAQC2EQKLHuOhd5s73L+UPreVp0A8of2C+X0yBoJx9vaMf/vo
27xqLpeXo4xL+Sv2sfnOhB2x+cWX3u+58qPpvBKJXqeqUqv4IyfLpLGcY9vXmX7w
Cl7raKb0xlpHDU0QM+NOsROjyBhsS+z8CZDfnWQpJSMHobTSPS5g4M/SCYe7zUjw
TcLCeoiKu7rPWRnWr4+wB7CeMfGCwcDfLqZtbBkOtdh+JhpFAz2weaSUKK0Pfybl
qAj+lug8aJRT7oM6iCsVlgmy4HqMLnXWnOunVmSPlk9orj2XwoSPwLxAwAtcvfaH
szVsrBhQf4TgTM2S0yDpM7xSma8ytSmzJSq0SPly4cpk9+aCEI3oncKKiPo4Zor8
Y/kB+Xj9e1x3+naH+uzfsQ55lVe0vSbv1gHR6xYKu44LtcXFilWr06zqkUspzBmk
MiVOKvFlRNACzqrOSbTqn3yDsEB750Orp2yjj32JgfpMpf/VjsPOS+C12LOORc92
wO1AK/1TD7Cn1TsNsYqiA94xrcx36m97PtbfkSIS5r762DL8EGMUUXLeXdYWk70p
aDPvOmbsB4om3xPXV2V4J95eSRQAogB/mqghtqmxlbCluQ0WEdrHbEg8QOB+DVrN
VjzRlwW5y0vtOUucxD/SVRNuJLDWcfr0wbrM7Rv1/oFB2ACYPTrIrnqYNxgFlQID
AQABo0IwQDAOBgNVHQ8BAf8EBAMCAYYwDwYDVR0TAQH/BAUwAwEB/zAdBgNVHQ4E
FgQU5K8rJnEaK0gnhS9SZizv8IkTcT4wDQYJKoZIhvcNAQEMBQADggIBAJ+qQibb
C5u+/x6Wki4+omVKapi6Ist9wTrYggoGxval3sBOh2Z5ofmmWJyq+bXmYOfg6LEe
QkEzCzc9zolwFcq1JKjPa7XSQCGYzyI0zzvFIoTgxQ6KfF2I5DUkzps+GlQebtuy
h6f88/qBVRRiClmpIgUxPoLW7ttXNLwzldMXG+gnoot7TiYaelpkttGsN/H9oPM4
7HLwEXWdyzRSjeZ2axfG34arJ45JK3VmgRAhpuo+9K4l/3wV3s6MJT/KYnAK9y8J
ZgfIPxz88NtFMN9iiMG1D53Dn0reWVlHxYciNuaCp+0KueIHoI17eko8cdLiA6Ef
MgfdG+RCzgwARWGAtQsgWSl4vflVy2PFPEz0tv/bal8xa5meLMFrUKTX5hgUvYU/
Z6tGn6D/Qqc6f1zLXbBwHSs09dR2CQzreExZBfMzQsNhFRAbd03OIozUhfJFfbdT
6u9AWpQKXCBfTkBdYiJ23//OYb2MI3jSNwLgjt7RETeJ9r/tSQdirpLsQBqvFAnZ
0E6yove+7u7Y/9waLd64NnHi/Hm3lCXRSHNboTXns5lndcEZOitHTtNCjv0xyBZm
2tIMPNuzjsmhDYAPexZ3FL//2wmUspO8IFgV6dtxQ/PeEMMA3KgqlbbC1j+Qa3bb
bP6MvPJwNQzcmRk13NfIRmPVNnGuV/u3gm3c
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIICCTCCAY6gAwIBAgINAgPlwGjvYxqccpBQUjAKBggqhkjOPQQDAzBHMQswCQYD
VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG
A1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw
WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz
IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQAIgNi
AATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzuhXyi
QHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/lxKvR
HYqjQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW
BBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNpADBmAjEA6ED/g94D
9J+uHXqnLrmvT/aDHQ4thQEd0dlq7A/Cr8deVl5c1RxYIigL9zC2L7F8AjEA8GE8
p/SgguMh1YQdc4acLa/KNJvxn7kjNuK8YAOdgLOaVsjh4rsUecrNIdSUtUlD
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIDQTCCAimgAwIBAgITBmyfz5m/jAo54vB4ikPmljZbyjANBgkqhkiG9w0BAQsF
ADA5MQswCQYDVQQGEwJVUzEPMA0GA1UEChMGQW1hem9uMRkwFwYDVQQDExBBbWF6
b24gUm9vdCBDQSAxMB4XDTE1MDUyNjAwMDAwMFoXDTM4MDExNzAwMDAwMFowOTEL
MAkGA1UEBhMCVVMxDzANBgNVBAoTBkFtYXpvbjEZMBcGA1UEAxMQQW1hem9uIFJv
b3QgQ0EgMTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALJ4gHHKeNXj
ca9HgFB0fW7Y14h29Jlo91ghYPl0hAEvrAIthtOgQ3pOsqTQNroBvo3bSMgHFzZM
9O6II8c+6zf1tRn4SWiw3te5djgdYZ6k/oI2peVKVuRF4fn9tBb6dNqcmzU5L/qw
IFAGbHrQgLKm+a/sRxmPUDgH3KKHOVj4utWp+UhnMJbulHheb4mjUcAwhmahRWa6
VOujw5H5SNz/0egwLX0tdHA114gk957EWW67c4cX8jJGKLhD+rcdqsq08p8kDi1L
93FcXmn/6pUCyziKrlA4b9v7LWIbxcceVOF34GfID5yHI9Y/QCB/IIDEgEw+OyQm
jgSubJrIqg0CAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMC
AYYwHQYDVR0OBBYEFIQYzIU07LwMlJQuCFmcx7IQTgoIMA0GCSqGSIb3DQEBCwUA
A4IBAQCY8jdaQZChGsV2USggNiMOruYou6r4lK5IpDB/G/wkjUu0yKGX9rbxenDI
U5PMCCjjmCXPI6T53iHTfIUJrU6adTrCC2qJeHZERxhlbI1Bjjt/msv0tadQ1wUs
N+gDS63pYaACbvXy8MWy7Vu33PqUXHeeE6V/Uq2V8viTO96LXFvKWlJbYK8U90vv
o/ufQJVtMVT8QtPHRh8jrdkPSHCa2XV4cdFyQzR1bldZwgJcJmApzyMZFo6IQ6XU
5MsI+yMRQ+hDKXJioaldXgjUkK642M4UwtBV8ob2xJNDd2ZhwLnoQdeXeGADbkpy
rqXRfboQnoZsG4q5WTP468SQvvG5
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh
MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3
d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH
MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT
MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j
b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG
9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI
2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx
1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ
q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz
tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ
vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP
BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV
5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY
1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4
NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG
Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91
8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe
pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl
MrY=
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw
TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh
cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4
WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu
ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY
MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc
h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+
0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U
A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW
T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH
B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC
B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv
KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn
OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn
jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw
qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI
rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV
HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq
hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL
ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ
3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK
NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5
ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur
TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC
jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc
oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq
4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA
mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d
emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIDXzCCAkegAwIBAgILBAAAAAABIVhTCKIwDQYJKoZIhvcNAQELBQAwTDEgMB4G
A1UECxMXR2xvYmFsU2lnbiBSb290IENBIC0gUjMxEzARBgNVBAoTCkdsb2JhbFNp
Z24xEzARBgNVBAMTCkdsb2JhbFNpZ24wHhcNMDkwMzE4MTAwMDAwWhcNMjkwMzE4
MTAwMDAwWjBMMSAwHgYDVQQLExdHbG9iYWxTaWduIFJvb3QgQ0EgLSBSMzETMBEG
A1UEChMKR2xvYmFsU2lnbjETMBEGA1UEAxMKR2xvYmFsU2lnbjCCASIwDQYJKoZI
hvcNAQEBBQADggEPADCCAQoCggEBAMwldpB5BngiFvXAg7aEyiie/QV2EcWtiHL8
RgJDx7KKnQRfJMsuS+FggkbhUqsMgUdwbN1k0ev1LKMPgj0MK66X17YUhhB5uzsT
gHeMCOFJ0mpiLx9e+pZo34knlTifBtc+ycsmWQ1z3rDI6SYOgxXG71uL0gRgykmm
KPZpO/bLyCiR5Z2KYVc3rHQU3HTgOu5yLy6c+9C7v/U9AOEGM+iCK65TpjoWc4zd
QQ4gOsC0p6Hpsk+QLjJg6VfLuQSSaGjlOCZgdbKfd/+RFO+uIEn8rUAVSNECMWEZ
XriX7613t2Saer9fwRPvm2L7DWzgVGkWqQPabumDk3F2xmmFghcCAwEAAaNCMEAw
DgYDVR0PAQH/BAQDAgEGMA8GA1UdEwEB/wQFMAMBAf8wHQYDVR0OBBYEFI/wS3+o
LkUkrk1Q+mOai97i3Ru8MA0GCSqGSIb3DQEBCwUAA4IBAQBLQNvAUKr+yAzv95ZU
RUm7lgAJQayzE4aGKAczymvmdLm6AC2upArT9fHxD4q/c2dKg8dEe3jgr25sbwMp
jjM5RcOO5LlXbKr8EpbsU8Yt5CRsuZRj+9xTaGdWPoO4zzUhw8lo/s7awlOqzJCK
6fBdRoyV3XpYKBovHd7NADdBj+1EbddTKJd+82cEHhXXipa0095MJ6RMG3NzdvQX
mcIfeg7jLQitChws/zyrVQ4PkX4268NXSb7hLi18YIvDQVETI53O9zJrlAGomecs
Mx86OyXShkDOOyyGeMlhLxS67ttVb9+E7gUJTb0o2HLO02JQZR7rkpeDMdmztcpH
WD9f
-----END CERTIFICATE-----
-----BEGIN CERTIFICATE-----
MIIFgzCCA2ugAwIBAgIORea7A4Mzw4VlSOb/RVEwDQYJKoZIhvcNAQEMBQAwTDEg
MB4GA1UECxMXR2xvYmFsU2lnbiBSb290IENBIC0gUjYxEzARBgNVBAoTCkdsb2Jh
bFNpZ24xEzARBgNVBAMTCkdsb2JhbFNpZ24wHhcNMTQxMjEwMDAwMDAwWhcNMzQx
MjEwMDAwMDAwWjBMMSAwHgYDVQQLExdHbG9iYWxTaWduIFJvb3QgQ0EgLSBSNjET
MBEGA1UEChMKR2xvYmFsU2lnbjETMBEGA1UEAxMKR2xvYmFsU2lnbjCCAiIwDQYJ
KoZIhvcNAQEBBQADggIPADCCAgoCggIBAJUH6HPKZvnsFMp7PPcNCPG0RQssgrRI
xutbPK6DuEGSMxSkb3/pKszGsIhrxbaJ0cay/xTOURQh7ErdG1rG1ofuTToVBu1k
ZguSgMpE3nOUTvOniX9PeGMIyBJQbUJmL025eShNUhqKGoC3GYEOfsSKvGRMIRxD
aNc9PIrFsmbVkJq3MQbFvuJtMgamHvm566qjuL++gmNQ0PAYid/kD3n16qIfKtJw
LnvnvJO7bVPiSHyMEAc4/2ayd2F+4OqMPKq0pPbzlUoSB239jLKJz9CgYXfIWHSw
1CM69106yqLbnQneXUQtkPGBzVeS+n68UARjNN9rkxi+azayOeSsJDa38O+2HBNX
k7besvjihbdzorg1qkXy4J02oW9UivFyVm4uiMVRQkQVlO6jxTiWm05OWgtH8wY2
SXcwvHE35absIQh1/OZhFj931dmRl4QKbNQCTXTAFO39OfuD8l4UoQSwC+n+7o/h
bguyCLNhZglqsQY6ZZZZwPA1/cnaKI0aEYdwgQqomnUdnjqGBQCe24DWJfncBZ4n
WUx2OVvq+aWh2IMP0f/fMBH5hc8zSPXKbWQULHpYT9NLCEnFlWQaYw55PfWzjMpY
rZxCRXluDocZXFSxZba/jJvcE+kNb7gu3GduyYsRtYQUigAZcIN5kZeR1Bonvzce
MgfYFGM8KEyvAgMBAAGjYzBhMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8EBTAD
AQH/MB0GA1UdDgQWBBSubAWjkxPioufi1xzWx/B/yGdToDAfBgNVHSMEGDAWgBSu
bAWjkxPioufi1xzWx/B/yGdToDANBgkqhkiG9w0BAQwFAAOCAgEAgyXt6NH9lVLN
nsAEoJFp5lzQhN7craJP6Ed41mWYqVuoPId8AorRbrcWc+ZfwFSY1XS+wc3iEZGt
Ixg93eFyRJa0lV7Ae46ZeBZDE1ZXs6KzO7V33EByrKPrmzU+sQghoefEQzd5Mr61
55wsTLxDKZmOMNOsIeDjHfrYBzN2VAAiKrlNIC5waNrlU/yDXNOd8v9EDERm8tLj
vUYAGm0CuiVdjaExUd1URhxN25mW7xocBFymFe944Hn+Xds+qkxV/ZoVqW/hpvvf
cDDpw+5CRu3CkwWJ+n1jez/QcYF8AOiYrg54NMMl+68KnyBr3TsTjxKM4kEaSHpz
oHdpx7Zcf4LIHv5YGygrqGytXm3ABdJ7t+uA/iU3/gKbaKxCXcPu9czc8FB10jZp
nOZ7BN9uBmm23goJSFmH63sUYHpkqmlD75HHTOwY3WzvUy2MmeFe8nI+z1TIvWfs
pA9MRf/TuTAjB0yPEL+GltmZWrSZVxykzLsViVO6LAUP5MSeGbEYNNVMnbrt9x+v
JJUEeKgDu+6B5dpffItKoZB0JaezPkvILFa9x8jvOOJckvB595yEunQtYQEgfn7R
8k8HWV+LLUNS60YMlOH1Zkd5d9VUWx+tJDfLRVpOoERIyNiwmcUVhAn21klJwGW4
5hpxbqCo8YLoRT5s1gLXCmeDBVrJpBA=
-----END CERTIFICATE-----
)NEXUSCA";

static inline void configureTLS(WiFiClientSecure& client) {
  client.setCACert(NEXUS_ROOT_CA_BUNDLE);
}

// Bounded sink used with HTTPClient::writeToStream(), which handles both
// Content-Length and chunked transfer encoding. Never allocate beyond maxBytes.
class BoundedStringSink : public Stream {
public:
  BoundedStringSink(String& target, size_t limit) : out(target), maxBytes(limit), overflow(false) {}
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t write(uint8_t value) override {
    if (out.length() >= maxBytes) { overflow = true; return 0; }
    out += (char)value;
    return 1;
  }
  size_t write(const uint8_t* buffer, size_t size) override {
    if (size > maxBytes - out.length()) { overflow = true; return 0; }
    size_t before = out.length();
    for (size_t i = 0; i < size; ++i) out += (char)buffer[i];
    return out.length() - before;
  }
  bool overflowed() const { return overflow; }
private:
  String& out;
  size_t maxBytes;
  bool overflow;
};

static bool readBoundedPayload(HTTPClient& http, String& out, size_t maxBytes) {
  out = String();
  int length = http.getSize();
  if (length > 0 && (size_t)length > maxBytes) return false;
  // Reserve the hard limit once to avoid repeated String reallocations.
  out.reserve(maxBytes);
  BoundedStringSink sink(out, maxBytes);
  int written = http.writeToStream(&sink);
  if (written < 0 || sink.overflowed()) { out = String(); return false; }
  if (length >= 0 && out.length() != (size_t)length) { out = String(); return false; }
  return true;
}

// ============================ USER SETTINGS ============================
#define FIRMWARE_VERSION "NEXUS-S3 V7.0"

// Default panel = ILI9341 (2.8" module). Uncomment ONLY for an ST7789 panel.
// #define PANEL_ST7789


// Fixed XPT2046 touch bounds (preset; no on-screen calibration).
// These are generic starting values and may need adjustment for the exact panel.
static constexpr int TX_MIN = 200;
static constexpr int TX_MAX = 3800;
static constexpr int TY_MIN = 200;
static constexpr int TY_MAX = 3800;

// ============================ PINS (CYD 2432S028R) ============================
// ESP32-S3 + SPI TFT / XPT2046 touch. TFT and touch share SPI signal wires; IRQ is optional.
#define PIN_BL      15
#define PIN_BOOT     0
#define PIN_LED_R   -1      // RGB indicator not connected in this pin map
#define PIN_LED_G   -1
#define PIN_LED_B   -1
#define PIN_SD_CS    5      // optional SD: default VSPI pins 18/19/23
#define PIN_T_CS    16
#define PIN_T_CLK   12
#define PIN_T_MOSI  11
#define PIN_T_MISO  13
#define PIN_T_IRQ   17
#define PIN_TFT_CS  10
#define PIN_TFT_RST 14
#define PIN_TFT_DC   9

// ============================ DISPLAY (LovyanGFX, config in sketch) ============================
class LGFX : public lgfx::LGFX_Device {
#ifdef PANEL_ST7789
  lgfx::Panel_ST7789 _panel;
#else
  lgfx::Panel_ILI9341 _panel;
#endif
  lgfx::Bus_SPI _bus;
  lgfx::Touch_XPT2046 _touch;
  lgfx::Light_PWM _light;

public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host = SPI2_HOST;
      cfg.spi_mode = 0;
      cfg.freq_write = 62500000;   // tested OK on the CYD
      cfg.freq_read = 16000000;
      cfg.spi_3wire = false;
      cfg.use_lock = true;
      cfg.dma_channel = 1;
      cfg.pin_sclk = 12;
      cfg.pin_mosi = 11;
      cfg.pin_miso = 13;
      cfg.pin_dc = PIN_TFT_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs = PIN_TFT_CS;
      cfg.pin_rst = PIN_TFT_RST;
      cfg.pin_busy = -1;
      cfg.memory_width = 240;
      cfg.memory_height = 320;
      cfg.panel_width = 240;
      cfg.panel_height = 320;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      cfg.offset_rotation = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits = 1;
      cfg.readable = true;
      cfg.invert = false;
      cfg.rgb_order = false;
      cfg.dlen_16bit = false;
      cfg.bus_shared = true;  // TFT and XPT2046 share SPI2_HOST
#ifdef PANEL_ST7789
      cfg.invert = false;
#endif
      _panel.config(cfg);
    }
    {
      // Native LovyanGFX XPT2046 driver. Touch shares the TFT SPI bus.
      // IRQ is intentionally disabled (-1), so the driver polls over SPI.
      auto cfg = _touch.config();
      cfg.x_min = TX_MIN;
      cfg.x_max = TX_MAX;
      cfg.y_min = TY_MIN;
      cfg.y_max = TY_MAX;
      cfg.pin_int = -1;
      cfg.bus_shared = true;
      cfg.offset_rotation = 0;
      cfg.spi_host = SPI2_HOST;
      cfg.freq = 1000000;
      cfg.pin_sclk = PIN_T_CLK;
      cfg.pin_mosi = PIN_T_MOSI;
      cfg.pin_miso = PIN_T_MISO;
      cfg.pin_cs = PIN_T_CS;
      _touch.config(cfg);
      _panel.setTouch(&_touch);
    }
    {
      auto cfg = _light.config();
      cfg.pin_bl = PIN_BL;
      cfg.invert = false;
      cfg.freq = 44100;
      cfg.pwm_channel = 7;
      _light.config(cfg);
      _panel.setLight(&_light);
    }
    setPanel(&_panel);
  }
};

LGFX lcd;   // the physical panel + touch controller

// ============================ FRAME BUFFER (flicker-free rendering) ============================
// Everything the UI draws goes through tft -> nxGfx(), which targets a 16-bit sprite in PSRAM.
// present() sends the finished frame to the panel in one transfer. If PSRAM is missing the
// sketch falls back to drawing directly on the panel (the old behaviour).
static lgfx::LGFX_Sprite fbMain(&lcd);   // the frame being drawn / currently shown
static lgfx::LGFX_Sprite fbOld(&lcd);    // snapshot of the previous page, used by the slide
static bool fbOK = false, fbOldOK = false, fbDirty = false;

static inline lgfx::LovyanGFX& nxGfx() {
  fbDirty = true;
  if (fbOK) return fbMain;
  return lcd;
}
#define tft nxGfx()

// ---- Pwnagotchi skin: square corners ----
// The e-ink look has no rounded corners, so every "rounded rectangle" in the UI is drawn square.
// The radius argument is accepted and ignored, which keeps all the old call sites unchanged.
static inline void sqFill(int x, int y, int w, int h, int r, uint16_t c)  { (void)r; tft.fillRect(x, y, w, h, c); }
static inline void sqFrame(int x, int y, int w, int h, int r, uint16_t c) { (void)r; tft.drawRect(x, y, w, h, c); }

static void fbCreate() {
  fbMain.deleteSprite();
  fbOld.deleteSprite();
  fbMain.setColorDepth(16);
  fbOld.setColorDepth(16);
  fbMain.setPsram(true);
  fbOld.setPsram(true);
  fbOK = (fbMain.createSprite(lcd.width(), lcd.height()) != nullptr);
  fbOldOK = fbOK && (fbOld.createSprite(lcd.width(), lcd.height()) != nullptr);
  if (!fbOK) fbMain.deleteSprite();
  fbDirty = true;
}

// send the whole frame to the panel (no-op when nothing was drawn since the last call)
static void present() {
  if (!fbOK || !fbDirty) return;
  fbDirty = false;
  lcd.startWrite();
  fbMain.pushSprite(&lcd, 0, 0);
  lcd.endWrite();
}

// send only a rectangle of the frame (small animations). Call present() first so nothing else is pending.
static void presentRect(int x, int y, int w, int h) {
  if (!fbOK) return;
  const int W = lcd.width(), H = lcd.height();
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > W) w = W - x;
  if (y + h > H) h = H - y;
  if (w <= 0 || h <= 0) return;
  lcd.startWrite();
  lcd.setClipRect(x, y, w, h);
  fbMain.pushSprite(&lcd, 0, 0);
  lcd.clearClipRect();
  lcd.endWrite();
  fbDirty = false;
}

// delay() that first shows whatever has been drawn
static void nxDelay(uint32_t ms) {
  present();
  delay(ms);
}

// integer smoothstep: x 0..1000 -> 0..1000 (ease in-out)
static inline int nxSmooth(uint32_t x) {
  if (x > 1000) x = 1000;
  return (int)((x * x * (3000UL - 2UL * x)) / 1000000UL);
}
// integer cubic ease-out: x 0..1000 -> 0..1000
static inline int nxEaseOut(uint32_t x) {
  if (x > 1000) x = 1000;
  uint32_t r = 1000UL - x;
  return (int)(1000UL - (r * r * r) / 1000000UL);
}

static void nxCopyFrame() {   // fbMain -> fbOld
  memcpy(fbOld.getBuffer(), fbMain.getBuffer(), (size_t)lcd.width() * lcd.height() * 2);
}

// page slide: fbOld leaves, fbMain arrives. back = false slides to the left, true to the right.
static void nxSlide(bool back) {
  const int W = lcd.width();
  const uint32_t DUR = 210;
  const uint32_t t0 = millis();
  for (;;) {
    uint32_t el = millis() - t0;
    bool last = el >= DUR;
    int e = nxSmooth(last ? 1000 : (el * 1000UL) / DUR);
    int off = (W * e) / 1000;
    lcd.startWrite();
    if (!back) {
      if (off < W) fbOld.pushSprite(&lcd, -off, 0);
      fbMain.pushSprite(&lcd, W - off, 0);
    } else {
      if (off < W) fbOld.pushSprite(&lcd, off, 0);
      fbMain.pushSprite(&lcd, off - W, 0);
    }
    lcd.endWrite();
    if (last) break;
  }
  fbDirty = false;
}

// drawer wipe: reveal the new frame from the top (open) or from the bottom (close)
static void nxWipe(bool fromTop) {
  const int W = lcd.width(), H = lcd.height();
  const uint32_t DUR = 190;
  const uint32_t t0 = millis();
  int shown = 0;
  for (;;) {
    uint32_t el = millis() - t0;
    bool last = el >= DUR;
    int h = (H * nxEaseOut(last ? 1000 : (el * 1000UL) / DUR)) / 1000;
    if (h > shown) {
      int y0 = fromTop ? shown : (H - h);
      lcd.startWrite();
      lcd.setClipRect(0, y0, W, h - shown);
      fbMain.pushSprite(&lcd, 0, 0);
      lcd.clearClipRect();
      lcd.endWrite();
      shown = h;
    }
    if (last) break;
  }
  fbDirty = false;
}

// ============================ TYPES & CONSTANTS ============================

// NEXUS looks (nxTheme): 0 Mono, 1 Dark, 2 Ocean.
// Every UI colour is derived from the paper and the ink; the layout never depends on them.
// The character has its own palette per look (ink, skin, red eye, outline): see NX_LOOK.
struct NxLook {
  const char* name;
  uint32_t bg, ink, acc;      // paper, text/lines, alert colour
  uint32_t si, sk, sa;        // character: ink, skin (face), red
  uint32_t ol;                // Chibi outline (0 = none, the paper shows through)
  uint32_t md, hoodOl;        // Hood: mid tone of the folds, outline (0 = none)
  uint32_t ui;                // UI accent: header rule, selected buttons, bars
};
static const NxLook NX_LOOK[3] = {
  {"Mono",      0xDCDCE2, 0x101014, 0xD8202A, 0x101014, 0xF6F6F8, 0xD8202A, 0,        0x60606A, 0x101014, 0x101014},
  {"Dark",      0x15161B, 0xECECF2, 0xFF4650, 0x101014, 0xF6F6F8, 0xFF4650, 0xF6F6F8, 0x3A3B44, 0,        0xECECF2},
  {"Ocean",     0x0D1B2A, 0xE0ECF4, 0xFF6B6B, 0x101014, 0xF6F6F8, 0xFF6B6B, 0xF6F6F8, 0x24465F, 0,        0x3FD0C9},
};
const int NX_THEMES = 3;
uint8_t nxTheme = 0;
bool darkMode = false;                   // true when the paper is dark (Dark)
void nxSetTheme(uint8_t t) { nxTheme = t % NX_THEMES; darkMode = (nxTheme != 0); }
Theme ACTIVE_THEME = {"Mono", 0xDCDCE2, 0xDCDCE2, 0xA3A3AC, 0x101014, 0x44444A, 0x101014, 0x74747B, true, nullptr};

// colour between a and b (t = 0..255), used to derive the grey levels from paper and ink
uint32_t pwMix(uint32_t a, uint32_t b, int t) {
  uint32_t r = 0;
  for (int s = 16; s >= 0; s -= 8) {
    int x = (a >> s) & 255, y = (b >> s) & 255;
    r |= (uint32_t)((x + (y - x) * t / 255) & 255) << s;
  }
  return r;
}

void refreshThemePalette() {
  const NxLook& lk = NX_LOOK[nxTheme % NX_THEMES];
  uint32_t bg  = lk.bg;
  uint32_t ink = lk.ink;
  // surface = paper (no raised cards), line / dim / acc2 = increasing amounts of ink
  ACTIVE_THEME = Theme{lk.name, bg, bg, pwMix(bg, ink, 70),
                       lk.ui, pwMix(bg, lk.ui, 195), ink, pwMix(bg, ink, 135), true, nullptr};
}

const char* SET_LABEL[10] = {"Appearance", "Brightness", "AI personality", "Night sleep", "AI memory", "AI learning", "Chat history", "Rotation", "Firmware update", "Lock & screen"};
const char* APP_LABEL[13]  = {"AI Chat", "WiFi", "Bluetooth", "PWN", "Detectors", "Bad USB", "SD Card", "Utilities", "Clock", "Weather", "NEXUS Center", "Settings", "About"};
const int  APP_COUNT = 13;
enum { APP_AI = 0, APP_WIFI, APP_BLE, APP_PWN, APP_DETECT, APP_HID, APP_SD, APP_UTIL, APP_CLOCK, APP_WEATHER, APP_SYSTEM, APP_SETTING, APP_ABOUT };
const int  ROW_H = 38, ROW_PITCH = 40;      // home list row height and spacing
int        selIdx = 0, scrollTop = 0;       // highlighted app and first visible row
int        homeDragRemainder = 0;
bool       homeMenuOpen = false;  // true while the home-screen hamburger drawer is open
// Special keys use control-character codes, so every printable ASCII
// character can be typed: a-z, A-Z (SHF), 0-9 and all 32 symbols.
#define KC_SHIFT '\x01'
#define KC_MODE  '\x02'
#define KC_DEL   '\x03'
#define KC_SPACE '\x04'
#define KC_SEND  '\x05'
#define S_SHIFT  "\x01"
#define S_MODE   "\x02"
#define S_DEL    "\x03"
#define S_SPACE  "\x04"
#define S_SEND   "\x05"

// 3 pages x 4 rows. MODE key cycles: abc -> 123 -> {} -> abc
const char* KB_PAGE[3][4] = {
  // page 0: letters (SHF makes capitals)
  { "qwertyuiop", "asdfghjkl", S_SHIFT "zxcvbnm" S_DEL,
    S_MODE "," S_SPACE "." S_SEND },
  // page 1: digits and common punctuation
  { "1234567890", "@#$%&*-+=/", "!?'\":;()" S_DEL,
    S_MODE "," S_SPACE "." S_SEND },
  // page 2: coding symbols
  { "{}[]()<>|\\", "=+-*/&%$#@", "^_~`'\":;" S_DEL,
    S_MODE "," S_SPACE "." S_SEND },
};
const char* MODE_NEXT[3] = {"123", "{}", "abc"};   // label of MODE = next page

int KB_Y = 140;   // keyboard top, set by computeLayout()
const int KB_ROW = 25;

// ============================ GLOBAL STATE ============================
Preferences prefs;
ScreenId  screen = SCR_HOME;
InTarget  inputTarget = IN_CHAT;
String    inputBuf;
// shift like a phone keyboard: 0 = off, 1 = next letter only (tap once),
// 2 = caps lock (tap twice quickly). Tapping again turns it off.
int       shiftState  = 0;
uint32_t  lastShiftTap = 0;
int       kbPage  = 0;          // 0 = abc, 1 = 123, 2 = {}
std::vector<ChatMsg> chat;

static volatile bool aiBusy = false;
static size_t aiPlaceholderIndex = 0;

// ---- small UI animations (state) ----
static bool     typingValid = false;            // the chat screen currently shows the "typing" bubble
static int      typingX = 0, typingY = 0, typingW = 0, typingH = 0;
static bool     cursorOn = true;                // blinking cursor in the input bar
static uint32_t cursorT = 0;
static Key      flashKey = {0, 0, 0, 0, 0};     // key that stays lit for a moment after a tap
static uint32_t flashT = 0;
static bool     flashActive = false;
static int      radarHead = 0;                  // sweep angle of the Wi-Fi scan radar (degrees)
static uint32_t radarT = 0;
Key       keys[48];
int       keyCount = 0;

int      brightPct = 70;                       // backlight 5..100 %
bool     themeMono = false;
int      rotIdx = 0;                              // index into ROT_VAL / ROT_LABEL
const uint8_t ROT_VAL[4]   = {1, 0, 2, 3};        // LovyanGFX rotation: landscape, 90 left, 90 right, 180
const char*   ROT_LABEL[4] = {"Landscape", "Portrait +90", "Portrait -90", "Landscape 180"};
int      SW = 320, SH = 240;                      // logical screen size, set by computeLayout()
String   cfgSSID, cfgPass;
bool     sdOK = false, wifiOK = false;
// SD viewer
String   sdPath = "/";
String   sdFileName, sdFilePath;
int      sdCount = 0, sdSel = 0, sdScroll = 0;
const int SD_MAX_ENTRIES = 64;
String   sdNames[SD_MAX_ENTRIES];
bool     sdDirs[SD_MAX_ENTRIES];
uint32_t sdSizes[SD_MAX_ENTRIES];
int      sdTotal = 0;                 // all entries in the folder (the list shows up to SD_MAX_ENTRIES)
bool     sdInFile = false, sdBinary = false;
uint32_t sdFileSize = 0, sdPageOff = 0, sdNextOff = 0;
std::vector<uint32_t> sdPageHist;
// weather app
float    wxTemp = 0, wxWind = 0;
int      wxHum = 0, wxCode = -1;
bool     wxHas = false;
static volatile bool wxFetchBusy = false;
static bool wxFetchReady = false;
static TaskHandle_t wxFetchTaskHandle = nullptr;
static float wxFetchLat = 0.0f, wxFetchLon = 0.0f;
static WxFetchResult wxFetchResult = {};
static portMUX_TYPE wxFetchMux = portMUX_INITIALIZER_UNLOCKED;                          // true when the last request worked
String   clockCityName = "";
String   clockCityCountry = "";
String   clockCityTimezone = "";
float    clockCityLat = 0.0f, clockCityLon = 0.0f;
int      clockCityOffsetSec = 0;
bool     clockCityConfigured = false;
String   wxCityName = "";
String   wxCityCountry = "";
String   wxCityTimezone = "";
float    wxCityLat = 0.0f, wxCityLon = 0.0f;
bool     wxCityConfigured = false;
String   wxStatus = "";
String   wxUpdated = "";

uint16_t C_BG, C_ACC, C_ACC2, C_FG, C_KEY, C_DIM, C_LINE, C_GOOD, C_BAD;   // C_KEY = card/surface colour
uint32_t gradTop = 0, gradBot = 0;                          // home screen background gradient

// Keep more scan results than fit on screen; the Wi-Fi list is touch-scrollable.
const int WIFI_MAX_NETWORKS = 32;
const int WIFI_LIST_TOP = 46;          // below the tab bar
int wifiRowHeight() { return SW < 280 ? 34 : 26; }
int wifiRowPitch()  { return SW < 280 ? 38 : 30; }
const int WIFI_TABS = 8;
const char* WIFI_TAB_LABEL[WIFI_TABS] = {"SCAN", "INFO", "CHANNELS", "SIGNAL", "WATCH", "PACKETS", "LAN SCAN", "PING"};
String  scanSsid[WIFI_MAX_NETWORKS];
String  scanBssid[WIFI_MAX_NETWORKS];  // persist BSSID before WiFi.scanDelete()
int     scanRssi[WIFI_MAX_NETWORKS], scanCh[WIFI_MAX_NETWORKS];
bool    scanOpen[WIFI_MAX_NETWORKS];
bool    scanWps[WIFI_MAX_NETWORKS];   // access point advertises WPS
int     scanCount = 0;
int     scanScroll = 0;
// WIFI section: tabs and tools
int     wifiTab = 0;                              // 0 SCAN, 1 INFO, 2 CHAN, 3 SIG, 4 WATCH, 5 PKT, 6 LAN
// Channel Packet Monitor: state lives in nx_pktmon.h

const int RSSI_HIST_N = 60;                       // about 2 minutes at one sample every 2 s
int     rssiHist[RSSI_HIST_N];
int     rssiHistCount = 0, rssiHistHead = 0;
uint32_t rssiLastSample = 0;
const int WATCH_MAX = 32;
String  watchBssid[WATCH_MAX], watchSsid[WATCH_MAX];
int     watchCount = 0;
int     watchReplaceIndex = 0;          // circular replacement when WATCH table is full
bool    watchReady = false;                       // the first scan only learns, it does not alert
String  watchAlert[4];                            // newest first
int     watchAlertCount = 0;
uint32_t wifiForgetArmedAt = 0;
String  wifiToolMsg = "";
// Wi-Fi scan runs in a worker task so the UI radar can keep animating while the
// driver performs its reliable synchronous scan. Only the main loop touches the display.
volatile WifiScanState wifiScanState = WSCAN_IDLE;
uint32_t wifiScanStart = 0, wifiScanDoneAt = 0;
static TaskHandle_t wifiScanTaskHandle = nullptr;
static volatile bool wifiScanFinalizePending = false;
bool     wifiConnecting = false;
uint32_t wifiConnectStart = 0, wifiRetryAt = 0;
uint32_t wifiBackoffMs = 5000;
String  pendingSsid;                           // network picked on the Wi-Fi screen
bool    clockEdit = false;                     // clock app: editing mode
int     clkY = 2026, clkM = 1, clkD = 1, clkH = 0, clkMin = 0;
int      tzHours = 0;                           // UTC offset of the local clock, set in the clock app
int      clockView = 0;                         // 0 = local time, 1 = world list

// ============================ COLOR & THEME ============================
static uint16_t c565(uint32_t c) {
  return lcd.color565((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

// linear blend: t = 0 gives a, t = 255 gives b
static uint32_t mixC(uint32_t a, uint32_t b, int t) {
  int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
  int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
  int r = ar + (br - ar) * t / 255;
  int g = ag + (bg - ag) * t / 255;
  int bl = ab + (bb - ab) * t / 255;
  return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

// perceived brightness 0..255
static uint32_t luma(uint32_t c) {
  return (((c >> 16) & 0xFF) * 30 + ((c >> 8) & 0xFF) * 59 + (c & 0xFF) * 11) / 100;
}

// ---- smooth drawing helpers ----
// The home-screen gradient is looked up per screen row instead of being calculated for every row of every frame.
static uint16_t gradLut[360];
static int gradLutRows = 0;

void buildGradLut() {
  gradLutRows = (SH < 360) ? SH : 360;
  for (int y = 0; y < gradLutRows; y++)
    gradLut[y] = c565(mixC(gradTop, gradBot, y * 255 / (SH > 1 ? SH - 1 : 1)));
}

static inline uint16_t gradAt(int y) {
  if (gradLutRows == 0) return C_BG;
  if (y < 0) y = 0;
  if (y >= gradLutRows) y = gradLutRows - 1;
  return gradLut[y];
}

// Fill rows y0..y1-1 of columns x..x+w-1 with the background gradient. Neighbouring rows that share
// one colour (most of them, the gradient is subtle) are merged into a single fill.
static void fillGrad(int x, int y0, int y1, int w) {
  if (y0 < 0) y0 = 0;
  if (y1 > SH) y1 = SH;
  int y = y0;
  while (y < y1) {
    uint16_t c = gradAt(y);
    int e = y + 1;
    while (e < y1 && gradAt(e) == c) e++;
    tft.fillRect(x, y, w, e - y, c);
    y = e;
  }
}

// ease-out curve on 0..1000 (integer maths): fast start, soft landing
static int easeOut(int x) {
  int u = 1000 - x;
  return 1000 - (u * u / 1000) * u / 1000;
}

void applyTheme() {
  refreshThemePalette();
  const Theme& th = ACTIVE_THEME;
  themeMono = th.mono;
  uint32_t bg   = th.bg;
  uint32_t surf = th.surf;
  uint32_t line = th.line;
  uint32_t acc  = th.acc;
  uint32_t acc2 = th.acc2;
  uint32_t txt  = th.txt;
  uint32_t dim  = th.dim;

  C_BG   = c565(bg);
  C_KEY  = c565(surf);
  C_LINE = c565(line);
  C_ACC  = c565(acc);
  C_ACC2 = c565(acc2);
  C_FG   = c565(txt);
  C_DIM  = c565(dim);
  C_GOOD = C_FG;            // status "ok": full ink
  C_BAD  = C_DIM;           // status "missing": grey ink

  gradTop = bg;
  gradBot = mixC(bg, surf, 90);                    // subtle depth towards the bottom
  buildGradLut();
}

void led(bool r, bool g, bool b) {
  // RGB status LED is not connected in this ESP32-S3 wiring configuration.
}

// ============================ TOUCH (LovyanGFX native XPT2046) ============================
// XPT2046 raw bounds are configured in LGFX above. LovyanGFX applies the panel's
// current rotation inside getTouch(); do NOT rotate these coordinates a second time.
// One sample is acquired per loop and cached so touchPressed()/touchXY() cannot
// accidentally read two different points for the same tap.
static lgfx::touch_point_t nexusTouchPoint;
static bool nexusTouchValid = false;
static bool nexusTouchFilterValid = false;
static int nexusTouchFilteredX = 0;
static int nexusTouchFilteredY = 0;
static int nexusTouchRotation = -1;

// Saved affine correction for the active XPT2046/display orientation.
// The correction is applied after LovyanGFX maps the controller coordinates.
static bool touchCalibrationValid = false;
static float touchCalX[3] = {1.0f, 0.0f, 0.0f};
static float touchCalY[3] = {0.0f, 1.0f, 0.0f};

// Call after changing display rotation. This prevents old filtered coordinates
// from the previous orientation contaminating the first touch in the new one.
void touchResetFilter() {
  nexusTouchValid = false;
  nexusTouchFilterValid = false;
  nexusTouchRotation = (int)lcd.getRotation();
}

bool touchPressed() {
  lgfx::touch_point_t sample;
  bool pressed = (lcd.getTouch(&sample, 1) > 0);

  const int rotation = (int)lcd.getRotation();
  if (rotation != nexusTouchRotation) {
    nexusTouchFilterValid = false;
    nexusTouchRotation = rotation;
  }

  if (!pressed) {
    nexusTouchValid = false;
    nexusTouchFilterValid = false;  // next touch-down starts without stale lag
    return false;
  }

  // Clamp against the actual active display geometry, not a hard-coded
  // 320x240 frame. LovyanGFX has already transformed the point for rotation.
  const int maxX = max(1, (int)lcd.width()) - 1;
  const int maxY = max(1, (int)lcd.height()) - 1;
  const int x = constrain((int)sample.x, 0, maxX);
  const int y = constrain((int)sample.y, 0, maxY);

  if (!nexusTouchFilterValid) {
    nexusTouchFilteredX = x;
    nexusTouchFilteredY = y;
    nexusTouchFilterValid = true;
  } else {
    // Light adaptive low-pass filtering: suppress ADC jitter, but allow fast
    // finger movement to pass immediately instead of creating a long drag lag.
    const int dx = x - nexusTouchFilteredX;
    const int dy = y - nexusTouchFilteredY;
    if (abs(dx) > 36 || abs(dy) > 36) {
      nexusTouchFilteredX = x;
      nexusTouchFilteredY = y;
    } else {
      nexusTouchFilteredX += (dx * 3) / 5;
      nexusTouchFilteredY += (dy * 3) / 5;
    }
  }

  nexusTouchPoint.x = (uint16_t)nexusTouchFilteredX;
  nexusTouchPoint.y = (uint16_t)nexusTouchFilteredY;
  nexusTouchValid = true;
  return true;
}

void touchXY(int& sx, int& sy) {
  if (!nexusTouchValid) {
    sx = sy = 0;
    return;
  }

  // Correct the coordinates using the four-point affine calibration.
  const float px = (float)nexusTouchPoint.x;
  const float py = (float)nexusTouchPoint.y;
  const float cx = touchCalibrationValid ? touchCalX[0] * px + touchCalX[1] * py + touchCalX[2] : px;
  const float cy = touchCalibrationValid ? touchCalY[0] * px + touchCalY[1] * py + touchCalY[2] : py;
  sx = constrain((int)lroundf(cx), 0, (int)lcd.width() - 1);
  sy = constrain((int)lroundf(cy), 0, (int)lcd.height() - 1);
}

// Solve a 3x3 linear system with Gaussian elimination.
static bool touchSolve3(float a[3][4], float out[3]) {
  for (int col = 0; col < 3; ++col) {
    int pivot = col;
    for (int r = col + 1; r < 3; ++r)
      if (fabsf(a[r][col]) > fabsf(a[pivot][col])) pivot = r;
    if (fabsf(a[pivot][col]) < 0.0001f) return false;
    if (pivot != col) for (int c = col; c < 4; ++c) {
      float t = a[col][c]; a[col][c] = a[pivot][c]; a[pivot][c] = t;
    }
    const float div = a[col][col];
    for (int c = col; c < 4; ++c) a[col][c] /= div;
    for (int r = 0; r < 3; ++r) if (r != col) {
      const float factor = a[r][col];
      for (int c = col; c < 4; ++c) a[r][c] -= factor * a[col][c];
    }
  }
  for (int i = 0; i < 3; ++i) out[i] = a[i][3];
  return true;
}

static bool touchFitAffine(const int rawX[4], const int rawY[4],
                           const int dstX[4], const int dstY[4]) {
  float normal[3][3] = {};
  float bx[3] = {}, by[3] = {};
  for (int i = 0; i < 4; ++i) {
    const float v[3] = {(float)rawX[i], (float)rawY[i], 1.0f};
    for (int r = 0; r < 3; ++r) {
      bx[r] += v[r] * (float)dstX[i];
      by[r] += v[r] * (float)dstY[i];
      for (int c = 0; c < 3; ++c) normal[r][c] += v[r] * v[c];
    }
  }
  float ax[3][4], ay[3][4];
  for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) {
    ax[r][c] = normal[r][c]; ay[r][c] = normal[r][c];
  }
  for (int r = 0; r < 3; ++r) { ax[r][3] = bx[r]; ay[r][3] = by[r]; }
  float outX[3], outY[3];
  if (!touchSolve3(ax, outX) || !touchSolve3(ay, outY)) return false;
  for (int i = 0; i < 3; ++i) { touchCalX[i] = outX[i]; touchCalY[i] = outY[i]; }
  return true;
}

static void touchDrawTarget(int x, int y, int index, int total) {
  const uint16_t orange = 0xFD20;
  lcd.fillScreen(0x0000);
  lcd.setTextColor(0xFFFF, 0x0000);
  lcd.setTextSize(1);
  lcd.drawString("NEXUS / TOUCH SETUP", 12, 12);
  lcd.setTextColor(0x7BEF, 0x0000);
  lcd.drawString("Touch the center of each target", 12, 30);
  char step[24]; snprintf(step, sizeof(step), "POINT %d / %d", index, total);
  lcd.setTextColor(orange, 0x0000);
  lcd.drawString(step, 12, 46);
  lcd.drawCircle(x, y, 15, orange);
  lcd.drawCircle(x, y, 8, orange);
  lcd.drawFastHLine(x - 21, y, 42, orange);
  lcd.drawFastVLine(x, y - 21, 42, orange);
  lcd.fillCircle(x, y, 2, 0xFFFF);
}

static bool touchCapturePoint(int& outX, int& outY) {
  lgfx::touch_point_t point;
  // Ignore any finger still resting on the previous target.
  while (lcd.getTouch(&point, 1) > 0) delay(10);
  uint32_t started = millis();
  while (lcd.getTouch(&point, 1) <= 0) {
    delay(8);
    if (millis() - started > 120000UL) return false;
  }
  int32_t sumX = 0, sumY = 0;
  int samples = 0;
  uint32_t sampleStart = millis();
  while (samples < 18 && millis() - sampleStart < 500) {
    if (lcd.getTouch(&point, 1) > 0) {
      sumX += point.x; sumY += point.y; ++samples;
    }
    delay(12);
  }
  while (lcd.getTouch(&point, 1) > 0) delay(10);
  if (samples < 5) return false;
  outX = (int)(sumX / samples);
  outY = (int)(sumY / samples);
  return true;
}

void runTouchCalibration() {
  const int w = lcd.width(), h = lcd.height();
  const int insetX = max(22, w / 12);
  const int insetY = max(22, h / 12);
  const int targetX[4] = {insetX, w - 1 - insetX, w - 1 - insetX, insetX};
  const int targetY[4] = {insetY, insetY, h - 1 - insetY, h - 1 - insetY};
  int measuredX[4], measuredY[4];

  // Calibration is only shown when no valid saved calibration exists.
  lcd.setBrightness(180);
  for (int i = 0; i < 4; ++i) {
    touchDrawTarget(targetX[i], targetY[i], i + 1, 4);
    while (!touchCapturePoint(measuredX[i], measuredY[i])) {
      lcd.setTextColor(0xF800, 0x0000);
      lcd.drawString("Touch not detected. Try again.", 12, h - 22);
    }
    delay(120);
  }

  if (touchFitAffine(measuredX, measuredY, targetX, targetY)) {
    touchCalibrationValid = true;
    const uint8_t r = (uint8_t)(rotIdx & 0x03);
    char validKey[8];
    snprintf(validKey, sizeof(validKey), "c%uok", r);
    prefs.putBool(validKey, true);
    for (int i = 0; i < 3; ++i) {
      char kx[8], ky[8];
      snprintf(kx, sizeof(kx), "c%ux%d", r, i);
      snprintf(ky, sizeof(ky), "c%uy%d", r, i);
      prefs.putFloat(kx, touchCalX[i]);
      prefs.putFloat(ky, touchCalY[i]);
    }
    lcd.fillScreen(0x0000);
    lcd.setTextColor(0x07E0, 0x0000);
    lcd.drawString("TOUCH CALIBRATION SAVED", 12, h / 2 - 8);
    delay(650);
  } else {
    touchCalibrationValid = false;
    prefs.putBool("tcal_ok", false);
    lcd.fillScreen(0x0000);
    lcd.setTextColor(0xF800, 0x0000);
    lcd.drawString("CALIBRATION FAILED", 12, h / 2 - 8);
    delay(900);
  }
  touchResetFilter();
  lcd.setBrightness(0); // normal boot animation controls the backlight from here
}

// Load calibration belonging only to the currently selected display rotation.
// Each orientation has its own coefficients because XPT2046 mapping changes
// when LovyanGFX rotates the display.
void loadTouchCalibrationForRotation() {
  const uint8_t r = (uint8_t)(rotIdx & 0x03);
  char validKey[8];
  snprintf(validKey, sizeof(validKey), "c%uok", r);
  touchCalibrationValid = prefs.getBool(validKey, false);

  for (int i = 0; i < 3; ++i) {
    char kx[8], ky[8];
    snprintf(kx, sizeof(kx), "c%ux%d", r, i);
    snprintf(ky, sizeof(ky), "c%uy%d", r, i);
    touchCalX[i] = prefs.getFloat(kx, (i == 0) ? 1.0f : 0.0f);
    touchCalY[i] = prefs.getFloat(ky, (i == 1) ? 1.0f : 0.0f);
  }
  touchResetFilter();
}

// ============================ TEXT HELPERS ============================
void toAscii(String& s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = s[i];
    if (c >= 32 && c < 127)            o += (char)c;
    else if (c == '\n' || c == '\r' || c == '\t') o += ' ';
    else if (c >= 128)                 o += '?';
  }
  s = o;
}

void centerText(const String& s, int cx, int cy, uint16_t fg, uint16_t bg) {
  tft.setTextColor(fg, bg);
  int w = tft.textWidth(s.c_str());
  int h = tft.fontHeight();
  tft.drawString(s.c_str(), cx - w / 2, cy - h / 2);
}

// small Wi-Fi signal icon for the home header: 4 bars, filled by signal strength
void drawWifiBars(int x, int baseY) {
  int lvl = 0;
  if (WiFi.status() == WL_CONNECTED) lvl = constrain((int)map(WiFi.RSSI(), -90, -50, 1, 4), 1, 4);
  for (int b = 0; b < 4; b++) {
    int h = 3 + b * 2;
    tft.fillRect(x + b * 5, baseY - h, 3, h, (b < lvl) ? C_ACC : C_LINE);
  }
}

// lighten a 16-bit colour towards white by k/255 (for highlights and rings)
uint16_t lightenC(uint16_t c, int k) {
  int r = ((c >> 11) & 31) * 255 / 31;
  int g = ((c >> 5) & 63) * 255 / 63;
  int b = (c & 31) * 255 / 31;
  r += (255 - r) * k / 255;
  g += (255 - g) * k / 255;
  b += (255 - b) * k / 255;
  return c565(((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
}

// The one button style used by every screen (same look as a keyboard key).
void uiButton(int x, int y, int w, int h, const char* label, bool active) {
  const uint16_t bg = active ? C_ACC : C_KEY;
  const uint16_t fg = active ? C_BG : C_FG;
  tft.fillRect(x, y, w, h, bg);
  if (!active) tft.drawRect(x, y, w, h, C_LINE);
  tft.setFont(&lgfx::fonts::Font2);
  if (h < 16 || tft.textWidth(label) > w - 4) tft.setFont(&lgfx::fonts::Font0);
  centerText(String(label), x + w / 2, y + h / 2, fg, bg);
}

// ---- scrollable tab strip: full names, drag sideways, tap to select
static struct { int screenId = -1, y = 0, n = 0, active = -1, scroll = 0, total = 0, x[10], w[10]; } tabs_;
static bool tabsDrag_ = false, tabsMoved_ = false;
static int  tabsX0_ = 0, tabsY0_ = 0, tabsScroll0_ = 0;
static const int TAB_H = 18;

void tabsDraw(const char* const* labels, int n, int active, int y) {
  tft.setFont(&lgfx::fonts::Font2);
  const int view = SW - 8;
  int total = 0;
  for (int i = 0; i < n; i++) { tabs_.w[i] = tft.textWidth(labels[i]) + 14; total += tabs_.w[i] + 3; }
  if (total < view) {                                    // room to spare: fill the width
    const int extra = (view - total) / n;
    for (int i = 0; i < n; i++) tabs_.w[i] += extra;
    total += extra * n;
  }
  for (int i = 0, x = 0; i < n; i++) { tabs_.x[i] = x; x += tabs_.w[i] + 3; }
  if (tabs_.screenId != (int)screen || tabs_.n != n || tabs_.active != active)     // bring the selection into view
    tabs_.scroll = tabs_.x[active] - (view - tabs_.w[active]) / 2;
  tabs_.screenId = (int)screen; tabs_.y = y; tabs_.n = n; tabs_.active = active; tabs_.total = total;
  tabs_.scroll = constrain(tabs_.scroll, 0, max(0, total - 3 - view));
  tft.fillRect(0, y, SW, TAB_H, C_BG);
  tft.setClipRect(4, y, view, TAB_H);
  for (int i = 0; i < n; i++) {
    const int x = 4 + tabs_.x[i] - tabs_.scroll;
    if (x < SW && x + tabs_.w[i] > 0) uiButton(x, y, tabs_.w[i], TAB_H, labels[i], i == active);
  }
  tft.clearClipRect();
  if (tabs_.scroll > 0) tft.fillTriangle(0, y + TAB_H / 2, 3, y + 4, 3, y + TAB_H - 4, C_FG);
  if (tabs_.scroll < total - 3 - view) tft.fillTriangle(SW - 1, y + TAB_H / 2, SW - 4, y + 4, SW - 4, y + TAB_H - 4, C_FG);
}

int tabsHit(int x, int y) {
  if (tabs_.screenId != (int)screen || y < tabs_.y || y >= tabs_.y + TAB_H + 4) return -1;
  for (int i = 0; i < tabs_.n; i++) {
    const int left = 4 + tabs_.x[i] - tabs_.scroll;
    if (x >= left && x < left + tabs_.w[i] + 3) return i;
  }
  return -1;
}

static bool tabsTouchDown(int x, int y) {                // only a strip that can scroll waits for the release
  if (tabs_.screenId != (int)screen || tabs_.total - 3 <= SW - 8) return false;
  if (y < tabs_.y || y >= tabs_.y + TAB_H + 4) return false;
  tabsDrag_ = true; tabsMoved_ = false; tabsX0_ = x; tabsY0_ = y; tabsScroll0_ = tabs_.scroll;
  return true;
}
static void tabsTouchMove(int x) {
  if (abs(x - tabsX0_) > 8) tabsMoved_ = true;
  if (!tabsMoved_) return;
  const int next = constrain(tabsScroll0_ - (x - tabsX0_), 0, max(0, tabs_.total - 3 - (SW - 8)));
  if (next != tabs_.scroll) { tabs_.scroll = next; redraw(); }
}
static void tabsTouchUp() {
  tabsDrag_ = false;
  if (!tabsMoved_) onTap(tabsX0_, tabsY0_);
}

void drawHeader(const String& title, const String& right) {
  // Pwnagotchi style: plain paper bar, the title as a lowercase prompt ("wifi>"), a hard rule under it
  tft.fillRect(0, 0, SW, 20, C_BG);
  tft.fillRect(0, 20, SW, 1, C_ACC);

  // on every sub-screen: an inverted "< BACK" tab on the left (header tap does the same)
  int tx = 6;
  if (screen != SCR_HOME) {
    tft.fillRect(4, 2, 46, 16, C_ACC);
    tft.setFont(&lgfx::fonts::Font0);
    tft.setTextColor(C_BG, C_ACC);
    tft.drawString("< BACK", 10, 6);
    tx = 56;
  }

  // right-hand text first, so the title can be shortened to fit before it
  tft.setFont(&lgfx::fonts::Font2);
  String r = right;
  int rw = r.length() ? tft.textWidth(r.c_str()) : 0;
  if (r.length()) {
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString(r.c_str(), SW - 6 - rw, 2);
  }

  String t = title;
  t.toLowerCase();
  int maxw = SW - tx - rw - 22;
  while (t.length() > 1 && tft.textWidth(t.c_str()) > maxw) t.remove(t.length() - 1);
  t += ">";
  tft.setTextColor(C_ACC, C_BG);
  tft.drawString(t.c_str(), tx, 2);
}

void wrapInto(const String& text, bool user, int maxW, std::vector<Line>& out) {
  String cur;
  int pos = 0, len = text.length();
  while (pos <= len) {
    int sp = text.indexOf(' ', pos);
    if (sp < 0) sp = len;
    String word = text.substring(pos, sp);
    pos = sp + 1;
    String test = cur.length() ? cur + " " + word : word;
    if (tft.textWidth(test.c_str()) <= maxW) { cur = test; continue; }
    if (cur.length()) out.push_back({cur, user});
    cur = word;
    while (cur.length() > 1 && tft.textWidth(cur.c_str()) > maxW) {   // hard-split long words
      int n = cur.length() - 1;
      while (n > 1 && tft.textWidth(cur.substring(0, n).c_str()) > maxW) n--;
      out.push_back({cur.substring(0, n), user});
      cur = cur.substring(n);
    }
  }
  if (cur.length()) out.push_back({cur, user});
}

// ============================ KEYBOARD ============================
float unitsFor(char c) {
  if (c == KC_SHIFT) return 1.55f;
  if (c == KC_DEL)   return 1.55f;
  if (c == KC_MODE)  return 1.75f;
  if (c == KC_SPACE) return 4.5f;
  if (c == KC_SEND)  return 2.15f;
  return 1.0f;
}

void buildKeyboard() {
  keyCount = 0;
  const char** rows = KB_PAGE[kbPage];
  for (int r = 0; r < 4; r++) {
    const char* s = rows[r];
    int n = strlen(s);
    float total = 0;
    for (int i = 0; i < n; i++) total += unitsFor(s[i]);
    float x = 0;
    for (int i = 0; i < n; i++) {
      float w = unitsFor(s[i]) * (float)SW / total;
      int xi = (int)x;
      int wi = (i == n - 1) ? SW - xi : (int)(x + w) - xi;
      keys[keyCount++] = {xi, KB_Y + r * KB_ROW, wi, KB_ROW, s[i]};
      x += w;
    }
  }
}

String keyLabel(char c) {
  switch (c) {
    case KC_SHIFT: return (shiftState == 2) ? "CAPS" : "SHIFT";
    case KC_DEL:   return "DEL";
    case KC_MODE:  return MODE_NEXT[kbPage];
    case KC_SPACE: return "space";
    case KC_SEND:
      if (screen == SCR_LOCK) return "OK";
      if (screen == SCR_HID || (screen == SCR_INPUT && inputTarget == IN_HID_SCRIPT)) return "ENTER";
      return (screen == SCR_CHAT) ? "SEND" : "SAVE";
  }
  if (shiftState != 0 && c >= 'a' && c <= 'z') return String((char)(c - 32));
  return String(c);
}

void drawKey(const Key& k) {
  uint16_t bg = C_KEY;
  if (k.code == KC_SEND) bg = C_ACC;
  else if (k.code == KC_MODE || k.code == KC_DEL) bg = C_LINE;
  else if (k.code == KC_SHIFT && shiftState == 1) bg = C_ACC;
  else if (k.code == KC_SHIFT && shiftState == 2) bg = C_ACC2;

  uint16_t fg = (bg == C_ACC || bg == C_ACC2) ? C_BG : C_FG;
  int radius = min(6, max(3, k.h / 4));
  // Slightly raised phone-style key with a narrow gutter between neighbors.
  sqFill(k.x + 1, k.y + 2, k.w - 2, k.h - 3, radius, bg);
  if (bg == C_KEY || bg == C_LINE) {
    sqFrame(k.x + 1, k.y + 2, k.w - 2, k.h - 3, radius, C_LINE);
  }
  centerText(keyLabel(k.code), k.x + k.w / 2, k.y + k.h / 2, fg, bg);
}

void drawKeyboard() {
  tft.fillRect(0, KB_Y, SW, SH - KB_Y, C_BG);
  tft.setFont(&lgfx::fonts::Font2);
  for (int i = 0; i < keyCount; i++) drawKey(keys[i]);
}

int hitKey(int x, int y) {
  for (int i = 0; i < keyCount; i++) {
    if (x >= keys[i].x && x < keys[i].x + keys[i].w &&
        y >= keys[i].y && y < keys[i].y + keys[i].h) return i;
  }
  return -1;
}

// light a key up the moment it is tapped; animTick() puts it back a moment later
void flashKeyDown(const Key& k) {
  bool lit = (k.code == KC_SEND) || (k.code == KC_SHIFT && shiftState == 1);   // these are already accent coloured
  uint16_t bg = lit ? C_ACC2 : C_ACC;
  int radius = min(6, max(3, k.h / 4));
  tft.setFont(&lgfx::fonts::Font2);
  sqFill(k.x + 1, k.y + 2, k.w - 2, k.h - 3, radius, bg);
  centerText(keyLabel(k.code), k.x + k.w / 2, k.y + k.h / 2, C_BG, bg);
  flashKey = k;
  flashT = millis();
  flashActive = true;
}

// ---- colour blend in RGB565: k = 0 gives a, k = 255 gives b ----
static uint16_t blend565(uint16_t a, uint16_t b, int k) {
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  int r = ar + ((br - ar) * k) / 255;
  int g = ag + ((bg - ag) * k) / 255;
  int l = ab + ((bb - ab) * k) / 255;
  return (uint16_t)((r << 11) | (g << 5) | l);
}

// Caret brightness 0..255: fully solid for 600 ms after every key press, then a slow soft pulse.
static int caretLevel() {
  uint32_t el = millis() - cursorT;
  if (el < 600) return 255;
  uint32_t p = (el - 600) % 1400;
  uint32_t tri = p < 700 ? p : 1400 - p;
  return 255 - (int)((tri * 190UL) / 700UL);
}

// the part of the text that fits in the input bar (the caret is drawn separately)
static String inputShown() {
  tft.setFont(&lgfx::fonts::Font2);
  String shown = inputBuf;
  while (shown.length() > 0 && tft.textWidth(shown.c_str()) > SW - 30) shown = shown.substring(1);
  return shown;
}

static int caretX = 10, caretY = 0;

// draws only the caret cell (no screen transfer)
void drawInputCursor() {
  caretY = KB_Y - 22;
  String shown = inputShown();
  caretX = 10 + tft.textWidth(shown.c_str()) + 1;
  if (caretX > SW - 10) caretX = SW - 10;
  tft.fillRect(caretX, caretY + 3, 3, 14, C_KEY);
  tft.fillRect(caretX, caretY + 3, 2, 14, blend565(C_KEY, C_ACC, caretLevel()));
}

void drawInputBar() {
  int y = KB_Y - 22;
  tft.fillRect(0, y - 2, SW, 24, C_BG);
  sqFill(3, y, SW - 6, 20, 6, C_KEY);
  sqFrame(3, y, SW - 6, 20, 6, C_ACC);
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_FG, C_KEY);
  String shown = inputShown();
  tft.drawString(shown.c_str(), 10, y + 2);
  drawInputCursor();
}

size_t inputMax() {
  if (inputTarget == IN_CHAT)   return 512;   // same limit as CHAT_MAX_MESSAGE_BYTES
  if (inputTarget == IN_WIFIPASS) return 63;
  if (inputTarget == IN_CLOCKCITY || inputTarget == IN_WXCITY) return 80;
  if (inputTarget == IN_HID_SCRIPT) return 4096;
  if (inputTarget == IN_TOTP) return 90;
  return 64;
}

void submitInput();

void onKey(char c) {
  int  wasShift = shiftState;
  bool layoutChanged = false;

  if (c == KC_SHIFT) {
    uint32_t now = millis();
    if (shiftState == 0) {
      shiftState = 1;                                  // next letter capital
    } else if (shiftState == 1 && now - lastShiftTap < 400) {
      shiftState = 2;                                  // double tap = caps lock
    } else {
      shiftState = 0;                                  // tap again = off
    }
    lastShiftTap = now;
    layoutChanged = true;
  } else if (c == KC_MODE) {
    kbPage = (kbPage + 1) % 3;
    buildKeyboard();
    layoutChanged = true;
  } else if (c == KC_DEL) {
    if (inputBuf.length()) inputBuf.remove(inputBuf.length() - 1);
  } else if (c == KC_SPACE) {
    if (inputBuf.length() < inputMax()) inputBuf += ' ';
  } else if (c == KC_SEND) {
    if (inputTarget == IN_HID_SCRIPT) {
      if (inputBuf.length() < inputMax()) inputBuf += '\n';
    } else {
      submitInput();
      return;
    }
  } else if (inputBuf.length() < inputMax()) {
    bool upper = (shiftState != 0) && c >= 'a' && c <= 'z';
    inputBuf += upper ? (char)(c - 32) : c;
    if (shiftState == 1) shiftState = 0;               // one-shot used up, caps lock stays
  }

  if (shiftState != wasShift) layoutChanged = true;

  // Only redraw what changed. Typing refreshes just the input bar, so the
  // screen does not blink. The keyboard is redrawn only when a toggle changes its look.
  if (layoutChanged) drawKeyboard();
  cursorOn = true;                                     // the cursor stays solid while typing
  cursorT = millis();
  drawInputBar();
}

// ============================ DRAWING: SCREENS ============================
// ---- home list geometry: full-width vertical list ----
int  listX() { return 6; }
int  listW() { return SW - 26; }   // room on the right for the scrollbar
int  listTop() { return 26; }
int  visibleRows() { return (SH - 34) / ROW_PITCH; }

// ---- NEXUS ICON SYSTEM v2: consistent optical weight, silhouettes and negative space ----
// All glyphs are vector primitives: no bitmaps, extra fonts, or heap allocations.
// The 24 px visual core is designed for the 30 px home-list icon plate.
void fatLine(int x0, int y0, int x1, int y1, uint16_t c) {
  tft.drawLine(x0, y0, x1, y1, c);
  tft.drawLine(x0 + 1, y0, x1 + 1, y1, c);
  tft.drawLine(x0, y0 + 1, x1, y1 + 1, c);
}

// Arc around (cx, cy), 0 degrees = up, clockwise.
void arcSeg(int cx, int cy, int r, int a0, int a1, uint16_t c) {
  int px = 0, py = 0;
  bool first = true;
  for (int a = a0; a <= a1; a += 3) {
    float rad = a * 0.0174533f;
    int x = cx + (int)(r * sinf(rad));
    int y = cy - (int)(r * cosf(rad));
    if (!first) fatLine(px, py, x, y, c);
    px = x; py = y; first = false;
  }
}

// ---- PIXEL ICON SET (Pwnagotchi skin) ----
// 12x12 one-bit glyphs, one uint16_t per row (bit 11 = left-most pixel), drawn at 2x so a glyph is 24 px.
// Single ink colour only, like the e-ink screen of a Pwnagotchi.
static const uint16_t PW_I_ROBOT[12]   = {0x0F0, 0x060, 0x7FE, 0x801, 0xB0D, 0xB0D, 0x801, 0xAF5, 0x801, 0x7FE, 0x204, 0x70E};
static const uint16_t PW_I_WIFI[12]    = {0x3FC, 0x606, 0xC03, 0x000, 0x1F8, 0x30C, 0x000, 0x0F0, 0x198, 0x000, 0x060, 0x060};
static const uint16_t PW_I_CLOCK[12]   = {0x1F8, 0x606, 0x462, 0x861, 0x861, 0x861, 0x87D, 0x801, 0x402, 0x606, 0x1F8, 0x000};
static const uint16_t PW_I_WEATHER[12] = {0x000, 0x0E0, 0x1F6, 0x7FD, 0xFFF, 0xFFF, 0xFFF, 0x7FE, 0x000, 0x248, 0x490, 0x000};
static const uint16_t PW_I_SD[12]      = {0x7F0, 0x558, 0x554, 0x552, 0x401, 0x401, 0x4F9, 0x489, 0x4F9, 0x401, 0x7FF, 0x000};
static const uint16_t PW_I_GEAR[12]    = {0x060, 0x264, 0x79E, 0x3FC, 0x70E, 0xE07, 0xE07, 0x70E, 0x3FC, 0x79E, 0x264, 0x060};
static const uint16_t PW_I_INFO[12]    = {0x1F8, 0x606, 0x462, 0x861, 0x801, 0x8F1, 0x861, 0x861, 0x861, 0x4F2, 0x606, 0x1F8};

// draw a 12x12 glyph centred on (cx, cy); horizontal runs are merged into single rectangles
static const uint16_t PW_I_BLE[12]     = {0x060, 0x070, 0x068, 0x464, 0x268, 0x170, 0x170, 0x268, 0x464, 0x068, 0x070, 0x060};
static const uint16_t PW_I_PWN[12]     = {0x3FC, 0x402, 0x801, 0x999, 0x999, 0x801, 0x801, 0xA05, 0x9F9, 0x402, 0x3FC, 0x000};
static void pwBitmap(const uint16_t* rows, int cx, int cy, int scale, uint16_t c) {
  const int x0 = cx - 6 * scale, y0 = cy - 6 * scale;
  for (int r = 0; r < 12; r++) {
    int b = 0;
    while (b < 12) {
      if (!(rows[r] & (1 << (11 - b)))) { b++; continue; }
      int e = b;
      while (e < 12 && (rows[r] & (1 << (11 - e)))) e++;
      tft.fillRect(x0 + b * scale, y0 + r * scale, (e - b) * scale, scale, c);
      b = e;
    }
  }
}

// Pwnagotchi-style text: the 6x8 bitmap font scaled up, drawn twice (1 px apart) for a bold weight.
// The background stays transparent. The text size is always put back to 1 afterwards.
static void pwText(const char* s, int x, int y, uint16_t fg, int size, bool bold) {
  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextSize(size);
  tft.setTextColor(fg);
  tft.drawString(s, x, y);
  if (bold) tft.drawString(s, x + 1, y);
  tft.setTextSize(1);
}

static int pwTextW(const char* s, int size) { return (int)strlen(s) * 6 * size; }

// App icons: the pixel glyphs above, one ink colour (the second colour argument is not needed any more)
void iconRobot(int cx, int cy, uint16_t c, uint16_t bg)   { (void)bg; pwBitmap(PW_I_ROBOT, cx, cy, 2, c); }
void iconWifi(int cx, int cy, uint16_t c)                 { pwBitmap(PW_I_WIFI, cx, cy, 2, c); }
void iconClock(int cx, int cy, uint16_t c)                { pwBitmap(PW_I_CLOCK, cx, cy, 2, c); }
void iconGear(int cx, int cy, uint16_t c, uint16_t bg)    { (void)bg; pwBitmap(PW_I_GEAR, cx, cy, 2, c); }
void iconInfo(int cx, int cy, uint16_t c, uint16_t bg)    { (void)bg; pwBitmap(PW_I_INFO, cx, cy, 2, c); }

// ---- weather icons (drawn with primitives) ----
// cloud made of circles; k = size factor (1 = app icon, 2 = large)
void wxCloud(int cx, int cy, int k, uint16_t c) {
  tft.fillCircle(cx - 5 * k, cy + 2 * k, 4 * k, c);
  tft.fillCircle(cx, cy - 1 * k, 5 * k, c);
  tft.fillCircle(cx + 5 * k, cy + 2 * k, 4 * k, c);
  tft.fillRect(cx - 5 * k, cy + 2 * k, 10 * k, 4 * k, c);
}

// condition icon for a WMO weather code
void wxIcon(int code, int cx, int cy, int k, uint16_t c) {
  if (code == 0) {                                          // clear: sun with rays
    tft.fillCircle(cx, cy, 6 * k, c);
    for (int a = 0; a < 8; a++) {
      float r = a * 45 * 0.0174533f;
      tft.drawLine(cx + (int)(8 * k * sinf(r)), cy - (int)(8 * k * cosf(r)),
                   cx + (int)(11 * k * sinf(r)), cy - (int)(11 * k * cosf(r)), c);
    }
    return;
  }
  if (code >= 1 && code <= 3) {                             // partly cloudy
    tft.fillCircle(cx - 4 * k, cy - 4 * k, 4 * k, c);
    wxCloud(cx + 2 * k, cy + 2 * k, k, c);
    return;
  }
  if (code == 45 || code == 48) {                           // fog
    wxCloud(cx, cy - 3 * k, k, c);
    for (int i = 0; i < 3; i++) tft.drawFastHLine(cx - 9 * k, cy + 7 * k + i * 3 * k, 18 * k, c);
    return;
  }
  wxCloud(cx, cy - 2 * k, k, c);
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) {          // rain
    for (int i = 0; i < 3; i++)
      tft.drawLine(cx - 6 * k + i * 6 * k, cy + 8 * k, cx - 8 * k + i * 6 * k, cy + 13 * k, c);
  } else if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) {  // snow
    for (int i = 0; i < 3; i++) tft.fillCircle(cx - 6 * k + i * 6 * k, cy + 11 * k, k + 1, c);
  } else if (code >= 95) {                                                 // thunderstorm
    tft.drawLine(cx, cy + 6 * k, cx - 3 * k, cy + 11 * k, c);
    tft.drawLine(cx - 3 * k, cy + 11 * k, cx + 2 * k, cy + 11 * k, c);
    tft.drawLine(cx + 2 * k, cy + 11 * k, cx - 1 * k, cy + 16 * k, c);
  }
}

void iconWeather(int cx, int cy, uint16_t c)              { pwBitmap(PW_I_WEATHER, cx, cy, 2, c); }
void iconBle(int cx, int cy, uint16_t c)                  { pwBitmap(PW_I_BLE, cx, cy, 2, c); }
void iconPwn(int cx, int cy, uint16_t c)                  { pwBitmap(PW_I_PWN, cx, cy, 2, c); }
void iconSD(int cx, int cy, uint16_t c, uint16_t bg)      { (void)bg; pwBitmap(PW_I_SD, cx, cy, 2, c); }

// App icon plate colour. Full-colour themes give every app its own colour; the other themes fade the plates
// from the accent colour (first app) to the secondary accent (last app).
uint16_t appIconColor(int i) {
  const Theme& th = ACTIVE_THEME;
  if (th.icons) return c565(th.icons[i % APP_COUNT]);              // full-colour theme: a fixed colour per app
  return c565(mixC(th.acc, th.acc2, i * 255 / (APP_COUNT - 1)));
}

// 24x24 1-bit app icons, one per app (bit 23 = leftmost pixel)
static const uint32_t NX_I_SHIELD[24] = {0x000000, 0x001800, 0x007E00, 0x01E780, 0x0F81F0, 0x1C0038, 0x180018, 0x180018, 0x180C18, 0x181C18, 0x183818, 0x1B7018, 0x1BE018, 0x0DC030, 0x0C8030, 0x060060, 0x0700E0, 0x0381C0, 0x01C380, 0x00E700, 0x007E00, 0x003C00, 0x001800, 0x000000};
static const uint32_t NX_I_UTIL[24] = {0x000000, 0x0FFFF0, 0x1FFFF8, 0x180018, 0x1BFFD8, 0x1BFFD8, 0x1BFFD8, 0x180018, 0x180018, 0x1B9CD8, 0x1B9CD8, 0x180018, 0x180018, 0x1B9CD8, 0x1B9CD8, 0x180018, 0x180018, 0x1B9CD8, 0x1B9CD8, 0x180018, 0x180018, 0x1FFFF8, 0x0FFFF0, 0x000000};
static const uint32_t NX_I_AI[24] = {0x000000, 0x000000, 0x000000, 0x07FFE0, 0x1FFFF8, 0x180018, 0x30080C, 0x30080C, 0x301C0C, 0x301C0C, 0x30FF8C, 0x301C0C, 0x301C0C, 0x30080C, 0x30080C, 0x180018, 0x1FFFF8, 0x07FFE0, 0x03F000, 0x03E000, 0x038000, 0x030000, 0x020000, 0x000000};
static const uint32_t NX_I_WIFI[24] = {0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x000000, 0x00FE00, 0x03FF80, 0x0701C0, 0x1C0070, 0x087C20, 0x01FF00, 0x038380, 0x010100, 0x003C00, 0x007E00, 0x002400, 0x001800, 0x003C00, 0x003C00, 0x001800, 0x000000, 0x000000};
static const uint32_t NX_I_BLE[24] = {0x000000, 0x000000, 0x003800, 0x003C00, 0x003E00, 0x003700, 0x003380, 0x0131C0, 0x03B380, 0x01F700, 0x00FE00, 0x007C00, 0x007C00, 0x00FE00, 0x01F700, 0x03B380, 0x0131C0, 0x003380, 0x003700, 0x003E00, 0x003C00, 0x003800, 0x000000, 0x000000};
static const uint32_t NX_I_PWN[24] = {0x000000, 0x000C00, 0x000C00, 0x000C00, 0x0FFFF0, 0x1FFFF8, 0x30000C, 0x30000C, 0x30000C, 0x3381CC, 0x3381CC, 0x3381CC, 0x3381CC, 0x30000C, 0x30000C, 0x30830C, 0x307C0C, 0x30000C, 0x1FFFF8, 0x0FFFF0, 0x000000, 0x000000, 0x000000, 0x000000};
static const uint32_t NX_I_BADUSB[24] = {0x000000, 0x01FF80, 0x01FF80, 0x01E780, 0x01E780, 0x01E780, 0x018180, 0x01FF80, 0x01FF80, 0x01FF80, 0x03FFC0, 0x07FFE0, 0x07FFE0, 0x07DFE0, 0x078FE0, 0x07C7E0, 0x07E3E0, 0x07C7E0, 0x078FE0, 0x07D860, 0x07FFE0, 0x03FFC0, 0x01FF80, 0x000000};
static const uint32_t NX_I_SD[24] = {0x000000, 0x000000, 0x1FFF80, 0x1FFFC0, 0x1800E0, 0x19B670, 0x19B638, 0x19B61C, 0x19B60C, 0x19B60C, 0x18000C, 0x18000C, 0x18000C, 0x18000C, 0x19FFCC, 0x19004C, 0x19004C, 0x19004C, 0x19FFCC, 0x18000C, 0x1FFFFC, 0x1FFFFC, 0x000000, 0x000000};
static const uint32_t NX_I_CLOCK[24] = {0x000000, 0x000000, 0x007E00, 0x01FF80, 0x0381C0, 0x060060, 0x0C1830, 0x181818, 0x181818, 0x30180C, 0x30180C, 0x30180C, 0x30180C, 0x301C0C, 0x30038C, 0x180098, 0x180018, 0x0C0030, 0x060060, 0x0381C0, 0x01FF80, 0x007E00, 0x000000, 0x000000};
static const uint32_t NX_I_WEATHER[24] = {0x000000, 0x0000E0, 0x0003F8, 0x0003F8, 0x0003FC, 0x0003FC, 0x0003FC, 0x003DF0, 0x00FFE0, 0x01FF80, 0x01FF80, 0x07FFE0, 0x1FFFF8, 0x1FFFF8, 0x3FFFFC, 0x3FFFFC, 0x3FFFFC, 0x1FFFF8, 0x1FFFF8, 0x07FFE0, 0x000000, 0x010840, 0x021080, 0x021080};
static const uint32_t NX_I_CENTER[24] = {0x000000, 0x000000, 0x000000, 0x1FFFF8, 0x3FFFFC, 0x600006, 0x600006, 0x607006, 0x607006, 0x60D806, 0x60D806, 0x619806, 0x6F8BF6, 0x6F8FF6, 0x600E06, 0x600E06, 0x600E06, 0x600E06, 0x600006, 0x3FFFFC, 0x1FFFF8, 0x000000, 0x000000, 0x000000};
static const uint32_t NX_I_SETTINGS[24] = {0x003800, 0x007C00, 0x007C00, 0x0E7CE0, 0x1F7FF0, 0x1FFFF0, 0x1FFFF0, 0x0FFFE0, 0x07C3E0, 0x7F81FC, 0xFF00FE, 0xFF00FE, 0xFF00FE, 0x7F00FC, 0x0F81F0, 0x0FC3E0, 0x1FFFF0, 0x1FFFF0, 0x1FFFF0, 0x0E7EE0, 0x007C00, 0x007C00, 0x003800, 0x000000};
static const uint32_t NX_I_ABOUT[24] = {0x000000, 0x000000, 0x007E00, 0x01FF80, 0x0381C0, 0x060060, 0x0C1830, 0x181818, 0x181818, 0x30000C, 0x30180C, 0x30180C, 0x30180C, 0x30180C, 0x30180C, 0x181818, 0x181818, 0x0C1830, 0x060060, 0x0381C0, 0x01FF80, 0x007E00, 0x000000, 0x000000};

void drawAppIcon(int i, int cx, int cy, uint16_t c, uint16_t bg) {
  (void)bg;
  const uint32_t* rows;
  switch (i) {
    case APP_AI: rows = NX_I_AI; break;
    case APP_WIFI: rows = NX_I_WIFI; break;
    case APP_BLE: rows = NX_I_BLE; break;
    case APP_PWN: rows = NX_I_PWN; break;
    case APP_HID: rows = NX_I_BADUSB; break;
    case APP_DETECT: rows = NX_I_SHIELD; break;
    case APP_SD: rows = NX_I_SD; break;
    case APP_UTIL: rows = NX_I_UTIL; break;
    case APP_CLOCK: rows = NX_I_CLOCK; break;
    case APP_WEATHER: rows = NX_I_WEATHER; break;
    case APP_SYSTEM: rows = NX_I_CENTER; break;
    case APP_SETTING: rows = NX_I_SETTINGS; break;
    case APP_ABOUT: rows = NX_I_ABOUT; break;
    default: rows = NX_I_ABOUT; break;
  }
  const int x0 = cx - 12, y0 = cy - 12;
  for (int r = 0; r < 24; r++) {
    for (int b = 0; b < 24; b++) {
      if (!(rows[r] & (1UL << (23 - b)))) continue;
      int e = b;
      while (e < 23 && (rows[r] & (1UL << (22 - e)))) e++;
      tft.drawFastHLine(x0 + b, y0 + r, e - b + 1, c);
      b = e;
    }
  }
}

// short status line shown under each app name on the home list
String appSub(int i) {
  String s;
  switch (i) {
    case APP_AI:      s = "Local AI, no cloud"; break;
    case APP_WIFI:    s = wifiOK ? String("Connected - ") + cfgSSID : "Scan and connect to WiFi"; break;
    case APP_BLE:     s = "Passive scan, radar, tracker hints"; break;
    case APP_PWN:     s = String(nxApCountNow()) + " APs nearby"; break;
    case APP_CLOCK:   s = wifiOK ? "Internet clock" : "Clock - WiFi offline"; break;
    case APP_WEATHER: s = wxCityConfigured ? "Selected city, live" : "Choose a city"; break;
    case APP_UTIL:    s = "Timer, calculator, codes"; break;
    case APP_SD:      s = sdOK ? "Browse files" : "No card inserted"; break;
    case APP_SYSTEM:  s = "Health, RF, logs, tools"; break;
    case APP_DETECT:  s = detAlarm() ? "ALERT - open me" : "Wi-Fi and Bluetooth watch"; break;
    case APP_HID:     s = "USB keyboard, mouse and scripts"; break;
    case APP_SETTING: s = "Theme, screen, update"; break;
    default: s = FIRMWARE_VERSION; break;
  }
  if (s.length() > 24) s = s.substring(0, 24);
  return s;
}

// one app row. sel = highlighted (accent fill, marker on the right)
void drawRowAt(int i, int y, bool sel) {
  int x = listX(), w = listW();
  uint16_t bg = sel ? C_ACC : C_KEY;
  uint16_t fg = sel ? C_BG : C_FG;
  tft.setFont(&lgfx::fonts::Font2);
  if (sel) sqFrame(x - 1, y - 1, w + 2, ROW_H + 2, 9, C_ACC2);   // glow outline
  sqFill(x, y, w, ROW_H, 8, bg);
  if (!sel) {
    sqFrame(x, y, w, ROW_H, 8, C_LINE);
    tft.drawFastHLine(x + 8, y + 1, w - 16, lightenC(C_KEY, 30));           // top highlight
  }

  int px = x + 6, py = y + (ROW_H - 30) / 2;
  uint16_t tile = appIconColor(i);
  uint16_t appBg, appFg;
  if (themeMono)  { appBg = C_KEY; appFg = C_ACC; }   // single-colour themes: one colour for every icon
  else if (sel)   { appBg = C_BG;  appFg = tile;  }   // selected row is accent-filled, so the plate is inverted
  else            { appBg = tile;  appFg = C_BG;  }   // plate from the theme gradient, glyph in the background colour
  sqFill(px, py, 30, 30, 8, appBg);
  sqFrame(px, py, 30, 30, 8, sel ? C_BG : C_LINE);              // icon frame
  drawAppIcon(i, px + 15, py + 15, appFg, appBg);

  tft.setTextColor(fg, bg);
  tft.drawString(APP_LABEL[i], x + 44, y + 4);
  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextColor(sel ? C_BG : C_DIM, bg);
  tft.drawString(appSub(i).c_str(), x + 44, y + 24);
  tft.setFont(&lgfx::fonts::Font2);

  if (sel) {
    int mx = x + w - 16, my = y + ROW_H / 2;
    tft.fillTriangle(mx, my - 5, mx, my + 5, mx + 6, my, fg);
  }
}
// One animation frame of the home list. Row idx[k] is drawn with its top edge at ys[k]; the highlighted
// row is drawn last. Only the band clipTop..clipBot is touched and every pixel in it is painted once:
// the gradient only where no row body will be (gaps, glow margins, rounded corners), then the rows
// themselves, clipped to the same band. Compared with "repaint everything, then draw the rows" this
// pushes far fewer pixels, so more frames fit into the same time, and nothing blinks.
void drawListFrame(const int* idx, const int* ys, int n, int hlIdx, int clipTop, int clipBot) {
  if (clipTop < listTop()) clipTop = listTop();
  if (clipBot > SH) clipBot = SH;
  if (clipBot <= clipTop) return;
  tft.setClipRect(listX() - 2, clipTop, listW() + 4, clipBot - clipTop);
  // 1) background where no row body will be. The rows are sorted by their y first (n is tiny), because
  //    the moving highlight can sit between its neighbours.
  int ord[8];
  for (int k = 0; k < n; k++) ord[k] = k;
  for (int k = 1; k < n; k++) {
    int v = ord[k], q = k - 1;
    while (q >= 0 && ys[ord[q]] > ys[v]) { ord[q + 1] = ord[q]; q--; }
    ord[q + 1] = v;
  }
  int covered = clipTop;
  for (int q = 0; q < n; q++) {
    int y = ys[ord[q]];
    if (y + ROW_H <= clipTop) continue;
    if (y >= clipBot) break;
    if (y > covered) fillGrad(listX() - 2, covered, y, listW() + 4);
    if (y + ROW_H > covered) covered = y + ROW_H;
    // the rounded corners (and the glow arcs) of a row are not painted by the row itself
    fillGrad(listX() - 2, y - 2, y + 10, 12);
    fillGrad(listX() + listW() - 10, y - 2, y + 10, 12);
    fillGrad(listX() - 2, y + ROW_H - 10, y + ROW_H + 2, 12);
    fillGrad(listX() + listW() - 10, y + ROW_H - 10, y + ROW_H + 2, 12);
  }
  if (covered < clipBot) fillGrad(listX() - 2, covered, clipBot, listW() + 4);
  fillGrad(listX() - 2, clipTop, clipBot, 2);                 // glow margin, left
  fillGrad(listX() + listW(), clipTop, clipBot, 2);           // glow margin, right
  // 2) the rows: unselected first, the highlight on top
  for (int pass = 0; pass < 2; pass++) {
    for (int k = 0; k < n; k++) {
      bool hl = (idx[k] == hlIdx);
      if (hl != (pass == 1)) continue;
      int y = ys[k];
      if (y + ROW_H + 1 <= clipTop || y - 1 >= clipBot) continue;
      drawRowAt(idx[k], y, hl);
    }
  }
  tft.clearClipRect();
}

// How long one frame took last time (ms). It decides how many frames fit into an animation, so the
// glide gets more steps when the display is fast and never fewer than a minimum when it is slow.
static uint32_t glideFrameMs = 8;
static uint32_t slideFrameMs = 24;
static void noteFrameCost(uint32_t& store, uint32_t elapsed, int frames) {
  if (frames <= 0) return;
  uint32_t one = elapsed / (uint32_t)frames;
  if (one < 1) one = 1;
  store = (store * 3 + one) / 4;
}

// slide the highlight from one row to another (the list itself does not scroll)
void animateSelection(int fromIdx, int toIdx) {
  int fromY = listTop() + (fromIdx - scrollTop) * ROW_PITCH;
  int toY   = listTop() + (toIdx - scrollTop) * ROW_PITCH;
  int dist  = (toY > fromY) ? (toY - fromY) : (fromY - toY);
  uint32_t dur = 120 + (uint32_t)dist / 2;                  // one row about 140 ms, a wrap-around up to 220 ms
  if (dur > 220) dur = 220;
  int frames = (int)(dur / glideFrameMs);
  if (frames < 8) frames = 8;
  if (frames > 24) frames = 24;
  int vis = visibleRows();
  int idx[8], ys[8];
  int prevY = fromY, drawn = 0;
  uint32_t t0 = millis();
  for (int k = 1; k <= frames; k++) {
    int y = fromY + (int)((long)(toY - fromY) * easeOut(k * 1000 / frames) / 1000);
    if (y == prevY && k < frames) continue;
    int n = 0;
    for (int r = 0; r < vis && scrollTop + r < APP_COUNT && n < 8; r++) {
      int i = scrollTop + r;
      idx[n] = i;
      ys[n] = (i == toIdx) ? y : listTop() + r * ROW_PITCH;
      n++;
    }
    tft.startWrite();                                       // one SPI transaction for the whole frame
    drawListFrame(idx, ys, n, toIdx, min(prevY, y) - 2, max(prevY, y) + ROW_H + 2);
    tft.endWrite();
    prevY = y;
    drawn++;
  }
  noteFrameCost(glideFrameMs, millis() - t0, drawn);
}

// Slide the home list from oldTop to newTop (used when the highlight moves past the visible rows).
void animateScroll(int oldTop, int newTop) {
  int rows = newTop - oldTop;
  if (rows == 0) return;
  int span = (rows < 0) ? -rows : rows;
  uint32_t dur = 140 + 50UL * (uint32_t)(span - 1);         // one row about 140 ms
  if (dur > 240) dur = 240;
  int frames = (int)(dur / slideFrameMs);
  if (frames < 6) frames = 6;
  if (frames > 20) frames = 20;
  int y0 = listTop();
  long totalPx = (long)rows * ROW_PITCH;                    // positive: the rows move up
  int idx[8], ys[8];
  int prevOff = 0, drawn = 0;
  uint32_t t0 = millis();
  for (int k = 1; k <= frames; k++) {
    int e = easeOut(k * 1000 / frames);
    int off = (int)(totalPx * e / 1000);
    if (off == prevOff && k < frames) continue;
    int n = 0;
    for (int i = 0; i < APP_COUNT && n < 8; i++) {
      idx[n] = i;
      ys[n] = y0 + (i - oldTop) * ROW_PITCH - off;
      n++;
    }
    tft.startWrite();
    drawListFrame(idx, ys, n, selIdx, y0, SH);
    int barTop = oldTop + (int)(((long)rows * e + (rows > 0 ? 500 : -500)) / 1000);   // thumb follows the slide
    drawListBar(SCROLL_HOME, barTop);
    tft.endWrite();
    prevOff = off;
    drawn++;
  }
  noteFrameCost(slideFrameMs, millis() - t0, drawn);
}

// move the highlight up (dir < 0) or down (dir > 0), animated when the list does not scroll
void homeMove(int dir) {
  int prevSel = selIdx, prevScroll = scrollTop;
  if (dir > 0) nextApp(); else prevApp();
  if (selIdx == prevSel) return;
  if (scrollTop != prevScroll) { animateScroll(prevScroll, scrollTop); return; }   // list scrolled: slide it
  animateSelection(prevSel, selIdx);
}

const int LIST_STRIP_H = 16;   // strip height in pixels
const int BAR_HIT_W    = 18;   // touch column at the right edge (the bar is grabbed here)
const int BAR_W        = 10;   // visible bar width

// Draw a home-list frame at a fractional-row offset. This is used by the
// swipe animation so content glides instead of jumping one row at a time.
void drawHomeOffset(int baseTop, int offsetPx) {
  int y0 = listTop(), y1 = SH;
  int vis = visibleRows();
  tft.startWrite();
  for (int sy = y0; sy < y1; sy += LIST_STRIP_H) {
    int sy1 = min(y1, sy + LIST_STRIP_H);
    tft.setClipRect(0, sy, SW, sy1 - sy);
    fillGrad(0, sy, sy1, SW);
    for (int r = -1; r <= vis; r++) {
      int i = baseTop + r;
      if (i < 0 || i >= APP_COUNT) continue;
      int y = listTop() + r * ROW_PITCH - offsetPx;
      if (y + ROW_H + 1 <= sy || y - 1 >= sy1) continue;   // +-1: the glow outline sticks out of the row
      drawRowAt(i, y, i == selIdx);
    }
    drawListBar(SCROLL_HOME, baseTop);
    tft.clearClipRect();
  }
  tft.endWrite();
}

// ============================ SCROLLBARS AND FLICKER-FREE LISTS ============================
// Lists are painted in short horizontal strips. Each strip gets its background, its rows and its
// part of the bar in one go, inside a clip rectangle. The screen therefore never shows a blank
// background while a list is redrawn, which removes the blinking while scrolling.

bool listScrollable(int total, int visible) { return total > visible; }

int appDrawerVis();
int appDrawerTop();
int appDrawerRowH();
void pwDrawDrawer();
int listTotalOf(ScrollTarget t) { return t == SCROLL_HOME ? APP_COUNT : (t == SCROLL_WIFI ? scanCount : sdCount); }
int listVisibleOf(ScrollTarget t) {
  return t == SCROLL_HOME ? appDrawerVis() : (t == SCROLL_WIFI ? wifiVisibleRows() : sdVisibleRows());
}
int listTopOf(ScrollTarget t) { return t == SCROLL_HOME ? scrollTop : (t == SCROLL_WIFI ? scanScroll : sdScroll); }
void setListTopOf(ScrollTarget t, int v) {
  if (t == SCROLL_HOME) scrollTop = v;
  else if (t == SCROLL_WIFI) scanScroll = v;
  else sdScroll = v;
}
int trackY0Of(ScrollTarget t) { return t == SCROLL_WIFI ? WIFI_LIST_TOP : (t == SCROLL_HOME ? appDrawerTop() : listTop()); }
int trackY1Of(ScrollTarget t) {
  if (t == SCROLL_HOME) return appDrawerTop() + appDrawerVis() * appDrawerRowH() - 2;
  if (t == SCROLL_WIFI) return SH - 18;
  return 26 + sdVisibleRows() * 22 - 2;
}

// thumb position and height for a track from y0 to y1
void barThumb(int y0, int y1, int total, int visible, int top, int& thumbY, int& thumbH) {
  int trackH = y1 - y0;
  thumbH = max(16, trackH * visible / max(1, total));
  if (thumbH > trackH) thumbH = trackH;
  int range = total - visible;
  thumbY = y0 + ((range > 0) ? (trackH - thumbH) * top / range : 0);
}

// the bar, drawn for the list at 'top'. Nothing is drawn when the list fits.
void drawListBar(ScrollTarget t, int top) {
  int total = listTotalOf(t), vis = listVisibleOf(t);
  if (!listScrollable(total, vis)) return;
  int y0 = trackY0Of(t), y1 = trackY1Of(t);
  int thumbY, thumbH;
  barThumb(y0, y1, total, vis, top, thumbY, thumbH);
  sqFill(SW - BAR_W - 4, y0, BAR_W, y1 - y0, 3, C_LINE);
  sqFill(SW - BAR_W - 4, thumbY, BAR_W, thumbH, 3, C_ACC);
}

// which list (if any) a touch on the right edge belongs to
ScrollTarget barHitAt(int x, int y) {
  if (x < SW - BAR_HIT_W) return SCROLL_NONE;
  ScrollTarget t = SCROLL_NONE;
  if (screen == SCR_HOME && homeMenuOpen) t = SCROLL_HOME;           // the app drawer
  else if (screen == SCR_WIFI && wifiTab == 0) t = SCROLL_WIFI;
  else if (screen == SCR_SDVIEW && !sdInFile) t = SCROLL_SD;
  if (t == SCROLL_NONE) return SCROLL_NONE;
  if (!listScrollable(listTotalOf(t), listVisibleOf(t))) return SCROLL_NONE;
  if (y < trackY0Of(t) || y >= trackY1Of(t)) return SCROLL_NONE;
  return t;
}

// the bar follows the finger: the list moves in proportion to the bar's movement
int barTopFromY(ScrollTarget t, int startY, int startTop, int y) {
  int total = listTotalOf(t), vis = listVisibleOf(t);
  int range = total - vis;
  if (range <= 0) return 0;
  int y0 = trackY0Of(t), y1 = trackY1Of(t);
  int thumbY, thumbH;
  barThumb(y0, y1, total, vis, startTop, thumbY, thumbH);
  int travel = (y1 - y0) - thumbH;
  if (travel <= 0) return startTop;
  return constrain(startTop + (y - startY) * range / travel, 0, range);
}

void dragListBar(ScrollTarget t, int startY, int startTop, int y) {
  int top = barTopFromY(t, startY, startTop, y);
  if (top == listTopOf(t)) return;
  setListTopOf(t, top);
  int vis = listVisibleOf(t);
  if (t == SCROLL_HOME) selIdx = constrain(selIdx, top, min(APP_COUNT - 1, top + vis - 1));
  if (t == SCROLL_SD)   sdSel  = constrain(sdSel, top, min(sdCount - 1, top + vis - 1));
  if (t == SCROLL_HOME) pwDrawDrawer();
  else if (t == SCROLL_WIFI) drawWifiList();
  else drawSdRows();
}

// Adaptive home geometry for all four LovyanGFX rotations.
// ROT_VAL 1/3 are landscape (including 180-degree flip); 0/2 are portrait (+90/-90).
bool homeLandscape() { return SW >= SH; }
int homeMargin() { return (SW >= 300 ? 8 : 6); }

// ---- home layout (the drawing is in nx_ui.h) ----
//   top bar     0..23: NEXUS, BT, Wi-Fi bars
//   art area    24..footer line: time / date / weather on the left, the character and the cat
//   footer      hard rule, MOOD label (or status text) and the MENU button
int pwBotLineY()    { return SH - 36; }

// Tap targets: the time opens the clock, the weather refreshes / opens the weather app.
// (the time sits in the top bar, the weather next to it; in portrait the weather is the text next to the date)
int homeClockX() { return 0; }
int homeClockY() { return 0; }
int homeClockW() { return 130; }
int homeClockH() { return 36; }
int homeWeatherX() { return (SW >= SH ? 0 : 122); }
int homeWeatherY() { return (SW >= SH ? 64 : 12); }
int homeWeatherW() { return (SW >= SH ? 130 : 118); }
int homeWeatherH() { return (SW >= SH ? 52 : 56); }
int appDrawerTop() { return 51; }
// The drawer rows are tall enough for the 24 px icons (no overlap) and the list scrolls
// (swipe the list, drag the bar, or use the BOOT button).
int appDrawerRowH() { return (SH < 280) ? 30 : 32; }
int appDrawerVis()  { return max(3, (SH - appDrawerTop() - 4) / appDrawerRowH()); }
int appDrawerMaxTop() { return max(0, APP_COUNT - appDrawerVis()); }
int appDrawerRowY(int i) { return appDrawerTop() + (i - scrollTop) * appDrawerRowH(); }
// keep the highlighted app on screen and the scroll position inside its range
void appDrawerClamp() {
  scrollTop = constrain(scrollTop, 0, appDrawerMaxTop());
  if (selIdx < scrollTop) scrollTop = selIdx;
  if (selIdx >= scrollTop + appDrawerVis()) scrollTop = selIdx - appDrawerVis() + 1;
  scrollTop = constrain(scrollTop, 0, appDrawerMaxTop());
}

// ============================ CHARACTER, HOME AND BOOT SCREEN ============================
// Everything that draws the character (six moods), the home screen and the start-up screen is in nx_ui.h.
#include "nx_ui.h"

// ============================ APP MENU ============================
// (the home screen itself is drawHome() in nx_ui.h)

// the app menu: pixel icon + name per row, the selected row inverted, a scroll bar when the list does not fit
void pwDrawDrawer() {
  appDrawerClamp();
  tft.fillRect(0, 17, SW, SH - 17, C_BG);
  pwText("apps>", 6, 24, C_FG, 2, true);
  tft.drawRect(SW - 34, 21, 30, 22, C_ACC);
  pwText("X", SW - 34 + 9, 24, C_FG, 2, true);
  tft.fillRect(0, appDrawerTop() - 5, SW, 1, C_ACC);
  const int rowH = appDrawerRowH(), vis = appDrawerVis();
  const bool bar = listScrollable(APP_COUNT, vis);
  const int rowR = bar ? (SW - BAR_W - 8) : (SW - 4);              // right edge of a row
  for (int r = 0; r < vis && scrollTop + r < APP_COUNT; ++r) {
    const int i = scrollTop + r;
    const int y = appDrawerTop() + r * rowH;
    const bool sel = (i == selIdx);
    const uint16_t fg = sel ? C_BG : C_FG;
    if (sel) tft.fillRect(4, y, rowR - 4, rowH - 2, C_ACC);
    else tft.drawFastHLine(8, y + rowH - 1, rowR - 12, C_LINE);
    drawAppIcon(i, 24, y + (rowH - 2) / 2, fg, sel ? C_ACC : C_BG);
    pwText(APP_LABEL[i], 46, y + (rowH - 2 - 16) / 2, fg, 2, true);
    pwText(">", rowR - 20, y + (rowH - 2 - 16) / 2, fg, 2, true);
  }
  if (bar) drawListBar(SCROLL_HOME, scrollTop);
}

// three dots doing a smooth wave: each one rises and glows in turn (time-based, no phase steps)
void drawTypingDots() {
  if (!typingValid) return;
  const uint32_t now = millis();
  int cx = typingX + typingW / 2, cy = typingY + typingH / 2;
  tft.fillRect(typingX + 6, typingY + 4, typingW - 12, typingH - 8, C_KEY);   // only the dots area
  for (int k = 0; k < 3; k++) {
    uint32_t p = (now + 900UL - (uint32_t)k * 140UL) % 900UL;
    int tri = p < 450 ? (int)p : (int)(900 - p);       // 0..450
    int lift = (tri * 255) / 450;                       // 0..255
    int dy = (lift * 3) / 255;                          // 0..3 px up
    tft.fillCircle(cx + (k - 1) * 11, cy - dy, lift > 170 ? 3 : 2, blend565(C_DIM, C_ACC, lift));
  }
}

void drawChatScreen() {
  cursorOn = true;
  cursorT = millis();
  typingValid = false;
  tft.fillScreen(C_BG);
  drawHeader("NEXUS AI", "local");
  tft.setFont(&lgfx::fonts::Font0);

  const int top = 26;
  int areaBot = KB_Y - 26;                       // chat area ends above the input bar

  if (chat.empty()) {                            // empty state: face + hint
    int mid = (top + areaBot) / 2;
    pwDrawFace(FACE_AWAKE, SW / 2, mid - 14, 6, C_DIM, C_BG);
    centerText("Try: status | best channel | last wifi", SW / 2, mid + 20, C_DIM, C_BG);
    centerText("Type below, then press SEND", SW / 2, mid + 34, C_DIM, C_BG);
  }

  // bubbles, newest at the bottom. You = accent bubble on the right, AI = card on the left.
  const int pad = 5, gap = 4;
  int lh = tft.fontHeight() + 2;
  int maxBubble = SW * 80 / 100;
  int y = areaBot;
  for (int m = (int)chat.size() - 1; m >= 0 && y > top + lh; m--) {
    // the answer is on its way: a small bubble with animated dots instead of the waiting text
    if (aiBusy && !chat[m].user && (size_t)m == aiPlaceholderIndex && chat[m].text == "Waiting for response...") {
      int tbw = 44, tbh = 22;
      int tby = y - tbh;
      if (tby < top) break;
      sqFill(4, tby, tbw, tbh, 8, C_KEY);
      sqFrame(4, tby, tbw, tbh, 8, C_LINE);
      typingX = 4; typingY = tby; typingW = tbw; typingH = tbh;
      typingValid = true;
      drawTypingDots();
      y = tby - gap;
      continue;
    }
    std::vector<Line> lines;
    wrapInto(chat[m].text, chat[m].user, maxBubble - 2 * pad, lines);
    int n = (int)lines.size(), first = 0;
    if (n == 0) continue;
    int maxN = (y - top - 2 * pad + 2) / lh;
    bool cut = false;
    if (n > maxN) {                              // too tall: show only the last lines that fit
      if (maxN < 1) break;
      first = n - maxN;
      n = maxN;
      cut = true;
    }
    int bw = 0;
    for (int i = 0; i < n; i++) {
      int tw = tft.textWidth(lines[first + i].s.c_str());
      if (tw > bw) bw = tw;
    }
    bw += 2 * pad;
    int bh = n * lh + 2 * pad - 2;
    bool u = chat[m].user;
    int bx = u ? SW - 4 - bw : 4;
    int by = y - bh;
    uint16_t fill = u ? C_ACC : C_KEY;
    sqFill(bx, by, bw, bh, 6, fill);
    if (!u) sqFrame(bx, by, bw, bh, 6, C_LINE);
    tft.setTextColor(u ? C_BG : C_FG, fill);
    for (int i = 0; i < n; i++) tft.drawString(lines[first + i].s.c_str(), bx + pad, by + pad + i * lh);
    y = by - gap;
    if (cut) break;
  }

  drawInputBar();
  drawKeyboard();
}

void drawInputScreen() {
  cursorOn = true;
  cursorT = millis();
  tft.fillScreen(C_BG);
  drawHeader("ENTER VALUE", "");
  if (SW < 300) tft.setFont(&lgfx::fonts::Font0);
  else          tft.setFont(&lgfx::fonts::Font2);
  String hint;
  switch (inputTarget) {
    case IN_WIFIPASS: hint = "Wi-Fi password for " + pendingSsid; break;
    case IN_CLOCKCITY: hint = "Clock city: city, country"; break;
    case IN_WXCITY: hint = "Weather city: city, country"; break;
    case IN_HID_SCRIPT: hint = "NEXUS Script Studio: type script lines"; break;
    case IN_TOTP: hint = "TOTP: name SECRET"; break;
    default: break;
  }
  tft.setTextColor(C_FG, C_BG);
  tft.drawString(hint.c_str(), 6, 40);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString("Type, then press SAVE. BOOT = cancel", 6, 66);
  drawInputBar();
  drawKeyboard();
}

int wifiVisibleRows() {
  return max(1, (SH - WIFI_LIST_TOP - 22) / wifiRowPitch());
}

void clampWifiScroll() {
  scanScroll = constrain(scanScroll, 0, max(0, scanCount - wifiVisibleRows()));
}

// ---- Wi-Fi scan radar: shown while the first scan runs and the list is still empty ----
int radarCx() { return SW / 2; }
int radarCy() { return (WIFI_LIST_TOP + SH - 18) / 2 - 8; }
int radarR()  { int r = (SH - 18 - WIFI_LIST_TOP) / 2 - 18; return r > 56 ? 56 : r; }

// point at angle a (degrees, 0 = up, clockwise) and distance r from the radar centre
void radarPoint(int a, int r, int& x, int& y) {
  float rad = a * 0.0174533f;
  x = radarCx() + (int)(r * sinf(rad));
  y = radarCy() - (int)(r * cosf(rad));
}

void drawRadarGrid() {
  int cx = radarCx(), cy = radarCy(), R = radarR();
  tft.drawCircle(cx, cy, R, C_ACC2);
  tft.drawCircle(cx, cy, R * 2 / 3, C_LINE);
  tft.drawCircle(cx, cy, R / 3, C_LINE);
  tft.fillRect(cx - R, cy, 2 * R + 1, 1, C_LINE);
  tft.fillRect(cx, cy - R, 1, 2 * R + 1, C_LINE);
  tft.drawCircle(cx, cy, 5, C_ACC2);
  tft.fillCircle(cx, cy, 2, C_GOOD);
}

// One sweep frame: the disc is repainted completely (no ghost trails) with a 64 degree trail
// that fades smoothly into the background, then the blips and the grid on top.
void drawRadarFrame(int head) {
  const Theme& th = ACTIVE_THEME;
  const int STEP = 4, TRAIL = 16;
  int cx = radarCx(), cy = radarCy(), R = radarR();
  tft.fillCircle(cx, cy, R + 1, C_BG);
  for (int i = TRAIL; i >= 0; i--) {                    // dimmest wedge first, the head last
    int a1 = head - i * STEP, a0 = a1 - STEP;
    uint16_t col = c565(mixC(th.acc, th.bg, (i * 235) / TRAIL));
    int x0, y0, x1, y1;
    radarPoint(a0, R, x0, y0);
    radarPoint(a1, R, x1, y1);
    tft.fillTriangle(cx, cy, x0, y0, x1, y1, col);
  }
  // Multi-colour access-point blips brighten as the sweep passes over them.
  static const int BLIP_A[5] = {40, 110, 165, 230, 300};
  static const int BLIP_R[5] = {60, 85, 35, 72, 50};
  for (int k = 0; k < 5; k++) {
    int behind = ((head - BLIP_A[k]) % 360 + 360) % 360;
    int b = (behind < 300) ? 255 - behind * 255 / 300 : 0;
    int bx, by;
    radarPoint(BLIP_A[k], R * BLIP_R[k] / 100, bx, by);
    uint16_t dot = c565(mixC(th.bg, th.acc, b));
    tft.fillCircle(bx, by, b > 170 ? 3 : 2, dot);
    if (b > 220) tft.drawCircle(bx, by, 5, dot);
  }
  drawRadarGrid();
}

// Draw only the scrollable Wi-Fi results area. The header and footer remain fixed.
uint16_t wifiRssiColor(int rssi) {
  if (rssi >= -67) return C_ACC;           // strong / good: full ink
  return C_ACC2;                           // fair / weak: lighter ink
}

void drawWifiRow(int i, int y, bool up) {
  const int rh = wifiRowHeight();
  const int rw = SW - 18;
  bool current = up && (scanSsid[i] == cfgSSID);
  uint16_t signalCol = wifiRssiColor(scanRssi[i]);
  uint16_t borderCol = current ? C_GOOD : C_LINE;

  tft.setFont(&lgfx::fonts::Font2);
  sqFill(6, y, rw, rh, 7, C_KEY);
  sqFrame(6, y, rw, rh, 7, borderCol);

  String name = scanSsid[i].length() ? scanSsid[i] : String("<hidden SSID>");
  tft.setTextColor(current ? C_GOOD : C_FG, C_KEY);

  if (SW < 280) {
    // Portrait: SSID on the first line; compact radio/security details below.
    const int nameMax = SW - 78;
    while (name.length() > 1 && tft.textWidth(name.c_str()) > nameMax) name.remove(name.length() - 1);
    tft.drawString(name.c_str(), 12, y + 3);

    tft.setFont(&lgfx::fonts::Font0);
    String ch = "CH" + String(scanCh[i]);
    uint16_t chipCol = C_ACC;
    sqFill(SW - 48, y + 3, 34, 12, 4, chipCol);
    centerText(ch, SW - 31, y + 9, C_BG, chipCol);

    String detail = String(scanRssi[i]) + " dBm  " + (scanOpen[i] ? "OPEN" : "SECURE") + (scanWps[i] ? " WPS" : "");
    while (detail.length() > 1 && tft.textWidth(detail.c_str()) > SW - 64) detail.remove(detail.length() - 1);
    tft.setTextColor(scanOpen[i] ? C_ACC : C_DIM, C_KEY);
    tft.drawString(detail.c_str(), 12, y + 20);

    int base = y + rh - 4;
    for (int b = 0; b < 4; b++) {
      int h = 4 + b * 3;
      tft.fillRect(SW - 42 + b * 6, base - h, 3, h,
                   (scanRssi[i] >= -95 + b * 13) ? signalCol : C_DIM);
    }
  } else {
    int infoX = SW - 180;
    int secX = SW - 88;
    int barX = SW - 48;
    while (name.length() > 1 && tft.textWidth(name.c_str()) > infoX - 22) name.remove(name.length() - 1);
    tft.drawString(name.c_str(), 12, y + 5);

    String info = String(scanRssi[i]) + "dBm CH" + String(scanCh[i]);
    tft.setTextColor(signalCol, C_KEY);
    tft.drawString(info.c_str(), infoX, y + 5);

    uint16_t badge = scanOpen[i] ? C_ACC : C_LINE;
    uint16_t badgeTxt = scanOpen[i] ? C_BG : C_FG;
    sqFill(secX - 4, y + 5, 36, 16, 4, badge);
    tft.setFont(&lgfx::fonts::Font0);
    centerText(scanOpen[i] ? String("OPEN") : (scanWps[i] ? String("WPS") : String("LOCK")), secX + 14, y + 13,
               badgeTxt, badge);

    int lvl = constrain((int)map(scanRssi[i], -95, -40, 0, 5), 0, 5);
    for (int b = 0; b < 5; b++) {
      tft.fillRect(barX + b * 6, y + 20 - b * 3, 4, 3 + b * 3,
                   (b < lvl) ? signalCol : C_LINE);
    }
  }
}
void drawWifiList() {
  clampWifiScroll();
  int y0 = WIFI_LIST_TOP, y1 = SH - 18;
  bool up = (WiFi.status() == WL_CONNECTED);
  bool scanning = (wifiScanState == WSCAN_RUNNING);
  int vis = wifiVisibleRows();
  int end = min(scanCount, scanScroll + vis);
  for (int sy = y0; sy < y1; sy += LIST_STRIP_H) {
    int sy1 = min(y1, sy + LIST_STRIP_H);
    tft.setClipRect(0, sy, SW, sy1 - sy);
    tft.fillRect(0, sy, SW, sy1 - sy, C_BG);
    for (int i = scanScroll; i < end; i++) {
      int ry = WIFI_LIST_TOP + (i - scanScroll) * wifiRowPitch();
      if (ry + wifiRowHeight() <= sy || ry >= sy1) continue;
      drawWifiRow(i, ry, up);
    }
    drawListBar(SCROLL_WIFI, scanScroll);
    tft.clearClipRect();
  }
  tft.setFont(&lgfx::fonts::Font0);
  if (scanCount == 0) {
    if (scanning) {                                           // radar; animTick() turns the sweep
      drawRadarGrid();
      centerText("SCANNING", SW / 2, radarCy() + radarR() + 14, C_ACC2, C_BG);
    } else {
      tft.setTextColor(C_DIM, C_BG);
      String msg = (wifiScanState == WSCAN_FAILED ? String("scan failed, tap to retry")
                                                  : String("no networks seen, tap to rescan"));
      tft.drawString(msg.c_str(), 8, 40);
    }
  }
  tft.setFont(&lgfx::fonts::Font0);
}

// one RSSI sample every 2 s (-100 when not connected); feeds the SIGNAL tab
void wifiSampleRssi() {
  if (millis() - rssiLastSample < 2000) return;
  rssiLastSample = millis();
  int v = (WiFi.status() == WL_CONNECTED) ? WiFi.RSSI() : -100;
  rssiHist[rssiHistHead] = v;
  rssiHistHead = (rssiHistHead + 1) % RSSI_HIST_N;
  if (rssiHistCount < RSSI_HIST_N) rssiHistCount++;
  if (screen == SCR_WIFI && wifiTab == 3) drawWifiBody();
}

void wifiAlert(const String& msg) {
  for (int k = 3; k > 0; k--) watchAlert[k] = watchAlert[k - 1];
  watchAlert[0] = msg.length() > 64 ? msg.substring(0, 64) : msg;
  if (watchAlertCount < 4) watchAlertCount++;
}

// learn the access points of a finished scan; after the first scan, report new ones
void wifiWatchLearn() {
  for (int i = 0; i < scanCount; i++) {
    String bssid = scanBssid[i];
    String ssid = scanSsid[i];
    bool known = false;
    bool sameName = false;
    for (int k = 0; k < watchCount; k++) {
      if (watchBssid[k] == bssid) known = true;
      if (ssid.length() && watchSsid[k] == ssid) sameName = true;
    }
    if (known) continue;
    if (watchReady) {
      if (sameName) wifiAlert("twin? " + ssid + " " + bssid.substring(9));
      else          wifiAlert("new AP: " + (ssid.length() ? ssid : String("<hidden>")));
    }
    // Keep the table bounded. Once full, replace entries in a circular order
    // rather than silently forgetting every AP observed after the first 32.
    // This is a bounded observation cache, not a permanent inventory.
    if (bssid.length() > 0) {
      int slot;
      if (watchCount < WATCH_MAX) {
        slot = watchCount++;
      } else {
        slot = watchReplaceIndex;
        watchReplaceIndex = (watchReplaceIndex + 1) % WATCH_MAX;
      }
      watchBssid[slot] = bssid;
      watchSsid[slot] = ssid;
    }
  }
  watchReady = true;
}

void wifiAlertsClear() {
  watchAlertCount = 0;
  for (int k = 0; k < 4; k++) watchAlert[k] = "";
  wifiToolMsg = "alerts cleared";
}

// append the last scan to /nexus/wifi_scan.csv (only when the user asks for it)
void wifiExportCsv() {
  if (!sdOK) { wifiToolMsg = "SD card not found"; return; }
  if (scanCount == 0) { wifiToolMsg = "scan first, then export"; return; }
  SD.mkdir("/nexus");
  bool fresh = !SD.exists("/nexus/wifi_scan.csv");
  File f = SD.open("/nexus/wifi_scan.csv", FILE_APPEND);
  if (!f) { wifiToolMsg = "cannot write the file"; return; }
  if (fresh) f.println("time,ssid,bssid,rssi,channel,open");
  String stamp = "";
  if (timeIsSet()) {
    struct tm t = localNow();
    char b[24];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
    stamp = String(b);
  }
  for (int i = 0; i < scanCount; i++) {
    String ssid = scanSsid[i];
    ssid.replace("\"", "'");
    f.println(stamp + ",\"" + ssid + "\"," + scanBssid[i] + "," + String(scanRssi[i]) + ","
              + String(scanCh[i]) + "," + (scanOpen[i] ? "1" : "0"));
  }
  f.close();
  wifiToolMsg = "exported " + String(scanCount) + " networks";
}

// FORGET asks twice (within 4 s) so it cannot be removed by one accidental tap
void wifiForget() {
  if (cfgSSID.length() == 0) { wifiToolMsg = "no saved network"; return; }
  if (wifiForgetArmedAt == 0 || millis() > wifiForgetArmedAt) {
    wifiForgetArmedAt = millis() + 4000;
    wifiToolMsg = "tap FORGET again to confirm";
    return;
  }
  wifiForgetArmedAt = 0;
  WiFi.disconnect();
  cfgSSID = "";
  cfgPass = "";
  prefs.putString("ssid", "");
  prefs.putString("pass", "");
  wifiOK = false;
  wifiConnecting = false;
  wifiRetryAt = 0;
  wifiToolMsg = "network forgotten";
}

void wifiButton(int x, int y, int w, const char* label, bool hot) {
  uiButton(x, y, w, 24, label, hot);
}

// Each Wi-Fi tool gets a distinct colour cue, while inactive tabs stay subdued.
uint16_t wifiTabColor(int tab) {
  (void)tab;
  return C_ACC;                       // single ink: the selected tab is simply inverted

}

void drawWifiTabs() {
  tabsDraw(WIFI_TAB_LABEL, WIFI_TABS, wifiTab, 22);
}

void clearWifiBody() {
  tft.fillRect(0, WIFI_LIST_TOP - 2, SW, (SH - 18) - (WIFI_LIST_TOP - 2), C_BG);
}

// a label and a value on one line, the value is shortened to fit
void wifiInfoRow(int y, const char* label, const String& value) {
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(label, 8, y);
  String v = value;
  while (v.length() > 1 && tft.textWidth(v.c_str()) > SW - 112) v.remove(v.length() - 1);
  tft.setTextColor(C_FG, C_BG);
  tft.drawString(v.c_str(), 100, y);
}

// INFO: connection details and the FORGET button
void drawWifiInfo() {
  bool up = (WiFi.status() == WL_CONNECTED);
  int y = WIFI_LIST_TOP;
  wifiInfoRow(y, "state", wifiConnecting ? String("connecting") : (up ? String("connected") : String("offline"))); y += 16;
  wifiInfoRow(y, "ssid", cfgSSID.length() ? cfgSSID : String("-")); y += 16;
  wifiInfoRow(y, "bssid", up ? WiFi.BSSIDstr() : String("-")); y += 16;
  wifiInfoRow(y, "channel", up ? String(WiFi.channel()) : String("-")); y += 16;
  wifiInfoRow(y, "signal", up ? String(WiFi.RSSI()) + " dBm" : String("-")); y += 16;
  wifiInfoRow(y, "ip", up ? WiFi.localIP().toString() : String("-")); y += 16;
  wifiInfoRow(y, "gateway", up ? WiFi.gatewayIP().toString() : String("-")); y += 16;
  wifiInfoRow(y, "mac", WiFi.macAddress());
  bool armed = (wifiForgetArmedAt != 0 && millis() < wifiForgetArmedAt);
  wifiButton(SW / 2 - 60, SH - 52, 120, armed ? "CONFIRM" : "FORGET", armed);
}

// CHAN: networks per channel from the last scan, the connected channel is highlighted
void drawWifiChannels() {
  int cnt[15] = {0};
  for (int i = 0; i < scanCount; i++) {
    int ch = scanCh[i];
    if (ch >= 1 && ch <= 14) cnt[ch]++;
  }
  int maxc = 1;
  for (int ch = 1; ch <= 14; ch++) maxc = max(maxc, cnt[ch]);
  int x0 = 10, x1 = SW - 10, base = SH - 56, top = WIFI_LIST_TOP + 14;
  int slot = (x1 - x0) / 14;
  int cur = (WiFi.status() == WL_CONNECTED) ? WiFi.channel() : 0;
  tft.setFont(&lgfx::fonts::Font0);
  tft.drawFastHLine(x0, base, x1 - x0, C_LINE);
  for (int ch = 1; ch <= 14; ch++) {
    int bx = x0 + (ch - 1) * slot + 1, bw = max(2, slot - 3);
    int h = cnt[ch] * (base - top) / maxc;
    uint16_t col = (ch == cur) ? C_GOOD : c565(mixC(ACTIVE_THEME.acc, ACTIVE_THEME.acc2, (ch - 1) * 255 / 13));
    if (h > 0) sqFill(bx, base - h, bw, h, 2, col);
    if (cnt[ch] > 0) {
      String n = String(cnt[ch]);
      tft.setTextColor(C_FG, C_BG);
      tft.drawString(n.c_str(), bx + (bw - tft.textWidth(n.c_str())) / 2, base - h - 9);
    }
    String lbl = String(ch);
    tft.setTextColor(ch == cur ? C_GOOD : C_DIM, C_BG);
    tft.drawString(lbl.c_str(), bx + (bw - tft.textWidth(lbl.c_str())) / 2, base + 4);
  }
  if (scanCount == 0) {
    tft.setFont(&lgfx::fonts::Font2);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("scan first on the SCAN tab", 8, WIFI_LIST_TOP + 4);
  }
}

// SIGNAL: the RSSI history as a line graph, -100 dBm at the bottom and -30 dBm at the top
void drawWifiSignal() {
  int x0 = 30, x1 = SW - 12, y0 = WIFI_LIST_TOP + 10, y1 = SH - 62;
  tft.setFont(&lgfx::fonts::Font0);
  int grid[3] = {-40, -60, -80};
  for (int g = 0; g < 3; g++) {
    int gy = y0 + (int)((long)(-30 - grid[g]) * (y1 - y0) / 70);
    tft.drawFastHLine(x0, gy, x1 - x0, C_LINE);
    String lbl = String(grid[g]);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString(lbl.c_str(), 2, gy - 4);
  }
  int n = rssiHistCount;
  if (n == 0) {
    tft.setFont(&lgfx::fonts::Font2);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("collecting samples...", 8, WIFI_LIST_TOP + 4);
    return;
  }
  int mn = 0, mx = -200, last = 0, prevX = -1, prevY = 0;
  long sum = 0;
  for (int k = 0; k < n; k++) {
    int v = rssiHist[(rssiHistHead - n + k + RSSI_HIST_N) % RSSI_HIST_N];
    if (k == 0 || v < mn) mn = v;
    if (v > mx) mx = v;
    sum += v;
    last = v;
    int px = x0 + (n > 1 ? (x1 - x0) * k / (n - 1) : 0);
    int py = y0 + (int)((long)(-30 - constrain(v, -100, -30)) * (y1 - y0) / 70);
    if (prevX >= 0) tft.drawLine(prevX, prevY, px, py, C_ACC);
    prevX = px;
    prevY = py;
  }
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_FG, C_BG);
  String line1 = "now " + String(last) + " dBm";
  tft.drawString(line1.c_str(), 8, SH - 56);
  String line2 = "min " + String(mn) + "  max " + String(mx) + "  avg " + String((int)(sum / n));
  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(line2.c_str(), 8, SH - 34);
}

// WATCH: how many access points are known, and the latest alerts
void drawWifiWatch() {
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_FG, C_BG);
  String head = "known access points: " + String(watchCount);
  tft.drawString(head.c_str(), 8, WIFI_LIST_TOP);
  if (watchAlertCount == 0) {
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("no alerts yet", 8, WIFI_LIST_TOP + 22);
  }
  for (int k = 0; k < watchAlertCount; k++) {
    String a = watchAlert[k];
    while (a.length() > 1 && tft.textWidth(a.c_str()) > SW - 16) a.remove(a.length() - 1);
    tft.setTextColor(C_ACC2, C_BG);
    tft.drawString(a.c_str(), 8, WIFI_LIST_TOP + 22 + k * 16);
  }
  wifiButton(SW / 2 - 96, SH - 52, 90, "CLEAR", false);
  wifiButton(SW / 2 + 6, SH - 52, 90, "EXPORT CSV", true);
}

// the area under the tab bar, depending on the selected tab
void drawWifiBody() {
  if (wifiTab == 0) { drawWifiList(); return; }
  clearWifiBody();
  if (wifiTab == 1)      drawWifiInfo();
  else if (wifiTab == 2) drawWifiChannels();
  else if (wifiTab == 3) drawWifiSignal();
  else if (wifiTab == 4) drawWifiWatch();
  else if (wifiTab == 5) drawWifiPacketMonitor();
  else if (wifiTab == 6) ArpScanner::drawScreen();
  else                   pingDraw();
}

void drawWifi() {
  tft.fillScreen(C_BG);
  bool up = (WiFi.status() == WL_CONNECTED);
  bool scanning = (wifiScanState == WSCAN_RUNNING);
  String right;
  if (scanning) right = "SCANNING";
  else if (wifiConnecting) right = "connecting...";
  else if (up) right = cfgSSID.substring(0, 14);
  else right = "offline";
  drawHeader("WIFI", right);
  drawWifiTabs();
  drawWifiBody();
  tft.setFont(&lgfx::fonts::Font0);
  if (wifiToolMsg.length()) centerText(wifiToolMsg, SW / 2, SH - 26, C_ACC, C_BG);
  String foot;
  if (wifiTab == 0)      foot = "bar scrolls | tap network | blank = rescan";
  else if (wifiTab == 1) foot = "FORGET removes the saved network";
  else if (wifiTab == 2) foot = "bars = networks per channel (last scan)";
  else if (wifiTab == 3) foot = "signal history, one sample every 2 s";
  else if (wifiTab == 4) foot = "new access points are reported after scans";
  else if (wifiTab == 6) foot = "hosts on the network you joined";
  else if (wifiTab == 7) foot = "one ping per second, red = lost";
  else                   foot = "tap a bar = lock channel | STOP reconnects";
  centerText(foot, SW / 2, SH - 8, C_DIM, C_BG);
}
String settingValue(int i) {
  switch (i) {
    case 0: return String(NX_LOOK[nxTheme % NX_THEMES].name);
    case 1: return String(brightPct) + "%";
    case 2: return String(nxAiPersonaName());
    case 3: return nxAiNight() ? String("On") : String("Off");
    case 4: return nxAiMemText();
    case 5: return nxAiLearnOn() ? String("On") : String("Off");
    case 6: return String(chat.size()) + " msgs";
    case 7: return String(ROT_LABEL[rotIdx]);
    case 8: return String("SD / Web >");
    case 9: return lockIsSet() ? String("Password on") : String("No password");
  }
  return String("");
}

// slider geometry for the Brightness row (row 1)
int sliderX0() { return SW * 45 / 100; }
int sliderX1() { return SW - 60; }

bool inBrightSlider(int x, int y) {
  int rowY = 26 + 1 * 19;
  return x >= sliderX0() - 8 && x <= sliderX1() + 8 && y >= rowY && y < rowY + 17;
}

// 5..100 % -> backlight PWM 13..255 (keeps the screen readable at the lowest step)
void applyBrightness() {
  lcd.setBrightness((uint8_t)map(brightPct, 0, 100, 13, 255));
}

void drawSettingsRow(int i) {
  int y = 26 + i * 19;
  tft.setFont(&lgfx::fonts::Font2);
  sqFill(6, y, SW - 12, 17, 5, C_KEY);
  sqFrame(6, y, SW - 12, 17, 5, C_LINE);
  tft.setTextColor(C_FG, C_KEY);
  tft.drawString(SET_LABEL[i], 14, y + 1);

  if (i == 1) {                                    // brightness slider
    int x0 = sliderX0(), x1 = sliderX1(), cy = y + 9;
    int kx = x0 + (brightPct - 5) * (x1 - x0) / 95;
    sqFill(x0, cy - 2, x1 - x0, 5, 2, C_LINE);       // track
    if (kx > x0) sqFill(x0, cy - 2, kx - x0, 5, 2, C_ACC);   // filled part
    tft.fillCircle(kx, cy, 6, C_FG);                             // knob
    tft.fillCircle(kx, cy, 3, C_ACC);
  }

  int rx = SW - 14;                                // right edge of the value text
  String v = settingValue(i);
  int vw = tft.textWidth(v.c_str());
  tft.setTextColor(C_ACC, C_KEY);
  tft.drawString(v.c_str(), rx - vw, y + 1);
}

// set brightness from a touch x position on the slider track
void brightFromX(int x) {
  int x0 = sliderX0(), x1 = sliderX1();
  x = constrain(x, x0, x1);
  int pct = 5 + (x - x0) * 95 / (x1 - x0);
  if (pct == brightPct) return;
  brightPct = pct;
  applyBrightness();
  if (screen == SCR_SETTINGS) drawSettingsRow(1);
}

void drawSettings() {
  tft.fillScreen(C_BG);
  drawHeader("SETTINGS", "");
  for (int i = 0; i < 10; i++) drawSettingsRow(i);
}

void drawAbout() {
  tft.fillScreen(C_BG);
  drawHeader("ABOUT", "");
  tft.setFont(&lgfx::fonts::Font2);
  int y = 30;
  int vx = (SW < 300) ? 104 : 120;
  auto line = [&](const String& k, const String& v) {
    String vv = v;
    while (vv.length() > 1 && tft.textWidth(vv.c_str()) > SW - vx - 4) vv.remove(vv.length() - 1);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString(k.c_str(), 8, y);
    tft.setTextColor(C_FG, C_BG);
    tft.drawString(vv.c_str(), vx, y);
    y += 22;
  };
  line("Firmware", FIRMWARE_VERSION);
  line("Wi-Fi", (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("offline"));
  line("AI", "local, no cloud");
  line("Memory", String(nxAiMemCount()) + " events");
  line("Time", timeIsSet() ? String("synced") : String("not set"));
  line("SD card", sdOK ? String("ok") : String("missing"));
  line("Free RAM", String(ESP.getFreeHeap() / 1024) + " KB");
  tft.setFont(&lgfx::fonts::Font0);
  centerText("passive tools only  |  BOOT = back", SW / 2, SH - 8, C_DIM, C_BG);
}

static NavFx pendingFx = FX_NONE;     // wipe effect for the next redraw() (home drawer)
static bool  navBack = false;          // set by goBack(): the next page change slides to the right
static int   lastDrawnScreen = -1;

static void drawCurrentScreen() {
  switch (screen) {
    case SCR_HOME:     drawHome(); break;
    case SCR_CHAT:     drawChatScreen(); break;
    case SCR_INPUT:    drawInputScreen(); break;
    case SCR_WIFI:     drawWifi(); break;
    case SCR_SETTINGS: drawSettings(); break;
    case SCR_ABOUT:    drawAbout(); break;
    case SCR_CLOCK:    drawClock(); break;
    case SCR_SDVIEW:   sdDraw(); break;
    case SCR_WEATHER:  drawWeather(); break;
    case SCR_BLE:      drawBleScreen(); break;
    case SCR_PWN:      drawPwnScreen(); break;
    case SCR_SYSTEM:   nxSystemDraw(); break;
    case SCR_HID:      nxHIDDraw(); break;
    case SCR_LOCK: drawLock(); break;
    case SCR_DETECT: drawDetect(); break;
    case SCR_UTIL: drawUtil(); break;
    case SCR_RUNBIN: drawRunBin(); break;
    case SCR_SECURITY: drawSecurity(); break;
    case SCR_FWUPDATE: FirmwareUpdate::drawScreen(); break;
  }
}

// Draws the current screen off-screen, then shows it: a slide when the page changes,
// a wipe for the home drawer, otherwise one plain frame transfer.
void redraw() {
  const bool changed = (lastDrawnScreen != -1) && (lastDrawnScreen != (int)screen);
  const NavFx fx = pendingFx;
  const bool back = navBack || screen == SCR_HOME;
  pendingFx = FX_NONE;
  navBack = false;
  lastDrawnScreen = (int)screen;

  if (!fbOK) { drawCurrentScreen(); return; }

  present();                                   // the panel now shows exactly what fbMain holds
  const bool slide = changed && fbOldOK;
  if (slide) nxCopyFrame();
  drawCurrentScreen();
  if (slide) nxSlide(back);
  else if (fx == FX_WIPE_OPEN) nxWipe(true);
  else if (fx == FX_WIPE_CLOSE) nxWipe(false);
  else present();
}

// ============================ LOADING SCREEN ============================
// Partial-update version. The screen is cleared once; each frame only redraws
// small regions (rain bands, title, progress bar, stage line). This is much
// faster and does not blink.
//
// Layout (320x240):
//   rows   0..62  : rain band A
//   rows  68..150 : central box (title + progress bar). Rain never enters it.
//   rows 156..173 : stage text + percentage
//   rows 180..216 : rain band B
//   row  224      : firmware version

#define RAIN_W      12
#define LB_H        82
int RAIN_COLS = 26, RA_BOT = 62, RB_TOP = 180, RB_BOT = 216;   // set by computeLayout()
int LB_X = 36, LB_Y = 68, LB_W = 248;                          // set by computeLayout()

uint16_t loadP     = 0;       // progress 0..1000 (fixed-point, avoids Xtensa float ICE)
uint32_t loadT0    = 0;       // millis() when loading started
bool     loadReady = false;   // true while the loading screen owns the display
int rainPrevTop[27];
int rainPrevBot[27];

// ============================ ROTATION & LAYOUT ============================
// Every screen position is computed from SW and SH, so the UI works in
// landscape and portrait. applyRotation() runs at boot and after each change.
void computeLayout() {
  SW = lcd.width();
  SH = lcd.height();
  KB_Y      = SH - 100;                   // keyboard: 4 taller rows x 25px at the bottom
  LB_W      = min(248, SW - 40);
  LB_X      = (SW - LB_W) / 2;
  LB_Y      = SH / 2 - 52;
  RAIN_COLS = SW / RAIN_W;
  RA_BOT    = LB_Y - 6;                   // rain band above the loading box
  RB_TOP    = LB_Y + LB_H + 30;           // rain band below it
  RB_BOT    = SH - 24;
}

void applyRotation() {
  lcd.setRotation(ROT_VAL[rotIdx]);
  fbCreate();                      // the buffer must match the new width/height
  lastDrawnScreen = -1;            // no slide across an orientation change
  touchResetFilter();              // discard coordinates from the previous orientation
  computeLayout();
  buildGradLut();                         // the gradient is per screen row, so it depends on the height
  buildKeyboard();                        // key positions depend on the screen size
  loadReady = false;
}

uint32_t lhash(uint32_t x) {
  x ^= x >> 16; x *= 0x7feb352dU;
  x ^= x >> 15; x *= 0x846ca68bU;
  x ^= x >> 16;
  return x;
}

// true if a 6x8 character drawn at row y lies completely inside a rain band
bool rainCellInBand(int y) {
  return (y >= 0 && y + 7 <= RA_BOT) || (y >= RB_TOP && y + 7 <= RB_BOT);
}

// clears rows y0..y1 of one rain column, but only inside the rain bands
void rainClearColumn(int x, int y0, int y1) {
  int a0 = max(y0, 0), a1 = min(y1, RA_BOT);
  if (a0 <= a1) tft.fillRect(x, a0, RAIN_W, a1 - a0 + 1, C_BG);
  int b0 = max(y0, RB_TOP), b1 = min(y1, RB_BOT);
  if (b0 <= b1) tft.fillRect(x, b0, RAIN_W, b1 - b0 + 1, C_BG);
}

// ---- boot / loading frame: logo, LED eye, wordmark and the real progress bar (nx_ui.h) ----
void drawLoadingFrame(uint32_t t, uint16_t progress, const char* stage) {
  (void)t;
  if (progress > 1000) progress = 1000;
  loadReady = true;
  nxBootDraw(progress, stage);
  present();
}

// call before a loading sequence: the next frame re-initialises the screen
void loadingBegin() {
  loadReady = false;
  loadT0 = millis();
  loadP  = 0;
}

// call after the loading sequence: the caller redraws its own screen next
void loadingEnd() {
  loadReady = false;
}

// animates the bar from its current value to `to` over `ms` milliseconds
void loadingRun(const char* stage, uint16_t to, uint32_t ms) {
  if (to > 1000) to = 1000;
  uint16_t from = loadP;
  uint32_t t0 = millis();
  uint32_t frameAt = t0;
  if (ms == 0) { loadP = to; drawLoadingFrame(millis() - loadT0, loadP, stage); return; }
  while (true) {
    uint32_t now = millis();
    uint32_t elapsed = now - t0;
    uint32_t x;
    if (elapsed >= ms) x = 1000;
    else x = (elapsed * 1000UL) / ms;

    // Integer smoothstep easing: x is 0..1000. This avoids float-register
    // allocation failures seen with some ESP32 GCC 8.4 builds.
    uint32_t eased = (x * x * (3000UL - 2UL * x)) / 1000000UL;
    int32_t delta = (int32_t)to - (int32_t)from;
    int32_t value = (int32_t)from + (delta * (int32_t)eased) / 1000;
    if (value < 0) value = 0;
    if (value > 1000) value = 1000;
    loadP = (uint16_t)value;
    drawLoadingFrame(now - loadT0, loadP, stage);
    if (elapsed >= ms) break;
    frameAt += 16;                              // target ~60 Hz; display limits actual rate
    int32_t waitMs = (int32_t)(frameAt - millis());
    if (waitMs > 0) nxDelay((uint32_t)waitMs);
  }
  loadP = to;
  drawLoadingFrame(millis() - loadT0, loadP, stage);
}

// kept for compatibility: draws the current loading frame with a message
void splash(const char* msg) {
  drawLoadingFrame(millis() - loadT0, loadP, msg);
}

// ============================ WI-FI ============================
// Packet monitor v2 (channel hopping, spectrum, live feed). Must come before startWifiConnect().
#include "nx_pktmon.h"
#include "nx_pwn.h"
#include "nx_ble.h"
#include "nx_ai.h"
#include "nx_voice.h"
#include "nx_stream.h"
#include "nx_system.h"
#include "nx_HID.h"

// Network tools: shared drawing helpers first, then modules that depend on the
// existing packet monitor / PWN engine. These are separate headers in the sketch folder.
#include "nx_wifitools_common.h"
#include "lwip/tcpip.h"
#include "nx_arpscanner.h"
#include "nx_firmwareupdate.h"
#include "nx_lock.h"
#include "nx_detect.h"
#include "nx_tools.h"
#include "nx_runbin.h"

void nxHIDOpenEditorKeyboard() {
  inputTarget = IN_HID_SCRIPT;
  inputBuf = nxHIDGetEditor();
  kbPage = 0;
  shiftState = 0;
  buildKeyboard();
  screen = SCR_INPUT;
  redraw();
}

// start joining the saved network. Returns at once; pollWifi() finishes the job.
void startWifiConnect() {
  if (pktMonRunning) stopChannelPacketMonitor();
  if (cfgSSID.length() == 0) return;
  WiFi.setAutoReconnect(true);
  WiFi.begin(cfgSSID.c_str(), cfgPass.c_str());
  wifiConnecting = true;
  wifiConnectStart = millis();
  wifiOK = false;
}

void connectWifi() {
  startWifiConnect();
}

// Connection state machine, called from loop(): success, timeout, drop and retry with backoff.
void pollWifi() {
  if (pktMonRunning) return; // do not let reconnect logic retune the radio during monitoring
  bool up = (WiFi.status() == WL_CONNECTED);
  if (wifiScanState == WSCAN_RUNNING || wifiScanFinalizePending || wifiScanTaskHandle != nullptr) return;
  if (wifiConnecting) {
    if (up) {
      wifiConnecting = false;
      wifiOK = true;
      wifiBackoffMs = 5000;
      wifiRetryAt = 0;
      ntpSync();
      if (screen == SCR_WIFI) redraw();
    } else if (millis() - wifiConnectStart > 15000) {
      wifiConnecting = false;
      wifiOK = false;
      wifiRetryAt = millis() + wifiBackoffMs;
      wifiBackoffMs = (wifiBackoffMs * 2 > 60000UL) ? 60000UL : wifiBackoffMs * 2;
      if (screen == SCR_WIFI) redraw();
    }
    return;
  }
  if (up) {                                           // connected by the automatic reconnect
    if (!wifiOK) {
      wifiOK = true;
      nxSystemLog("Wi-Fi connected");
      wifiBackoffMs = 5000;
      wifiRetryAt = 0;
      ntpSync();
      if (screen == SCR_WIFI) redraw();
    }
    return;
  }
  if (wifiOK) {                                       // connection dropped
    nxSystemLog("Wi-Fi disconnected");
    wifiOK = false;
    wifiBackoffMs = 5000;
    wifiRetryAt = millis() + wifiBackoffMs;
    if (screen == SCR_WIFI) redraw();
  }
  // Reconnect work resumes once the scan worker and its result finalization have both finished.
  if (cfgSSID.length() && wifiRetryAt && millis() >= wifiRetryAt) {
    wifiRetryAt = 0;
    startWifiConnect();
  }
}

// Blocking driver scan runs in its own FreeRTOS task. This preserves the known-reliable
// synchronous scan path while the Arduino loop continues to animate the radar and handle touch.
void wifiScanWorker(void* parameter) {
  (void)parameter;
  int oldScan = WiFi.scanComplete();
  if (oldScan == WIFI_SCAN_RUNNING) {
    Serial.println("[NEXUS][WiFi] clearing stale scan state");
    WiFi.scanDelete();
    vTaskDelay(pdMS_TO_TICKS(50));
  } else if (oldScan >= 0) {
    WiFi.scanDelete();
  }

  WiFi.setSleep(false);
  int n = WiFi.scanNetworks(false, true);
  Serial.printf("[NEXUS][WiFi] scanNetworks returned %d; status=%d; mode=%d\n",
                n, (int)WiFi.status(), (int)WiFi.getMode());

  if (n < 0) {
    scanCount = 0;
    wifiScanState = WSCAN_FAILED;
    Serial.printf("[NEXUS][WiFi] scan failed, code=%d\n", n);
  } else {
    int count = (n < WIFI_MAX_NETWORKS) ? n : WIFI_MAX_NETWORKS;
    // Keep scanCount at zero while copying so the UI never renders half-written rows.
    for (int i = 0; i < count; ++i) {
      scanSsid[i] = WiFi.SSID(i);
      scanBssid[i] = WiFi.BSSIDstr(i);
      scanRssi[i] = WiFi.RSSI(i);
      scanCh[i] = WiFi.channel(i);
      scanOpen[i] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
      const wifi_ap_record_t* rec = (const wifi_ap_record_t*)WiFi.getScanInfoByIndex(i);
      scanWps[i] = rec && rec->wps;
    }
    scanCount = count;
    wifiScanState = WSCAN_DONE;
    Serial.printf("[NEXUS][WiFi] scan complete; networks=%d\n", scanCount);
  }
  WiFi.scanDelete();

  // Final UI/state work is deliberately deferred to the main loop.
  wifiScanFinalizePending = true;
  wifiScanTaskHandle = nullptr;
  vTaskDelete(nullptr);
}

void scanWifi() {
  if (wxFetchBusy) { wifiToolMsg = "weather request is still running"; return; }
  if (pktMonRunning) stopChannelPacketMonitor();
  if (wifiScanState == WSCAN_RUNNING || wifiScanTaskHandle != nullptr || wifiScanFinalizePending) return;

  Serial.printf("[NEXUS][WiFi] scan requested; mode=%d status=%d connected=%s\n",
                (int)WiFi.getMode(), (int)WiFi.status(),
                WiFi.status() == WL_CONNECTED ? "yes" : "no");

  // Cancel only an unfinished connection attempt. Preserve an established association.
  if (wifiConnecting) {
    if (WiFi.status() != WL_CONNECTED) WiFi.disconnect(false, false);
    wifiConnecting = false;
    wifiOK = (WiFi.status() == WL_CONNECTED);
  }

  scanCount = 0;
  scanScroll = 0;
  wifiScanState = WSCAN_RUNNING;
  nxSystemLog("Wi-Fi scan started");
  wifiScanStart = millis();
  wifiScanDoneAt = 0;
  radarHead = 0;
  radarT = 0;
  wifiToolMsg = "";
  if (screen == SCR_WIFI) redraw();

  BaseType_t created = xTaskCreate(wifiScanWorker, "nexusWifiScan", 8192, nullptr, 1, &wifiScanTaskHandle);
  if (created != pdPASS) {
    wifiScanTaskHandle = nullptr;
    wifiScanState = WSCAN_FAILED;
    wifiToolMsg = "could not start Wi-Fi scan";
    Serial.println("[NEXUS][WiFi] failed to create scan task");
    if (screen == SCR_WIFI) redraw();
  }
}

// Called from loop(): performs all non-thread-safe UI and watcher work after the scan worker finishes.
void pollWifiScan() {
  if (!wifiScanFinalizePending) return;
  wifiScanFinalizePending = false;

  if (wifiScanState == WSCAN_DONE) {
    nxSystemLog("Wi-Fi scan completed");
    wifiWatchLearn();
    wifiScanDoneAt = millis();
  }
  if (cfgSSID.length() && WiFi.status() != WL_CONNECTED) {
    wifiConnecting = false;
    wifiOK = false;
    wifiRetryAt = millis() + 1000;
  }
  if (screen == SCR_WIFI) redraw();
}

// ============================ SD & PREFERENCES ============================
// Keep RAM and SD usage bounded on long-running devices. NVS is authoritative
// for values explicitly saved by the UI; config.txt supplies initial defaults.
static const size_t CHAT_MAX_MESSAGES = 24;
static const size_t CHAT_MAX_MESSAGE_BYTES = 512;
static const uint32_t CHATLOG_MAX_BYTES = 64 * 1024;

void trimChatHistory() {
  // Called only when no AI response placeholder is in flight.
  while (chat.size() > CHAT_MAX_MESSAGES) chat.erase(chat.begin());
  for (auto &m : chat) {
    if (m.text.length() > CHAT_MAX_MESSAGE_BYTES)
      m.text = m.text.substring(0, CHAT_MAX_MESSAGE_BYTES);
  }
}

void logChat(const char* who, const String& text) {
  if (!sdOK) return;
  SD.mkdir("/nexus");
  const char* path = "/nexus/chatlog.txt";
  const char* oldPath = "/nexus/chatlog.old";
  File existing = SD.open(path, FILE_READ);
  bool rotate = false;
  if (existing) { rotate = existing.size() >= CHATLOG_MAX_BYTES; existing.close(); }
  if (rotate) {
    SD.remove(oldPath);
    SD.rename(path, oldPath); // retain one previous log instead of filling the card
  }
  File f = SD.open(path, FILE_APPEND);
  if (f) {
    f.print(who);
    f.print(": ");
    // Bound a single log record even if a provider returns an unexpectedly long reply.
    if (text.length() > CHAT_MAX_MESSAGE_BYTES) f.println(text.substring(0, CHAT_MAX_MESSAGE_BYTES));
    else f.println(text);
    f.close();
  }
}

void loadPrefs() {
  prefs.begin("nexus", false);
  cfgSSID    = prefs.getString("ssid", "");
  cfgPass    = prefs.getString("pass", "");
  nxSetTheme(prefs.isKey("theme") ? prefs.getUChar("theme", 0) : (prefs.getBool("darkui", false) ? 1 : 0));
  brightPct  = prefs.getUChar("bpct", 70);
  rotIdx     = prefs.getUChar("rot", 0);
  tzHours    = (int)prefs.getUChar("tzh", 12) - 12;
  clockCityName = prefs.getString("clkname", "");
  clockCityCountry = prefs.getString("clkcountry", "");
  clockCityTimezone = prefs.getString("clktz", "");
  clockCityLat = prefs.getFloat("clklat", 0.0f);
  clockCityLon = prefs.getFloat("clklon", 0.0f);
  clockCityOffsetSec = prefs.getInt("clkoff", 0);
  clockCityConfigured = clockCityName.length() > 0;
  wxCityName = prefs.getString("wxname", "");
  wxCityCountry = prefs.getString("wxcountry", "");
  wxCityTimezone = prefs.getString("wxtz", "");
  wxCityLat = prefs.getFloat("wxlat", 0.0f);
  wxCityLon = prefs.getFloat("wxlon", 0.0f);
  wxCityConfigured = wxCityName.length() > 0;
  brightPct  = constrain(brightPct, 5, 100);
  if (rotIdx > 3) rotIdx = 0;
  loadTouchCalibrationForRotation();
  if (tzHours < -12 || tzHours > 14) tzHours = 0;
}

// Create a documented starter config only when the file is missing.
// Existing user config is never overwritten.
bool createDefaultSdConfig() {
  if (!sdOK) return false;
  if (SD.exists("/nexus/config.txt")) return true;

  File out = SD.open("/nexus/config.txt", FILE_WRITE);
  if (!out) return false;
  out.println("# NEXUS-CYD configuration");
  out.println("# Generated automatically by " FIRMWARE_VERSION "");
  out.println("# Hardware: ESP32-2432S028R (CYD), ESP32, 2.8-inch 320x240 TFT");
  out.println("# Display driver is selected in the sketch build configuration.");
  out.println("# SD: SPI, CS=GPIO5, SCK=GPIO18, MISO=GPIO19, MOSI=GPIO23");
  out.println("# Touch: LovyanGFX native XPT2046; CS=16, CLK=12, MOSI=11, MISO=13, IRQ unused");
  out.println("# Rotation options: Landscape, Portrait +90, Portrait -90, Landscape 180");
  out.println("# Lines use KEY=VALUE. Keep values on one line; do not add quotes.");
  out.println("# SD config values are defaults only when no value is saved in device Preferences.");
  out.println();
  out.println("# Wi-Fi credentials (optional)");
  out.println("SSID=");
  out.println("PASS=");
  out.println();
  out.flush();
  out.close();
  return SD.exists("/nexus/config.txt");
}

void loadSdConfig() {
  sdOK = SD.begin(PIN_SD_CS);
  if (!sdOK) return;
  SD.mkdir("/nexus");
  if (!SD.exists("/nexus/config.txt")) createDefaultSdConfig();
  File f = SD.open("/nexus/config.txt", FILE_READ);
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    if (line.length() > 512) continue;  // ignore malformed/oversized config lines
    line.trim();
    int eq = line.indexOf('=');
    if (line.startsWith("#") || eq < 0) continue;
    String k = line.substring(0, eq);
    k.trim();
    k.toUpperCase();
    String v = line.substring(eq + 1);
    v.trim();
    const char* hex = v.c_str();
    if (*hex == '#') hex++;
    // SD config is a fallback for values not explicitly saved in NVS.
    // This prevents an old config.txt from silently undoing changes made in the UI.
    if (k == "SSID") { if (!prefs.isKey("ssid")) cfgSSID = v; }
    else if (k == "PASS") { if (!prefs.isKey("pass")) cfgPass = v; }
  }
  f.close();
}

// ============================ AI (local, on-device) ============================
// The chat talks to the on-device brain in nx_ai.h: no network, no account, no key.
// A reply shows up after a short "thinking" pause so the typing bubble still plays.
void pushAi(const String& text) {
  trimChatHistory();
  String bounded = text;
  if (bounded.length() > CHAT_MAX_MESSAGE_BYTES) bounded.remove(CHAT_MAX_MESSAGE_BYTES);
  chat.push_back({false, bounded});
  trimChatHistory();
  logChat("nexus", bounded);
}

static String   aiPendingQuestion;
static uint32_t aiReplyAt = 0;

static void pollAIRequest() {
  if (!aiBusy) return;
  if ((int32_t)(millis() - aiReplyAt) < 0) return;
  String reply = nxAiAnswer(aiPendingQuestion, false);
  aiPendingQuestion = String();
  if (reply.length() > CHAT_MAX_MESSAGE_BYTES) reply.remove(CHAT_MAX_MESSAGE_BYTES);
  if (aiPlaceholderIndex < chat.size() && !chat[aiPlaceholderIndex].user &&
      chat[aiPlaceholderIndex].text == "Waiting for response...") {
    chat[aiPlaceholderIndex].text = reply;
    if (nxAiReplyWasSecret()) nxAiMarkSecret(aiPlaceholderIndex);   // on screen only: never logged, wiped after 15 s
    else logChat("nexus", reply);
  }
  aiBusy = false;
  trimChatHistory();
  led(false, false, false);
  if (screen == SCR_CHAT) redraw();
}

void sendChat() {
  if (aiBusy) return;
  String text = inputBuf;
  inputBuf = "";
  text.trim();
  if (text.length() == 0) return;
  if (text.length() > CHAT_MAX_MESSAGE_BYTES) text.remove(CHAT_MAX_MESSAGE_BYTES);
  trimChatHistory();
  toAscii(text); // display font is ASCII-only
  chat.push_back({true, text});
  logChat("you", text);
  aiPlaceholderIndex = chat.size();
  chat.push_back({false, "Waiting for response..."});
  aiPendingQuestion = text;
  aiReplyAt = millis() + nxAiThinkMs(text);
  aiBusy = true;
  redraw();
  led(false, false, true);
}

// ============================ CLOCK ============================
// The system clock always runs in UTC. NTP sets it when Wi-Fi is up, and the
// clock app can set it by hand. Shown time = UTC + tzHours.
bool timeIsSet() { return time(nullptr) > 1700000000; }   // later than Nov 2023 = real time

// HTTPS checks certificate dates, so it only works after Wi-Fi is up AND the clock is set
String netBlockReason() {
  return (WiFi.status() != WL_CONNECTED) ? String("connect Wi-Fi first") : String("waiting for clock sync, retry in a few s");
}

void refreshClockCityOffset();

void ntpSync() {
  // configTime starts SNTP without waiting for a city-offset HTTPS request.
  // Do not perform blocking HTTP inside pollWifi(), which runs on the UI loop.
  configTime(0, 0, "pool.ntp.org", "time.google.com");    // system clock remains UTC
}

// days since 1970-01-01 for a civil date
long daysFromCivil(int y, int m, int d) {
  y -= (m <= 2);
  long era = (y >= 0 ? y : y - 399) / 400;
  long yoe = y - era * 400;
  long doy = (153L * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + doe - 719468;
}

int daysInMonth(int y, int m) {
  static const int dm[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
  return dm[m - 1];
}

// ----- world clock: fixed standard offsets plus DST rules -----
// dst: 0 none, 1 EU (Frankfurt, London), 2 US (New York, Los Angeles), 3 Australia (Sydney)
const WorldCity WORLD_CITIES[8] = {
  {"Tehran",        210, 0},
  {"Frankfurt",      60, 1},
  {"London",          0, 1},
  {"Dubai",         240, 0},
  {"New York",     -300, 2},
  {"Los Angeles",  -480, 2},
  {"Tokyo",         540, 0},
  {"Sydney",        600, 3},
};
const int WORLD_COUNT = 8;

// day of month of the n-th Sunday (n = 1..4), or the last Sunday (n = 0)
int sundayOfMonth(int y, int m, int n) {
  long d1 = daysFromCivil(y, m, 1);
  int wd1 = (int)(((d1 % 7) + 7 + 4) % 7);            // 0 = Sunday
  int firstSun = 1 + (7 - wd1) % 7;
  if (n > 0) return firstSun + (n - 1) * 7;
  int dim = daysInMonth(y, m);
  int d = firstSun;
  while (d + 7 <= dim) d += 7;
  return d;
}

bool worldDst(uint8_t kind, int stdMin, long utc) {
  if (kind == 0) return false;
  time_t t = (time_t)utc;
  struct tm g;
  gmtime_r(&t, &g);
  int y = g.tm_year + 1900;
  long stdSec = (long)stdMin * 60;
  if (kind == 1) {          // EU: last Sunday of March 01:00 UTC -> last Sunday of October 01:00 UTC
    long start = daysFromCivil(y, 3, sundayOfMonth(y, 3, 0)) * 86400L + 3600;
    long end   = daysFromCivil(y, 10, sundayOfMonth(y, 10, 0)) * 86400L + 3600;
    return utc >= start && utc < end;
  }
  if (kind == 2) {          // US: 2nd Sunday of March 02:00 local -> 1st Sunday of November 02:00 local
    long start = daysFromCivil(y, 3, sundayOfMonth(y, 3, 2)) * 86400L + 7200 - stdSec;
    long end   = daysFromCivil(y, 11, sundayOfMonth(y, 11, 1)) * 86400L + 3600 - stdSec;
    return utc >= start && utc < end;
  }
  // Australia (southern): DST from 1st Sunday of October to 1st Sunday of April
  long endA   = daysFromCivil(y, 4, sundayOfMonth(y, 4, 1)) * 86400L + 7200 - stdSec;
  long startA = daysFromCivil(y, 10, sundayOfMonth(y, 10, 1)) * 86400L + 7200 - stdSec;
  return utc < endA || utc >= startA;
}

struct tm worldTm(int i, long utc) {
  const WorldCity& c = WORLD_CITIES[i];
  long off = (long)c.stdMin * 60 + (worldDst(c.dst, c.stdMin, utc) ? 3600 : 0);
  time_t t = (time_t)(utc + off);
  struct tm g;
  gmtime_r(&t, &g);
  return g;
}

String worldOffsetText(int i, long utc) {
  const WorldCity& c = WORLD_CITIES[i];
  int m = c.stdMin + (worldDst(c.dst, c.stdMin, utc) ? 60 : 0);
  char buf[12];
  snprintf(buf, sizeof(buf), "UTC%+d:%02d", m / 60, abs(m % 60));
  return String(buf);
}

void drawWorldList() {
  tft.fillRect(0, 22, SW, SH - 22 - 48, C_BG);
  tft.setFont(&lgfx::fonts::Font2);
  if (!timeIsSet()) {
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("time is not set", 8, 40);
    return;
  }
  long utc = (long)time(nullptr);
  for (int i = 0; i < WORLD_COUNT; i++) {
    const WorldCity& c = WORLD_CITIES[i];
    int y = 26 + i * 20;
    tft.setFont(&lgfx::fonts::Font2);
    sqFill(6, y, SW - 12, 18, 5, C_KEY);
    sqFrame(6, y, SW - 12, 18, 5, C_LINE);
    tft.setTextColor(C_FG, C_KEY);
    tft.drawString(c.name, 12, y + 1);
    String off = worldOffsetText(i, utc);
    tft.setFont(&lgfx::fonts::Font0);
    tft.setTextColor(C_DIM, C_KEY);
    tft.drawString(off.c_str(), 124, y + 6);
    struct tm g = worldTm(i, utc);
    char hm[6];
    snprintf(hm, sizeof(hm), "%02d:%02d", g.tm_hour, g.tm_min);
    tft.setFont(&lgfx::fonts::Font2);
    tft.setTextColor(C_ACC, C_KEY);
    tft.drawString(hm, SW - 14 - tft.textWidth(hm), y + 1);
  }
}

struct tm localNow() {
  int offset = clockCityConfigured ? clockCityOffsetSec : tzHours * 3600;
  time_t t = time(nullptr) + (time_t)offset;
  struct tm tmv;
  gmtime_r(&t, &tmv);
  return tmv;
}

// set the system clock from a local date and time
void setLocalTime(int y, int mo, int d, int h, int mi) {
  int offset = clockCityConfigured ? clockCityOffsetSec : tzHours * 3600;
  long epoch = daysFromCivil(y, mo, d) * 86400L + h * 3600L + mi * 60L - (long)offset;
  struct timeval tv = {(time_t)epoch, 0};
  settimeofday(&tv, nullptr);
}

void clockEditBegin() {
  struct tm t = localNow();
  clkY   = constrain(t.tm_year + 1900, 2000, 2099);
  clkM   = t.tm_mon + 1;
  clkD   = t.tm_mday;
  clkH   = t.tm_hour;
  clkMin = t.tm_min;
  clockEdit = true;
}

void clampDay() {
  int dm = daysInMonth(clkY, clkM);
  if (clkD > dm) clkD = dm;
  if (clkD < 1) clkD = 1;
}

// field: 0 year, 1 month, 2 day, 3 hour, 4 minute, 5 UTC offset
void clockAdjust(int field, int delta) {
  switch (field) {
    case 0: clkY = constrain(clkY + delta, 2000, 2099); break;
    case 1: clkM = (clkM - 1 + delta + 12) % 12 + 1; break;
    case 2: clkD = (clkD - 1 + delta + 31) % 31 + 1; break;
    case 3: clkH = (clkH + delta + 24) % 24; break;
    case 4: clkMin = (clkMin + delta + 60) % 60; break;
    case 5: tzHours = constrain(tzHours + delta, -12, 14); break;
  }
  clampDay();
}

void drawClockTime() {
  tft.fillRect(0, 26, SW, 124, C_BG);
  tft.setFont(&lgfx::fonts::Font2);
  if (clockCityConfigured) centerText(clockCityName + (clockCityCountry.length() ? String(", ") + clockCityCountry : String("")), SW / 2, 36, C_DIM, C_BG);
  else centerText("tap here to choose clock city", SW / 2, 36, C_DIM, C_BG);
  if (!timeIsSet()) {
    tft.setTextColor(C_DIM, C_BG);
    centerText("time is not set", SW / 2, 84, C_DIM, C_BG);
    centerText((WiFi.status() == WL_CONNECTED) ? "press SYNC to fetch the time" : "connect Wi-Fi, or press SET",
               SW / 2, 110, C_DIM, C_BG);
    return;
  }
  struct tm t = localNow();
  char hm[6], sec[4];
  snprintf(hm, sizeof(hm), "%02d:%02d", t.tm_hour, t.tm_min);
  snprintf(sec, sizeof(sec), "%02d", t.tm_sec);

  tft.setFont(&lgfx::fonts::Font7);
  int tw = tft.textWidth(hm);
  int x0 = SW / 2 - tw / 2;
  tft.setTextColor(C_ACC, C_BG);
  tft.drawString(hm, x0, 64);

  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(sec, x0 + tw + 6, 80);

  static const char* WDN[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* MON[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  String dl = String(WDN[t.tm_wday]) + " " + String(t.tm_mday) + " " + MON[t.tm_mon] + " " + String(t.tm_year + 1900);
  tft.setTextColor(C_FG, C_BG);
  centerText(dl, SW / 2, 134, C_FG, C_BG);

  int bx = 40, bw = SW - 80;                       // seconds progress bar
  sqFill(bx, 146, bw, 3, 1, C_LINE);
  int fw = bw * t.tm_sec / 59;
  if (fw > 0) sqFill(bx, 146, fw, 3, 1, C_ACC);
}

void drawClockButtons() {
  int y = SH - 44;
  int bw = (SW - 32) / 3;
  bool net = (WiFi.status() == WL_CONNECTED);
  const char* mid = (clockView == 1) ? "LOCAL" : "WORLD";
  tft.setFont(&lgfx::fonts::Font2);
  for (int b = 0; b < 3; b++) {
    int x = 10 + b * (bw + 6);
    const char* lbl = (b == 0) ? "SET" : ((b == 1) ? mid : "SYNC");
    uiButton(x, y, bw, 30, lbl, false);
    if (b == 2 && !net) centerText(lbl, x + bw / 2, y + 15, C_DIM, C_KEY);
  }
}

void drawClockEdit() {
  static const char* NAMES[6] = {"YEAR", "MONTH", "DAY", "HOUR", "MIN", "UTC"};
  int cw = SW / 3;
  for (int f = 0; f < 6; f++) {
    int r = f / 3, c = f % 3;
    int x = c * cw + 3, y = 34 + r * 66, w = cw - 6, h = 60;
    int cx = x + w / 2;
    sqFill(x, y, w, h, 8, C_KEY);
    sqFrame(x, y, w, h, 8, C_LINE);
    tft.setFont(&lgfx::fonts::Font0);
    tft.setTextColor(C_DIM, C_KEY);
    tft.drawString(NAMES[f], x + 6, y + 4);
    tft.fillTriangle(cx - 6, y + 12, cx + 6, y + 12, cx, y + 6, C_ACC);            // up
    tft.fillTriangle(cx - 6, y + h - 12, cx + 6, y + h - 12, cx, y + h - 6, C_ACC); // down

    char buf[12];
    switch (f) {
      case 0: snprintf(buf, sizeof(buf), "%d", clkY); break;
      case 1: snprintf(buf, sizeof(buf), "%02d", clkM); break;
      case 2: snprintf(buf, sizeof(buf), "%02d", clkD); break;
      case 3: snprintf(buf, sizeof(buf), "%02d", clkH); break;
      case 4: snprintf(buf, sizeof(buf), "%02d", clkMin); break;
      default: snprintf(buf, sizeof(buf), "%+d", tzHours); break;
    }
    tft.setFont(&lgfx::fonts::Font2);
    centerText(String(buf), cx, y + h / 2, C_FG, C_KEY);
  }
  sqFill(10, 176, SW - 20, 30, 8, C_ACC);
  centerText("DONE", SW / 2, 191, C_BG, C_ACC);
  tft.setFont(&lgfx::fonts::Font0);
  centerText("tap upper half +1, lower half -1   |   BOOT = cancel", SW / 2, SH - 8, C_DIM, C_BG);
}

void drawClock() {
  tft.fillScreen(C_BG);
  String right = clockCityConfigured ? clockCityName.substring(0, 10) : (timeIsSet() ? (String("UTC") + (tzHours >= 0 ? "+" : "") + String(tzHours)) : String("not set"));
  if (clockEdit) {
    drawHeader("CLOCK", right);
    drawClockEdit();
    return;
  }
  if (clockView == 1) {
    drawHeader("WORLD TIME", String("8 cities"));
    drawWorldList();
  } else {
    drawHeader("CLOCK", right);
    drawClockTime();
  }
  drawClockButtons();
}

// Open the shared on-screen input page for passwords, keys, and city names.
void openInput(InTarget target) {
  inputTarget = target;
  inputBuf = "";
  shiftState = 0;
  lastShiftTap = 0;
  kbPage = 0;
  buildKeyboard();
  screen = SCR_INPUT;
  redraw();
}

void clockTap(int x, int y) {
  if (clockEdit) {
    if (y >= 176 && y < 206) {                              // DONE: apply and save
      setLocalTime(clkY, clkM, clkD, clkH, clkMin);
      prefs.putUChar("tzh", (uint8_t)(tzHours + 12));
      clockEdit = false;
      redraw();
      return;
    }
    int cw = SW / 3;
    int col = constrain(x / cw, 0, 2);
    int f = -1;
    for (int r = 0; r < 2; r++) {
      int top = 34 + r * 66;
      if (y >= top && y < top + 60) f = r * 3 + col;
    }
    if (f < 0) return;
    int top = 34 + (f / 3) * 66;
    clockAdjust(f, (y - top < 30) ? 1 : -1);
    redraw();
    return;
  }
  // Tap the clock face to choose a city worldwide.
  if (y >= 24 && y < 58) { openInput(IN_CLOCKCITY); return; }
  // normal mode: SET | LOCAL/WORLD | SYNC
  if (y >= SH - 44 && y < SH - 14) {
    int bw = (SW - 32) / 3;
    int b = constrain((x - 10) / (bw + 6), 0, 2);
    if (b == 0) { clockEditBegin(); redraw(); return; }
    if (b == 1) { clockView = 1 - clockView; redraw(); return; }
    if (WiFi.status() == WL_CONNECTED) ntpSync();
    redraw();
  }
}

// ============================ SD VIEWER ============================
// browse folders and read text files on the SD card (pages of text)
String sdFormatSize(uint64_t b) {
  if (b < 1024ULL) return String((unsigned long)b) + " B";
  if (b < 1024ULL * 1024ULL) return String((double)b / 1024.0, 1) + " KB";
  if (b < 1024ULL * 1024ULL * 1024ULL) return String((double)b / (1024.0 * 1024.0), 1) + " MB";
  return String((double)b / (1024.0 * 1024.0 * 1024.0), 1) + " GB";
}

String sdJoin(const String& dir, const String& name) {
  return (dir == "/") ? ("/" + name) : (dir + "/" + name);
}

int sdVisibleRows() { return (SH - 50) / 22; }

void sdLoadDir() {
  sdCount = 0;
  sdTotal = 0;
  sdSel = 0;
  sdScroll = 0;
  if (!sdOK) return;
  for (int pass = 0; pass < 2; pass++) {          // pass 0: folders, pass 1: files
    File dir = SD.open(sdPath.c_str());
    if (!dir || !dir.isDirectory()) return;
    File e = dir.openNextFile();
    while (e) {
      bool isDir = e.isDirectory();
      if (isDir == (pass == 0)) {
        String n = String(e.name());
        int slash = n.lastIndexOf('/');
        if (slash >= 0) n = n.substring(slash + 1);
        if (n.length()) {
          sdTotal++;
          if (sdCount < SD_MAX_ENTRIES) {
            sdNames[sdCount] = n;
            sdDirs[sdCount] = isDir;
            sdSizes[sdCount] = isDir ? 0 : e.size();
            sdCount++;
          }
        }
      }
      e.close();
      e = dir.openNextFile();
    }
    dir.close();
  }
  // The NEXUS system folder is always the first row at root.
  if (sdPath == "/") {
    for (int k = 0; k < sdCount; k++) {
      if (sdDirs[k] && sdNames[k].equalsIgnoreCase("nexus")) {
        String tn = sdNames[0]; sdNames[0] = sdNames[k]; sdNames[k] = tn;
        bool td = sdDirs[0];    sdDirs[0] = sdDirs[k];   sdDirs[k] = td;
        uint32_t ts = sdSizes[0]; sdSizes[0] = sdSizes[k]; sdSizes[k] = ts;
        break;
      }
    }
  }

  // Keep the list deterministic: folders first, then files, each alphabetically.
  int dirEnd = 0;
  while (dirEnd < sdCount && sdDirs[dirEnd]) dirEnd++;
  const int dirStart = (sdPath == "/" && sdCount > 0 && sdDirs[0] && sdNames[0].equalsIgnoreCase("nexus")) ? 1 : 0;
  for (int i = dirStart; i < dirEnd; ++i) {
    for (int j = i + 1; j < dirEnd; ++j) {
      String a = sdNames[i], b = sdNames[j]; a.toLowerCase(); b.toLowerCase();
      if (a.compareTo(b) > 0) {
        String tn = sdNames[i]; sdNames[i] = sdNames[j]; sdNames[j] = tn;
        uint32_t ts = sdSizes[i]; sdSizes[i] = sdSizes[j]; sdSizes[j] = ts;
      }
    }
  }
  for (int i = dirEnd; i < sdCount; ++i) {
    for (int j = i + 1; j < sdCount; ++j) {
      String a = sdNames[i], b = sdNames[j]; a.toLowerCase(); b.toLowerCase();
      if (a.compareTo(b) > 0) {
        String tn = sdNames[i]; sdNames[i] = sdNames[j]; sdNames[j] = tn;
        uint32_t ts = sdSizes[i]; sdSizes[i] = sdSizes[j]; sdSizes[j] = ts;
      }
    }
  }
}

void sdUp() {
  int slash = sdPath.lastIndexOf('/');
  sdPath = (slash <= 0) ? String("/") : sdPath.substring(0, slash);
  sdLoadDir();
}

void sdMove(int d) {
  if (sdCount == 0) return;
  sdSel = constrain(sdSel + d, 0, sdCount - 1);
  int vis = sdVisibleRows();
  if (sdSel < sdScroll) sdScroll = sdSel;
  if (sdSel >= sdScroll + vis) sdScroll = sdSel - vis + 1;
  redraw();
}

// check the first 256 bytes: mostly text or binary?
void sdCheckFile() {
  sdBinary = false;
  sdFileSize = 0;
  File f = SD.open(sdFilePath.c_str());
  if (!f) return;
  sdFileSize = f.size();
  int bad = 0, n = 0;
  while (f.available() && n < 256) {
    int c = f.read();
    n++;
    if (c == '\n' || c == '\r' || c == '\t') continue;
    if (c < 32 || c > 126) bad++;
  }
  f.close();
  sdBinary = (n > 0 && bad * 5 > n);          // more than 20% non-text bytes
}

void sdOpenItem(int i) {
  if (sdCount == 0 || i < 0 || i >= sdCount) return;
  if (sdDirs[i]) {
    sdPath = sdJoin(sdPath, sdNames[i]);
    sdLoadDir();
  } else {
    sdFileName = sdNames[i];
    sdFilePath = sdJoin(sdPath, sdNames[i]);
    String lower = sdFileName; lower.toLowerCase();
    if (lower.endsWith(".bin")) { runOffer(sdFilePath); return; }
    sdCheckFile();
    sdInFile = true;
    sdPageOff = 0;
    sdNextOff = 0;
    sdPageHist.clear();
  }
  redraw();
}

void sdNextPage() {
  if (sdNextOff >= sdFileSize) return;
  sdPageHist.push_back(sdPageOff);
  sdPageOff = sdNextOff;
  redraw();
}

void sdPrevPage() {
  if (sdPageHist.empty()) return;
  sdPageOff = sdPageHist.back();
  sdPageHist.pop_back();
  redraw();
}

void sdDrawLine(int row, const String& text) {
  int lh = tft.fontHeight() + 2;
  tft.setTextColor(C_FG, C_BG);
  tft.drawString(text.c_str(), 6, 26 + row * lh);
}

// NEXUS system items: the folder in the root, and config, chat log and Wi-Fi log inside it
bool sdIsSystem(int i) {
  if (sdPath == "/") return sdDirs[i] && sdNames[i].equalsIgnoreCase("nexus");
  if (sdPath.equalsIgnoreCase("/nexus")) {
    const String& n = sdNames[i];
    return n.equalsIgnoreCase("config.txt") || n.equalsIgnoreCase("chatlog.txt") || n.equalsIgnoreCase("wifi_scan.csv");
  }
  return false;
}

void drawSdRow(int i, int y) {
  tft.setFont(&lgfx::fonts::Font2);
  bool sel = (i == sdSel);
  uint16_t bg = sel ? C_ACC : C_KEY;
  uint16_t fg = sel ? C_BG : C_FG;
  sqFill(6, y, SW - 26, 20, 5, bg);
  if (!sel) sqFrame(6, y, SW - 26, 20, 5, C_LINE);
  String tag = sdIsSystem(i) ? String("[SYS] ") : (sdDirs[i] ? String("[DIR] ") : String(""));
  String name = tag + sdNames[i];
  int maxw = SW - 26 - 80;
  while (name.length() > 1 && tft.textWidth(name.c_str()) > maxw) name.remove(name.length() - 1);
  tft.setTextColor(fg, bg);
  tft.drawString(name.c_str(), 12, y + 2);
  if (!sdDirs[i]) {
    String sz = sdFormatSize(sdSizes[i]);
    tft.drawString(sz.c_str(), SW - 30 - tft.textWidth(sz.c_str()), y + 2);
  }
}

// the SD rows and their bar, painted in strips
void drawSdRows() {
  int vis = sdVisibleRows();
  int y0 = 26, y1 = SH - 14;
  for (int sy = y0; sy < y1; sy += LIST_STRIP_H) {
    int sy1 = min(y1, sy + LIST_STRIP_H);
    tft.setClipRect(0, sy, SW, sy1 - sy);
    tft.fillRect(0, sy, SW, sy1 - sy, C_BG);
    for (int r = 0; r < vis; r++) {
      int i = sdScroll + r;
      if (i >= sdCount) break;
      int y = 26 + r * 22;
      if (y + 20 <= sy || y >= sy1) continue;
      drawSdRow(i, y);
    }
    drawListBar(SCROLL_SD, sdScroll);
    tft.clearClipRect();
  }
}

void drawSdList() {
  tft.fillScreen(C_BG);
  String path = sdPath;
  if (path.length() > 18) path = "..." + path.substring(path.length() - 15);
  drawHeader("SD CARD", sdOK ? path : String("no card"));
  drawSdRows();
  tft.setFont(&lgfx::fonts::Font2);
  if (!sdOK) {
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("SD card not found", 8, 40);
  } else if (sdCount == 0) {
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("empty folder", 8, 40);
  }
  tft.setFont(&lgfx::fonts::Font0);
  String foot;
  if (!sdOK) foot = "Insert SD card to browse files";
  else {
    foot = "SD " + sdFormatSize(SD.usedBytes()) + "/" + sdFormatSize(SD.totalBytes());
    foot += " | " + String(sdTotal) + " entries";
  }
  while (foot.length() > 1 && tft.textWidth(foot.c_str()) > SW - 12) foot.remove(foot.length() - 1);
  centerText(foot, SW / 2, SH - 8, C_DIM, C_BG);
}

void drawSdFile() {
  tft.fillScreen(C_BG);
  drawHeader(sdFileName.substring(0, 20), sdFormatSize(sdFileSize));
  if (sdBinary) {
    tft.setFont(&lgfx::fonts::Font2);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString("binary file, not shown as text", 8, 40);
  } else {
    File f = SD.open(sdFilePath.c_str());
    tft.setFont(&lgfx::fonts::Font0);
    if (!f) {
      tft.setTextColor(C_DIM, C_BG);
      tft.drawString("cannot open file", 8, 40);
    } else {
      int lh = tft.fontHeight() + 2;
      int cw = tft.textWidth("M");
      int maxCols = (SW - 12) / cw;
      int maxRows = (SH - 26 - 16) / lh;
      f.seek(sdPageOff);
      uint32_t pos = sdPageOff;
      int rows = 0;
      String line = "";
      bool stop = false;
      while (!stop && f.available()) {
        int ch = f.read();
        pos++;
        if (ch == '\r') continue;
        if (ch == '\n') {
          sdDrawLine(rows++, line);
          line = "";
          if (rows >= maxRows) { sdNextOff = pos; stop = true; }
          continue;
        }
        if (ch == '\t') ch = ' ';
        if (ch < 32 || ch > 126) ch = '.';
        if ((int)line.length() >= maxCols) {
          sdDrawLine(rows++, line);
          line = "";
          if (rows >= maxRows) { sdNextOff = pos - 1; stop = true; break; }   // this char starts the next page
        }
        line += (char)ch;
      }
      if (!stop) {
        if (line.length()) sdDrawLine(rows++, line);
        sdNextOff = sdFileSize;
      }
      f.close();
    }
  }
  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(("page " + String(sdPageHist.size() + 1) + "   BOOT: next   hold: back").c_str(), 6, SH - 12);
}

void sdDraw() {
  if (sdInFile) drawSdFile();
  else drawSdList();
}

// touch: list = top third up, bottom third down, middle opens
//        file = top third previous page, bottom third next page, middle = back to list
void sdTap(int x, int y) {
  if (sdInFile) {
    if (y < SH / 3) sdPrevPage();
    else if (y >= 2 * SH / 3) sdNextPage();
    else { sdInFile = false; redraw(); }
    return;
  }
  // list: a tap opens the row under the finger. Only the bar scrolls the list.
  int vis = sdVisibleRows();
  if (x >= 6 && x < SW - BAR_HIT_W && y >= 26 && y < 26 + vis * 22) {
    int r = (y - 26) / 22;
    if ((y - 26) % 22 < 20 && sdScroll + r < sdCount) {
      sdSel = sdScroll + r;
      sdOpenItem(sdSel);
    }
  }
}

// BOOT: short press = next item / next page, hold = open item / back to list
void sdShortBoot() {
  if (sdInFile) { sdNextPage(); return; }
  if (sdCount > 0 && sdSel >= sdCount - 1) { sdSel = 0; sdScroll = 0; redraw(); return; }
  sdMove(+1);
}

void sdLongBoot() {
  if (sdInFile) { sdInFile = false; redraw(); return; }
  sdOpenItem(sdSel);
}

// ============================ WEATHER ============================
// current weather from Open-Meteo (free, no API key, non-commercial use)
String wxText(int c) {
  if (c == 0) return String("Clear");
  if (c <= 3) return String("Partly cloudy");
  if (c == 45 || c == 48) return String("Fog");
  if (c >= 51 && c <= 57) return String("Drizzle");
  if (c >= 61 && c <= 67) return String("Rain");
  if (c >= 71 && c <= 77) return String("Snow");
  if (c >= 80 && c <= 82) return String("Showers");
  if (c >= 85 && c <= 86) return String("Snow showers");
  if (c >= 95) return String("Thunderstorm");
  return String("Unknown");
}

// HTTPS is performed in a worker task so touch, animations and the rest of the
// firmware remain responsive. The worker only publishes a small POD result;
// the main loop is the only code that mutates UI-facing weather strings/state.
static void wxFetchWorker(void* parameter) {
  (void)parameter;
  WxFetchResult result = {};
  snprintf(result.status, sizeof(result.status), "network request failed");

  char url[260];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
           "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m&timezone=auto",
           wxFetchLat, wxFetchLon);

  if (WiFi.status() != WL_CONNECTED || !timeIsSet()) {
    snprintf(result.status, sizeof(result.status), "Wi-Fi/time unavailable");
  } else {
    WiFiClientSecure client;
    configureTLS(client);
    HTTPClient http;
    if (!http.begin(client, url)) {
      snprintf(result.status, sizeof(result.status), "cannot start HTTPS request");
    } else {
      http.setTimeout(10000);
      const int code = http.GET();
      String payload;
      const bool payloadOk = code > 0 && readBoundedPayload(http, payload, 6000);
      http.end();
      if (code != 200 || !payloadOk) {
        if (!payloadOk && code > 0) snprintf(result.status, sizeof(result.status), "response too large or timed out");
        else snprintf(result.status, sizeof(result.status), "HTTP/network error %d", code);
      } else {
        JsonDocument filter;
        filter["current"]["temperature_2m"] = true;
        filter["current"]["relative_humidity_2m"] = true;
        filter["current"]["weather_code"] = true;
        filter["current"]["wind_speed_10m"] = true;
        JsonDocument doc;
        const DeserializationError parseErr = deserializeJson(doc, payload, DeserializationOption::Filter(filter));
        if (parseErr != DeserializationError::Ok) {
          snprintf(result.status, sizeof(result.status), "bad data from server");
        } else {
          JsonObject cur = doc["current"].as<JsonObject>();
          if (cur.isNull()) {
            snprintf(result.status, sizeof(result.status), "no current data");
          } else {
            result.temperature = cur["temperature_2m"] | 0.0f;
            result.humidity = cur["relative_humidity_2m"] | 0;
            result.code = cur["weather_code"] | -1;
            result.wind = cur["wind_speed_10m"] | 0.0f;
            result.ok = true;
            result.status[0] = 0;
            if (timeIsSet()) {
              time_t now = time(nullptr);
              struct tm tmv;
              localtime_r(&now, &tmv);
              snprintf(result.updated, sizeof(result.updated), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
            }
          }
        }
      }
    }
  }

  portENTER_CRITICAL(&wxFetchMux);
  wxFetchResult = result;
  wxFetchReady = true;
  wxFetchBusy = false;
  wxFetchTaskHandle = nullptr;
  portEXIT_CRITICAL(&wxFetchMux);
  vTaskDelete(nullptr);
}

bool wxFetch() {
  if (!wxCityConfigured) { wxStatus = "tap city title to choose location"; return false; }
  if (WiFi.status() != WL_CONNECTED || !timeIsSet()) { wxStatus = netBlockReason(); return false; }
  if (pktMonRunning || bleActive() || nxPeersOn || wifiScanState == WSCAN_RUNNING) { wxStatus = "radio busy - stop radio task first"; return false; }
  if (wxFetchBusy) { wxStatus = "weather request already running"; return false; }

  wxFetchLat = wxCityLat;
  wxFetchLon = wxCityLon;
  wxStatus = "loading...";
  portENTER_CRITICAL(&wxFetchMux);
  wxFetchBusy = true;
  wxFetchReady = false;
  portEXIT_CRITICAL(&wxFetchMux);
  if (xTaskCreate(wxFetchWorker, "nexusWeather", 12288, nullptr, 1, &wxFetchTaskHandle) != pdPASS) {
    portENTER_CRITICAL(&wxFetchMux);
    wxFetchBusy = false;
    wxFetchTaskHandle = nullptr;
    portEXIT_CRITICAL(&wxFetchMux);
    wxStatus = "could not start weather task";
    return false;
  }
  return true;
}

void wxPoll() {
  WxFetchResult result;
  bool ready = false;
  portENTER_CRITICAL(&wxFetchMux);
  if (wxFetchReady) {
    result = wxFetchResult;
    wxFetchReady = false;
    ready = true;
  }
  portEXIT_CRITICAL(&wxFetchMux);
  if (!ready) return;

  if (result.ok) {
    wxTemp = result.temperature;
    wxHum = result.humidity;
    wxCode = result.code;
    wxWind = result.wind;
    wxHas = true;
    wxOkAt = millis() ? millis() : 1;
    wxStatus = "";
    wxUpdated = result.updated;
    nxSystemLog("Weather data updated");
  } else {
    wxStatus = result.status;
    nxSystemLog("Weather request failed");
  }
  if (screen == SCR_WEATHER) redraw();
  else if (screen == SCR_HOME && !homeMenuOpen) drawHome();
}

void wxRefresh() {
  wxStatus = "loading...";
  redraw();
  wxFetch();
  redraw();
}

void wxStep(int d) {
  // There is no built-in city list. Refresh only the user-selected location.
  (void)d;
  wxRefresh();
}

void wxTap(int x, int y) {
  // City title opens global search; tapping the body refreshes that city.
  if (y >= 24 && y < 58) { openInput(IN_WXCITY); return; }
  wxRefresh();
}

void drawWeather() {
  tft.fillScreen(C_BG);
  drawHeader("WEATHER", wxCityConfigured ? String("SELECTED") : String("NO CITY"));
  tft.setFont(&lgfx::fonts::Font2);
  String displayCity = wxCityConfigured
      ? wxCityName + (wxCityCountry.length() ? String(", ") + wxCityCountry : String(""))
      : String("Tap to choose city");
  centerText(displayCity, SW / 2, 36, C_ACC, C_BG);

  if (!wxHas) {
    tft.setTextColor(C_DIM, C_BG);
    String msg = wxStatus.length() ? wxStatus : String("tap city title to choose location");
    centerText(msg, SW / 2, SH / 2, C_DIM, C_BG);
  } else {
    int lx = SW / 4, cy = SH / 2 - 14;
    wxIcon(wxCode, lx, cy, 2, C_ACC);
    tft.setFont(&lgfx::fonts::Font2);
    centerText(wxText(wxCode), lx, SH / 2 + 30, C_FG, C_BG);

    int tx = SW / 2 + 4;
    String t = String((int)round(wxTemp));
    tft.setFont(&lgfx::fonts::Font7);
    tft.setTextColor(C_ACC, C_BG);
    tft.drawString(t.c_str(), tx, SH / 2 - 44);
    int tw = tft.textWidth(t.c_str());
    tft.setFont(&lgfx::fonts::Font2);
    tft.setTextColor(C_FG, C_BG);
    tft.drawString("C", tx + tw + 4, SH / 2 - 30);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString(("humidity " + String(wxHum) + " %").c_str(), tx, SH / 2 + 12);
    tft.drawString(("wind " + String(wxWind, 1) + " km/h").c_str(), tx, SH / 2 + 32);
  }

  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextColor(C_DIM, C_BG);
  String foot = wxCityConfigured ? String("tap title: change city  tap body: refresh") : String("tap title to choose city");
  if (wxUpdated.length()) foot += "   updated " + wxUpdated;
  if (wxHas && wxStatus.length()) foot = wxStatus + " (old data)";
  tft.drawString(foot.c_str(), 6, SH - 12);
}

// ============================ NAVIGATION & ACTIONS ============================
void openApp(int i) {
  if (lockGate(i)) return;          // idle app lock
  detBgStop();
  if (i == APP_AI) {
    screen = SCR_CHAT;
    inputTarget = IN_CHAT;
    inputBuf = "";
    kbPage = 0;
    shiftState = 0;
    buildKeyboard();
  } else if (i == APP_WIFI) {       // WiFi scanner and connection screen
    nxAiAmbientAbort();               // the AI's background scan must not fight the scanner
    screen = SCR_WIFI;
    scanWifi();
  } else if (i == APP_BLE) {        // BLE scanner, radar and tracker hints
    screen = SCR_BLE;
    bleEnter();
  } else if (i == APP_DETECT) {
    screen = SCR_DETECT;
    nxAiAmbientAbort();
    detEnter();                       // starts the radio for the selected section
  } else if (i == APP_PWN) {        // passive engine stats, APs, alerts, settings
    screen = SCR_PWN;
  } else if (i == APP_CLOCK) {      // Clock
    screen = SCR_CLOCK;
    clockEdit = false;
  } else if (i == APP_WEATHER) {    // Weather
    screen = SCR_WEATHER;
    wxRefresh();
    return;
  } else if (i == APP_UTIL) {
    screen = SCR_UTIL;
  } else if (i == APP_SD) {         // SD Card
    screen = SCR_SDVIEW;
    sdPath = "/";
    sdInFile = false;
    sdLoadDir();
  } else if (i == APP_SYSTEM) {     // NEXUS system center
    screen = SCR_SYSTEM;
    nxSystemLog("System Center opened");
  } else if (i == APP_HID) {
    screen = SCR_HID;
    nxHIDInit();
  } else if (i == APP_SETTING) {  // Settings
    screen = SCR_SETTINGS;
  } else {                           // About
    screen = SCR_ABOUT;
  }
  redraw();
}
void goBack() {
  if (screen == SCR_HOME) return;
  if (screen == SCR_LOCK) { lockCancel(); return; }
  if (screen == SCR_RUNBIN) { navBack = true; screen = SCR_SDVIEW; redraw(); return; }
  if (screen == SCR_SECURITY) { navBack = true; screen = SCR_SETTINGS; redraw(); return; }
  navBack = true;                                   // the page change slides to the right
  if (screen == SCR_WIFI && pktMonRunning) stopChannelPacketMonitor();
  if (screen == SCR_BLE) bleLeave();
  if (screen == SCR_DETECT) detLeave();
  if (screen == SCR_HID) nxHIDStop();
  if (screen == SCR_FWUPDATE) FirmwareUpdate::firmwareupdateLeave();
  if (screen == SCR_CLOCK && clockEdit) { clockEdit = false; redraw(); return; }
  if (screen == SCR_SDVIEW) {
    if (sdInFile) { sdInFile = false; redraw(); return; }
    if (sdPath == "/") { screen = SCR_HOME; redraw(); return; }
    sdUp();
    redraw();
    return;
  }
  if (screen == SCR_FWUPDATE) { screen = SCR_SETTINGS; redraw(); return; }
  if (screen == SCR_INPUT) {
    if (inputTarget == IN_WIFIPASS) screen = SCR_WIFI;
    else if (inputTarget == IN_CLOCKCITY) screen = SCR_CLOCK;
    else if (inputTarget == IN_WXCITY) screen = SCR_WEATHER;
    else if (inputTarget == IN_HID_SCRIPT) { nxHIDSetEditor(inputBuf); screen = SCR_HID; }
    else if (inputTarget == IN_TOTP) screen = SCR_UTIL;
    else screen = SCR_SETTINGS;
  } else {
    screen = SCR_HOME;
  }
  redraw();
  if (screen == SCR_HOME) radioRestore();
}

// connect to a Wi-Fi network, then sync the clock if it worked
void joinNetwork(const String& ssid, const String& pass) {
  if (wxFetchBusy) { wifiToolMsg = "wait for weather request to finish"; screen = SCR_WIFI; redraw(); return; }
  cfgSSID = ssid;
  cfgPass = pass;
  // These values persist in NVS. Enable ESP32 flash/NVS encryption in the deployment
  // configuration if physical access to the device is in scope.
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  wifiBackoffMs = 5000;
  wifiRetryAt = 0;
  startWifiConnect();
  screen = SCR_WIFI;
  redraw();
}

// a network row was tapped: open it directly, or ask for its password first
void chooseNetwork(int i) {
  pendingSsid = scanSsid[i];
  if (scanOpen[i]) { joinNetwork(pendingSsid, ""); return; }
  openInput(IN_WIFIPASS);
}

String urlEncode(const String& in) {
  const char *hex = "0123456789ABCDEF";
  String out;
  for (size_t i = 0; i < in.length(); ++i) {
    uint8_t c = (uint8_t)in[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
    else if (c == ' ') out += "%20";
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}

static bool containsNoCase(const String& hay, const String& needle) {
  String h = hay, n = needle;
  h.toLowerCase();
  n.toLowerCase();
  return n.length() > 0 && h.indexOf(n) >= 0;
}

// current UTC offset (DST included) of a place, from the Open-Meteo forecast endpoint
static bool fetchUtcOffset(float lat, float lon, int& offsetSec) {
  if (!(WiFi.status() == WL_CONNECTED && timeIsSet())) return false;
  String url = "https://api.open-meteo.com/v1/forecast?latitude=" + String(lat, 4) +
               "&longitude=" + String(lon, 4) + "&current=temperature_2m&timezone=auto";
  WiFiClientSecure client;
  configureTLS(client);
  HTTPClient http;
  if (!http.begin(client, url)) return false;
  http.setTimeout(10000);
  int code = http.GET();
  String payload;
  bool payloadOk = code == 200 && readBoundedPayload(http, payload, 4096);
  http.end();
  if (!payloadOk) return false;
  JsonDocument filter;
  filter["utc_offset_seconds"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, payload, DeserializationOption::Filter(filter)) != DeserializationError::Ok) return false;
  if (doc["utc_offset_seconds"].isNull()) return false;
  offsetSec = doc["utc_offset_seconds"].as<int>();
  return true;
}

// query = "Berlin" or "Berlin, Germany". The geocoding API only matches the place NAME, so the part
// after the comma is not sent: it picks the right result (country, country code or region) afterwards.
bool geocodeCity(const String& query, bool forClock) {
  present();                       // show the current frame before the request blocks the UI
  if (wxFetchBusy || nxPeersOn) { wxStatus = "radio busy - wait for other task"; return false; }
  if (WiFi.status() != WL_CONNECTED || !timeIsSet()) { wxStatus = netBlockReason(); return false; }
  String namePart = query, hint = "";
  int comma = query.indexOf(',');
  if (comma >= 0) { namePart = query.substring(0, comma); hint = query.substring(comma + 1); }
  namePart.trim();
  hint.trim();
  if (namePart.length() < 2) { wxStatus = "type a city name"; return false; }

  String url = "https://geocoding-api.open-meteo.com/v1/search?name=" + urlEncode(namePart) +
               "&count=" + String(hint.length() ? 10 : 1) + "&language=en&format=json";
  WiFiClientSecure client;
  configureTLS(client);
  HTTPClient http;
  if (!http.begin(client, url)) { wxStatus = "cannot start request"; return false; }
  http.setTimeout(12000);
  int code = http.GET();
  String payload;
  bool payloadOk = code == 200 && readBoundedPayload(http, payload, 12000);
  http.end();
  if (code != 200 || !payloadOk) {
    wxStatus = (code == 200) ? "response too large or timed out" : (code > 0 ? "geocoding HTTP " + String(code) : "geocoding network error");
    return false;
  }

  JsonDocument filter;
  filter["results"][0]["name"] = true;
  filter["results"][0]["country"] = true;
  filter["results"][0]["country_code"] = true;
  filter["results"][0]["admin1"] = true;
  filter["results"][0]["timezone"] = true;
  filter["results"][0]["latitude"] = true;
  filter["results"][0]["longitude"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, payload, DeserializationOption::Filter(filter)) != DeserializationError::Ok) { wxStatus = "invalid geocoding data"; return false; }
  JsonArray results = doc["results"].as<JsonArray>();
  if (results.isNull() || results.size() == 0) { wxStatus = "city not found"; return false; }

  JsonObject r;
  bool found = false;
  for (JsonObject cand : results) {
    if (hint.length() == 0) { r = cand; found = true; break; }
    String cn = cand["country"] | "";
    String cc = cand["country_code"] | "";
    String a1 = cand["admin1"] | "";
    if (cc.equalsIgnoreCase(hint) || containsNoCase(cn, hint) || containsNoCase(a1, hint)) { r = cand; found = true; break; }
  }
  if (!found) { wxStatus = "no city found in that country"; return false; }

  String name = r["name"] | "";
  String country = r["country"] | "";
  String timezone = r["timezone"] | "";
  float lat = r["latitude"] | 0.0f;
  float lon = r["longitude"] | 0.0f;
  if (name.length() == 0 || timezone.length() == 0) { wxStatus = "city data incomplete"; return false; }

  if (forClock) {
    // get the offset first: if that fails the old clock city stays untouched instead of a wrong time
    int newOffset = 0;
    if (!fetchUtcOffset(lat, lon, newOffset)) { wxStatus = "could not get the UTC offset"; return false; }
    clockCityName = name; clockCityCountry = country; clockCityTimezone = timezone;
    clockCityLat = lat; clockCityLon = lon; clockCityOffsetSec = newOffset; clockCityConfigured = true;
    prefs.putString("clkname", clockCityName); prefs.putString("clkcountry", clockCityCountry);
    prefs.putString("clktz", clockCityTimezone); prefs.putFloat("clklat", clockCityLat);
    prefs.putFloat("clklon", clockCityLon); prefs.putInt("clkoff", clockCityOffsetSec);
  } else {
    wxCityName = name; wxCityCountry = country; wxCityTimezone = timezone;
    wxCityLat = lat; wxCityLon = lon; wxCityConfigured = true;
    prefs.putString("wxname", wxCityName); prefs.putString("wxcountry", wxCityCountry);
    prefs.putString("wxtz", wxCityTimezone); prefs.putFloat("wxlat", wxCityLat); prefs.putFloat("wxlon", wxCityLon);
    wxHas = false;
    wxUpdated = "";
  }
  wxStatus = "";
  return true;
}

// DST changes the offset of a city twice a year, so the saved offset is refreshed from time to time
void refreshClockCityOffset() {
  if (wxFetchBusy || nxPeersOn || !clockCityConfigured) return;
  present();                       // show the current frame before the synchronous offset request
  int off = 0;
  if (fetchUtcOffset(clockCityLat, clockCityLon, off) && off != clockCityOffsetSec) {
    clockCityOffsetSec = off;
    prefs.putInt("clkoff", clockCityOffsetSec);
  }
}

void submitInput() {
  if (screen == SCR_CHAT) {
    sendChat();
    redraw();
    return;
  }
  String v = inputBuf;
  v.trim();
  switch (inputTarget) {
    case IN_TOTP: totpAdd(v); inputBuf = ""; screen = SCR_UTIL; redraw(); return;
    case IN_WIFIPASS: joinNetwork(pendingSsid, v); return;
    case IN_CLOCKCITY:
    case IN_WXCITY: {
      bool forClock = inputTarget == IN_CLOCKCITY;
      if (v.length() && geocodeCity(v, forClock)) {
        screen = forClock ? SCR_CLOCK : SCR_WEATHER;
        if (!forClock) wxRefresh(); else redraw();
      } else { screen = forClock ? SCR_CLOCK : SCR_WEATHER; redraw(); }
      return;
    }
    default: break;
  }
  screen = SCR_SETTINGS;
  redraw();
}

void settingsAction(int row) {
  switch (row) {
    case 0:
      nxSetTheme(nxTheme + 1);
      prefs.putUChar("theme", nxTheme);
      applyTheme();
      break;
    case 1: break;                          // brightness: slider

    case 2: nxAiPersonaNext(); break;
    case 3: nxAiNightToggle(); break;
    case 4: nxAiMemClear(); break;           // two taps within 4 s wipe the AI memory
    case 5: nxAiLearnToggle(); break;
    case 6: if (!aiBusy) chat.clear(); break;
    case 7:
      rotIdx = (rotIdx + 1) % 4;
      prefs.putUChar("rot", (uint8_t)rotIdx);
      applyRotation();
      // A rotation change always requires a fresh calibration for that
      // orientation. The resulting values are stored in that rotation's slot.
      touchCalibrationValid = false;
      runTouchCalibration();

      // runTouchCalibration() turns the backlight off because boot animation
      // normally takes ownership of brightness. A runtime rotation change has
      // no boot animation, so restore the user's configured brightness here.
      applyBrightness();

      // Rebuild and present the current screen in the new orientation.
      lastDrawnScreen = -1;
      redraw();
      return;
  }
  redraw();
}

// move the highlight and scroll the list so the highlighted app stays visible
void moveSel(int delta) {
  selIdx = constrain(selIdx + delta, 0, APP_COUNT - 1);
  appDrawerClamp();
}

static void homeSay(FaceId face, const char* msg) {       // the character reports on the home screen
  portENTER_CRITICAL(&nxMux);
  nxEventLocked(face, msg, 4000);
  portEXIT_CRITICAL(&nxMux);
}

static void homeUpdateClock() {
  if (WiFi.status() != WL_CONNECTED) { homeSay(FACE_SAD, "No Wi-Fi, clock not updated"); drawHome(); return; }
  detBgStop();
  homeSay(FACE_HAPPY, "Syncing the clock...");
  drawHome();
  ntpSync();
  refreshClockCityOffset();
  homeOffsetAt = millis() ? millis() : 1;
  drawHome();
}

static void homeUpdateWeather() {
  detBgStop();
  wxRefresh();                                  // asynchronous; the card changes when it arrives
  homeWeatherAt = millis() ? millis() : 1;
  homeSay(wxFetchBusy ? FACE_HAPPY : FACE_SAD, wxFetchBusy ? "Updating the weather..." : wxStatus.c_str());
  drawHome();
}

// stop whatever an app was doing with the radios or USB, then rejoin the saved network
void radioRestore() {
  if (pktMonRunning) stopChannelPacketMonitor();
  if (!nxStreamIsOn()) pktKeepLinkReq = false;
  esp_wifi_set_promiscuous(false);
  if (bleActive()) bleShutdown();
  pingStop();
  nxHIDReleaseAll();
  WiFi.setAutoReconnect(true);
  if (WiFi.status() != WL_CONNECTED && !wifiConnecting && cfgSSID.length()) {
    wifiBackoffMs = 5000;
    wifiRetryAt = millis() + 600;
  }
}

void onTap(int x, int y) {
  nxTouchNote();                                            // remembers when the device was last touched ("you're back!")
  if (screenIsOff()) { screenWake(); return; }      // taps from the web screen
  lockActivity();
  if (screen == SCR_LOCK) { lockTap(x, y); return; }
  if (y < 24 && screen != SCR_HOME) { goBack(); return; }   // header tap = back

  switch (screen) {
    case SCR_DETECT:
      detectTap(x, y);
      break;
    case SCR_UTIL:
      utilTap(x, y);
      break;
    case SCR_RUNBIN:
      runBinTap(x, y);
      break;
    case SCR_SECURITY:
      securityTap(x, y);
      break;
    case SCR_HOME: {
      if (!homeMenuOpen && y >= SH - 24 && x < 100) { screenOff(); break; }   // POWER, bottom left
      // Use a generous hit box around the hamburger. Resistive panels rarely land
      // on the exact pixel that the finger visually covers.
      const bool menuHit = homeMenuOpen ? (y <= 30 && x >= SW - 58)
                                        : (y >= nxHomeMenuY() && x >= SW - 72);
      if (menuHit) {
        homeMenuOpen = !homeMenuOpen;
        pendingFx = homeMenuOpen ? FX_WIPE_OPEN : FX_WIPE_CLOSE;
        redraw();
        break;
      }
      if (homeMenuOpen) {
        const int rowTop = appDrawerTop();
        const int rowH = appDrawerRowH();
        const int rowsShown = min(appDrawerVis(), APP_COUNT - scrollTop);
        const int rowBottom = rowTop + rowsShown * rowH;
        if (y >= rowTop - 2 && y < rowBottom) {
          int app = constrain(scrollTop + (y - rowTop) / rowH, 0, APP_COUNT - 1);
          selIdx = app;
          homeMenuOpen = false;
          openApp(app);                              // openApp() redraws (with the page slide)
        } else if (y < rowTop) {
          homeMenuOpen = false;
          pendingFx = FX_WIPE_CLOSE;
          redraw();
        }
        break;
      }
      // the dialog box (next sentence) and the character (petting)
      if (nxHomeTap(x, y)) break;
      // Hit areas follow the actual responsive cards in portrait and landscape.
      if (x >= homeClockX() && x < homeClockX() + homeClockW() && y >= homeClockY() && y < homeClockY() + homeClockH()) {
        homeUpdateClock();
      } else if (x >= homeWeatherX() && x < homeWeatherX() + homeWeatherW() && y >= homeWeatherY() && y < homeWeatherY() + homeWeatherH()) {
        if (wxCityConfigured) homeUpdateWeather();   // refresh the card, stays on home
        else openApp(APP_WEATHER);
      }
      break;
    }
    case SCR_CHAT:
    case SCR_INPUT: {
      int k = hitKey(x, y);
      if (k >= 0) {
        Key pk = keys[k];                            // copy: onKey may rebuild the keyboard
        flashKeyDown(pk);                            // lit now, restored by animTick()
        onKey(pk.code);
      }
      break;
    }
    case SCR_WIFI:
      if (y >= 22 && y < 38) {                                  // tab bar
        int tw = (SW - 8) / WIFI_TABS;
        int newTab = tabsHit(x, y);
        if (newTab < 0) newTab = wifiTab;
        if (wifiTab == 5 && newTab != 5 && pktMonRunning) stopChannelPacketMonitor();   // leaving PKT: Wi-Fi comes back
        wifiTab = newTab;
        if (newTab == 6) ArpScanner::arpScannerSetup();
        redraw();
        break;
      }
      if (wifiTab == 0) {
        if (x < SW - BAR_HIT_W && y >= WIFI_LIST_TOP && y < SH - 18) {
          int row = scanScroll + (y - WIFI_LIST_TOP) / wifiRowPitch();
          if (row >= 0 && row < scanCount && (y - WIFI_LIST_TOP) % wifiRowPitch() < wifiRowHeight() && scanSsid[row].length()) {
            chooseNetwork(row); return;
          }
        }
        scanWifi();                                              // tap empty area = rescan
        redraw();
      } else if (wifiTab == 1) {
        if (y >= SH - 52 && y < SH - 28 && x >= SW / 2 - 60 && x < SW / 2 + 60) { wifiForget(); redraw(); }
      } else if (wifiTab == 4) {
        if (y >= SH - 52 && y < SH - 28) {
          if (x < SW / 2) wifiAlertsClear();
          else            wifiExportCsv();
          redraw();
        }
      } else if (wifiTab == 5) {
        if (pktTap(x, y)) redraw();
      } else if (wifiTab == 6) {
        if (ArpScanner::arpScannerTap(x, y)) redraw();
      } else if (wifiTab == 7) {
        if (pingTap(x, y)) redraw();
      }
      break;
    case SCR_BLE:
      if (bleTap(x, y)) redraw();
      break;
    case SCR_PWN:
      if (pwnTap(x, y)) redraw();
      break;
    case SCR_SYSTEM:
      if (nxSystemTap(x, y)) redraw();
      break;
    case SCR_HID:
      nxHIDTap(x, y);
      redraw();
      break;
    case SCR_FWUPDATE:
      FirmwareUpdate::firmwareupdateTap(x, y); redraw();
      break;
    case SCR_SETTINGS:
      if (x >= 6 && x < SW - 6 && y >= 26 && (y - 26) % 19 < 17) {
        int row = (y - 26) / 19;
        if (row == 1) { if (inBrightSlider(x, y)) brightFromX(x); }
        else if (row == 8) { screen = SCR_FWUPDATE; FirmwareUpdate::firmwareupdateSetup(); redraw(); }
        else if (row == 9) { screen = SCR_SECURITY; redraw(); }
        else if (row < 8) settingsAction(row);
      }
      break;
    case SCR_CLOCK:
      clockTap(x, y);
      break;
    case SCR_SDVIEW:
      sdTap(x, y);
      break;
    case SCR_WEATHER:
      wxTap(x, y);
      break;
    default:
      break;
  }
}

// ============================ SETUP & LOOP ============================
static void bootStep(uint32_t t0, uint16_t permille, const char* label) {
  loadP = permille;
  drawLoadingFrame(millis() - t0, loadP, label);
  nxDelay(15);
}

// Stay on the loading screen until the saved network is joined and the clock and weather are in.
// Holding the screen or BOOT after 20 s skips it (hotspot off, no internet ...).
static void bootFetchData(uint32_t t0) {
  if (cfgSSID.length() == 0) return;          // nothing saved yet: first set-up
  const ScreenId keep = screen;
  screen = SCR_ABOUT;                         // stops wxPoll() painting the home screen early
  const uint32_t start = millis();
  uint32_t wxAt = 0;
  bool offsetDone = false;
  for (;;) {
    pollWifi();
    wxPoll();
    const bool online = wifiOK && WiFi.status() == WL_CONNECTED;
    const char* step = "Connecting WiFi";
    uint16_t bar = 450;
    if (!online) {
      if (!wifiConnecting && millis() - start > 2000UL && (!wifiRetryAt || millis() > wifiRetryAt)) startWifiConnect();
    } else if (!timeIsSet()) {
      step = "Getting time"; bar = 700;
    } else {
      if (clockCityConfigured && !offsetDone) { bootStep(t0, 800, "Getting time"); refreshClockCityOffset(); offsetDone = true; homeOffsetAt = millis(); }
      if (!wxCityConfigured || wxHas) break;
      step = "Getting weather"; bar = 900;
      if (!wxFetchBusy && (!wxAt || millis() - wxAt > 6000UL)) { wxAt = millis(); wxFetch(); homeWeatherAt = wxAt; }
    }
    const bool canSkip = millis() - start > 20000UL;
    bootStep(t0, bar, canSkip ? "Hold screen to skip" : step);
    if (canSkip && (touchPressed() || digitalRead(PIN_BOOT) == LOW)) break;
  }
  screen = keep;
}

void setup() {
  heap_caps_malloc_extmem_enable(512);   // default was 4096: small objects filled internal RAM
  Serial.begin(115200);

  pinMode(PIN_BOOT, INPUT_PULLUP);
  led(false, false, false);

  // LovyanGFX initializes both the TFT and its attached XPT2046 touch driver.
  lcd.init();
  lcd.setBrightness(0);            // stay dark until the first frame is ready (no start-up flash)
  lcd.fillScreen(0x0000);

  loadPrefs();
  lockInit();
  detBg = prefs.getBool("detbg", false);
  pktLoadSettings();
  nxPwnInit();
  nxAiInit();
  loadSdConfig();        // SD config overrides saved settings
  nxSystemInit();        // boot/reset telemetry, diagnostics and power profile
  applyTheme();
  applyRotation();       // orientation, layout and the PSRAM frame buffer
  if (!touchCalibrationValid) runTouchCalibration(); // first boot for this rotation
  Serial.printf("[NEXUS] PSRAM %u bytes, frame buffer %s\n", (unsigned)ESP.getPsramSize(),
                fbOK ? "ON (flicker-free)" : "OFF - enable Tools > PSRAM > OPI PSRAM");

  // NEXUS boot animation before the lengthy peripheral/network work.
  loadingBegin();
  drawLoadingFrame(0, 0, "NEXUS BOOT");   // first frame is painted while the backlight is still off
  applyBrightness();
  runPromoteSelf();                             // finish a NEXUS update, if one just arrived
  loadingRun("NEXUS BOOT", 1000, 1100);
  loadingEnd();

  WiFi.mode(WIFI_STA);
  loadingBegin();
  loadingRun("Mount SD card", 250, 350);
  loadingRun("Load settings", 400, 300);
  if (!nxSystemSafeModeOn()) startWifiConnect();
  else nxSystemLog("Safe mode: skipped automatic Wi-Fi connect");
  if (!nxSystemSafeModeOn()) bootFetchData(loadT0);
  loadingRun("Ready", 1000, 400);
  loadingEnd();

  lockActivity();
  if (lockIsSet()) {
    lockStart(LK_BOOT);    // nothing else is shown before the password
  } else {
    screen = SCR_HOME;
    nxBootExit();          // the home screen wipes in over the last boot frame
  }
  redraw();
}

// next app, wrapping back to the first one at the end
void nextApp() {
  if (selIdx >= APP_COUNT - 1) { selIdx = 0; scrollTop = 0; }
  else moveSel(+1);
}

// previous app, wrapping to the last one at the top
void prevApp() {
  if (selIdx <= 0) {
    selIdx = APP_COUNT - 1;
    scrollTop = appDrawerMaxTop();
  } else {
    selIdx--;
    if (selIdx < scrollTop) scrollTop = selIdx;
  }
}

// Small non-blocking UI animations, called from loop(). Each one redraws only its own little area
// into the frame buffer and sends just that rectangle to the panel (loop() calls present() first).
void animTick() {
  uint32_t now = millis();

  // AI chat: three dots doing a wave while the answer is on its way (~30 fps)
  if (screen == SCR_CHAT && aiBusy && typingValid) {
    static uint32_t dotsAt = 0;
    if (now - dotsAt >= 33) {
      dotsAt = now;
      drawTypingDots();
      presentRect(typingX, typingY, typingW, typingH);
    }
  }

  // text caret: soft pulse, redrawn only when its brightness actually changes
  if (screen == SCR_CHAT || screen == SCR_INPUT) {
    static uint32_t caretAt = 0;
    static int lastLevel = -1;
    if (now - caretAt >= 33) {
      caretAt = now;
      int lvl = caretLevel();
      if (lvl != lastLevel) {
        lastLevel = lvl;
        drawInputCursor();
        presentRect(caretX - 1, caretY + 2, 6, 16);
      }
    }
  }

  // a tapped key goes back to normal after ~70 ms, but not while the finger is still on it
  if (flashActive && now - flashT >= 70 && (!touchPressed() || now - flashT >= 400)) {
    flashActive = false;
    if (screen == SCR_CHAT || screen == SCR_INPUT) {
      int k = hitKey(flashKey.x + flashKey.w / 2, flashKey.y + flashKey.h / 2);
      if (k >= 0) {
        tft.setFont(&lgfx::fonts::Font2);
        drawKey(keys[k]);
        presentRect(keys[k].x, keys[k].y, keys[k].w, keys[k].h);
      }
    }
  }

  // Wi-Fi radar: the sweep angle follows the clock (150 deg/s), so it stays smooth at any frame rate
  if (screen == SCR_WIFI && wifiTab == 0 && wifiScanState == WSCAN_RUNNING && scanCount == 0) {
    static uint32_t radarAt = 0;
    if (now - radarAt >= 20) {
      radarAt = now;
      radarHead = (int)(((now - wifiScanStart) * 150UL / 1000UL) % 360UL);
      drawRadarFrame(radarHead);
      int dots = (int)((now / 300) % 4);
      String label = "SCANNING";
      for (int d = 0; d < dots; d++) label += ".";
      const int ly = radarCy() + radarR() + 8;
      tft.fillRect(SW / 2 - 44, ly, 88, 12, C_BG);          // clear the old label, it can be wider
      tft.setFont(&lgfx::fonts::Font0);
      centerText(label, SW / 2, radarCy() + radarR() + 14, C_ACC2, C_BG);
      const int R = radarR();
      presentRect(min(radarCx() - R - 2, SW / 2 - 44), radarCy() - R - 2,
                  max(2 * R + 5, 88), 2 * R + 5 + 22);
    }
  }
}

// the home character (blinks, looks around, talks), the clock and the status line: repainted ~15 times a second
static void homeSecBarTick() {
  if (screen != SCR_HOME || homeMenuOpen) return;
  static uint32_t at = 0;
  uint32_t now = millis();
  if (now - at < 66) return;
  at = now;
  pwHomeTick();
}

// While the home screen is idle: refresh the clock city's UTC offset (DST) every 6 h and weather

// every 30 min. Forecast fetch is asynchronous; the periodic UTC-offset request is still synchronous.
void homeBackgroundTasks() {
  if (screen != SCR_HOME || homeMenuOpen || aiBusy || wxFetchBusy || nxPeersOn || !wifiOK || !timeIsSet() || touchPressed() ||
      wifiScanState == WSCAN_RUNNING || wifiScanFinalizePending || wifiScanTaskHandle != nullptr) return;
  uint32_t now = millis();
  if (clockCityConfigured && homeOffsetAt == 0) {
    homeOffsetAt = now;
    refreshClockCityOffset();
    drawHomeTop();
    return;
  }
  static uint8_t fails = 0;
  static uint32_t seenOk = 0;
  if (wxOkAt != seenOk) { seenOk = wxOkAt; fails = 0; }
  const bool stale = !wxOkAt || now - wxOkAt > 30UL * 60UL * 1000UL;
  const uint32_t wait = fails ? min(1UL << (fails - 1), 10UL) * 60000UL : 0;
  if (wxCityConfigured && stale && (!homeWeatherAt || now - homeWeatherAt > max(wait, 15000UL))) {
    detBgStop();                              // the request needs the radio
    homeWeatherAt = now;
    if (fails < 5) fails++;
    wxFetch();
    drawHome();
  }
}

// D-pad / OK / ESC from the web screen: u d l r = up down left right (left/right = a page), o = OK, e = ESC / back
void nxKey(char k) {
  if (screenIsOff()) { screenWake(); return; }
  lockActivity();
  if (k == 'e') { goBack(); return; }
  if (k == 'o') {
    if (screen == SCR_HOME && homeMenuOpen) openApp(selIdx);
    else if (screen == SCR_SDVIEW) sdLongBoot();
    else if (screen == SCR_WIFI && wifiTab == 5 && pktPaused) { pktPaused = false; drawWifiPacketMonitor(); }
    return;
  }
  const bool page = (k == 'l' || k == 'r');
  const int dir = (k == 'u' || k == 'l') ? -1 : ((k == 'd' || k == 'r') ? 1 : 0);
  if (!dir) return;
  if (screen == SCR_WIFI && wifiTab == 5) { pktLogStep(-dir * (page ? 8 : 2)); return; }   // up = older frames
  ScrollTarget t = SCROLL_NONE;
  if (screen == SCR_HOME && homeMenuOpen) t = SCROLL_HOME;
  else if (screen == SCR_WIFI && wifiTab == 0) t = SCROLL_WIFI;
  else if (screen == SCR_SDVIEW && !sdInFile) t = SCROLL_SD;
  if (t == SCROLL_NONE) return;
  const int total = listTotalOf(t), vis = listVisibleOf(t), step = page ? max(1, vis - 1) : 1;
  if (t == SCROLL_HOME) {
    selIdx = constrain(selIdx + dir * step, 0, APP_COUNT - 1);
    appDrawerClamp();
    pwDrawDrawer();
  } else if (t == SCROLL_SD) {
    sdSel = constrain(sdSel + dir * step, 0, max(0, sdCount - 1));
    if (sdSel < sdScroll) sdScroll = sdSel;
    if (sdSel >= sdScroll + vis) sdScroll = sdSel - vis + 1;
    drawSdRows();
  } else {
    scanScroll = constrain(scanScroll + dir * step, 0, max(0, total - vis));
    drawWifiList();
  }
}

void loop() {
  static bool touchWas = false;
  static bool bootWas = false;
  static bool sliderDrag = false;
  static ScrollTarget barDrag = SCROLL_NONE;     // list whose bar is being dragged
  static int barStartY = 0, barStartTop = 0;
  static bool drawerPress = false, drawerSwipe = false;   // app drawer: a press that may turn into a swipe
  static bool gestOn = false, gestLong = false, gestMoved = false;   // home screen: tap / hold / swipe is decided on release
  static int  gestX0 = 0, gestY0 = 0, gestX = 0, gestY = 0;
  static uint32_t gestT0 = 0;
  static bool pktDrag = false, pktSwipe = false;           // packet monitor log: drag to scroll
  static int  pktX0 = 0, pktYStart = 0;
  static int drawerX0 = 0, drawerY0 = 0, drawerTop0 = 0;

  pollAIRequest();
  wxPoll();
  pollWifiScan();
  pollWifi();
  wifiSampleRssi();
  packetMonitorTick();
  nxPwnTick();
  bleTick();
  nxAiTick();
  nxStreamTick();
  nxSystemTick();
  nxHIDTick();
  detTick();
  detBgTick();
  pingTick();
  utilTick();
  if (screen == SCR_WIFI && wifiTab == 6) ArpScanner::arpScannerLoop();
  else if (screen == SCR_FWUPDATE) FirmwareUpdate::firmwareupdateLoop();
  static uint32_t homeClockTick = 0;
  if (screen == SCR_HOME && !homeMenuOpen && millis() - homeClockTick >= 1000) {
    homeClockTick = millis();
    drawHomeClock();  // partial refresh prevents the entire screen from blinking
  }
  lockIdleCheck();
  bool down = touchPressed();
  if (tabsDrag_) {                              // finger on a scrolling tab strip
    if (down) { int tx, ty; touchXY(tx, ty); tabsTouchMove(tx); }
    else tabsTouchUp();
  }
  static bool wakeSwallow = false;          // the press that wakes the screen does nothing else
  const bool anyPress = down || digitalRead(PIN_BOOT) == LOW;
  if (screenIsOff() && anyPress) { screenWake(); wakeSwallow = true; }
  if (screenIsOff() || wakeSwallow) {
    if (!anyPress) wakeSwallow = false;
    touchWas = false; bootWas = false;
    present();
    nxDelay(10);
    return;
  }
  if (down || digitalRead(PIN_BOOT) == LOW) lockActivity();
  if (down && !touchWas) {
    // Keep the first valid sample. A second getTouch() after a delay can return
    // false on a short resistive-panel tap and silently discard the whole click.
    int x, y;
    touchXY(x, y);
    const bool onTabs = tabsTouchDown(x, y);
    ScrollTarget bar = onTabs ? SCROLL_NONE : barHitAt(x, y);
    if (onTabs) {
    } else if (bar != SCROLL_NONE) {        // only the bar scrolls a list
      barDrag = bar;
      barStartY = y;
      barStartTop = listTopOf(bar);
    } else if (screen == SCR_HOME && homeMenuOpen && y >= appDrawerTop() && y < SH - 3) {
      drawerPress = true;            // a tap opens the app on release, a swipe scrolls the list
      drawerSwipe = false;
      drawerX0 = x; drawerY0 = y; drawerTop0 = scrollTop;
    } else if (screen == SCR_WIFI && wifiTab == 5 && pktLogHit(x, y)) {
      pktDrag = true;                // a tap on the log goes live again, a drag scrolls it
      pktSwipe = false;
      pktX0 = x; pktYStart = y;
      pktLogDragBegin(y);
    } else if (screen == SCR_HOME && !homeMenuOpen) {
      gestOn = true;                 // tap, hold (sleep / wake) or swipe (sentences): decided while the finger is down / on release
      gestLong = gestMoved = false;
      gestX0 = gestX = x; gestY0 = gestY = y;
      gestT0 = millis();
    } else {
      sliderDrag = (screen == SCR_SETTINGS) && inBrightSlider(x, y);
      if (sliderDrag) brightFromX(x);
      else onTap(x, y);              // dispatch exactly once on touch-down
    }
  } else if (down && screen == SCR_HID) {
    int x, y; touchXY(x, y); nxHIDTouchMove(x, y);
  } else if (down && barDrag != SCROLL_NONE) {
    int x, y;
    touchXY(x, y);
    dragListBar(barDrag, barStartY, barStartTop, y);
  } else if (down && drawerPress) {
    int x, y;
    touchXY(x, y);
    const int dy = y - drawerY0;
    if (!drawerSwipe && abs(dy) > 8) drawerSwipe = true;
    if (drawerSwipe && homeMenuOpen) {
      const int top = constrain(drawerTop0 - dy / appDrawerRowH(), 0, appDrawerMaxTop());   // finger up = list moves up
      if (top != scrollTop) {
        scrollTop = top;
        selIdx = constrain(selIdx, top, min(APP_COUNT - 1, top + appDrawerVis() - 1));
        pwDrawDrawer();
      }
    }
  } else if (down && pktDrag) {
    int x, y;
    touchXY(x, y);
    if (!pktSwipe && abs(y - pktYStart) > 6) pktSwipe = true;
    if (pktSwipe) pktLogDragMove(y);
  } else if (down && gestOn) {
    int x, y;
    touchXY(x, y);
    gestX = x; gestY = y;
    if (abs(x - gestX0) > 14 || abs(y - gestY0) > 14) gestMoved = true;
    if (!gestLong && !gestMoved && millis() - gestT0 >= 700 && nxGestLongOK(gestX0, gestY0)) {
      gestLong = true;
      nxGestLong();
    }
  } else if (down && sliderDrag) {
    int x, y;
    touchXY(x, y);
    brightFromX(x);                  // follow the finger while it drags
  }
  if (!down && touchWas) {
    if (screen == SCR_HID) nxHIDTouchEnd();
    if (pktDrag) {
      pktDrag = false;
      if (!pktSwipe) onTap(pktX0, pktYStart);
      pktSwipe = false;
    }
    if (gestOn) {
      gestOn = false;
      if (screen == SCR_HOME && !homeMenuOpen) {
        if (gestLong) { /* the hold already did its job */ }
        else if (gestMoved) nxGestSwipe(gestX0, gestY0, gestX - gestX0, gestY - gestY0);
        else onTap(gestX0, gestY0);
      }
    }
    if (drawerPress) {
      drawerPress = false;
      if (!drawerSwipe && screen == SCR_HOME && homeMenuOpen) onTap(drawerX0, drawerY0);
      drawerSwipe = false;
    }
    barDrag = SCROLL_NONE;
    if (sliderDrag) {
      sliderDrag = false;
      prefs.putUChar("bpct", (uint8_t)brightPct);   // save once, on release
    }
  }
  touchWas = down;

  present();                        // show everything the taps / pollers drew this round, in one go
  animTick();
  homeSecBarTick();
  homeBackgroundTasks();

  // the HH:MM and Wi-Fi bars in the home header only change once a minute or when Wi-Fi changes
  static uint32_t homeTopSig = 0xFFFFFFFFUL;
  if (screen == SCR_HOME && !homeMenuOpen) {
    uint32_t sig = (timeIsSet() ? (uint32_t)((time(nullptr) + (clockCityConfigured ? clockCityOffsetSec : tzHours * 3600)) / 60) : 0) * 2 + (wifiOK ? 1 : 0);
    if (sig != homeTopSig) { homeTopSig = sig; drawHomeTop(); }
  }

  static uint32_t lastClockTick = 0;
  if (screen == SCR_CLOCK && !clockEdit && millis() - lastClockTick >= 1000) {
    lastClockTick = millis();
    if (clockView == 0) drawClockTime();   // live seconds
    else drawWorldList();
  }

  // BOOT button. Home screen: hold (~0.6 s) = open selected app; short press does nothing.
  // Other screens: release = back.
  static uint32_t bootT0 = 0;
  static bool bootLongDone = false;
  bool bootDown = (digitalRead(PIN_BOOT) == LOW);
  if (bootDown && !bootWas) { bootT0 = millis(); bootLongDone = false; }
  if (bootDown && bootWas && !bootLongDone && millis() - bootT0 >= 600 &&
      (screen == SCR_HOME || screen == SCR_SDVIEW || screen == SCR_WEATHER)) {
    bootLongDone = true;
    if (screen == SCR_HOME) openApp(selIdx);
    else if (screen == SCR_SDVIEW) sdLongBoot();
    else wxRefresh();
  }
  if (!bootDown && bootWas && !bootLongDone) {
    if (screen == SCR_HOME) { /* Short BOOT press no longer cycles apps. */ }
    else if (screen == SCR_SDVIEW) sdShortBoot();
    else if (screen == SCR_WEATHER) wxRefresh();
    else goBack();
  }
  bootWas = bootDown;

  nxDelay(2);                       // shows any pending frame, then yields
}
