#pragma once
// SD Card > tap a .bin > RUN. The image is written to the "userapp" partition and started.
// NEXUS stays in the "factory" partition. Apps built from app_template/ return on RESET.
#include <esp_ota_ops.h>
#include <esp_partition.h>

static String   runPath, runError;
static uint32_t runOffset = 0, runSize = 0;
static bool     runValid = false;

static const esp_partition_t* runNexusPart() { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr); }
static const esp_partition_t* runUserPart()  { return esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr); }

static void runProgress(const char* title, uint32_t done, uint32_t total) {
  tft.fillScreen(C_BG);
  tft.setFont(&lgfx::fonts::Font2);
  centerText(title, SW / 2, SH / 2 - 30, C_FG, C_BG);
  tft.drawRect(20, SH / 2, SW - 40, 18, C_FG);
  tft.fillRect(22, SH / 2 + 2, (int)((uint64_t)(SW - 44) * done / (total ? total : 1)), 14, C_ACC);
  centerText("do not switch off", SW / 2, SH / 2 + 40, C_DIM, C_BG);
  present();
}

// A NEXUS update (web or SD) arrives in the user partition. Move it to its own place.
void runPromoteSelf() {
  const esp_partition_t* me = esp_ota_get_running_partition();
  const esp_partition_t* home = runNexusPart();
  if (!me || !home || me->address == home->address) return;
  const uint32_t len = min(me->size, home->size);
  NX_PSRAM_ARRAY(uint8_t, buf, 4096);
  if (esp_partition_erase_range(home, 0, home->size) != ESP_OK) return;
  for (uint32_t off = 0; off < len; off += sizeof(buf)) {
    if (esp_partition_read(me, off, buf, sizeof(buf)) != ESP_OK || esp_partition_write(home, off, buf, sizeof(buf)) != ESP_OK) return;
    if (!(off & 0x1FFFF)) runProgress("Finishing NEXUS update", off, len);
  }
  if (esp_ota_set_boot_partition(home) != ESP_OK) return;       // verifies the copy first
  prefs.remove("appid");
  esp_restart();
}

static bool runRead(File& f, uint32_t at, uint8_t* b, size_t n) { return f.seek(at) && f.read(b, n) == (int)n; }

// accepts a plain app image, or a merged "factory" image (bootloader + partitions + app)
static void runInspect() {
  runValid = false; runError = ""; runOffset = 0; runSize = 0;
  File f = SD.open(runPath, FILE_READ);
  if (!f) { runError = "Cannot open the file"; return; }
  const uint32_t total = f.size();
  uint8_t h[64];
  if (total > 0x10040 && runRead(f, 0x8000, h, 32) && h[0] == 0xAA && h[1] == 0x50) {
    for (uint32_t at = 0x8000; at < 0x8C00 && runRead(f, at, h, 32) && h[0] == 0xAA && h[1] == 0x50; at += 32) {
      if (h[2] == 0) { memcpy(&runOffset, h + 4, 4); break; }
    }
    if (!runOffset) runError = "No app inside this image";
  }
  if (!runError.length()) {
    if (!runRead(f, runOffset, h, 64) || h[0] != 0xE9) runError = "Not an ESP32 program";
    else if (h[12] != 9) runError = "Built for another chip (need S3)";
    else if (!(h[32] == 0x32 && h[33] == 0x54 && h[34] == 0xCD && h[35] == 0xAB)) runError = "Not an application image";
  }
  f.close();
  if (runError.length()) return;
  const esp_partition_t* p = runUserPart();
  if (!p) { runError = "No app partition: flash NEXUS over USB"; return; }
  runSize = total - runOffset;
  if (runSize > p->size) { if (runOffset) runSize = p->size; else { runError = "Too large"; return; } }
  runValid = true;
}

void runOffer(const String& path) {
  runPath = path;
  runInspect();
  screen = SCR_RUNBIN;
  redraw();
}

void runInstall() {
  const esp_partition_t* p = runUserPart();
  File f = SD.open(runPath, FILE_READ);
  if (!runValid || !p || !f) { runError = "Cannot read the file"; runValid = false; redraw(); return; }
  const String id = runPath + ":" + String((uint32_t)f.size()) + ":" + String((uint32_t)f.getLastWrite());
  if (prefs.getString("appid", "") == id && esp_ota_set_boot_partition(p) == ESP_OK) esp_restart();   // already installed
  prefs.remove("appid");
  esp_ota_handle_t ota = 0;
  NX_PSRAM_ARRAY(uint8_t, buf, 4096);
  runProgress("Preparing...", 0, 1);
  bool ok = esp_ota_begin(p, runSize, &ota) == ESP_OK && f.seek(runOffset);
  for (uint32_t done = 0; ok && done < runSize;) {
    const size_t want = min((uint32_t)sizeof(buf), runSize - done);
    const int got = f.read(buf, want);
    ok = got == (int)want && esp_ota_write(ota, buf, got) == ESP_OK;
    done += want;
    if (!(done & 0x7FFF) || done == runSize) runProgress("Installing", done, runSize);
  }
  f.close();
  if (ok) ok = esp_ota_end(ota) == ESP_OK;          // checks the image
  else if (ota) esp_ota_abort(ota);
  if (ok) ok = esp_ota_set_boot_partition(p) == ESP_OK;
  if (!ok) { runError = "Install failed, file may be damaged"; runValid = false; redraw(); return; }
  prefs.putString("appid", id);
  esp_restart();
}

void drawRunBin() {
  tft.fillScreen(C_BG);
  drawHeader("RUN APP", runValid ? "ESP32-S3" : "");
  tft.setFont(&lgfx::fonts::Font2);
  String name = runPath.substring(runPath.lastIndexOf('/') + 1);
  if ((int)name.length() > 30) name = name.substring(0, 30);
  centerText(name, SW / 2, 50, C_FG, C_BG);
  if (!runValid) { centerText(runError, SW / 2, 100, nxRedUi(), C_BG); return; }
  centerText(String(runSize / 1024) + " KB" + (runOffset ? " (from merged image)" : ""), SW / 2, 72, C_DIM, C_BG);
  tft.setFont(&lgfx::fonts::Font0);
  centerText("The program gets the whole chip.", SW / 2, 100, C_FG, C_BG);
  centerText("It must be built for this board's pins.", SW / 2, 114, C_DIM, C_BG);
  centerText("RESET returns to NEXUS only if it was", SW / 2, 134, C_DIM, C_BG);
  centerText("built from app_template.", SW / 2, 148, C_DIM, C_BG);
  uiButton(20, 170, SW - 40, 36, "RUN", true);
}

void runBinTap(int, int y) {
  if (!runValid || y < 170 || y >= 206) return;
  if (lockIsSet()) { lockStart(LK_RUN); redraw(); return; }
  runInstall();
}
