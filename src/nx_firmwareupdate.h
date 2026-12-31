// ============================================================================
// nx_firmwareupdate.h  -  NEXUS-S3 firmware update app (SD / Web OTA)
//
//   * Menu with two buttons, same visual language as the other wifi tools:
//     SD UPDATE (flashes /firmware.bin from the SD card) and WEB OTA (serves
//     a small upload page at http://<device-ip>:8080/ on the network NEXUS is
//     already joined to, and flashes the uploaded .bin).
//   * Unlike the blocking-while-loop version this is modelled on, this one is
//     a small state machine driven by firmwareupdateLoop(), to fit the
//     project's per-frame Setup/Loop/Tap pattern: SD flashing happens a chunk
//     at a time per tick, and the web server is polled (non-blocking
//     handleClient()) each tick once it is up.
//   * Web OTA uses a random one-session Basic Auth password shown on the LCD.
//     HTTP is still unencrypted; use only on a trusted local network.
//
// #included by Nexus-S3.ino after nx_wifitools_common.h. Needs the Update
// library (ships with the ESP32 Arduino core) and a WebServer instance;
// uses the sketch's own sdOK / startWifiConnect() / wifiOK / wifiConnecting.
// ============================================================================
#pragma once
#include <Update.h>
#include <WebServer.h>

namespace FirmwareUpdate {

enum class FwState : uint8_t { Menu, SdConfirm, SdRunning, SdDone, WebConnecting, WebReady, WebFlashing, WebDone };
static FwState s_state = FwState::Menu;
static String  s_msg1 = "", s_msg2 = "";
static bool    s_ok = false;

// ---------------------------------------------------------------- SD flashing
static File     s_fwFile;
static size_t   s_fwTotal = 0, s_fwDone = 0;
static const char* FW_PATH = "/firmware.bin";
static const size_t FW_CHUNK = 4096;

static void sdFlashStep() {
  if (s_state != FwState::SdRunning) return;

  if (!s_fwFile) {                                   // first tick: open + begin
    if (!sdOK) { s_msg1 = "SD card not available."; s_ok = false; s_state = FwState::SdDone; return; }
    s_fwFile = SD.open(FW_PATH, FILE_READ);
    if (!s_fwFile) { s_msg1 = "No " + String(FW_PATH) + " on SD."; s_ok = false; s_state = FwState::SdDone; return; }
    s_fwTotal = s_fwFile.size();
    s_fwDone = 0;
    const int imageMagic = s_fwFile.read();
    s_fwFile.seek(0);
    if (imageMagic != 0xE9 || s_fwTotal < 1024) {
      s_msg1 = "Invalid firmware image."; s_ok = false;
      s_fwFile.close(); s_state = FwState::SdDone; return;
    }
    if (!Update.begin(s_fwTotal, U_FLASH)) {
      s_msg1 = "Not enough space for update.";
      s_ok = false; s_fwFile.close(); s_state = FwState::SdDone; return;
    }
    return;
  }

  uint8_t buf[FW_CHUNK];
  const size_t n = s_fwFile.read(buf, sizeof(buf));
  if (n > 0) {
    if (Update.write(buf, n) != n) {
      s_msg1 = "Write failed."; s_ok = false;
      s_fwFile.close(); Update.abort(); s_state = FwState::SdDone; return;
    }
    s_fwDone += n;
    return;
  }

  s_fwFile.close();
  if (Update.end(true) && !Update.hasError()) {
    s_msg1 = "Update OK! Rebooting..."; s_ok = true;
  } else {
    s_msg1 = "Update failed."; s_ok = false;
  }
  s_state = FwState::SdDone;
}

// ---------------------------------------------------------------- Web OTA
static WebServer s_server(8080);
static bool      s_serverUp = false;
static size_t    s_webUploaded = 0;
static bool      s_webInUpdate = false;
static bool      s_webFail = false;
static char       s_otaPassword[11] = {0};

static const char NX_FW_UPLOAD[] PROGMEM = R"HTML(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>NEXUS-S3 OTA</title><style>body{background:#101114;color:#c9ced8;font:14px system-ui,sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;margin:0}.c{background:#1a1c21;padding:24px;border-radius:8px;width:280px;text-align:center}</style></head>
<body><div class="c"><h3>NEXUS-S3 firmware update</h3><p>Choose a trusted NEXUS-S3 firmware .bin file.</p>
<form method="POST" action="/update" enctype="multipart/form-data"><input type="file" name="update" accept=".bin" required><br><button type="submit">Flash</button></form></div></body></html>)HTML";

static bool webAuthorized() {
  return s_server.authenticate("admin", s_otaPassword);
}

static void webSetup() {
  // A fresh one-time password is generated whenever the temporary OTA server starts.
  snprintf(s_otaPassword, sizeof(s_otaPassword), "%08lX", (unsigned long)esp_random());
  s_server.on("/", ::HTTP_GET, []() {
    if (!webAuthorized()) { s_server.requestAuthentication(); return; }
    s_server.send_P(200, "text/html", NX_FW_UPLOAD);
  });
  s_server.on("/upload", ::HTTP_GET, []() {
    if (!webAuthorized()) { s_server.requestAuthentication(); return; }
    s_server.send_P(200, "text/html", NX_FW_UPLOAD);
  });
  s_server.on("/update", ::HTTP_POST, []() {
    if (!webAuthorized()) { s_server.requestAuthentication(); return; }
    s_server.sendHeader("Connection", "close");
    s_server.send(200, "text/plain", (s_webFail || Update.hasError()) ? "FAIL" : "OK");
    if (!s_webFail && !Update.hasError()) { s_state = FwState::WebDone; s_ok = true; s_msg1 = "Update OK! Rebooting..."; }
  }, []() {
    HTTPUpload& up = s_server.upload();
    if (!webAuthorized()) {
      s_webFail = true;
      if (s_webInUpdate) Update.abort();
      s_webInUpdate = false;
      return;
    }
    if (up.status == UPLOAD_FILE_START) {
      s_webUploaded = 0; s_webInUpdate = true; s_webFail = false;
      if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) s_webFail = true;
      s_state = FwState::WebFlashing;
    } else if (up.status == UPLOAD_FILE_WRITE) {
      // Reject obvious non-ESP firmware files before writing them to the OTA partition.
      if (s_webUploaded == 0 && up.currentSize > 0 && up.buf[0] != 0xE9) s_webFail = true;
      if (!s_webFail && Update.write(up.buf, up.currentSize) != up.currentSize) s_webFail = true;
      s_webUploaded += up.currentSize;
    } else if (up.status == UPLOAD_FILE_END) {
      if (s_webFail || !Update.end(true)) { Update.abort(); s_ok = false; s_msg1 = "Update failed."; s_state = FwState::WebDone; }
      s_webInUpdate = false;
    } else if (up.status == UPLOAD_FILE_ABORTED) {
      Update.abort(); s_webInUpdate = false; s_webFail = true; s_ok = false;
      s_msg1 = "Upload aborted."; s_state = FwState::WebDone;
    }
  });
  s_server.begin();
  s_serverUp = true;
}

// ---------------------------------------------------------------- drawing
static void drawMenu() {
  tft.fillScreen(C_BG);
  drawHeader("FIRMWARE UPDATE", "OTA");
  tft.drawFastHLine(0, WIFI_LIST_TOP - 10, SW, C_LINE);
  pwText("Firmware update", 6, WIFI_LIST_TOP, C_FG, 1, true);
  pwText("Flash from SD, or over Wi-Fi.", 6, WIFI_LIST_TOP + 16, C_DIM, 1, false);
  wifiButton(4, WIFI_LIST_TOP + 40, SW - 8, "SD UPDATE", false);
  wifiButton(4, WIFI_LIST_TOP + 70, SW - 8, "WEB OTA", false);
}

static void drawStatus(const char* title) {
  tft.fillScreen(C_BG);
  drawHeader("FIRMWARE UPDATE", "OTA");
  tft.drawFastHLine(0, WIFI_LIST_TOP - 10, SW, C_LINE);
  pwText(title, 6, WIFI_LIST_TOP, C_FG, 1, true);
}

static void drawSdConfirm() {
  drawStatus("SD update");
  pwText("Put firmware.bin in the SD", 6, WIFI_LIST_TOP + 20, C_FG, 1, false);
  pwText("card's root, then tap START.", 6, WIFI_LIST_TOP + 34, C_FG, 1, false);
  wifiButton(4, SH - 52, (SW - 12) / 2, "START", false);
  wifiButton(8 + (SW - 12) / 2, SH - 52, (SW - 12) / 2, "BACK", false);
}

static void drawSdRunning() {
  drawStatus("Flashing from SD...");
  char b[32];
  const int pct = s_fwTotal ? (int)((uint64_t)s_fwDone * 100 / s_fwTotal) : 0;
  snprintf(b, sizeof(b), "%u%%", pct);
  pwText(b, 6, WIFI_LIST_TOP + 20, C_FG, 2, true);
  tft.drawRect(6, WIFI_LIST_TOP + 44, SW - 12, 14, C_LINE);
  tft.fillRect(8, WIFI_LIST_TOP + 46, (int)((SW - 16) * pct / 100), 10, C_ACC);
}

static void drawDone() {
  drawStatus(s_ok ? "Done" : "Failed");
  pwText(s_msg1.c_str(), 6, WIFI_LIST_TOP + 20, s_ok ? C_FG : C_BAD, 1, false);
  if (!s_ok) wifiButton(4, SH - 52, SW - 8, "BACK", false);
}

static void drawWebConnecting() {
  drawStatus("Web OTA");
  pwText("Joining Wi-Fi...", 6, WIFI_LIST_TOP + 20, C_FG, 1, false);
  wifiButton(4, SH - 52, SW - 8, "CANCEL", false);
}

static void drawWebReady() {
  drawStatus("Web OTA ready");
  char b[48];
  pwText("Open in a browser:", 6, WIFI_LIST_TOP + 16, C_DIM, 1, false);
  snprintf(b, sizeof(b), "http://%s:8080", WiFi.localIP().toString().c_str());
  pwText(b, 6, WIFI_LIST_TOP + 30, C_FG, 1, true);
  pwText("user: admin", 6, WIFI_LIST_TOP + 60, C_DIM, 1, false);
  String pw = String("pass: ") + s_otaPassword;
  pwText(pw.c_str(), 6, WIFI_LIST_TOP + 74, C_ACC, 1, true);
  wifiButton(4, SH - 52, SW - 8, "BACK", false);
}

static void drawWebFlashing() {
  drawStatus("Receiving firmware...");
  char b[32];
  snprintf(b, sizeof(b), "%u KB", (unsigned)(s_webUploaded / 1024));
  pwText(b, 6, WIFI_LIST_TOP + 20, C_FG, 2, true);
}

static void render() {
  switch (s_state) {
    case FwState::Menu:          drawMenu(); break;
    case FwState::SdConfirm:     drawSdConfirm(); break;
    case FwState::SdRunning:     drawSdRunning(); break;
    case FwState::SdDone:        drawDone(); break;
    case FwState::WebConnecting: drawWebConnecting(); break;
    case FwState::WebReady:      drawWebReady(); break;
    case FwState::WebFlashing:   drawWebFlashing(); break;
    case FwState::WebDone:       drawDone(); break;
  }
}

// ---------------------------------------------------------------- lifecycle
void firmwareupdateSetup() {
  if (s_serverUp) { s_server.close(); s_serverUp = false; }
  s_state = FwState::Menu;
  s_ok = false; s_msg1 = ""; s_msg2 = "";
  s_serverUp = false;
  render();
}

void firmwareupdateLeave() {
  if (s_serverUp) { s_server.close(); s_serverUp = false; }
  if (s_webInUpdate) { Update.abort(); s_webInUpdate = false; }
  if (s_fwFile) s_fwFile.close();
  if (s_state == FwState::SdRunning) Update.abort();
  s_state = FwState::Menu;
}

void drawScreen() { render(); }


void firmwareupdateLoop() {
  switch (s_state) {
    case FwState::SdRunning:
      sdFlashStep();
      render();
      if (s_state == FwState::SdDone && s_ok) { delay(1200); ESP.restart(); }
      break;
    case FwState::WebConnecting:
      if (wifiOK) {
        webSetup();
        s_state = FwState::WebReady;
        render();
      } else if (!wifiConnecting) {
        s_msg1 = "Wi-Fi join failed."; s_ok = false; s_state = FwState::WebDone; render();
      }
      break;
    case FwState::WebReady:
    case FwState::WebFlashing:
      if (s_serverUp) s_server.handleClient();
      if (s_state == FwState::WebFlashing || s_state == FwState::WebDone) render();
      if (s_state == FwState::WebDone && s_ok) { delay(1200); ESP.restart(); }
      break;
    default:
      break;
  }
}

bool firmwareupdateTap(int x, int y) {
  switch (s_state) {
    case FwState::Menu:
      if (y >= WIFI_LIST_TOP + 40 && y < WIFI_LIST_TOP + 64) { s_state = FwState::SdConfirm; render(); return true; }
      if (y >= WIFI_LIST_TOP + 70 && y < WIFI_LIST_TOP + 94) {
        if (pktMonRunning) stopChannelPacketMonitor();
        if (wifiOK) { webSetup(); s_state = FwState::WebReady; }
        else { startWifiConnect(); s_state = FwState::WebConnecting; }
        render();
        return true;
      }
      return false;

    case FwState::SdConfirm:
      if (y >= SH - 52 && y < SH - 28) {
        const int half = (SW - 12) / 2;
        if (x < 4 + half) { if (pktMonRunning) stopChannelPacketMonitor(); s_state = FwState::SdRunning; s_fwFile = File(); s_fwTotal = s_fwDone = 0; render(); }
        else { s_state = FwState::Menu; render(); }
        return true;
      }
      return false;

    case FwState::SdDone:
      if (!s_ok && y >= SH - 52) { s_state = FwState::Menu; render(); return true; }
      return false;

    case FwState::WebConnecting:
      if (y >= SH - 52) { s_state = FwState::Menu; render(); return true; }
      return false;

    case FwState::WebReady:
    case FwState::WebDone:
      if (y >= SH - 52) {
        if (s_serverUp) { s_server.close(); s_serverUp = false; }
              s_state = FwState::Menu; render();
        return true;
      }
      return false;

    default:
      return false;
  }
}

} // namespace FirmwareUpdate
