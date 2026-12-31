// ============================================================================
// nx_pktmon.h  -  NEXUS-S3 packet monitor v2   (stage 1)
//
//   * Full channel hopping 1..13 (optional 14) while the Wi-Fi link is dropped.
//     STOP (or leaving the PKT tab / the Wi-Fi app) reconnects automatically.
//   * Per-channel activity bars (spectrum), pkt/s graph, live frame feed,
//     management / data / control counters, beacon / probe / deauth counters.
//   * Tap a channel bar to lock the radio on it, tap again to hop again.
//   * Passive only: nothing is ever transmitted. Frame payloads are not stored,
//     and client MAC addresses are never kept (only counted by stage 2 as hashes).
//
// This file is #included by Nexus-S3.ino (right under the "WI-FI" banner) and
// uses the sketch's own drawing helpers, so it must not be compiled on its own.
// ============================================================================
#pragma once

// ---------------------------------------------------------------- constants
static const int      PKT_RATE_N  = 40;      // pkt/s history length (1 sample per second)
static const int      PKT_CH_MAX  = 14;
static const int      PKT_FEED_N  = 128;     // frames kept for the live feed (scroll back through them)
static const int      PKT_FEED_WIN = 12;     // rows copied for drawing
static const uint16_t PKT_DWELL_MS[3] = {100, 250, 500};

enum PktKind : uint8_t {
  PK_BEACON, PK_PROBEREQ, PK_PROBERESP, PK_AUTH, PK_ASSOC, PK_DEAUTH,
  PK_ACTION, PK_MGMT, PK_DATA, PK_CTRL, PK_OTHER
};

struct PktFrame {
  uint32_t ms;
  uint8_t  ch;
  int8_t   rssi;
  uint8_t  kind;
  char     info[16];
};

struct PktSnap {
  uint32_t total, mgmt, data, ctrl, misc, beacon, probe, deauth;
  uint16_t chPps[PKT_CH_MAX + 1];
  int      curCh;
  int      feedCount;                 // frames in the ring
  int      winN;                      // rows copied into feed[]
  uint32_t seq;                       // frames ever stored
  PktFrame feed[PKT_FEED_WIN];        // newest first, starting `off` frames back
};

// ---------------------------------------------------------------- state
static portMUX_TYPE pktMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t pktTotal = 0, pktMgmt = 0, pktData = 0, pktCtrl = 0, pktMisc = 0;
static uint32_t pktBeacon = 0, pktProbe = 0, pktDeauth = 0;
static uint32_t pktChCount[PKT_CH_MAX + 1];
static uint16_t pktChPps[PKT_CH_MAX + 1];
static float pktBarVisual[PKT_CH_MAX + 1] = {0};
NX_PSRAM_ARRAY(PktFrame, pktFeed, PKT_FEED_N);
static int      pktFeedHead = 0, pktFeedCount = 0;
static uint32_t pktFeedSeq = 0;               // frames ever stored (a frame's id = its number)
static bool     pktPaused = false;            // scrolled back: the view stays put while new frames arrive
static uint32_t pktAnchor = 0;                // id of the frame at the top of the paused view
static uint32_t pktDataTick = 0;

// stage-2 hook: called for every received frame (outside the counter lock)
static void (*pktSniffHook)(const uint8_t* p, int len, int8_t rssi, int ch, uint8_t type) = nullptr;
// stage-2 hook: the radio listened on `ch` for `ms` milliseconds (hop task, outside any lock)
static void (*pktDwellHook)(int ch, uint32_t ms) = nullptr;
// stage-2 hooks: session start / end
static void (*pktSessionHook)(bool started) = nullptr;

bool     pktMonRunning = false;
static volatile int pktCurCh  = 1;
static bool pktKeepLinkReq = false;   // set by the live-screen server: keep the Wi-Fi link while sniffing
static bool pktKeepLink    = false;   // this session: promiscuous on the AP channel, link stays up, no hopping
static volatile int pktLockCh = 0;           // 0 = hop, 1..14 = stay on this channel
static bool pktCh14 = false;                 // include channel 14 (needs the JP country setting)
static int  pktDwellIdx = 1;                 // index into PKT_DWELL_MS
static volatile bool pktHopStop = false;
static volatile TaskHandle_t pktHopTask = nullptr;
static wifi_country_t pktCountryOrig;
static bool pktCountryValid = false;

uint32_t pktLastSampleAt = 0, pktLastUiAt = 0, pktLastTotalForRate = 0, pktRateNow = 0;
uint16_t pktRateHist[PKT_RATE_N] = {0};
int      pktRateHead = 0, pktRateCount = 0;
String   pktMonMessage = "";
uint32_t pktSessionStart = 0;

// ---------------------------------------------------------------- settings (NVS)
void pktLoadSettings() {
  pktDwellIdx = constrain((int)prefs.getUChar("pkdw", 1), 0, 2);
  pktCh14     = prefs.getBool("pk14", false);
  int lk      = (int)prefs.getUChar("pklk", 0);
  pktLockCh   = (lk >= 1 && lk <= (pktCh14 ? 14 : 13)) ? lk : 0;
}

static void pktSaveSettings() {
  prefs.putUChar("pkdw", (uint8_t)pktDwellIdx);
  prefs.putBool("pk14", pktCh14);
  prefs.putUChar("pklk", (uint8_t)pktLockCh);
}

// ---------------------------------------------------------------- frame helpers
static const char* pktKindName(uint8_t k) {
  switch (k) {
    case PK_BEACON:    return "BCN";
    case PK_PROBEREQ:  return "PRQ";
    case PK_PROBERESP: return "PRS";
    case PK_AUTH:      return "AUT";
    case PK_ASSOC:     return "ASC";
    case PK_DEAUTH:    return "DEA";
    case PK_ACTION:    return "ACT";
    case PK_MGMT:      return "MGT";
    case PK_DATA:      return "DAT";
    case PK_CTRL:      return "CTL";
    default:           return "???";
  }
}

// SSID of a beacon / probe response (first tagged parameter, after the 24 byte header and 12 fixed bytes)
static void pktSsidFrom(const uint8_t* p, int len, char* out, int n) {
  out[0] = 0;
  if (len < 38 || p[36] != 0) return;
  const int l = p[37];
  if (l > 32 || 38 + l > len) return;
  if (l == 0) { snprintf(out, n, "<hidden>"); return; }
  const int m = (l < n - 1) ? l : (n - 1);
  bool allZero = true;
  for (int i = 0; i < m; i++) {
    const uint8_t c = p[38 + i];
    if (c) allZero = false;
    out[i] = (c >= 32 && c < 127) ? (char)c : '?';
  }
  out[m] = 0;
  if (allZero) snprintf(out, n, "<hidden>");
}

// Runs in the Wi-Fi driver task. Keep it short: counters, a tiny feed record, no drawing, no Serial.
void channelPacketRxCallback(void* buf, wifi_promiscuous_pkt_type_t type) {
  if (!buf) return;
  const wifi_promiscuous_pkt_t* pk = (const wifi_promiscuous_pkt_t*)buf;
  const uint8_t* p = pk->payload;
  const int len = (int)pk->rx_ctrl.sig_len;
  int ch = (int)pk->rx_ctrl.channel;
  if (ch < 1 || ch > PKT_CH_MAX) ch = pktCurCh;
  const int8_t rssi = (int8_t)pk->rx_ctrl.rssi;

  uint8_t kind = PK_OTHER;
  char info[16] = {0};
  bool keep = false;

  if (type == WIFI_PKT_MGMT && len >= 24) {
    const uint8_t sub = (p[0] >> 4) & 0x0F;
    keep = true;
    switch (sub) {
      case 8:  kind = PK_BEACON;    pktSsidFrom(p, len, info, sizeof(info)); break;
      case 5:  kind = PK_PROBERESP; pktSsidFrom(p, len, info, sizeof(info)); break;
      case 4:  kind = PK_PROBEREQ;  break;                      // the SSID asked for is not shown (client privacy)
      case 11: kind = PK_AUTH;      break;
      case 0: case 1: case 2: case 3: kind = PK_ASSOC; break;
      case 10: case 12: {
        kind = PK_DEAUTH;
        if (len >= 26) snprintf(info, sizeof(info), "reason %u", (unsigned)(p[24] | (p[25] << 8)));
        break;
      }
      case 13: kind = PK_ACTION; break;
      default: kind = PK_MGMT;   break;
    }
  } else if (type == WIFI_PKT_DATA) {
    kind = PK_DATA;
    keep = ((pktDataTick++ & 15u) == 0);                           // data frames are very frequent: show 1 in 16
  } else if (type == WIFI_PKT_CTRL) {
    kind = PK_CTRL;
  }

  portENTER_CRITICAL(&pktMux);
  pktTotal++;
  pktChCount[ch]++;
  if (type == WIFI_PKT_MGMT)      pktMgmt++;
  else if (type == WIFI_PKT_DATA) pktData++;
  else if (type == WIFI_PKT_CTRL) pktCtrl++;
  else                            pktMisc++;
  if (kind == PK_BEACON) pktBeacon++;
  else if (kind == PK_PROBEREQ || kind == PK_PROBERESP) pktProbe++;
  else if (kind == PK_DEAUTH) pktDeauth++;
  if (keep) {
    PktFrame& f = pktFeed[pktFeedHead];
    f.ms = millis();
    f.ch = (uint8_t)ch;
    f.rssi = rssi;
    f.kind = kind;
    memcpy(f.info, info, sizeof(f.info));
    pktFeedHead = (pktFeedHead + 1) % PKT_FEED_N;
    if (pktFeedCount < PKT_FEED_N) pktFeedCount++;
    pktFeedSeq++;
  }
  portEXIT_CRITICAL(&pktMux);

  if (pktSniffHook) pktSniffHook(p, len, rssi, ch, (uint8_t)type);
}

void packetCountersSnapshot(uint32_t& total, uint32_t& mgmt, uint32_t& data, uint32_t& ctrl, uint32_t& misc) {
  portENTER_CRITICAL(&pktMux);
  total = pktTotal; mgmt = pktMgmt; data = pktData; ctrl = pktCtrl; misc = pktMisc;
  portEXIT_CRITICAL(&pktMux);
}

static void pktSnapshot(PktSnap& s, int off, int rows) {
  if (rows > PKT_FEED_WIN) rows = PKT_FEED_WIN;
  portENTER_CRITICAL(&pktMux);
  s.total = pktTotal; s.mgmt = pktMgmt; s.data = pktData; s.ctrl = pktCtrl; s.misc = pktMisc;
  s.beacon = pktBeacon; s.probe = pktProbe; s.deauth = pktDeauth;
  for (int c = 0; c <= PKT_CH_MAX; c++) s.chPps[c] = pktChPps[c];
  s.feedCount = pktFeedCount;
  s.seq = pktFeedSeq;
  s.winN = 0;
  for (int r = 0; r < rows && off + r < pktFeedCount; r++) {
    const int idx = (pktFeedHead - 1 - (off + r) + PKT_FEED_N * 2) % PKT_FEED_N;      // newest first
    s.feed[s.winN++] = pktFeed[idx];
  }
  portEXIT_CRITICAL(&pktMux);
  s.curCh = pktCurCh;
}

void packetMonitorReset() {
  portENTER_CRITICAL(&pktMux);
  pktTotal = pktMgmt = pktData = pktCtrl = pktMisc = 0;
  pktBeacon = pktProbe = pktDeauth = 0;
  memset(pktChCount, 0, sizeof(pktChCount));
  memset(pktChPps, 0, sizeof(pktChPps));
  memset(pktBarVisual, 0, sizeof(pktBarVisual));
  pktFeedHead = pktFeedCount = 0;
  pktFeedSeq = 0;
  portEXIT_CRITICAL(&pktMux);
  pktPaused = false;
  pktRateNow = 0;
  pktLastTotalForRate = 0;
  pktRateHead = pktRateCount = 0;
  for (int i = 0; i < PKT_RATE_N; ++i) pktRateHist[i] = 0;
  pktLastSampleAt = millis();
  pktMonMessage = "counters reset";
}

// ---------------------------------------------------------------- channel hopping task
static void pktHopWorker(void* arg) {
  (void)arg;
  int ch = (pktLockCh >= 1) ? (int)pktLockCh : 1;
  while (!pktHopStop) {
    const int lock = pktLockCh;
    if (lock >= 1 && lock <= PKT_CH_MAX) ch = lock;
    esp_wifi_set_channel((uint8_t)ch, WIFI_SECOND_CHAN_NONE);
    pktCurCh = ch;

    portENTER_CRITICAL(&pktMux);
    const uint32_t startCnt = pktChCount[ch];
    portEXIT_CRITICAL(&pktMux);

    const uint32_t t0 = millis();
    const uint32_t slice = lock ? 500UL : (uint32_t)PKT_DWELL_MS[pktDwellIdx];
    while (!pktHopStop && millis() - t0 < slice) vTaskDelay(pdMS_TO_TICKS(10));

    uint32_t dt = millis() - t0;
    if (dt == 0) dt = 1;
    if (pktDwellHook) pktDwellHook(ch, dt);
    portENTER_CRITICAL(&pktMux);
    const uint32_t cnt = pktChCount[ch] - startCnt;
    uint32_t pps = (cnt * 1000UL) / dt;
    if (pps > 65535UL) pps = 65535UL;
    pktChPps[ch] = (pktChPps[ch] == 0) ? (uint16_t)pps : (uint16_t)(((uint32_t)pktChPps[ch] * 3UL + pps) / 4UL);
    portEXIT_CRITICAL(&pktMux);

    if (!lock) ch = (ch >= (pktCh14 ? 14 : 13)) ? 1 : ch + 1;
  }
  pktHopTask = nullptr;
  vTaskDelete(nullptr);
}

// ---------------------------------------------------------------- start / stop
void stopChannelPacketMonitor() {
  if (!pktMonRunning) return;
  pktHopStop = true;
  for (int i = 0; i < 100 && pktHopTask != nullptr; i++) vTaskDelay(pdMS_TO_TICKS(10));   // up to 1 s
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(nullptr);
  if (pktCountryValid && !pktKeepLink) esp_wifi_set_country(&pktCountryOrig);
  pktMonRunning = false;
  if (pktSessionHook) pktSessionHook(false);

  if (pktKeepLink) {                              // the link was never dropped
    pktKeepLink = false;
    pktMonMessage = "monitor stopped";
    return;
  }
  WiFi.setAutoReconnect(true);
  if (cfgSSID.length()) {
    wifiRetryAt = millis() + 600;                 // pollWifi() reconnects to the saved network
    pktMonMessage = "monitor stopped, reconnecting";
  } else {
    pktMonMessage = "monitor stopped";
  }
}

bool startChannelPacketMonitor() {
  if (pktMonRunning) return true;
  if (wxFetchBusy) { pktMonMessage = "wait for weather request to finish"; return false; }
  if (wifiScanState == WSCAN_RUNNING || wifiScanFinalizePending || wifiScanTaskHandle != nullptr) {
    pktMonMessage = "finish the Wi-Fi scan first";
    return false;
  }
  if (aiBusy) {
    pktMonMessage = "wait for the AI reply first";
    return false;
  }

  if (bleActive()) bleShutdown();                 // BLE shares the radio: close the BLE app's stack first

  if (pktKeepLinkReq && WiFi.status() == WL_CONNECTED) {
    // Live screen is open: stay linked and sniff the AP's channel only, so the stream does not drop.
    pktCountryValid = false;
    pktCurCh = WiFi.channel();
    wifi_promiscuous_filter_t kf;
    kf.filter_mask = WIFI_PROMIS_FILTER_MASK_ALL;
    esp_wifi_set_promiscuous_filter(&kf);
    esp_wifi_set_promiscuous(false);
    if (esp_wifi_set_promiscuous_rx_cb(&channelPacketRxCallback) != ESP_OK ||
        esp_wifi_set_promiscuous(true) != ESP_OK) {
      esp_wifi_set_promiscuous_rx_cb(nullptr);
      pktMonMessage = "monitor could not start";
      return false;
    }
    pktKeepLink = true;
    packetMonitorReset();
    pktMonRunning = true;
    pktSessionStart = millis();
    pktMonMessage = "linked: sniffing the AP channel only";
    pktLastSampleAt = millis();
    if (pktSessionHook) pktSessionHook(true);
    return true;
  }

  // The radio has one channel at a time: drop the link so it can hop freely.
  wifiConnecting = false;
  wifiRetryAt = 0;
  wifiOK = false;
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  nxDelay(80);

  pktCountryValid = (esp_wifi_get_country(&pktCountryOrig) == ESP_OK);
  wifi_country_t c;
  memset(&c, 0, sizeof(c));
  if (pktCh14) { c.cc[0] = 'J'; c.cc[1] = 'P'; c.nchan = 14; }
  else         { c.cc[0] = 'C'; c.cc[1] = 'N'; c.nchan = 13; }
  c.cc[2] = 0;
  c.schan = 1;
  c.max_tx_power = 20;
  c.policy = WIFI_COUNTRY_POLICY_MANUAL;
  esp_wifi_set_country(&c);

  const int startCh = (pktLockCh >= 1 && pktLockCh <= (pktCh14 ? 14 : 13)) ? (int)pktLockCh : 1;
  if (esp_wifi_set_channel((uint8_t)startCh, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    pktMonMessage = "cannot tune the radio";
    if (pktCountryValid) esp_wifi_set_country(&pktCountryOrig);
    WiFi.setAutoReconnect(true);
    if (cfgSSID.length()) wifiRetryAt = millis() + 1000;
    return false;
  }
  pktCurCh = startCh;

  wifi_promiscuous_filter_t flt;
  flt.filter_mask = WIFI_PROMIS_FILTER_MASK_ALL;
  esp_wifi_set_promiscuous_filter(&flt);
  esp_wifi_set_promiscuous(false);
  if (esp_wifi_set_promiscuous_rx_cb(&channelPacketRxCallback) != ESP_OK ||
      esp_wifi_set_promiscuous(true) != ESP_OK) {
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    pktMonMessage = "monitor could not start";
    if (pktCountryValid) esp_wifi_set_country(&pktCountryOrig);
    WiFi.setAutoReconnect(true);
    if (cfgSSID.length()) wifiRetryAt = millis() + 1000;
    return false;
  }

  pktHopStop = false;
  if (xTaskCreate(pktHopWorker, "nexusHop", 3072, nullptr, 2, (TaskHandle_t*)&pktHopTask) != pdPASS) {
    pktHopTask = nullptr;
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(nullptr);
    if (pktCountryValid) esp_wifi_set_country(&pktCountryOrig);
    pktMonMessage = "could not start the hop task";
    WiFi.setAutoReconnect(true);
    if (cfgSSID.length()) wifiRetryAt = millis() + 1000;
    return false;
  }

  packetMonitorReset();
  pktMonRunning = true;
  pktSessionStart = millis();
  pktMonMessage = pktLockCh ? "locked on one channel" : "hopping, Wi-Fi link dropped";
  pktLastSampleAt = millis();
  if (pktSessionHook) pktSessionHook(true);
  return true;
}

// once a second: rate history; a few times a second: repaint the PKT tab when it is on screen
void packetMonitorTick() {
  if (!pktMonRunning) return;
  const uint32_t now = millis();
  if (now - pktLastSampleAt >= 1000) {
    pktLastSampleAt = now;
    uint32_t total, mgmt, data, ctrl, misc;
    packetCountersSnapshot(total, mgmt, data, ctrl, misc);
    const uint32_t rate = total - pktLastTotalForRate;
    pktLastTotalForRate = total;
    pktRateNow = rate;
    pktRateHist[pktRateHead] = (rate > 65535U) ? 65535U : (uint16_t)rate;
    pktRateHead = (pktRateHead + 1) % PKT_RATE_N;
    if (pktRateCount < PKT_RATE_N) pktRateCount++;
  }
  if (screen == SCR_WIFI && wifiTab == 5 && now - pktLastUiAt >= 300) {
    pktLastUiAt = now;
    drawWifiPacketMonitor();                 // drawn into the frame buffer, loop() presents it
  }
}

// ---------------------------------------------------------------- drawing
static void pktFmt(uint32_t v, char* out, int n) {
  if (v < 10000UL)        snprintf(out, n, "%lu", (unsigned long)v);
  else if (v < 1000000UL) snprintf(out, n, "%lu.%luk", (unsigned long)(v / 1000), (unsigned long)((v % 1000) / 100));
  else                    snprintf(out, n, "%lu.%lum", (unsigned long)(v / 1000000UL), (unsigned long)((v % 1000000UL) / 100000UL));
}

// geometry of the channel bars, shared by the drawing and the touch code
static void pktSpecGeom(int& sx0, int& sy, int& colW, int& nch, int& specH) {
  nch   = pktCh14 ? 14 : 13;
  colW  = (SW - 12) / nch;
  sx0   = (SW - colW * nch) / 2;
  sy    = WIFI_LIST_TOP + 12;
  specH = (SH < 280) ? 36 : 84;
}

// the live feed under the counters: top y and number of rows (shared by drawing and touch)
static void pktLogGeom(int& top, int& rows) {
  int sx0, sy, colW, nch, specH;
  pktSpecGeom(sx0, sy, colW, nch, specH);
  top = sy + specH + 14 + 11;
  rows = ((SH - 64) - top) / 10;
  if (rows < 1) rows = 1;
  if (rows > PKT_FEED_WIN) rows = PKT_FEED_WIN;
}

// how many frames back the top of the view is (0 = live). Keeps the view still while it is paused.
static int pktViewOff(int rows) {
  uint32_t seq; int cnt;
  portENTER_CRITICAL(&pktMux);
  seq = pktFeedSeq; cnt = pktFeedCount;
  portEXIT_CRITICAL(&pktMux);
  int off = 0;
  if (pktPaused) {
    off = (int)(seq - 1 - pktAnchor);
    const int mx = max(0, cnt - rows);
    if (off < 0) off = 0;
    if (off > mx) { off = mx; pktAnchor = seq - 1 - (uint32_t)off; }       // the oldest frames were overwritten
    if (off <= 0) { off = 0; pktPaused = false; }
  }
  return off;
}

void drawWifiPacketMonitor() {
  clearWifiBody();
  int logTop, logRows;
  pktLogGeom(logTop, logRows);
  const int viewOff = pktViewOff(logRows);
  PktSnap s;
  pktSnapshot(s, viewOff, logRows);
  const bool compact = (SH < 280);
  const uint32_t now = millis();
  char b[72], n1[16], n2[16], n3[16];
  int y = WIFI_LIST_TOP;

  // --- status row: channel + mode on the left, pkt/s and a sparkline on the right
  if (pktMonRunning) snprintf(b, sizeof(b), "CH %02d  %s", s.curCh, pktLockCh ? "LOCK" : "HOP");
  else               snprintf(b, sizeof(b), "IDLE  %s", pktLockCh ? "(lock set)" : "");
  pwText(b, 6, y, C_FG, 1, true);

  const int sparkW = compact ? 52 : 72;
  const int sparkX = SW - 6 - sparkW;
  snprintf(b, sizeof(b), "%lu/s", (unsigned long)pktRateNow);
  pwText(b, sparkX - 6 - pwTextW(b, 1), y, C_FG, 1, true);
  {
    uint32_t mx = 1;
    const int cnt = (pktRateCount < sparkW) ? pktRateCount : sparkW;
    for (int k = 0; k < cnt; k++) {
      const uint16_t v = pktRateHist[(pktRateHead - 1 - k + PKT_RATE_N * 2) % PKT_RATE_N];
      if (v > mx) mx = v;
    }
    tft.drawFastHLine(sparkX, y + 9, sparkW, C_LINE);
    for (int k = 0; k < cnt; k++) {
      const uint16_t v = pktRateHist[(pktRateHead - 1 - k + PKT_RATE_N * 2) % PKT_RATE_N];
      const int h = (int)((uint32_t)v * 8UL / mx);
      if (h > 0) tft.drawFastVLine(sparkX + sparkW - 1 - k, y + 9 - h, h, C_ACC);
    }
  }

  // --- channel bars (log scale so a quiet channel is still visible next to a busy one)
  int sx0, sy, colW, nch, specH;
  pktSpecGeom(sx0, sy, colW, nch, specH);
  uint32_t mx = 1;
  for (int c = 1; c <= nch; c++) if (s.chPps[c] > mx) mx = s.chPps[c];
  const float lmx = logf((float)mx + 1.0f);
  tft.drawFastHLine(sx0, sy + specH, colW * nch, C_ACC);
  for (int c = 1; c <= nch; c++) {
    const int bx = sx0 + (c - 1) * colW;
    const bool cur  = pktMonRunning && (c == s.curCh);
    const bool lock = (pktLockCh == c);
    const float target = (lmx > 0.01f) ? (logf((float)s.chPps[c] + 1.0f) / lmx * (float)(specH - 3)) : 0.0f;
    // Attack quickly, decay slowly: responsive peaks without flicker between channel hops.
    float& visual = pktBarVisual[c];
    const float delta = target - visual;
    if (delta > 0.0f) visual += (delta > 7.0f) ? 7.0f : delta;
    else if (delta < 0.0f) visual -= ((-delta) > 2.0f) ? 2.0f : -delta;
    int h = (int)(visual + 0.5f);
    h = constrain(h, 0, specH - 3);
    // Absolute per-channel packet-rate bands. Keep the current/locked channel outlined,
    // but let traffic intensity determine the fill colour.
    const uint16_t heat = (s.chPps[c] >= 180) ? 0xF800 : ((s.chPps[c] >= 45) ? 0xFFE0 : 0x07E0);
    const uint16_t fill = themeMono ? ((cur || lock) ? C_ACC : C_FG) : heat;
    if (h > 0) tft.fillRect(bx + 2, sy + specH - h, colW - 4, h, fill);
    if (cur || lock) tft.drawRect(bx + 1, sy, colW - 2, specH, C_ACC);
    snprintf(b, sizeof(b), "%d", c);
    tft.setFont(&lgfx::fonts::Font0);
    const int tw = tft.textWidth(b);
    const int ly = sy + specH + 3;
    if (cur) {
      tft.fillRect(bx + 1, ly - 1, colW - 2, 10, C_ACC);
      tft.setTextColor(C_BG, C_ACC);
    } else {
      tft.setTextColor(C_DIM, C_BG);
    }
    tft.drawString(b, bx + (colW - tw) / 2, ly);
  }
  y = sy + specH + 14;

  // --- counters
  pktFmt(s.mgmt, n1, sizeof(n1)); pktFmt(s.data, n2, sizeof(n2)); pktFmt(s.ctrl, n3, sizeof(n3));
  snprintf(b, sizeof(b), "M %s  D %s  C %s", n1, n2, n3);
  pwText(b, 6, y, C_FG, 1, false);
  char n4[16], n5[16], n6[16];
  pktFmt(s.beacon, n4, sizeof(n4)); pktFmt(s.probe, n5, sizeof(n5)); pktFmt(s.deauth, n6, sizeof(n6));
  snprintf(b, sizeof(b), "BCN %s PRB %s DEA %s", n4, n5, n6);
  pwText(b, SW - 6 - pwTextW(b, 1), y, C_FG, 1, s.deauth > 0);
  y += 11;
  tft.drawFastHLine(6, y - 2, SW - 12, C_LINE);

  // --- live feed (newest first, scrollable) or the idle hint
  const int feedBot = SH - 64;
  const int rowH = 10;
  const int rows = logRows;
  if (!pktMonRunning && s.feedCount == 0) {
    tft.setFont(&lgfx::fonts::Font0);
    int hy = y + 4;
    centerText("START drops the Wi-Fi link and hops", SW / 2, hy, C_DIM, C_BG);
    centerText(pktCh14 ? "channels 1-14. STOP reconnects." : "channels 1-13. STOP reconnects.", SW / 2, hy + 12, C_DIM, C_BG);
    centerText("2.4 GHz only (this chip has no 5 GHz)", SW / 2, hy + 24, C_DIM, C_BG);
    if (!compact) centerText("tap a channel bar to lock the radio on it", SW / 2, hy + 40, C_DIM, C_BG);
  } else {
    for (int r = 0; r < rows && r < s.winN; r++) {
      const PktFrame& f = s.feed[r];
      uint32_t age = (now - f.ms) / 1000UL;
      if (age > 99) age = 99;
      snprintf(b, sizeof(b), "%2lus %02d %4d %s %s", (unsigned long)age, (int)f.ch, (int)f.rssi, pktKindName(f.kind), f.info);
      const bool hot = (f.kind == PK_DEAUTH);
      const int ry = y + r * rowH;
      if (hot) tft.fillRect(4, ry - 1, SW - 8, rowH, C_ACC);
      pwText(b, 6, ry, hot ? C_BG : C_FG, 1, false);
    }
    // scroll bar on the right edge + the "new frames" tag while the view is held back
    if (s.feedCount > rows) {
      const int barH = rows * rowH;
      const int th = max(6, barH * rows / s.feedCount);
      const int ty = y + (barH - th) * viewOff / max(1, s.feedCount - rows);
      tft.fillRect(SW - 4, y, 2, barH, C_LINE);
      tft.fillRect(SW - 4, ty, 2, th, C_ACC);
    }
    if (viewOff > 0) {
      snprintf(b, sizeof(b), " v %d new - tap for live ", viewOff);
      const int tw = pwTextW(b, 1);
      tft.fillRect(SW - 8 - tw, feedBot - 11, tw, 10, C_ACC);
      pwText(b, SW - 8 - tw, feedBot - 10, C_BG, 1, false);
    }
  }

  // --- buttons
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
  char dw[12], rg[8];
  snprintf(dw, sizeof(dw), "%ums", (unsigned)PKT_DWELL_MS[pktDwellIdx]);
  snprintf(rg, sizeof(rg), pktCh14 ? "1-14" : "1-13");
  wifiButton(4, by, bw, pktMonRunning ? "STOP" : "START", pktMonRunning);
  wifiButton(4 + (bw + gap) * 1, by, bw, dw, false);
  wifiButton(4 + (bw + gap) * 2, by, bw, rg, false);
  wifiButton(4 + (bw + gap) * 3, by, bw, "RESET", false);

  if (pktMonMessage.length()) {
    tft.setFont(&lgfx::fonts::Font0);
    String msg = pktMonMessage;
    while (msg.length() > 1 && tft.textWidth(msg.c_str()) > SW - 12) msg.remove(msg.length() - 1);
    centerText(msg, SW / 2, by - 7, C_DIM, C_BG);
  }
}

// ---------------------------------------------------------------- touch (called by onTap for tab 5)
// drag in the log area (called by the main loop): finger up = older frames, down = newer. Scrolled = paused.
static int pktDragY0 = 0, pktDragOff0 = 0;
bool pktLogHit(int x, int y) {
  int top, rows;
  pktLogGeom(top, rows);
  return pktMonRunning || pktFeedCount > 0 ? (y >= top - 2 && y < top + rows * 10 && x >= 0 && x < SW) : false;
}
void pktLogDragBegin(int y) {
  int top, rows;
  pktLogGeom(top, rows);
  pktDragY0 = y;
  pktDragOff0 = pktViewOff(rows);
}
void pktLogDragMove(int y) {
  int top, rows;
  pktLogGeom(top, rows);
  uint32_t seq; int cnt;
  portENTER_CRITICAL(&pktMux);
  seq = pktFeedSeq; cnt = pktFeedCount;
  portEXIT_CRITICAL(&pktMux);
  int off = pktDragOff0 + (pktDragY0 - y) / 10;
  off = constrain(off, 0, max(0, cnt - rows));
  if (off == 0) pktPaused = false;
  else { pktPaused = true; pktAnchor = seq - 1 - (uint32_t)off; }
  drawWifiPacketMonitor();
}

// keyboard / D-pad scroll: d > 0 = older frames, d < 0 = newer
void pktLogStep(int d) {
  int top, rows;
  pktLogGeom(top, rows);
  uint32_t seq; int cnt;
  portENTER_CRITICAL(&pktMux);
  seq = pktFeedSeq; cnt = pktFeedCount;
  portEXIT_CRITICAL(&pktMux);
  int off = constrain(pktViewOff(rows) + d, 0, max(0, cnt - rows));
  if (off == 0) pktPaused = false;
  else { pktPaused = true; pktAnchor = seq - 1 - (uint32_t)off; }
  drawWifiPacketMonitor();
}

bool pktTap(int x, int y) {
  {
    int top, rows;
    pktLogGeom(top, rows);
    if (pktPaused && y >= top - 2 && y < top + rows * 10) { pktPaused = false; return true; }     // tap the log = back to live
  }
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
  if (y >= by && y < by + 24) {
    const int b = (x - 4) / (bw + gap);
    if (b == 0) {
      if (pktMonRunning) stopChannelPacketMonitor();
      else startChannelPacketMonitor();
    } else if (b == 1) {
      pktDwellIdx = (pktDwellIdx + 1) % 3;
      pktSaveSettings();
      pktMonMessage = "dwell per channel changed";
    } else if (b == 2) {
      pktCh14 = !pktCh14;
      if (!pktCh14 && pktLockCh > 13) pktLockCh = 0;
      pktSaveSettings();
      if (pktMonRunning) {                       // the country setting changes: restart the session
        stopChannelPacketMonitor();
        startChannelPacketMonitor();
      } else {
        pktMonMessage = pktCh14 ? "channel 14 on (JP country)" : "channels 1-13";
      }
    } else if (b == 3) {
      packetMonitorReset();
    }
    return true;
  }
  int sx0, sy, colW, nch, specH;
  pktSpecGeom(sx0, sy, colW, nch, specH);
  if (y >= sy && y < sy + specH + 14 && x >= sx0 && x < sx0 + colW * nch) {
    const int c = (x - sx0) / colW + 1;
    if (pktLockCh == c) { pktLockCh = 0; pktMonMessage = "hopping again"; }
    else                { pktLockCh = c; pktMonMessage = String("locked on channel ") + c; }
    pktSaveSettings();
    return true;
  }
  return false;
}
