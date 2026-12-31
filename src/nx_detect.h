#pragma once
// Passive detectors. Nothing is transmitted except normal ARP requests to your own router.
//   ARP spoof : the router's MAC address changes while you stay on the same network
//   BLE spam  : many new addresses sending pairing pop-up adverts within a few seconds
//   Drone     : ASTM F3411 Remote ID in BLE adverts or (while sniffing) Wi-Fi beacons
// BLE is only listened to while the Detectors or Bluetooth app is running a scan.

static portMUX_TYPE detMux = portMUX_INITIALIZER_UNLOCKED;
static const uint32_t DET_SPAM_WINDOW = 10000UL;
static const int      DET_SPAM_LIMIT  = 12;          // distinct pop-up senders per window

enum DetId : uint8_t { D_ARP, D_DEAUTH, D_TWIN, D_KARMA, D_BEACON, D_AUTH, D_PWNA, D_DRONE,
                       D_SPAM, D_TRACKER, D_FLIPPER, D_SERIAL, D_COUNT };
static const char* const DET_NAME[D_COUNT] = {"ARP spoof", "Deauth flood", "Evil twin", "Karma AP", "Beacon flood", "Auth flood",
                                              "Pwnagotchi", "Drone ID", "BLE spam", "Tracker", "Flipper Zero", "Serial module"};
static const char* const DET_ALERT[D_COUNT] = {"ARP spoof? Router MAC changed!", "Deauth flood on the air!", "Evil twin of your Wi-Fi!",
                                              "Karma access point nearby!", "Fake beacon flood!", "Auth flood on the air!",
                                              "A Pwnagotchi is nearby!", "A drone is broadcasting nearby!", "BLE spam flood nearby!",
                                              "A tracker is staying with you!", "A Flipper Zero is nearby!", "Serial BLE module nearby!"};
static volatile uint32_t detHitAt[D_COUNT];          // last time the condition was seen (0 = never)
static char     detInfo[D_COUNT][34];
static uint32_t detRaisedAt[D_COUNT];
static uint8_t  detTab = 0;                          // 0 Wi-Fi, 1 Bluetooth
static uint8_t  detMode = 0;                         // 0 my channel (stays linked), 1 hop 1-13, 2 one channel
static uint8_t  detChan = 1;
static int      detSavedLock = -1;                   // PACKETS tab setting, restored afterwards
bool            detBg = false;                       // PWN > SETTINGS: watch in the background
static bool     detBgOn = false;

struct DetSender { uint8_t addr[6]; uint32_t ms; };
static DetSender detSenders[32];
static int       detSpamNow = 0;

struct DetTag { uint8_t addr[6]; uint32_t first, last; };
static DetTag    detTags[16];

// counters of the current 10 s Wi-Fi window
static uint16_t  detDeauthN = 0, detAuthN = 0, detBeaconN = 0;
static uint8_t   detBeaconSeen[32][6];
struct DetKarma { uint8_t bssid[6]; uint16_t names[5]; uint8_t n; };
static DetKarma  detKarma[6];
static uint8_t   detKarmaNext = 0;
static char      detHome[33] = "";                   // your network name and whether it is encrypted
static bool      detHomeSecure = false;

static void detHit(DetId id, const char* info) {     // safe from radio callbacks
  portENTER_CRITICAL(&detMux);
  detHitAt[id] = millis() ? millis() : 1;
  snprintf(detInfo[id], sizeof(detInfo[id]), "%s", info);
  portEXIT_CRITICAL(&detMux);
}

struct DetDrone { char id[21]; double lat, lon; bool hasPos; int rssi; uint32_t seen; };
static DetDrone  detDrone = {};

static uint8_t   detGwMac[6], detNewMac[6];
static bool      detGwKnown = false, detArpBad = false;
static String    detGwKey;

// ---- feeding (called from radio callbacks: copy only, no SD or drawing here)
static void detRidMessage(const uint8_t* m) {        // one 25-byte Remote ID message
  const uint8_t type = m[0] >> 4;
  if (type == 0) {                                   // Basic ID
    for (int i = 0; i < 20; i++) detDrone.id[i] = (m[2 + i] >= 32 && m[2 + i] < 127) ? (char)m[2 + i] : 0;
    detDrone.id[20] = 0;
  } else if (type == 1) {                            // Location
    int32_t la, lo;
    memcpy(&la, m + 5, 4); memcpy(&lo, m + 9, 4);
    if (la || lo) { detDrone.lat = la / 1e7; detDrone.lon = lo / 1e7; detDrone.hasPos = true; }
  }
}

// p points at the message (or message pack) that follows the message counter
void detFeedRid(const uint8_t* p, int len, int rssi) {
  if (len < 25) return;
  portENTER_CRITICAL(&detMux);
  if (millis() - detDrone.seen > 60000UL) detDrone = {};
  if ((p[0] >> 4) == 0xF) {                          // message pack
    for (int i = 0; i < p[2] && 3 + (i + 1) * 25 <= len; i++) detRidMessage(p + 3 + i * 25);
  } else detRidMessage(p);
  detDrone.rssi = rssi;
  detDrone.seen = millis() ? millis() : 1;
  portEXIT_CRITICAL(&detMux);
  char t[34];
  snprintf(t, sizeof(t), "%s %d dBm", detDrone.id[0] ? detDrone.id : "unknown id", rssi);
  detHit(D_DRONE, t);
}

void detFeedBle(const uint8_t* addr, int rssi, const uint8_t* pl, int plen) {
  bool popup = false, tag = false, flipper = false;
  const char* tagKind = "";
  char name[21] = "";
  for (int o = 0; o + 1 < plen && pl[o]; o += pl[o] + 1) {
    const int l = pl[o];
    if (o + 1 + l > plen) break;
    const uint8_t type = pl[o + 1];
    const uint8_t* d = pl + o + 2;
    const int n = l - 1;
    if (type == 0xFF && n >= 3) {
      const uint16_t co = d[0] | (d[1] << 8);
      if (co == 0x004C && (d[2] == 0x07 || d[2] == 0x0F)) popup = true;   // Apple pairing / nearby action
      if (co == 0x004C && d[2] == 0x12 && n >= 4 && d[3] == 0x19) { tag = true; tagKind = "AirTag / Find My"; }
      if (co == 0x0006 && d[2] == 0x03) popup = true;                     // Microsoft Swift Pair
      if (co == 0x0075) popup = true;                                     // Samsung
    } else if ((type == 0x02 || type == 0x03) && n >= 2) {                // 16-bit service list
      for (int i = 0; i + 1 < n; i += 2) {
        const uint16_t uuid = d[i] | (d[i + 1] << 8);
        if (uuid >= 0x3081 && uuid <= 0x3083) flipper = true;
        if (uuid == 0xFEED || uuid == 0xFEEC) { tag = true; tagKind = "Tile"; }
      }
    } else if (type == 0x16 && n >= 2) {
      const uint16_t uuid = d[0] | (d[1] << 8);
      if (uuid == 0xFE2C) popup = true;                                   // Google Fast Pair
      if (uuid == 0xFEED || uuid == 0xFEEC) { tag = true; tagKind = "Tile"; }
      if (uuid == 0xFD5A) { tag = true; tagKind = "SmartTag"; }
      if (uuid == 0xFEAA && n >= 3 && (d[2] == 0x40 || d[2] == 0x41)) { tag = true; tagKind = "Find My Device"; }
      if (uuid == 0xFFFA && n >= 4 && d[2] == 0x0D) detFeedRid(d + 4, n - 4, rssi);
    } else if ((type == 0x08 || type == 0x09) && n > 0) {
      const int m = n < 20 ? n : 20;
      for (int i = 0; i < m; i++) name[i] = (d[i] >= 32 && d[i] < 127) ? (char)d[i] : '?';
      name[m] = 0;
    }
  }
  char info[34];
  if (flipper || !strncmp(name, "Flipper", 7)) {
    snprintf(info, sizeof(info), "%s %d dBm", name[0] ? name : "found", rssi);
    detHit(D_FLIPPER, info);
  }
  if (!strcmp(name, "HMSoft") || !strcmp(name, "BT05") || !strcmp(name, "MLT-BT05") || !strncmp(name, "HC-", 3)) {
    snprintf(info, sizeof(info), "%s %d dBm", name, rssi);
    detHit(D_SERIAL, info);
  }
  const uint32_t now = millis() ? millis() : 1;
  if (tag) {                                          // "following" = the same tag for 10 minutes
    int slot = 0;
    portENTER_CRITICAL(&detMux);
    for (int i = 0; i < 16; i++) {
      if (detTags[i].last && !memcmp(detTags[i].addr, addr, 6)) { slot = i; break; }
      if (detTags[i].last < detTags[slot].last) slot = i;
    }
    if (!detTags[slot].last || memcmp(detTags[slot].addr, addr, 6) || now - detTags[slot].last > 300000UL) {
      memcpy(detTags[slot].addr, addr, 6);
      detTags[slot].first = now;
    }
    detTags[slot].last = now;
    const uint32_t age = now - detTags[slot].first;
    portEXIT_CRITICAL(&detMux);
    if (age >= 600000UL) {
      snprintf(info, sizeof(info), "%s, %lu min", tagKind, (unsigned long)(age / 60000UL));
      detHit(D_TRACKER, info);
    }
  }
  if (!popup) return;
  portENTER_CRITICAL(&detMux);
  int slot = 0;
  for (int i = 0; i < 32; i++) {
    if (detSenders[i].ms && memcmp(detSenders[i].addr, addr, 6) == 0) { slot = i; break; }
    if (detSenders[i].ms < detSenders[slot].ms) slot = i;
  }
  memcpy(detSenders[slot].addr, addr, 6);
  detSenders[slot].ms = now;
  portEXIT_CRITICAL(&detMux);
}

// every sniffed 802.11 frame passes here (Wi-Fi task: no SD, no drawing)
void detFeedFrame(const uint8_t* p, int len, int rssi) {
  if (len < 24) return;
  const uint8_t ft = (p[0] >> 2) & 3, sub = (p[0] >> 4) & 15;
  if (ft != 0) return;                                // management frames only
  const uint8_t* src = p + 10;
  const uint8_t* bssid = p + 16;
  char info[34];
  if (sub == 10 || sub == 12) {                       // disassoc / deauth
    if (++detDeauthN >= 10) { snprintf(info, sizeof(info), "%u frames in 10 s", (unsigned)detDeauthN); detHit(D_DEAUTH, info); }
    return;
  }
  if (sub == 11 || sub == 0) {                        // authentication / association request
    if (++detAuthN >= 40) { snprintf(info, sizeof(info), "%u frames in 10 s", (unsigned)detAuthN); detHit(D_AUTH, info); }
    return;
  }
  if ((sub != 8 && sub != 5) || len < 38) return;     // beacon / probe response from here on
  static const uint8_t PWNA[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD};
  if (!memcmp(src, PWNA, 6)) { snprintf(info, sizeof(info), "%d dBm", rssi); detHit(D_PWNA, info); }
  char ssid[33] = "";
  const int sl = p[37];
  if (p[36] == 0 && sl > 0 && sl <= 32 && 38 + sl <= len) { memcpy(ssid, p + 38, sl); ssid[sl] = 0; }
  const bool privacy = (p[34] & 0x10) != 0;
  if (detHomeSecure && !privacy && ssid[0] && !strcmp(ssid, detHome)) {
    snprintf(info, sizeof(info), "open copy, %02X:%02X:%02X", bssid[3], bssid[4], bssid[5]);
    detHit(D_TWIN, info);
  }
  if (sub == 8 && (bssid[0] & 2)) {                   // beacons from made-up (locally administered) addresses
    bool known = false;
    for (int i = 0; i < detBeaconN && i < 32; i++) if (!memcmp(detBeaconSeen[i], bssid, 6)) { known = true; break; }
    if (!known && detBeaconN < 32) memcpy(detBeaconSeen[detBeaconN++], bssid, 6);
    if (detBeaconN >= 25) { snprintf(info, sizeof(info), "%u random APs in 10 s", (unsigned)detBeaconN); detHit(D_BEACON, info); }
  }
  if (sub == 5 && ssid[0]) {                          // one radio answering to many names = Karma
    uint16_t h = 5381;
    for (const char* c = ssid; *c; c++) h = (uint16_t)(h * 33 + *c);
    DetKarma* k = nullptr;
    for (auto& e : detKarma) if (e.n && !memcmp(e.bssid, bssid, 6)) { k = &e; break; }
    if (!k) { k = &detKarma[detKarmaNext++ % 6]; memcpy(k->bssid, bssid, 6); k->n = 0; }
    bool have = false;
    for (int i = 0; i < k->n; i++) if (k->names[i] == h) have = true;
    if (!have && k->n < 5) k->names[k->n++] = h;
    if (k->n >= 5) { snprintf(info, sizeof(info), "5+ names, %02X:%02X:%02X", bssid[3], bssid[4], bssid[5]); detHit(D_KARMA, info); }
  }
}

// ---- main-loop side
static void detRaise(FaceId face, const char* msg) {   // character, alert list (AI memory reads it) and SD log
  portENTER_CRITICAL(&nxMux);
  nxPushAlertLocked(msg);
  nxEventLocked(face, msg, 9000);
  portEXIT_CRITICAL(&nxMux);
  if (sdOK) {
    File f = SD.open("/detectors.log", FILE_APPEND);
    if (f) { f.printf("%lu,%s\n", (unsigned long)(timeIsSet() ? time(nullptr) : millis() / 1000), msg); f.close(); }
  }
}

static bool detActive(int id) {
  if (id == D_ARP) return detArpBad;
  return detHitAt[id] && millis() - detHitAt[id] < 60000UL;
}
bool detAlarm() {
  for (int i = 0; i < D_COUNT; i++) if (detActive(i)) return true;
  return false;
}

String detSummary() {
  String s;
  for (int i = 0; i < D_COUNT; i++) if (detActive(i)) s += String(s.length() ? ", " : "Detector alerts: ") + DET_NAME[i];
  if (!s.length()) s = "No detector alerts";
  s += String(". Wi-Fi monitor ") + (pktMonRunning ? "on" : "off") + ", Bluetooth " + (bleScanning() ? "on." : "off.");
  return s;
}

static FaceId detFace(int id) { return (id == D_DRONE || id == D_PWNA || id == D_FLIPPER) ? FACE_EXCITED : FACE_INTENSE; }

static void detArpTick() {
  static uint32_t at = 0;
  static bool asked = false;
  if (!wifiOK) { detGwKnown = false; detArpBad = false; asked = false; return; }
  if (millis() - at < (asked ? 800UL : 5000UL)) return;
  at = millis();
  struct netif* nif = ArpScanner::arpStaNetif();
  const uint32_t gw = (uint32_t)WiFi.gatewayIP();
  if (!nif || !gw) return;
  if (!asked) { ArpScanner::arpAsk(nif, gw); asked = true; return; }
  asked = false;
  uint8_t mac[6];
  if (!ArpScanner::arpGet(nif, gw, mac)) return;
  const String key = WiFi.SSID() + "/" + WiFi.gatewayIP().toString();
  if (!detGwKnown || key != detGwKey) {                // new network: learn its router
    memcpy(detGwMac, mac, 6); detGwKey = key; detGwKnown = true; detArpBad = false; return;
  }
  const bool same = memcmp(mac, detGwMac, 6) == 0;
  if (!same) memcpy(detNewMac, mac, 6);
  if (!same && !detArpBad) detRaise(FACE_INTENSE, "ARP spoof? Router MAC changed!");
  detArpBad = !same;
}

// switch section: the radio is shared, so only one of the two listens at a time
static void detStopWifi() {
  if (pktMonRunning) stopChannelPacketMonitor();
  if (detSavedLock >= 0) { pktLockCh = detSavedLock; detSavedLock = -1; }
}
static void detStartWifi(bool force) {
  bleShutdown();
  if (pktMonRunning) return;
  if (detMode == 0) {                                       // linked: your access point's channel only
    if (WiFi.status() != WL_CONNECTED) return;
    pktKeepLinkReq = true;
  } else {
    if (!force) return;                                     // drops the link: ask first
    pktKeepLinkReq = false;
    detSavedLock = pktLockCh;
    pktLockCh = detMode == 2 ? detChan : 0;
  }
  startChannelPacketMonitor();
}
static void detStartBle() {
  detStopWifi();
  bleScanStart();
}
void detEnter() { if (detTab == 0) detStartWifi(false); else detStartBle(); }
void detLeave() {
  detStopWifi();
  bleShutdown();
}

void detBgStop() {
  if (!detBgOn) return;
  detBgOn = false;
  if (pktMonRunning) stopChannelPacketMonitor();
  pktKeepLinkReq = false;
}
// background watch: only while linked (the connection stays up) and no app needs the radio
void detBgTick() {
  static uint32_t at = 0;
  if (millis() - at < 3000UL) return;
  at = millis();
  const bool quiet = screen == SCR_HOME || screen == SCR_CLOCK || screen == SCR_SETTINGS || screen == SCR_UTIL || screen == SCR_ABOUT;
  const bool want = detBg && quiet && WiFi.status() == WL_CONNECTED && !wxFetchBusy && !aiBusy && !bleActive() &&
                    wifiScanState != WSCAN_RUNNING && !wifiScanFinalizePending && wifiScanTaskHandle == nullptr;
  if (detBgOn && (!want || !pktMonRunning)) { detBgStop(); return; }
  if (want && !pktMonRunning) {
    pktKeepLinkReq = true;
    detBgOn = startChannelPacketMonitor();
  }
}

void detTick() {
  detArpTick();
  if (WiFi.status() == WL_CONNECTED) {                      // remember your network for the evil twin check
    static uint32_t homeAt = 0;
    if (!homeAt || millis() - homeAt > 5000UL) {
      homeAt = millis() ? millis() : 1;
      wifi_ap_record_t ap;
      if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        detHomeSecure = ap.authmode != WIFI_AUTH_OPEN;
        snprintf(detHome, sizeof(detHome), "%s", (const char*)ap.ssid);
      }
    }
  }

  static uint32_t at = 0, window = 0;
  if (millis() - at < 1000UL) return;
  at = millis();
  if (millis() - window >= 10000UL) {                       // start a new counting window
    window = millis();
    detDeauthN = detAuthN = detBeaconN = 0;
    memset(detKarma, 0, sizeof(detKarma));
  }

  int n = 0;
  portENTER_CRITICAL(&detMux);
  for (int i = 0; i < 32; i++) if (detSenders[i].ms && millis() - detSenders[i].ms < DET_SPAM_WINDOW) n++;
  portEXIT_CRITICAL(&detMux);
  detSpamNow = n;
  if (n >= DET_SPAM_LIMIT) {
    char t[34];
    snprintf(t, sizeof(t), "%d senders in 10 s", n);
    detHit(D_SPAM, t);
  }
  for (int i = 1; i < D_COUNT; i++) {                       // ARP raises itself in detArpTick()
    if (!detActive(i) || (detRaisedAt[i] && millis() - detRaisedAt[i] < 120000UL)) continue;
    detRaisedAt[i] = millis() ? millis() : 1;
    detRaise(detFace(i), DET_ALERT[i]);
  }
  if (screen == SCR_DETECT && !screenIsOff()) redraw();
}

// ---- screen
static void detRow(int y, int id) {
  const bool bad = detActive(id);
  tft.drawRect(6, y, SW - 12, 18, bad ? nxRedUi() : C_LINE);
  tft.setFont(&lgfx::fonts::Font0);
  tft.setTextColor(C_FG, C_BG);
  tft.drawString(DET_NAME[id], 12, y + 5);
  String v;
  if (id == D_ARP) v = detArpBad ? "CHANGED! tap to trust" : (detGwKnown ? "ok" : "join a network");
  else if (bad) { portENTER_CRITICAL(&detMux); char t[34]; memcpy(t, detInfo[id], sizeof(t)); portEXIT_CRITICAL(&detMux); v = t; }
  else {
    const bool on = detTab == 0 ? pktMonRunning : bleScanning();
    v = on ? "ok" : (id == D_DRONE && (pktMonRunning || bleScanning()) ? "ok" : "not listening");
  }
  const int cols = (SW - 112 - 10) / 6;
  if ((int)v.length() > cols) v = v.substring(0, cols);
  tft.setTextColor(bad ? nxRedUi() : C_DIM, C_BG);
  tft.drawString(v.c_str(), 112, y + 5);
}

static const uint8_t DET_WIFI_ROWS[] = {D_ARP, D_DEAUTH, D_TWIN, D_KARMA, D_BEACON, D_AUTH, D_PWNA, D_DRONE};
static const uint8_t DET_BLE_ROWS[]  = {D_SPAM, D_TRACKER, D_FLIPPER, D_SERIAL, D_DRONE};

void drawDetect() {
  tft.fillScreen(C_BG);
  drawHeader("DETECTORS", detAlarm() ? "ALERT" : "ok");
  const int w = (SW - 16) / 2;
  uiButton(6, 26, w, 20, "Wi-Fi", detTab == 0);
  uiButton(10 + w, 26, w, 20, "Bluetooth", detTab == 1);
  const uint8_t* rows = detTab == 0 ? DET_WIFI_ROWS : DET_BLE_ROWS;
  const int count = detTab == 0 ? (int)sizeof(DET_WIFI_ROWS) : (int)sizeof(DET_BLE_ROWS);
  for (int i = 0; i < count; i++) detRow(50 + i * 20, rows[i]);
  if (detTab == 0) {
    const int third = (SW - 12) / 3;
    static const char* const MODE[3] = {"MY CH", "HOP ALL", "ONE CH"};
    uiButton(6, 213, third - 3, 24, MODE[detMode], false);
    const String ch = detMode == 2 ? "CH " + String(detChan) + " +" : (pktMonRunning ? "CH " + String(pktCurCh) : String("CH --"));
    uiButton(6 + third, 213, third - 3, 24, ch.c_str(), false);
    uiButton(6 + 2 * third, 213, third - 3, 24, pktMonRunning ? "STOP" : "START", pktMonRunning);
  } else {
    tft.setFont(&lgfx::fonts::Font0);
    tft.setTextColor(C_DIM, C_BG);
    tft.drawString((String("Pop-up senders in 10 s: ") + detSpamNow).c_str(), 10, 156);
    tft.drawString("Tracker warns after 10 min nearby.", 10, 170);
    tft.drawString("Serial module is only a hint.", 10, 184);
    DetDrone d;
    portENTER_CRITICAL(&detMux); d = detDrone; portEXIT_CRITICAL(&detMux);
    if (detActive(D_DRONE) && d.hasPos) tft.drawString((String("Drone at ") + String(d.lat, 5) + ", " + String(d.lon, 5)).c_str(), 10, 202);
    tft.drawString(bleScanning() ? "Bluetooth scan: on" : "Bluetooth scan: off", 10, 220);
  }
}

void detectTap(int x, int y) {
  if (y >= 24 && y < 48) {
    const uint8_t t = x < SW / 2 ? 0 : 1;
    if (t != detTab) { detTab = t; detEnter(); }
  } else if (detTab == 0 && y >= 213) {
    const int third = (SW - 12) / 3;
    const int btn = constrain((x - 6) / third, 0, 2);
    const bool was = pktMonRunning;
    if (btn == 2) { if (was) detStopWifi(); else detStartWifi(true); }
    else if (btn == 0 || detMode == 2) {
      detStopWifi();
      if (btn == 0) detMode = (detMode + 1) % 3; else detChan = detChan % 13 + 1;
      if (was) detStartWifi(true);
    }
  } else if (detTab == 0 && y >= 50 && y < 70 && detArpBad) {
    memcpy(detGwMac, detNewMac, 6); detArpBad = false;
  } else return;
  redraw();
}
