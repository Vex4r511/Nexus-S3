// ============================================================================
// nx_ble.h  -  NEXUS-S3 BLE app: passive scanner, radar, tracker hint
//
//   * Scanner: passive (no scan requests are sent). Devices are listed with signal, name or vendor,
//     and a class tag (BCN beacon, TRK tracker, AUD audio, WRB wearable, DEV other).
//   * Radar: devices placed by signal strength (centre = very close), sweep animation.
//   * Tracker hint: a Find My / SmartTag / Tile style advertiser that stays near for 15+ minutes
//     raises an alert. It is a heuristic (these trackers rotate addresses), not a guarantee.
//   * Uses the BLE library that ships with the ESP32 Arduino core. The stack is started when the
//     BLE app opens and shut down when you leave it, to give the RAM back to Wi-Fi/TLS.
//   * Only passive scanning: no BLE spam, no spoofing, no connecting to other people's devices.
//
// #included by Nexus-S3.ino after nx_pwn.h.
// ============================================================================
#pragma once

static const int BLE_MAX = 40;
enum BleCls : uint8_t { BC_UNK, BC_BEACON, BC_TRACKER, BC_AUDIO, BC_WEAR, BC_DEV };
static const char* const BLE_CLS_TAG[6] = {"?  ", "BCN", "TRK", "AUD", "WRB", "DEV"};
// sub kinds: 0 none, 1 Find My, 2 SmartTag, 3 Tile, 4 iBeacon, 5 Eddystone, 6 AirPods
static const char* const BLE_SUB_NAME[7] = {"", "FindMy", "SmartTag", "Tile", "iBeacon", "Eddystone", "AirPods"};

struct BleDev {
  uint8_t  addr[6];
  uint8_t  atype;
  char     name[20];
  int8_t   rssi;
  int16_t  rs10;                    // smoothed RSSI x10 (radar distance)
  uint8_t  cls, sub;
  uint16_t company;
  uint16_t hits;
  bool     used, alerted;
  uint32_t first, last;
};
struct BleAlert { char msg[44]; uint32_t ms; };
struct BleCo { uint16_t id; const char* name; };

static const BleCo BLE_CO[] = {
  {0x004C, "Apple"}, {0x0006, "Microsoft"}, {0x0075, "Samsung"}, {0x00E0, "Google"}, {0x0059, "Nordic"},
  {0x02E5, "Espressif"}, {0x038F, "Xiaomi"}, {0x027D, "Huawei"}, {0x012D, "Sony"}, {0x009E, "Bose"}, {0x0087, "Garmin"}
};

static const char* bleCompany(uint16_t id) {
  for (unsigned i = 0; i < sizeof(BLE_CO) / sizeof(BLE_CO[0]); i++) if (BLE_CO[i].id == id) return BLE_CO[i].name;
  return nullptr;
}

static const uint32_t BLE_TRACK_MS = 15UL * 60UL * 1000UL;   // "stays near" time for the tracker hint

// ---------------------------------------------------------------- state
static portMUX_TYPE bleMux = portMUX_INITIALIZER_UNLOCKED;
NX_PSRAM_ARRAY(BleDev, bleDev, BLE_MAX);
static int      bleCount = 0;
static BleAlert bleAlerts[6];
static int      bleAlertCount = 0;
static volatile bool bleScanOn = false, bleStopReq = false;
static volatile TaskHandle_t bleTask = nullptr;
static bool     bleInited = false;
static char     bleMsg[44] = "";
static int      bleTab = 0, bleScroll = 0;
NX_PSRAM_ARRAY(BleDev, bleView, BLE_MAX);
static uint8_t  bleOrd[BLE_MAX];
static int      bleViewN = 0;

// ---------------------------------------------------------------- advertising parse
static void bleLower(const char* in, char* out, int n) {
  int i = 0;
  for (; in[i] && i < n - 1; i++) out[i] = (in[i] >= 'A' && in[i] <= 'Z') ? (char)(in[i] + 32) : in[i];
  out[i] = 0;
}

static bool bleHas(const char* lower, const char* word) { return strstr(lower, word) != nullptr; }

static void bleUuid(uint16_t u, uint8_t* cls, uint8_t* sub) {
  if (u == 0xFD5A)                   { *cls = BC_TRACKER; *sub = 2; }
  else if (u == 0xFEED || u == 0xFEEC) { *cls = BC_TRACKER; *sub = 3; }
  else if (u == 0xFEAA && *cls != BC_TRACKER) { *cls = BC_BEACON; *sub = 5; }
}


static void bleHandleAdv(const char* addrStr, int rssi, int atype, const uint8_t* pl, int plen) {
  unsigned v[6];
  if (!addrStr || sscanf(addrStr, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return;
  uint8_t addr[6];
  for (int i = 0; i < 6; i++) addr[i] = (uint8_t)v[i];
  detFeedBle(addr, rssi, pl, plen);      // BLE spam and drone Remote ID

  char name[20];
  name[0] = 0;
  uint16_t company = 0;
  uint8_t cls = BC_UNK, sub = 0;
  bool haveCo = false;
  int i = 0;
  while (pl && i + 1 < plen) {
    const int l = pl[i];
    if (l == 0 || i + 1 + l > plen) break;
    const int t = pl[i + 1];
    const uint8_t* d = pl + i + 2;
    const int dl = l - 1;
    if ((t == 0x08 || t == 0x09) && dl > 0) {
      const int m = (dl < 19) ? dl : 19;
      for (int k = 0; k < m; k++) name[k] = (d[k] >= 32 && d[k] < 127) ? (char)d[k] : '?';
      name[m] = 0;
    } else if (t == 0xFF && dl >= 2) {
      company = (uint16_t)(d[0] | (d[1] << 8));
      haveCo = true;
      if (company == 0x004C && dl >= 4) {                       // Apple continuity payload types
        if (d[2] == 0x02 && d[3] == 0x15)  { cls = BC_BEACON;  sub = 4; }
        else if (d[2] == 0x12)             { cls = BC_TRACKER; sub = 1; }
        else if (d[2] == 0x07)             { cls = BC_AUDIO;   sub = 6; }
      }
    } else if ((t == 0x02 || t == 0x03) && dl >= 2) {
      for (int k = 0; k + 1 < dl; k += 2) bleUuid((uint16_t)(d[k] | (d[k + 1] << 8)), &cls, &sub);
    } else if (t == 0x16 && dl >= 2) {
      bleUuid((uint16_t)(d[0] | (d[1] << 8)), &cls, &sub);
    }
    i += l + 1;
  }
  if (cls == BC_UNK && name[0]) {
    char lw[20];
    bleLower(name, lw, sizeof(lw));
    if (bleHas(lw, "watch") || bleHas(lw, "band") || bleHas(lw, "fit")) cls = BC_WEAR;
    else if (bleHas(lw, "buds") || bleHas(lw, "pods") || bleHas(lw, "head") || bleHas(lw, "speaker") || bleHas(lw, "jbl")) cls = BC_AUDIO;
    else if (bleHas(lw, "tv") || bleHas(lw, "key") || bleHas(lw, "mouse") || bleHas(lw, "pc")) cls = BC_DEV;
  }

  const uint32_t now = millis();
  bool fireAlert = false;
  char alertMsg[44];
  alertMsg[0] = 0;

  portENTER_CRITICAL(&bleMux);
  int idx = -1;
  for (int k = 0; k < BLE_MAX; k++) if (bleDev[k].used && memcmp(bleDev[k].addr, addr, 6) == 0) { idx = k; break; }
  if (idx < 0) {
    int oldest = 0;
    for (int k = 0; k < BLE_MAX; k++) {
      if (!bleDev[k].used) { idx = k; break; }
      if ((int32_t)(bleDev[k].last - bleDev[oldest].last) < 0) oldest = k;
    }
    if (idx < 0) idx = oldest;
    memset(&bleDev[idx], 0, sizeof(BleDev));
    memcpy(bleDev[idx].addr, addr, 6);
    bleDev[idx].used = true;
    bleDev[idx].first = now;
    bleDev[idx].rssi = (int8_t)rssi;
    bleDev[idx].rs10 = (int16_t)(rssi * 10);
    bleCount = 0;
    for (int k = 0; k < BLE_MAX; k++) if (bleDev[k].used) bleCount++;
  }
  BleDev& d = bleDev[idx];
  d.rssi = (int8_t)(((int)d.rssi * 3 + rssi) / 4);
  d.rs10 = (int16_t)(((int)d.rs10 * 5 + rssi * 10) / 6);       // slower average: the radar must not jump around
  d.last = now;
  d.atype = (uint8_t)atype;
  if (d.hits < 65535) d.hits++;
  if (name[0]) snprintf(d.name, sizeof(d.name), "%s", name);
  if (haveCo) d.company = company;
  if (cls != BC_UNK) { d.cls = cls; d.sub = sub; }
  if (d.cls == BC_TRACKER && !d.alerted && now - d.first >= BLE_TRACK_MS && d.rssi > -80) {
    d.alerted = true;
    snprintf(alertMsg, sizeof(alertMsg), "%s near 15m+ ..%02X%02X", BLE_SUB_NAME[d.sub], d.addr[4], d.addr[5]);
    memmove(&bleAlerts[1], &bleAlerts[0], sizeof(BleAlert) * 5);
    snprintf(bleAlerts[0].msg, sizeof(bleAlerts[0].msg), "%s", alertMsg);
    bleAlerts[0].ms = now;
    if (bleAlertCount < 6) bleAlertCount++;
    fireAlert = true;
  }
  portEXIT_CRITICAL(&bleMux);

  if (fireAlert) {
    portENTER_CRITICAL(&nxMux);
    nxEventLocked(FACE_INTENSE, "A tracker has stayed near me!", 6000);
    portEXIT_CRITICAL(&nxMux);
  }
}

// ---------------------------------------------------------------- scanner (library callback + worker task)
// Arduino-ESP32 4.x BLE API: the scan result callback is a lambda that gets a const BLEAdvertisedDevice&.
// It runs on the BLE host task, so it only copies the advertisement into the table (bleHandleAdv).
static void bleOnDevice(const BLEAdvertisedDevice& dev) {
  const String as = dev.getAddress().toString();
  bleHandleAdv(as.c_str(), (int)dev.getRSSI(), 0, (const uint8_t*)dev.getPayload(), (int)dev.getPayloadLength());
}

static void bleScanWorker(void* arg) {
  (void)arg;
  BLEScan sc = BLE.getScan();
  sc.setActiveScan(false);                                     // passive: no scan requests are sent
  sc.setFilterDuplicates(false);                               // duplicates wanted: keeps RSSI fresh
  sc.setInterval(100);
  sc.setWindow(99);
  sc.onResult([](const BLEAdvertisedDevice& d) { bleOnDevice(d); });
  while (!bleStopReq) {
    sc.startBlocking(2000);
    sc.clearResults();
  }
  bleTask = nullptr;
  vTaskDelete(nullptr);
}

static bool bleEnsureInit() {
  if (bleInited) return true;
  if (ESP.getFreeHeap() < 70000) {
    snprintf(bleMsg, sizeof(bleMsg), "not enough free RAM for BLE");
    return false;
  }
  if (!BLE.begin("NEXUS-S3")) {
    snprintf(bleMsg, sizeof(bleMsg), "BLE start failed");
    return false;
  }
  bleInited = true;
  return true;
}

static void bleScanStart() {
  if (bleScanOn) return;
  if (wxFetchBusy) { snprintf(bleMsg, sizeof(bleMsg), "wait for weather request to finish"); return; }
  if (pktMonRunning) stopChannelPacketMonitor();             // one radio: leave the packet monitor first
  if (!bleEnsureInit()) return;
  bleStopReq = false;
  bleScanOn = true;
  if (xTaskCreate(bleScanWorker, "nexusBle", 8192, nullptr, 1, (TaskHandle_t*)&bleTask) != pdPASS) {
    bleTask = nullptr;
    bleScanOn = false;
    snprintf(bleMsg, sizeof(bleMsg), "could not start the scan task");
    return;
  }
  snprintf(bleMsg, sizeof(bleMsg), "scanning (passive)");
}

static void bleScanStop() {
  if (!bleScanOn) return;
  bleStopReq = true;
  { BLEScan sc = BLE.getScan(); sc.stop(); }
  for (int i = 0; i < 400 && bleTask != nullptr; i++) vTaskDelay(pdMS_TO_TICKS(10));       // up to 4 s
  bleScanOn = false;
  snprintf(bleMsg, sizeof(bleMsg), "scan stopped");
}

bool bleActive() { return bleInited || bleScanOn; }
int bleDeviceCount() {
  int n = 0;
  portENTER_CRITICAL(&bleMux);
  n = bleCount;
  portEXIT_CRITICAL(&bleMux);
  return n;
}
int bleTrackerCount() {
  int n = 0;
  portENTER_CRITICAL(&bleMux);
  for (int i = 0; i < BLE_MAX; ++i) if (bleDev[i].used && bleDev[i].cls == BC_TRACKER) n++;
  portEXIT_CRITICAL(&bleMux);
  return n;
}
bool bleScanning() { return bleScanOn; }

void bleShutdown() {
  bleScanStop();
  if (bleInited) {
    BLE.end(false);
    bleInited = false;
  }
}


// ---------------------------------------------------------------- UI snapshot helpers
// Copy the live scanner table under the BLE lock, then render from the private snapshot.
// bleView[] is compacted; bleOrd[] stores its display order (strongest RSSI first).
static void bleSnap() {
  portENTER_CRITICAL(&bleMux);
  bleViewN = 0;
  for (int i = 0; i < BLE_MAX; i++) {
    if (!bleDev[i].used) continue;
    bleView[bleViewN] = bleDev[i];
    bleOrd[bleViewN] = (uint8_t)bleViewN;
    bleViewN++;
  }
  portEXIT_CRITICAL(&bleMux);

  for (int i = 1; i < bleViewN; i++) {
    const uint8_t key = bleOrd[i];
    int j = i - 1;
    while (j >= 0 && bleView[bleOrd[j]].rssi < bleView[key].rssi) {
      bleOrd[j + 1] = bleOrd[j];
      j--;
    }
    bleOrd[j + 1] = key;
  }
}

static void bleLabel(const BleDev& d, char* out, size_t outSize) {
  if (!out || outSize == 0) return;
  if (d.name[0]) {
    snprintf(out, outSize, "%s", d.name);
    return;
  }
  const char* companyName = bleCompany(d.company);
  if (companyName) {
    snprintf(out, outSize, "%s", companyName);
    return;
  }
  snprintf(out, outSize, "..%02X%02X%02X", d.addr[3], d.addr[4], d.addr[5]);
}


// ---------------------------------------------------------------- CSV log (short addresses only)
static void bleLogCsv() {
  if (!sdOK) { snprintf(bleMsg, sizeof(bleMsg), "no SD card found"); return; }
  bleSnap();
  if (bleViewN == 0) { snprintf(bleMsg, sizeof(bleMsg), "nothing to log yet"); return; }
  SD.mkdir("/nexus");
  const bool fresh = !SD.exists("/nexus/ble.csv");
  File f = SD.open("/nexus/ble.csv", FILE_APPEND);
  if (!f) { snprintf(bleMsg, sizeof(bleMsg), "cannot write ble.csv"); return; }
  if (fresh) f.println("time,addr_tail,addr_type,vendor,class,rssi,seconds_seen");
  char stamp[24];
  nxStamp(stamp, sizeof(stamp));
  for (int i = 0; i < bleViewN; i++) {
    const BleDev& d = bleView[bleOrd[i]];
    const char* co = bleCompany(d.company);
    char line[120];
    snprintf(line, sizeof(line), "%s,%02X:%02X:%02X,%u,%s,%s,%d,%lu", stamp, d.addr[3], d.addr[4], d.addr[5], (unsigned)d.atype,
             co ? co : "", BLE_CLS_TAG[d.cls], (int)d.rssi, (unsigned long)((d.last - d.first) / 1000UL));
    f.println(line);
  }
  f.close();
  snprintf(bleMsg, sizeof(bleMsg), "logged %d devices", bleViewN);
}

// ---------------------------------------------------------------- drawing
static const char* const BLE_TABS[3] = {"DEVICES", "RADAR", "ALERTS"};

static int bleListRows() { return max(1, (SH - 64 - (WIFI_LIST_TOP + 12)) / 11); }

static void bleDrawList() {
  bleSnap();
  int trk = 0;
  for (int i = 0; i < bleViewN; i++) if (bleView[i].cls == BC_TRACKER) trk++;
  char b[64];
  int y = WIFI_LIST_TOP;
  snprintf(b, sizeof(b), "%d devices  %d tracker-like", bleViewN, trk);
  pwText(b, 6, y, C_FG, 1, true);
  tft.drawFastHLine(4, y + 9, SW - 8, C_LINE);
  y += 12;
  const int rows = bleListRows();
  const int maxScroll = max(0, bleViewN - rows);
  if (bleScroll > maxScroll) bleScroll = maxScroll;
  if (bleViewN == 0) {
    centerText(bleScanOn ? "listening for advertisements..." : "press SCAN to start", SW / 2, y + 22, C_DIM, C_BG);
    return;
  }
  const int colRssi = SW - 62, colAge = SW - 30;
  const int maxChars = (colRssi - 34) / 6;
  const uint32_t now = millis();
  for (int r = 0; r < rows && bleScroll + r < bleViewN; r++) {
    const BleDev& d = bleView[bleOrd[bleScroll + r]];
    const int ry = y + r * 11;
    const bool hot = (d.cls == BC_TRACKER);
    if (hot) tft.fillRect(2, ry - 1, SW - 4, 11, C_ACC);
    const uint16_t fg = hot ? C_BG : C_FG;
    pwText(BLE_CLS_TAG[d.cls], 6, ry, fg, 1, false);
    char lb[24];
    bleLabel(d, lb, sizeof(lb));
    snprintf(b, sizeof(b), "%.*s", maxChars, lb);
    pwText(b, 34, ry, fg, 1, false);
    snprintf(b, sizeof(b), "%d", (int)d.rssi);
    pwText(b, colRssi, ry, fg, 1, false);
    uint32_t age = (now - d.last) / 1000UL;
    if (age > 99) age = 99;
    snprintf(b, sizeof(b), "%lus", (unsigned long)age);
    pwText(b, colAge, ry, fg, 1, false);
  }
}

// ---- radar ----
// Bluetooth can tell how FAR a device is (signal strength), not in which DIRECTION: there is one antenna. So the
// distance is real (log-distance model, rings at 1 / 3 / 10 m, outer ring 40 m) and the angle only keeps dots apart.
// Tap a dot to follow it: distance, signal and "closer / farther" while you walk around with the device.
struct BleDot { int16_t x, y; uint8_t idx; };
static BleDot  bleDot[BLE_MAX];
static int     bleDotN = 0;
static bool    bleSelOn = false;
static uint8_t bleSelAddr[6];

static float bleDistM(float rssi) {                 // metres, rough: 1 m = -59 dBm, indoor path-loss exponent 2.2
  float d = powf(10.0f, (-59.0f - rssi) / 22.0f);
  if (d < 0.3f) d = 0.3f;
  if (d > 60.0f) d = 60.0f;
  return d;
}
static int bleRadiusPx(float dm, int R) {           // log scale 0.5 m .. 40 m  ->  0 .. R
  float f = log10f(dm / 0.5f) / log10f(80.0f);
  if (f < 0) f = 0;
  if (f > 1) f = 1;
  return (int)(f * R + 0.5f);
}

static void bleDrawRadar() {
  bleSnap();
  const bool narrow = SW < 280;
  int top = WIFI_LIST_TOP;
  const int bot = SH - 62;
  if (narrow) top += 33;                                       // portrait: the text goes above the circle
  const int R = min(narrow ? SW / 2 - 14 : SW / 2 - 6, (bot - top) / 2 - 1);
  const int cx = SW / 2, cy = (top + bot) / 2;
  static const int RING_M[3] = {1, 3, 10};
  for (int k = 0; k < 3; k++) {
    const int r = bleRadiusPx((float)RING_M[k], R);
    tft.drawCircle(cx, cy, r, C_LINE);
    char lb[6];
    snprintf(lb, sizeof(lb), "%dm", RING_M[k]);
    pwText(lb, cx + 3, cy - r + 1, C_DIM, 1, false);
  }
  tft.drawCircle(cx, cy, R, C_LINE);
  tft.drawFastHLine(cx - R, cy, 2 * R + 1, C_LINE);
  tft.drawFastVLine(cx, cy - R, 2 * R + 1, C_LINE);
  const float ang = (float)((millis() * 150UL / 1000UL) % 360UL) * 0.0174533f;
  tft.drawLine(cx, cy, cx + (int)(cosf(ang) * R), cy + (int)(sinf(ang) * R), C_ACC);

  // draw the far ones first, the near ones on top; keep dots apart by turning them around the centre
  uint8_t ord[BLE_MAX];
  float   dist[BLE_MAX];
  for (int i = 0; i < bleViewN; i++) { ord[i] = (uint8_t)i; dist[i] = bleDistM((float)bleView[i].rs10 / 10.0f); }
  for (int i = 1; i < bleViewN; i++) {
    const uint8_t k = ord[i];
    int j = i - 1;
    while (j >= 0 && dist[ord[j]] < dist[k]) { ord[j + 1] = ord[j]; j--; }
    ord[j + 1] = k;
  }
  const uint32_t now = millis();
  bleDotN = 0;
  int selI = -1;
  for (int q = 0; q < bleViewN; q++) {
    const int i = ord[q];
    const BleDev& d = bleView[i];
    const uint32_t age = (now - d.last) / 1000UL;
    if (age > 60) continue;                                    // gone
    const int rr = bleRadiusPx(dist[i], R);
    uint32_t h = 2166136261u;
    for (int k = 0; k < 6; k++) { h ^= d.addr[k]; h *= 16777619u; }
    float a = (float)(h % 360u) * 0.0174533f;
    int x = cx, y = cy;
    for (int t = 0; t < 18; t++) {
      x = cx + (int)(cosf(a) * rr);
      y = cy + (int)(sinf(a) * rr);
      bool hit = false;
      for (int p = 0; p < bleDotN; p++) if (abs(bleDot[p].x - x) < 8 && abs(bleDot[p].y - y) < 8) { hit = true; break; }
      if (!hit || rr < 6) break;
      a += 0.35f;
    }
    bleDot[bleDotN++] = {(int16_t)x, (int16_t)y, (uint8_t)i};
    float da = fabsf(a - ang);
    if (da > 3.14159f) da = 6.28318f - da;
    const bool sel = bleSelOn && memcmp(d.addr, bleSelAddr, 6) == 0;
    if (sel) selI = i;
    if (d.cls == BC_TRACKER) { tft.fillRect(x - 3, y - 3, 7, 7, C_ACC); tft.fillRect(x - 1, y - 1, 3, 3, C_BG); }
    else if (age > 20) tft.drawCircle(x, y, 2, C_DIM);         // not heard for a while: hollow
    else tft.fillCircle(x, y, (da < 0.35f) ? 3 : 2, C_ACC);
    if (sel) tft.drawCircle(x, y, 6, C_FG);
  }
  tft.fillCircle(cx, cy, 2, C_FG);

  // text: the followed device (left) and the legend (right); portrait: two lines above the circle
  char b[48];
  const int lx = 6, ly = WIFI_LIST_TOP;
  if (selI >= 0) {
    const BleDev& d = bleView[selI];
    static uint32_t trT = 0;
    static float trRef = 0;
    static int8_t trend = 0;
    static uint8_t trAddr[6];
    const float cur = (float)d.rs10 / 10.0f;
    if (memcmp(trAddr, d.addr, 6) != 0) { memcpy(trAddr, d.addr, 6); trRef = cur; trT = now; trend = 0; }
    if (now - trT >= 3000) {
      const float dd = cur - trRef;
      trend = dd > 2.5f ? 1 : (dd < -2.5f ? -1 : 0);
      trRef = cur;
      trT = now;
    }
    char lb[24];
    bleLabel(d, lb, sizeof(lb));
    const int mc = narrow ? 24 : 15;
    snprintf(b, sizeof(b), "%.*s", mc, lb);
    pwText(b, lx, ly, C_FG, 1, true);
    const float dm = dist[selI];
    snprintf(b, sizeof(b), "%d dBm ~%.1f m", (int)lroundf(cur), (double)dm);
    pwText(b, lx, ly + 11, C_FG, 1, false);
    if (narrow) {
      pwText(trend > 0 ? "CLOSER" : (trend < 0 ? "FARTHER" : "STEADY"), SW - 6 - 42, ly + 11, trend > 0 ? C_ACC : C_DIM, 1, true);
    } else {
      pwText(trend > 0 ? "getting CLOSER" : (trend < 0 ? "getting FARTHER" : "steady"), lx, ly + 22, trend > 0 ? C_ACC : C_DIM, 1, true);
      int m = (int)lroundf((cur + 95.0f) * 100.0f / 55.0f);   // signal meter: -95 .. -40 dBm
      m = constrain(m, 0, 100);
      tft.drawRect(lx, ly + 36, 80, 8, C_FG);
      tft.fillRect(lx + 1, ly + 37, (78 * m) / 100, 6, C_ACC);
      pwText("walk around: bigger bar", lx, ly + 48, C_DIM, 1, false);
      pwText("= closer to it", lx, ly + 58, C_DIM, 1, false);
    }
  } else {
    snprintf(b, sizeof(b), "%d devices", bleViewN);
    pwText(b, lx, ly, C_FG, 1, true);
    if (!narrow) {
      pwText("tap a dot to", lx, ly + 14, C_DIM, 1, false);
      pwText("follow it", lx, ly + 24, C_DIM, 1, false);
    } else {
      pwText("tap a dot to follow it", lx, ly + 11, C_DIM, 1, false);
    }
  }
  if (narrow) {
    pwText("[] tracker   o not heard for 20 s", lx, ly + 22, C_DIM, 1, false);
  } else {
    const int rx = SW - 6 - 84;
    pwText("[] tracker", rx, ly, C_DIM, 1, false);
    pwText("o  not heard", rx, ly + 11, C_DIM, 1, false);
    pwText("for 20 s", rx, ly + 21, C_DIM, 1, false);
    pwText("distance real,", rx, ly + 40, C_DIM, 1, false);
    pwText("angle is not", rx, ly + 50, C_DIM, 1, false);
  }
}

static void bleDrawAlerts() {
  BleAlert al[6];
  int n;
  portENTER_CRITICAL(&bleMux);
  n = bleAlertCount;
  memcpy(al, bleAlerts, sizeof(al));
  portEXIT_CRITICAL(&bleMux);
  int y = WIFI_LIST_TOP;
  pwText("tracker hint", 6, y, C_FG, 1, true);
  y += 12;
  pwText("Find My / SmartTag / Tile advertiser near you", 6, y, C_DIM, 1, false);
  pwText("for 15+ min (stronger than -80 dBm).", 6, y + 10, C_DIM, 1, false);
  pwText("Heuristic only: keep the BLE app open to watch.", 6, y + 20, C_DIM, 1, false);
  y += 36;
  if (n == 0) { centerText("no alerts", SW / 2, y + 8, C_DIM, C_BG); return; }
  const uint32_t now = millis();
  char b[64];
  for (int i = 0; i < n; i++) {
    uint32_t age = (now - al[i].ms) / 1000UL;
    if (age > 9999) age = 9999;
    snprintf(b, sizeof(b), "%4lus %.*s", (unsigned long)age, (SW - 40) / 6, al[i].msg);
    pwText(b, 6, y + i * 12, C_FG, 1, false);
  }
}

static void bleDrawBody() {
  if (bleTab == 0)      bleDrawList();
  else if (bleTab == 1) bleDrawRadar();
  else                  bleDrawAlerts();
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
  wifiButton(4, by, bw, bleScanOn ? "STOP" : "SCAN", bleScanOn);
  wifiButton(4 + (bw + gap), by, bw, "CLEAR", false);
  wifiButton(4 + (bw + gap) * 2, by, bw, "LOG", false);
  wifiButton(4 + (bw + gap) * 3, by, bw, "INFO", false);
  if (bleMsg[0]) {
    tft.setFont(&lgfx::fonts::Font0);
    centerText(String(bleMsg), SW / 2, by - 7, C_ACC, C_BG);
  }
}

void drawBleScreen() {
  tft.fillScreen(C_BG);
  char r[24];
  snprintf(r, sizeof(r), "%d devices", bleCount);
  drawHeader("BLE", String(r));
  nxDrawTabs(BLE_TABS, 3, bleTab);
  bleDrawBody();
  tft.setFont(&lgfx::fonts::Font0);
  centerText(String(bleTab == 0 ? "tap top/bottom of the list to scroll" : (bleTab == 1 ? "radar: tap a dot to follow it. passive scan" : "passive scan, nothing is transmitted")), SW / 2, SH - 8, C_DIM, C_BG);
}

bool bleTap(int x, int y) {
  const int t = nxTabHit(x, y, 3);
  if (t >= 0) { bleTab = t; bleMsg[0] = 0; return true; }
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
  if (y >= by && y < by + 24) {
    const int b = (x - 4) / (bw + gap);
    if (b == 0) { if (bleScanOn) bleScanStop(); else bleScanStart(); }
    else if (b == 1) {
      portENTER_CRITICAL(&bleMux);
      memset(bleDev, 0, sizeof(bleDev));
      bleCount = 0;
      bleAlertCount = 0;
      portEXIT_CRITICAL(&bleMux);
      bleScroll = 0;
      snprintf(bleMsg, sizeof(bleMsg), "list cleared");
    }
    else if (b == 2) bleLogCsv();
    else if (b == 3) { snprintf(bleMsg, sizeof(bleMsg), "passive BLE scan only"); }
    return true;
  }
  if (bleTab == 1 && y >= WIFI_LIST_TOP && y < SH - 62) {             // radar: tap a dot to follow it, tap elsewhere to let go
    int best = -1, bd = 18 * 18;
    for (int i = 0; i < bleDotN; i++) {
      const int dx = bleDot[i].x - x, dy = bleDot[i].y - y;
      if (dx * dx + dy * dy < bd) { bd = dx * dx + dy * dy; best = i; }
    }
    if (best >= 0 && bleDot[best].idx < bleViewN) { memcpy(bleSelAddr, bleView[bleDot[best].idx].addr, 6); bleSelOn = true; }
    else bleSelOn = false;
    return true;
  }
  if (bleTab == 0 && y >= WIFI_LIST_TOP + 12 && y < SH - 62) {
    const int rows = bleListRows();
    if (y < (WIFI_LIST_TOP + 12 + SH - 62) / 2) bleScroll = max(0, bleScroll - rows);
    else bleScroll += rows;
    return true;
  }
  return false;
}

void bleEnter() {
  nxSystemLog("BLE passive scanner opened");
  bleTab = 0;
  bleScroll = 0;
  bleMsg[0] = 0;
  bleSelOn = false;
  bleScanStart();                                    // opening the app starts a passive scan
}

void bleLeave() {
  int n = 0, trk = 0;
  portENTER_CRITICAL(&bleMux);
  for (int i = 0; i < BLE_MAX; i++) if (bleDev[i].used) { n++; if (bleDev[i].cls == BC_TRACKER) trk++; }
  portEXIT_CRITICAL(&bleMux);
  aiOnBleLeave(n, trk);                              // the local AI remembers what this look found
  char sysMsg[52];
  snprintf(sysMsg, sizeof(sysMsg), "BLE scan ended: %d devices, %d tracker-like", n, trk);
  nxSystemLog(sysMsg);
  bleShutdown();                                     // give the RAM back to Wi-Fi / TLS
}

// Background glance (scan mode Normal): a few seconds of passive scanning, then the stack goes away again.
static uint32_t bleGlanceUntil = 0;
bool bleGlanceStart() {
  if (bleActive()) return false;
  bleScanStart();
  if (!bleScanOn) return false;
  bleGlanceUntil = millis() + 8000UL;
  return true;
}
void bleGlanceTick() {
  if (!bleGlanceUntil) return;
  if (screen == SCR_BLE || screen == SCR_DETECT) { bleGlanceUntil = 0; return; }        // the app takes over the running scan
  if ((int32_t)(millis() - bleGlanceUntil) < 0) return;
  bleGlanceUntil = 0;
  bleLeave();                                                   // records the look and shuts the stack down
}

void bleTick() {
  static uint32_t tUi = 0;
  if (screen == SCR_DETECT) return;
  if (screen != SCR_BLE) {
    if (bleActive() && !bleGlanceUntil) bleShutdown();          // safety net: never keep the stack alive outside the app
    return;
  }
  const uint32_t now = millis();
  const uint32_t every = (bleTab == 1) ? 90 : 500;
  if (now - tUi >= every) {
    tUi = now;
    clearWifiBody();
    bleDrawBody();
    presentRect(0, WIFI_LIST_TOP - 2, SW, (SH - 18) - (WIFI_LIST_TOP - 2));
  }
}
