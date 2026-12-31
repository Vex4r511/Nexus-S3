// ============================================================================
// nx_system.h - NEXUS System Center for ESP32-S3 + TFT + microSD
//
// Adds on-device diagnostics, passive RF summary, bounded event logging,
// power profiles, settings backup/restore and a text system report.
// This is a compiled-in module registry, not an unsafe binary loader.
// All SD writes are performed from the main/UI task, never from RF callbacks.
// ============================================================================
#pragma once

#include <esp_system.h>
#include <esp_heap_caps.h>
#include <ArduinoJson.h>

// ---- bounded event log ------------------------------------------------------
static const uint8_t NX_SYS_LOG_N = 18;
static const size_t NX_SYS_LOG_MAX_BYTES = 32UL * 1024UL;
struct NxSysLogRec {
  uint32_t ms;
  char text[68];
};
static NxSysLogRec nxSysLogRing[NX_SYS_LOG_N];
static uint8_t nxSysLogHead = 0;
static uint8_t nxSysLogCount = 0;
static uint8_t nxSysPower = 1;                 // 0 ECO, 1 BALANCED, 2 PERFORMANCE
static uint8_t nxSysCrashStreak = 0;
static bool nxSysSafeMode = false;
static bool nxSysStableCleared = false;
static uint32_t nxSysLastMemWarn = 0;
static uint32_t nxSysBootCount = 0;
static esp_reset_reason_t nxSysResetReason = ESP_RST_UNKNOWN;
static uint8_t nxSysTab = 0;                   // 0 HEALTH, 1 RF, 2 EVENTS, 3 TOOLS, 4 PINS
static uint32_t nxSysLastTick = 0;
static uint32_t nxSysBootAt = 0;
static bool nxSysWifiSleepState = false;
static bool nxSysWifiSleepKnown = false;
static uint32_t nxSysAppliedCpuMHz = 0;
static uint32_t nxSysClearArmAt = 0;
static String nxSysMessage;
static char nxSysLastPwnAlert[44] = "";
static const char* const NX_SYS_MODULES[] = {"AI", "WIFI", "BLE", "PWN", "SD", "STREAM", "SYSTEM"};

static const char* const NX_SYS_POWER_NAMES[3] = {"ECO", "BALANCED", "FIELD"};

static const char* nxSysResetName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "Power-on";
    case ESP_RST_EXT:       return "External reset";
    case ESP_RST_SW:        return "Software reset";
    case ESP_RST_PANIC:     return "Panic / exception";
    case ESP_RST_INT_WDT:   return "Interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "Task watchdog";
    case ESP_RST_WDT:       return "Other watchdog";
    case ESP_RST_DEEPSLEEP: return "Deep-sleep wake";
    case ESP_RST_BROWNOUT:  return "Brownout";
    case ESP_RST_SDIO:      return "SDIO reset";
    default:                return "Unknown";
  }
}

static String nxSysStamp() {
  if (timeIsSet()) {
    time_t now = time(nullptr);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char b[24];
    snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d:%02d",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
             tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    return String(b);
  }
  return String("UP+") + String((unsigned long)(millis() / 1000UL)) + "s";
}

void nxSystemLog(const char* message) {
  if (!message || !message[0]) return;
  NxSysLogRec& rec = nxSysLogRing[nxSysLogHead];
  rec.ms = millis();
  snprintf(rec.text, sizeof(rec.text), "%s", message);
  nxSysLogHead = (uint8_t)((nxSysLogHead + 1) % NX_SYS_LOG_N);
  if (nxSysLogCount < NX_SYS_LOG_N) nxSysLogCount++;
  Serial.printf("[NEXUS][SYS] %s\n", message);

  // SD logging is deliberately kept out of BLE/Wi-Fi callbacks. Call this from
  // setup(), loop(), or a UI action only.
  if (!sdOK) return;
  SD.mkdir("/nexus");
  const char* path = "/nexus/events.log";
  const char* oldPath = "/nexus/events.old";
  File f = SD.open(path, FILE_APPEND);
  if (f && f.size() >= NX_SYS_LOG_MAX_BYTES) {
    f.close();
    SD.remove(oldPath);
    SD.rename(path, oldPath);
    f = SD.open(path, FILE_APPEND);
  }
  if (!f) return;
  f.print(nxSysStamp());
  f.print("  ");
  f.println(message);
  f.flush();
  f.close();
}

static String nxSysBytes(uint64_t bytes) {
  if (bytes < 1024ULL) return String((unsigned long)bytes) + " B";
  if (bytes < 1024ULL * 1024ULL) return String((float)bytes / 1024.0f, 1) + " KB";
  if (bytes < 1024ULL * 1024ULL * 1024ULL) return String((float)bytes / (1024.0f * 1024.0f), 1) + " MB";
  return String((float)bytes / (1024.0f * 1024.0f * 1024.0f), 2) + " GB";
}

static String nxSysUptime() {
  uint32_t s = millis() / 1000UL;
  uint32_t d = s / 86400UL; s %= 86400UL;
  uint32_t h = s / 3600UL; s %= 3600UL;
  uint32_t m = s / 60UL; s %= 60UL;
  char b[28];
  if (d) snprintf(b, sizeof(b), "%lud %02lu:%02lu:%02lu", (unsigned long)d, (unsigned long)h, (unsigned long)m, (unsigned long)s);
  else   snprintf(b, sizeof(b), "%02lu:%02lu:%02lu", (unsigned long)h, (unsigned long)m, (unsigned long)s);
  return String(b);
}

// ---- power manager ----------------------------------------------------------
static void nxSysSetPower(uint8_t profile, bool persist = true) {
  nxSysPower = profile % 3;
  // Operating profiles also tune the background AI workload:
  // ECO = no ambient scan, BALANCED = light Wi-Fi scan, FIELD = Wi-Fi + BLE glance.
  const uint8_t scanMode = (nxSysPower == 0) ? 0 : (nxSysPower == 1 ? 1 : 2);
  if (nxScanMode != scanMode) {
    nxScanMode = scanMode;
    nxPrefs.putUChar("scanm", nxScanMode);
  }
  const uint32_t mhz = (nxSysPower == 0) ? 80 : ((nxSysPower == 1) ? 160 : 240);
  const bool clockOk = setCpuFrequencyMhz(mhz);
  nxSysAppliedCpuMHz = clockOk ? mhz : ESP.getCpuFreqMHz();
  // ECO sleeps the Wi-Fi modem only while no live radio tool needs uninterrupted
  // receive time. The tick reevaluates this when a scan/monitor starts or stops.
  nxSysWifiSleepKnown = false;
  if (persist) prefs.putUChar("syspwr", nxSysPower);
  nxSysMessage = clockOk ? (String("Power profile: ") + NX_SYS_POWER_NAMES[nxSysPower])
                         : String("CPU clock change not supported");
  nxSystemLog(nxSysMessage.c_str());
}

void nxSystemSetProfile(uint8_t profile) { nxSysSetPower(profile); }

static void nxSysLoadRecentEvents() {
  if (!sdOK || !SD.exists("/nexus/events.log")) return;
  File f = SD.open("/nexus/events.log", FILE_READ);
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length()) continue;
    NxSysLogRec& rec = nxSysLogRing[nxSysLogHead];
    rec.ms = 0; // loaded from a previous boot; monotonic age is not available
    snprintf(rec.text, sizeof(rec.text), "%s", line.c_str());
    nxSysLogHead = (uint8_t)((nxSysLogHead + 1) % NX_SYS_LOG_N);
    if (nxSysLogCount < NX_SYS_LOG_N) nxSysLogCount++;
  }
  f.close();
}

static bool nxSysAbnormalReset(esp_reset_reason_t r) {
  return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
         r == ESP_RST_WDT || r == ESP_RST_BROWNOUT;
}

bool nxSystemSafeModeOn() { return nxSysSafeMode; }

void nxSystemInit() {
  nxSysLoadRecentEvents();
  nxSysPower = constrain((int)prefs.getUChar("syspwr", 1), 0, 2);
  nxSysBootCount = prefs.getUInt("sysboot", 0) + 1;
  prefs.putUInt("sysboot", nxSysBootCount);
  nxSysResetReason = esp_reset_reason();
  nxSysCrashStreak = prefs.getUChar("syscrash", 0);
  if (nxSysAbnormalReset(nxSysResetReason)) {
    if (nxSysCrashStreak < 10) nxSysCrashStreak++;
    prefs.putUChar("syscrash", nxSysCrashStreak);
  }
  nxSysSafeMode = nxSysCrashStreak >= 3;
  nxSysStableCleared = false;
  nxSysBootAt = millis();
  nxSysSetPower(nxSysPower, false);
  char msg[72];
  snprintf(msg, sizeof(msg), "Boot #%lu; reset: %s", (unsigned long)nxSysBootCount, nxSysResetName(nxSysResetReason));
  nxSystemLog(msg);
  if (nxSysSafeMode) nxSystemLog("SAFE MODE: repeated abnormal resets; automatic network tasks are held");
  nxSysLogRing[nxSysLogHead].ms = millis();
  nxSysLastTick = millis();
}

void nxSystemTick() {
  const uint32_t now = millis();
  if (now - nxSysLastTick < 1000UL) return;
  nxSysLastTick = now;
  if (!nxSysStableCleared && (uint32_t)(now - nxSysBootAt) >= 600000UL) {
    nxSysStableCleared = true;
    if (nxSysCrashStreak) {
      nxSysCrashStreak = 0;
      nxSysSafeMode = false;
      prefs.putUChar("syscrash", 0);
      nxSystemLog("System stable for 10 minutes; crash streak cleared");
    }
  }
  const uint32_t freeHeapNow = ESP.getFreeHeap();
  if (freeHeapNow < 45000UL && (nxSysLastMemWarn == 0 || now - nxSysLastMemWarn > 60000UL)) {
    nxSysLastMemWarn = now;
    nxSystemLog("Warning: low internal heap memory");
  }
  const bool webStreamBusy = nxStreamIsOn() && nxStreamMode == 0 && WiFi.status() == WL_CONNECTED;
  const bool radioBusy = wifiConnecting || pktMonRunning || bleScanning() || nxPeersOn ||
                         wifiScanState == WSCAN_RUNNING || aiScanRunning || wxFetchBusy || webStreamBusy;
  const bool wantSleep = (nxSysPower == 0) && !radioBusy;
  // ECO boosts to 160 MHz while radio tools are active, then returns to 80 MHz.
  const uint32_t targetCpu = (nxSysPower == 0) ? (radioBusy ? 160U : 80U)
                            : ((nxSysPower == 1) ? 160U : 240U);
  if (targetCpu != nxSysAppliedCpuMHz) {
    setCpuFrequencyMhz(targetCpu);
    nxSysAppliedCpuMHz = targetCpu;
  }
  // Promote new passive PWN detector alerts into the shared event journal. Copy
  // while holding the PWN lock; SD I/O happens after releasing it.
  char newestAlert[44] = "";
  portENTER_CRITICAL(&nxMux);
  if (nxAlertCount > 0) snprintf(newestAlert, sizeof(newestAlert), "%s", nxAlerts[0].msg);
  portEXIT_CRITICAL(&nxMux);
  if (newestAlert[0] && strcmp(newestAlert, nxSysLastPwnAlert) != 0) {
    snprintf(nxSysLastPwnAlert, sizeof(nxSysLastPwnAlert), "%s", newestAlert);
    nxSystemLog(newestAlert);
  }
  if (!nxSysWifiSleepKnown || wantSleep != nxSysWifiSleepState) {
    WiFi.setSleep(wantSleep);
    nxSysWifiSleepState = wantSleep;
    nxSysWifiSleepKnown = true;
  }
}

// ---- backup / restore (no credentials, chat, or personal AI memory) --------
bool nxSystemBackup() {
  if (!sdOK) { nxSysMessage = "SD card not available"; return false; }
  SD.mkdir("/nexus");
  const char* path = "/nexus/settings_backup.json";
  SD.remove(path);
  File f = SD.open(path, FILE_WRITE);
  if (!f) { nxSysMessage = "Cannot create backup"; return false; }

  JsonDocument doc;
  doc["schema"] = 1;
  doc["firmware"] = FIRMWARE_VERSION;
  doc["theme"] = nxTheme;
  doc["brightness"] = brightPct;
  doc["ai_persona"] = nxAiPersona();
  doc["ai_night"] = nxAiNight();
  doc["ai_learning"] = nxAiLearnOn();
  doc["power_profile"] = nxSysPower;
  // Wi-Fi credentials, chat history and AI's personal memory are intentionally excluded.
  const size_t written = serializeJsonPretty(doc, f);
  f.println();
  f.flush();
  f.close();
  const bool ok = written > 0 && SD.exists(path);
  nxSysMessage = ok ? "Settings backup saved" : "Backup write failed";
  nxSystemLog(ok ? "Settings backup created" : "Settings backup failed");
  return ok;
}

bool nxSystemRestore() {
  if (!sdOK || !SD.exists("/nexus/settings_backup.json")) {
    nxSysMessage = "No settings backup found";
    return false;
  }
  File f = SD.open("/nexus/settings_backup.json", FILE_READ);
  if (!f) { nxSysMessage = "Cannot read backup"; return false; }
  if (f.size() > 2048) { f.close(); nxSysMessage = "Backup file too large"; return false; }
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err || (int)(doc["schema"] | 0) != 1) {
    nxSysMessage = "Backup invalid / unsupported";
    return false;
  }

  nxSetTheme((uint8_t)constrain((int)(doc["theme"] | 0), 0, NX_THEMES - 1));
  brightPct = constrain((int)(doc["brightness"] | brightPct), 5, 100);
  nxAiSetPersona((uint8_t)constrain((int)(doc["ai_persona"] | nxAiPersona()), 0, 2));
  nxAiSetNight((bool)(doc["ai_night"] | nxAiNight()));
  nxAiSetLearn((bool)(doc["ai_learning"] | nxAiLearnOn()));
  const uint8_t power = (uint8_t)constrain((int)(doc["power_profile"] | nxSysPower), 0, 2);

  prefs.putUChar("theme", nxTheme);
  prefs.putUChar("bpct", (uint8_t)brightPct);
  applyTheme();
  applyBrightness();
  nxSysSetPower(power);
  nxSysMessage = "Settings restored (no secrets)";
  nxSystemLog("Settings restored from SD backup");
  return true;
}

// ---- hardware self-test -----------------------------------------------------
static bool nxSysTestBuffer(uint32_t caps) {
  uint8_t* p = (uint8_t*)heap_caps_malloc(256, caps);
  if (!p) return false;
  for (int i = 0; i < 256; ++i) p[i] = (uint8_t)(i ^ 0xA5);
  bool ok = true;
  for (int i = 0; i < 256; ++i) if (p[i] != (uint8_t)(i ^ 0xA5)) { ok = false; break; }
  heap_caps_free(p);
  return ok;
}

bool nxSystemSelfTest() {
  const bool internalMemOk = nxSysTestBuffer(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
  const bool psramOk = ESP.getPsramSize() > 0 && nxSysTestBuffer(MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM);
  const bool displayCfgOk = lcd.width() > 0 && lcd.height() > 0;
  bool sdTestOk = false;
  if (sdOK) {
    const char* testPath = "/nexus/.nexus_selftest.tmp";
    SD.remove(testPath);
    File out = SD.open(testPath, FILE_WRITE);
    if (out) {
      out.print("NEXUS-SD-TEST");
      out.flush();
      out.close();
      File in = SD.open(testPath, FILE_READ);
      if (in) {
        char b[20] = {};
        const size_t n = in.readBytes(b, sizeof(b) - 1);
        in.close();
        sdTestOk = n == 13 && strcmp(b, "NEXUS-SD-TEST") == 0;
      }
      SD.remove(testPath);
    }
  }
  const bool allCoreOk = internalMemOk && psramOk && displayCfgOk && sdTestOk;
  char msg[72];
  snprintf(msg, sizeof(msg), "Self-test %s: RAM %s, PSRAM %s, LCD CFG %s, SD %s",
           allCoreOk ? "PASS" : "CHECK", internalMemOk ? "OK" : "FAIL",
           psramOk ? "OK" : "FAIL", displayCfgOk ? "OK" : "FAIL", sdTestOk ? "OK" : "FAIL");
  nxSysMessage = msg;
  nxSystemLog(msg);
  return allCoreOk;
}

// ---- system report ----------------------------------------------------------
bool nxSystemExportReport() {
  if (!sdOK) { nxSysMessage = "SD card not available"; return false; }
  SD.mkdir("/nexus");
  SD.remove("/nexus/system_report.txt");
  File f = SD.open("/nexus/system_report.txt", FILE_WRITE);
  if (!f) { nxSysMessage = "Cannot create report"; return false; }
  f.println("NEXUS-S3 SYSTEM REPORT");
  f.println("=====================");
  f.print("Firmware: "); f.println(FIRMWARE_VERSION);
  f.print("Chip: "); f.print(ESP.getChipModel()); f.print(" / "); f.print(ESP.getChipCores()); f.println(" cores");
  f.print("Arduino core: "); f.println(ESP.getCoreVersion());
  f.print("ESP-IDF: "); f.println(ESP.getSdkVersion());
  f.print("CPU: "); f.print(ESP.getCpuFreqMHz()); f.println(" MHz");
  f.print("FreeRTOS tasks: "); f.println(uxTaskGetNumberOfTasks());
  f.print("Current task stack high-water: "); f.println(nxSysBytes((uint64_t)uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
  f.print("PSRAM detected: "); f.println(ESP.getPsramSize() > 0 ? "yes" : "no");
  f.print("Flash: "); f.println(nxSysBytes(ESP.getFlashChipSize()));
  f.print("Heap free: "); f.println(nxSysBytes(ESP.getFreeHeap()));
  f.print("Heap minimum: "); f.println(nxSysBytes(esp_get_minimum_free_heap_size()));
  f.print("Heap largest block: "); f.println(nxSysBytes(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)));
  f.print("PSRAM free / total: "); f.print(nxSysBytes(ESP.getFreePsram())); f.print(" / "); f.println(nxSysBytes(ESP.getPsramSize()));
  f.print("Uptime: "); f.println(nxSysUptime());
  f.print("Boot count: "); f.println(nxSysBootCount);
  f.print("Reset reason: "); f.println(nxSysResetName(nxSysResetReason));
  f.print("Abnormal reset streak: "); f.println(nxSysCrashStreak);
  f.print("Safe mode: "); f.println(nxSysSafeMode ? "yes" : "no");
  f.print("Power profile: "); f.println(NX_SYS_POWER_NAMES[nxSysPower]);
  f.print("Wi-Fi: "); f.println(WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("offline"));
  f.print("Last Wi-Fi scan APs: "); f.println(scanCount);
  f.print("BLE active / devices: "); f.print(bleActive() ? "yes" : "no"); f.print(" / "); f.println(bleDeviceCount());
  f.print("Packet monitor: "); f.println(pktMonRunning ? "running" : "stopped");
  f.print("SD mounted: "); f.println(sdOK ? "yes" : "no");
  f.println("Privacy: report excludes Wi-Fi password, chat and personal AI memory.");
  f.flush();
  f.close();
  nxSysMessage = "Report saved to /nexus";
  nxSystemLog("System report exported");
  return true;
}

// ---- diagnostics / UI helpers ----------------------------------------------
static void nxSysMetric(int y, const char* label, const String& value, uint16_t valueColor = C_FG) {
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(label, 9, y);
  String v = value;
  const int maxW = SW - 112;
  while (v.length() > 1 && tft.textWidth(v.c_str()) > maxW) v.remove(v.length() - 1);
  tft.setTextColor(valueColor, C_BG);
  tft.drawString(v.c_str(), SW - 8 - tft.textWidth(v.c_str()), y);
}

static void nxSysButton(int x, int y, int w, int h, const char* label, bool active = false) {
  uiButton(x, y, w, h, label, active);
}

// Wiring reference for breadboard builds. Two pages: the board itself, and the free pins.
static uint8_t nxPinPage = 0;                   // tap the list to switch
static void nxSysDrawPins() {
  struct Pin { const char* name; int gpio; };
  const Pin board[] = {
    {"SCK  (shared)", SCK}, {"MOSI (shared)", MOSI}, {"MISO (shared)", MISO},
    {"TFT CS", PIN_TFT_CS}, {"TFT DC", PIN_TFT_DC}, {"TFT RST", PIN_TFT_RST}, {"TFT LED/BL", PIN_BL},
    {"TOUCH CS", PIN_T_CS}, {"IRQ (unused)", PIN_T_IRQ}, {"SD CS", PIN_SD_CS},
    {"BOOT button", PIN_BOOT}, {"USB D-", 19}, {"USB D+", 20},
  };
  const Pin user[] = {
    {"SPI3 SCK", 39}, {"SPI3 MOSI", 40}, {"SPI3 MISO", 41}, {"SPI3 CS", 42},
    {"UART TX", 18}, {"UART RX", 21}, {"I2C SDA", 7}, {"I2C SCL", 8},
    {"GPIO / ADC", 1}, {"GPIO / ADC", 2}, {"GPIO / ADC", 4}, {"GPIO / ADC", 6}, {"GPIO", 47},
  };
  const Pin* pins = nxPinPage ? user : board;
  const int n = 13;
  tft.setFont(&lgfx::fonts::Font0);
  int y = 48;
  for (int i = 0; i < n; ++i, y += 12) {
    tft.setTextColor(C_FG, C_BG);
    tft.drawString(pins[i].name, 10, y);
    tft.setTextColor(C_ACC, C_BG);
    tft.drawString(("GPIO " + String(pins[i].gpio)).c_str(), 130, y);
  }
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString(nxPinPage ? "YOUR PINS - tap for board wiring" : "BOARD WIRING - tap for your free pins", 10, y + 4);
  tft.drawString("GPIO is 3.3 V only.", 10, y + 16);
}

static void nxSysDrawTabs() {
  static const char* const labels[5] = {"HEALTH", "RADIO", "EVENTS", "TOOLS", "PINOUT"};
  tabsDraw(labels, 5, nxSysTab, 24);
}

static void nxSysDrawHealth() {
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t minHeap = esp_get_minimum_free_heap_size();
  const uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  const uint32_t psramFree = ESP.getFreePsram();
  int y = 50;
  nxSysMetric(y, "CPU / POWER", String(ESP.getCpuFreqMHz()) + " MHz / " + NX_SYS_POWER_NAMES[nxSysPower]); y += 18;
  nxSysMetric(y, "HEAP FREE", nxSysBytes(freeHeap), freeHeap < 45000 ? C_BAD : C_GOOD); y += 18;
  nxSysMetric(y, "HEAP MIN / BLOCK", nxSysBytes(minHeap) + " / " + nxSysBytes(largest), largest < 12000 ? C_BAD : C_FG); y += 18;
  nxSysMetric(y, "PSRAM FREE", nxSysBytes(psramFree) + " / " + nxSysBytes(ESP.getPsramSize())); y += 18;
  nxSysMetric(y, "FLASH", nxSysBytes(ESP.getFlashChipSize())); y += 18;
  nxSysMetric(y, "SD CARD", sdOK ? (nxSysBytes(SD.usedBytes()) + " / " + nxSysBytes(SD.totalBytes())) : String("not mounted"), sdOK ? C_GOOD : C_BAD); y += 18;
  nxSysMetric(y, "RESET", nxSysResetName(nxSysResetReason)); y += 18;
  nxSysMetric(y, "UPTIME / BOOTS", nxSysUptime() + " / " + String(nxSysBootCount)); y += 18;
  const uint32_t stackFree = (uint32_t)uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t);
  nxSysMetric(y, "TASKS / STACK FREE", String(uxTaskGetNumberOfTasks()) + " / " + nxSysBytes(stackFree), stackFree < 1024 ? C_BAD : C_FG);
  if (nxSysSafeMode) {
    tft.setFont(&lgfx::fonts::Font0);
    centerText("SAFE MODE: automatic scans held", SW / 2, SH - 25, C_BAD, C_BG);
  }
  tft.setFont(&lgfx::fonts::Font0);
  centerText(String("Wi-Fi ") + (WiFi.status() == WL_CONNECTED ? "connected" : "offline") +
             "  |  BLE " + (bleActive() ? "active" : "off"), SW / 2, SH - 10, C_DIM, C_BG);
}

static String nxSysSuggestion() {
  if (ESP.getFreeHeap() < 45000UL) return String("Tip: stop one tool to free RAM");
  if (!sdOK) return String("Tip: mount an SD card for logs and backups");
  if (wxFetchBusy) return String("Tip: let the weather request finish first");
  if (pktMonRunning) return String("Tip: stop monitor before reconnecting Wi-Fi");
  if (bleScanning()) return String("Tip: BLE scan is active; Wi-Fi scan will wait");
  if (scanCount > 0) return String("Tip: review the channel distribution above");
  if (WiFi.status() != WL_CONNECTED) return String("Tip: connect Wi-Fi for time and weather");
  return String("System looks ready; no action is needed");
}

static void nxSysDrawRF() {
  int y = 51;
  nxSysMetric(y, "WI-FI SCAN", String(scanCount) + " APs cached", wifiOK ? C_GOOD : C_FG); y += 18;
  nxSysMetric(y, "PACKET MONITOR", pktMonRunning ? (String("CH ") + pktCurCh + "  " + pktRateNow + "/s") : String("stopped"), pktMonRunning ? C_GOOD : C_DIM); y += 18;
  nxSysMetric(y, "BLE SCANNER", bleScanning() ? String("passive scan running") : String("not scanning"), bleScanning() ? C_GOOD : C_DIM); y += 18;
  nxSysMetric(y, "BLE DEVICES / TRACKER HINTS", String(bleDeviceCount()) + " / " + String(bleTrackerCount())); y += 25;

  // Channel distribution from the most recent normal Wi-Fi scan. This is a
  // passive inventory view, not a transmitter or a claim of RF spectrum power.
  int counts[14] = {0};
  int maxCount = 1;
  for (int i = 0; i < scanCount; ++i) {
    const int ch = scanCh[i];
    if (ch >= 1 && ch <= 13) {
      counts[ch]++;
      if (counts[ch] > maxCount) maxCount = counts[ch];
    }
  }
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString("LAST SCAN CHANNEL DISTRIBUTION", 8, y);
  y += 18;
  const int chartX = 8, chartY = y, chartH = 43;
  const int barW = max(5, (SW - 24) / 13 - 3);
  for (int ch = 1; ch <= 13; ++ch) {
    const int x = chartX + (ch - 1) * ((SW - 24) / 13);
    const int h = (counts[ch] * chartH) / maxCount;
    tft.drawFastVLine(x + barW / 2, chartY, chartH, C_LINE);
    if (counts[ch]) sqFill(x, chartY + chartH - h, barW, h, 2, C_ACC);
    tft.setFont(&lgfx::fonts::Font0);
    tft.setTextColor(C_DIM, C_BG);
    if (ch == 1 || ch == 6 || ch == 11 || ch == 13) tft.drawString(String(ch).c_str(), x + 1, chartY + chartH + 2);
  }
  tft.setFont(&lgfx::fonts::Font0);
  centerText(nxSysSuggestion(), SW / 2, SH - 25, C_ACC, C_BG);
  centerText("Channel counts are from the last scan", SW / 2, SH - 10, C_DIM, C_BG);
}

static void nxSysDrawEvents() {
  const int rows = min((int)nxSysLogCount, max(1, (SH - 82) / 17));
  tft.setFont(&lgfx::fonts::Font2);
  if (!rows) {
    centerText("No recent events", SW / 2, SH / 2, C_DIM, C_BG);
  } else {
    for (int r = 0; r < rows; ++r) {
      const int idx = (nxSysLogHead - 1 - r + NX_SYS_LOG_N * 2) % NX_SYS_LOG_N;
      const NxSysLogRec& rec = nxSysLogRing[idx];
      const int y = 51 + r * 17;
      String text = rec.text;
      while (text.length() > 1 && tft.textWidth(text.c_str()) > SW - 18) text.remove(text.length() - 1);
      tft.setTextColor(C_FG, C_BG);
      tft.drawString(text.c_str(), 8, y);
      tft.drawFastHLine(8, y + 14, SW - 16, C_LINE);
    }
  }
  nxSysButton(8, SH - 34, SW - 16, 22, "CLEAR EVENTS (tap twice)", false);
  tft.setFont(&lgfx::fonts::Font0);
  centerText(sdOK ? "RAM ring + /nexus/events.log" : "RAM ring only - SD unavailable", SW / 2, SH - 8, C_DIM, C_BG);
}

static void nxSysDrawTools() {
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString("OPERATING PROFILE", 8, 49);
  const int gap = 5, bw = (SW - 22 - gap * 2) / 3;
  nxSysButton(8, 65, bw, 25, "ECO", nxSysPower == 0);
  nxSysButton(8 + bw + gap, 65, bw, 25, "BALANCED", nxSysPower == 1);
  nxSysButton(8 + (bw + gap) * 2, 65, bw, 25, "FIELD", nxSysPower == 2);

  const int half = (SW - 22) / 2;
  nxSysButton(8, 99, half, 28, "SAVE BACKUP");
  nxSysButton(14 + half, 99, half, 28, "RESTORE");
  nxSysButton(8, 135, half, 24, "SD FILES");
  nxSysButton(14 + half, 135, half, 24, "SYSTEM REPORT");

  nxSysButton(8, 160, SW - 16, 22, "HARDWARE SELF-TEST");
  tft.setFont(&lgfx::fonts::Font2);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString("BUILT-IN MODULES", 8, 185);
  tft.setTextColor(C_FG, C_BG);
  tft.drawString("AI  WIFI  BLE  PWN", 8, 199);
  tft.drawString("SD  STREAM  SYSTEM", 8, 212);
  tft.setFont(&lgfx::fonts::Font0);
  if (nxSysMessage.length()) centerText(nxSysMessage, SW / 2, SH - 5, C_ACC, C_BG);
}

void nxSystemDraw() {
  tft.fillScreen(C_BG);
  drawHeader("NEXUS CENTER", NX_SYS_POWER_NAMES[nxSysPower]);
  nxSysDrawTabs();
  if (nxSysTab == 0) nxSysDrawHealth();
  else if (nxSysTab == 1) nxSysDrawRF();
  else if (nxSysTab == 2) nxSysDrawEvents();
  else if (nxSysTab == 4) nxSysDrawPins();
  else nxSysDrawTools();
}

static void nxSysClearEvents() {
  memset(nxSysLogRing, 0, sizeof(nxSysLogRing));
  nxSysLogHead = nxSysLogCount = 0;
  if (sdOK) {
    SD.remove("/nexus/events.log");
    SD.remove("/nexus/events.old");
  }
  nxSysMessage = "Event log cleared";
  nxSystemLog("Event log cleared");
}

bool nxSystemTap(int x, int y) {
  if (y >= 24 && y < 46) {
    const int t = tabsHit(x, y);
    if (t >= 0) nxSysTab = (uint8_t)t;
    nxSysMessage = "";
    return true;
  }
  if (nxSysTab == 4 && y >= 46) { nxPinPage ^= 1; return true; }
  if (nxSysTab == 2 && y >= SH - 38 && y < SH - 12) {
    const uint32_t now = millis();
    if (nxSysClearArmAt && now - nxSysClearArmAt <= 4000UL) {
      nxSysClearArmAt = 0;
      nxSysClearEvents();
    } else {
      nxSysClearArmAt = now;
      nxSysMessage = "Tap CLEAR again within 4 seconds";
    }
    return true;
  }
  if (nxSysTab != 3) return false;
  if (y >= 65 && y < 91) {
    const int gap = 5, bw = (SW - 22 - gap * 2) / 3;
    int idx = (x - 8) / (bw + gap);
    if (idx >= 0 && idx < 3) nxSysSetPower((uint8_t)idx);
    return true;
  }
  if (y >= 99 && y < 128) {
    if (x < SW / 2) nxSystemBackup();
    else nxSystemRestore();
    return true;
  }
  if (y >= 135 && y < 159) {
    if (x < SW / 2) {
      screen = SCR_SDVIEW;
      sdPath = "/";
      sdInFile = false;
      sdLoadDir();
    } else nxSystemExportReport();
    return true;
  }
  if (y >= 160 && y < 183) {
    nxSystemSelfTest();
    return true;
  }
  return false;
}
