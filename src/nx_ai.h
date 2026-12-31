// ============================================================================
// nx_ai.h  -  NEXUS-S3 local AI ("brain")           100% on-device, no cloud, no API key
//
//   This is not a language model (an ESP32-S3 cannot hold one). It is a small expert system with
//   memory and learning, which is what actually works on this chip:
//
//   1. Language   : keyword + typo tolerant intent matching, a short conversation state
//                   (confirmations), and a personality (Chatty / Calm / Quiet).
//   2. Analysis   : reads the live access-point table (from sniffing and from background scans)
//                   and works out crowding, the quietest channel, open networks, evil-twin hints,
//                   strongest signal, client counts, and compares them with what is normal for
//                   this time of day.
//   3. Memory     : an event log kept in NVS (Wi-Fi connections, sniff sessions, alerts, Bluetooth
//                   looks) so you can ask "last wifi?", "what happened?", "last alert?".
//   4. Learning   : running averages per time of day (night/morning/afternoon/evening) for the
//                   number of APs, packet rate and Bluetooth devices -> "busier than usual".
//   5. Mood brain : the Pwnagotchi face reacts to the surroundings: crowded or empty air, open
//                   networks, anomalies, friends, Bluetooth crowds, weather, weak signal, boredom,
//                   night time, low RAM / hot chip.
//   6. Ambient    : a short background Wi-Fi scan every few minutes on the home screen (the link
//                   stays up), so the brain always knows what is around, even without sniffing.
//
//   Privacy: the Wi-Fi password is only ever shown on the device screen after you confirm, is never
//   written to the chat log or SD card, and is wiped from the chat after 15 s. No remote BLE
//   command interface is exposed. Client MAC addresses are never stored anywhere.
//
// #included by Nexus-S3.ino after nx_ble.h.
// ============================================================================
#pragma once

// ---------------------------------------------------------------- state
static Preferences aiPrefs;
static int  aiPersona = 0;                       // 0 Chatty, 1 Calm, 2 Quiet
static bool aiNightSleep = true;
static bool aiLearn = true;
static const char* const AI_PERSONA[3] = {"Chatty", "Calm", "Quiet"};

enum { H_NONE, H_WIFI, H_SNIFF, H_ALERT, H_BLE, H_LEVEL };
struct __attribute__((packed)) HistRec { uint32_t up; uint32_t epoch; uint8_t type; uint8_t pad; int16_t a, b; char text[24]; };
static const int HIST_N = 40;
static HistRec  histRing[HIST_N];
static uint8_t  histHead = 0, histCount = 0;
static bool     histDirty = false;
static uint32_t histSavedAt = 0;

struct AiBase { float mean, var; uint16_t n; };
enum { M_AP, M_PPS, M_BLE, M_N };
static AiBase   aiBase[M_N][4];
static bool     aiBaseDirty = false;
static uint32_t aiBaseSavedAt = 0;

struct AiEnv {
  int   n, open, legacy, hidden, twins, strongRssi, strongCh, bestCh, curCh;
  char  strongName[20];
  float load[16], bestLoad, curLoad, worstLoad;
  int   worstCh;
};
static AiEnv    aiEnvC;
static uint32_t aiEnvAt = 0;
NX_PSRAM_ARRAY(NxAP, aiTmp, NX_AP_MAX);

// conversation state
static int      aiPend = 0;                      // 0 none, 1 reveal password, 2 forget memory
static uint32_t aiPendUntil = 0;
static bool     aiSecretFlag = false;
static size_t   aiSecretIdx = 0;
static uint32_t aiSecretWipeAt = 0;
static uint32_t aiMemArm = 0;

// requests handled by the tick (they must not run while the AI is "thinking")
static int      aiSniffReq = 0;                  // seconds
static uint32_t aiSniffUntil = 0;
static bool     aiSniffFromChat = false;
static bool     aiScanReq = false, aiScanFromChat = false;

// ambient scan
static bool     aiScanRunning = false;
static uint32_t aiScanT = 0, aiScanDoneAt = 0, aiScanNextAt = 0;
static int      aiScanLastN = 0;

// bluetooth memory (the BLE stack only lives while the BLE app is open)
static uint32_t aiBleAt = 0;
static int      aiBleN = 0, aiBleTrk = 0;

// tick bookkeeping
static bool     aiWifiWas = false;
static uint32_t aiLastNxAlertMs = 0, aiLastBleAlertMs = 0;
static uint32_t aiNewApAt = 0;
static uint32_t aiNewApCount = 0;
static uint32_t aiMoodUntil = 0;
static uint32_t aiBleGlanceNext = 0;

// what the chat knows about you and the talk
static char     aiUserName[14] = "";                    // told with "my name is ...", kept in NVS, never sent anywhere
static uint8_t  aiIdNow = 255, aiLastId = 0;            // intent of the current / last answer
static uint32_t aiLastAt = 0;
static int      aiHint = -1;                            // NxMood the next reply should show on the character (-1 = by intent)
static uint8_t  aiRudeCount = 0;
const char* nxAiUserName() { return aiUserName; }

// ---------------------------------------------------------------- persistence
static void histSave() {
  aiPrefs.putBytes("hist", histRing, sizeof(histRing));
  aiPrefs.putUChar("hh", histHead);
  aiPrefs.putUChar("hc", histCount);
  histDirty = false;
  histSavedAt = millis();
}

static void aiBaseSave() {
  aiPrefs.putBytes("base", aiBase, sizeof(aiBase));
  aiBaseDirty = false;
  aiBaseSavedAt = millis();
}

static void histAdd(uint8_t type, const char* text, int a, int b) {
  HistRec& r = histRing[histHead];
  r.up = nxUpTotal();
  r.epoch = timeIsSet() ? (uint32_t)time(nullptr) : 0;
  r.type = type;
  r.pad = 0;
  r.a = (int16_t)a;
  r.b = (int16_t)b;
  snprintf(r.text, sizeof(r.text), "%s", text ? text : "");
  histHead = (uint8_t)((histHead + 1) % HIST_N);
  if (histCount < HIST_N) histCount++;
  histDirty = true;
}

// n-th most recent record of a type (0 = newest, type H_NONE = any type)
static const HistRec* histNth(uint8_t type, int n) {
  for (int i = 0; i < histCount; i++) {
    const HistRec& r = histRing[(histHead - 1 - i + HIST_N * 2) % HIST_N];
    if (type != H_NONE && r.type != type) continue;
    if (n-- == 0) return &r;
  }
  return nullptr;
}

static String aiAgo(uint32_t upThen) {
  const uint32_t now = nxUpTotal();
  const uint32_t d = (now > upThen) ? (now - upThen) : 0;
  if (d < 90)     return String((unsigned long)d) + " s";
  if (d < 5400)   return String((unsigned long)(d / 60)) + " min";
  if (d < 172800) return String((unsigned long)(d / 3600)) + " h";
  return String((unsigned long)(d / 86400)) + " d";
}

// ---------------------------------------------------------------- learning (time-of-day baselines)
static const char* const AI_BLOCK[4] = {"night", "morning", "afternoon", "evening"};

static int aiBlock() {
  if (!timeIsSet()) return 1;
  const int h = localNow().tm_hour;
  return h < 6 ? 0 : (h < 12 ? 1 : (h < 18 ? 2 : 3));
}

static void baseUpdate(int m, float x) {
  if (!aiLearn) return;
  AiBase& b = aiBase[m][aiBlock()];
  if (b.n == 0) { b.mean = x; b.var = 0; b.n = 1; }
  else {
    const float a = (b.n < 30) ? 1.0f / (float)(b.n + 1) : 0.05f;
    const float d = x - b.mean;
    b.mean += a * d;
    b.var = (1.0f - a) * (b.var + a * d * d);
    if (b.n < 65535) b.n++;
  }
  aiBaseDirty = true;
}

// the AP-count baseline gets one sample per 20 minutes at most, so it remembers hours/days, not just the last scan
static uint32_t aiBaseApAt = 0;
static void baseUpdateAp(int aps) {
  const uint32_t now = millis();
  if (aiBaseApAt && now - aiBaseApAt < 1200000UL) return;
  aiBaseApAt = now;
  baseUpdate(M_AP, (float)aps);
}

static bool baseZ(int m, float x, float* z) {
  const AiBase& b = aiBase[m][aiBlock()];
  if (b.n < 5) return false;
  float sd = sqrtf(b.var);
  const float floorSd = fmaxf(1.0f, 0.15f * b.mean);
  if (sd < floorSd) sd = floorSd;
  *z = (x - b.mean) / sd;
  return true;
}

// ---------------------------------------------------------------- environment analysis
static void aiEnvCompute(AiEnv& e) {
  memset(&e, 0, sizeof(e));
  e.strongRssi = -127;
  e.bestCh = 1;
  int cnt = 0;
  portENTER_CRITICAL(&nxMux);
  for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used) aiTmp[cnt++] = nxAP[i];
  portEXIT_CRITICAL(&nxMux);
  const uint32_t now = millis();
  static const float W[5] = {1.0f, 0.8f, 0.5f, 0.25f, 0.1f};
  for (int i = 0; i < cnt; i++) {
    const NxAP& a = aiTmp[i];
    if (now - a.last > 600000UL) continue;                     // older than 10 minutes: not "around" any more
    e.n++;
    if (a.sec == SEC_OPEN) e.open++;
    else if (a.sec == SEC_WEP || a.sec == SEC_WPA) e.legacy++;
    if (strcmp(a.ssid, "<hidden>") == 0) e.hidden++;
    if (a.twin) e.twins++;
    if (a.rssi > e.strongRssi) {
      e.strongRssi = a.rssi;
      e.strongCh = a.ch;
      snprintf(e.strongName, sizeof(e.strongName), "%.19s", a.ssid[0] ? a.ssid : "<hidden>");
    }
    float w = ((float)a.rssi + 100.0f) / 10.0f;
    if (w < 0.5f) w = 0.5f;
    if (w > 8.0f) w = 8.0f;
    const int ch = a.ch;
    if (ch < 1 || ch > 14) continue;
    for (int c = 1; c <= 13; c++) {
      const int d = abs(c - ch);
      if (d <= 4) e.load[c] += w * W[d];
    }
  }
  float minL = 1e9f, maxL = -1.0f;
  for (int c = 1; c <= 13; c++) {
    if (e.load[c] < minL) { minL = e.load[c]; e.bestCh = c; }
    if (e.load[c] > maxL) { maxL = e.load[c]; e.worstCh = c; }
  }
  static const int PREF[3] = {1, 6, 11};                       // the three non-overlapping channels
  for (int k = 0; k < 3; k++) {
    if (e.load[PREF[k]] <= minL * 1.15f + 0.3f && e.load[PREF[k]] < e.load[e.bestCh] + 0.31f) { e.bestCh = PREF[k]; break; }
  }
  e.bestLoad = e.load[e.bestCh];
  e.worstLoad = maxL < 0 ? 0 : maxL;
  if (WiFi.status() == WL_CONNECTED) {
    e.curCh = WiFi.channel();
    if (e.curCh >= 1 && e.curCh <= 13) e.curLoad = e.load[e.curCh];
  }
}

static const AiEnv& aiEnv() {
  const uint32_t now = millis();
  if (aiEnvAt == 0 || now - aiEnvAt > 3000) { aiEnvCompute(aiEnvC); aiEnvAt = now; }
  return aiEnvC;
}

static const char* aiCrowd(int n) { return n <= 3 ? "quiet" : (n <= 9 ? "normal" : (n <= 19 ? "busy" : "crowded")); }

static const char* aiFaceName(FaceId f) {
  switch (f) {
    case FACE_HAPPY: return "happy";
    case FACE_EXCITED: return "excited";
    case FACE_SAD: return "sad";
    case FACE_BORED: return "bored";
    case FACE_INTENSE: return "intense";
    case FACE_COOL: return "cool";
    case FACE_SLEEP: return "sleepy";
    case FACE_SMART: return "thoughtful";
    case FACE_DEMOTIVATED: return "tired";
    case FACE_LOOK_R: case FACE_LOOK_L: return "curious";
    default: return "awake";
  }
}

// ---------------------------------------------------------------- ambient scan (connection stays up)
static int aiSecFromEnc(int enc) {
  switch (enc) {
    case 0: return SEC_OPEN;
    case 1: return SEC_WEP;
    case 2: return SEC_WPA;
    case 6: case 7: return SEC_WPA3;
    default: return SEC_WPA2;
  }
}

static bool aiScanAllowed() {
  return !aiScanRunning && !pktMonRunning && !aiBusy && !wxFetchBusy && !nxPeersOn &&
         WiFi.getMode() != WIFI_MODE_NULL && !wifiConnecting && wifiScanState != WSCAN_RUNNING &&
         !wifiScanFinalizePending && wifiScanTaskHandle == nullptr && !bleActive();
}

static void aiScanStart() {
  if (!aiScanAllowed()) return;
  WiFi.scanDelete();
  const int r = WiFi.scanNetworks(true, true, false, 110);
  if (r == WIFI_SCAN_RUNNING) { aiScanRunning = true; aiScanT = millis(); }
  else WiFi.scanDelete();
}

void nxAiAmbientAbort() {                                     // called when another part of the sketch wants the scanner
  if (!aiScanRunning) return;
  esp_wifi_scan_stop();
  WiFi.scanDelete();
  aiScanRunning = false;
  aiScanNextAt = millis() + 60000UL;
}

static void aiScanPoll() {
  if (!aiScanRunning) return;
  if (screen != SCR_HOME && screen != SCR_CHAT) { nxAiAmbientAbort(); return; }
  const int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    if (millis() - aiScanT > 15000UL) nxAiAmbientAbort();
    return;
  }
  aiScanRunning = false;
  if (n >= 0) {
    for (int i = 0; i < n; i++) {
      String ss = WiFi.SSID(i);
      const uint8_t* b = WiFi.BSSID(i);
      if (b) nxIngestAP(b, ss.c_str(), WiFi.channel(i), WiFi.RSSI(i), (uint8_t)aiSecFromEnc((int)WiFi.encryptionType(i)));
    }
    aiScanLastN = n;
    aiScanDoneAt = millis();
    aiEnvAt = 0;
    baseUpdateAp(n);
    if (aiScanFromChat) {
      aiScanFromChat = false;
      const AiEnv& e = aiEnv();
      String m = String(e.n) + " networks around (" + aiCrowd(e.n) + "). Quietest channel: " + e.bestCh + ".";
      if (e.open) m += " " + String(e.open) + " open.";
      pushAi(m);
      if (screen == SCR_CHAT) redraw();
    }
  }
  WiFi.scanDelete();
  aiScanNextAt = millis() + nxScanGapMs();                     // Light: 3 min, Normal: 90 s
}

// ---------------------------------------------------------------- hooks called from the other modules
void aiOnSniffEnd(int aps, int clients, int deauth, uint32_t secs, uint32_t avgPps) {
  char t[24];
  snprintf(t, sizeof(t), "%d APs %d cli", aps, clients);
  histAdd(H_SNIFF, t, aps, clients);
  baseUpdateAp(aps);
  if (secs > 5) baseUpdate(M_PPS, (float)avgPps);
  histSave();
  aiEnvAt = 0;
  if (aiSniffFromChat) {
    aiSniffFromChat = false;
    aiSniffUntil = 0;
    String m = "Sniff done in " + String((unsigned long)secs) + " s: " + String(aps) + " APs, " + String(clients) + " clients counted";
    if (deauth > 0) m += ", " + String(deauth) + " deauth frames";
    m += ". Wi-Fi is coming back.";
    pushAi(m);
    if (screen == SCR_CHAT) redraw();
  }
}

void aiOnBleLeave(int devices, int trackers) {
  aiBleAt = millis();
  aiBleN = devices;
  aiBleTrk = trackers;
  if (devices > 0) {
    char t[24];
    snprintf(t, sizeof(t), "%d devices %d trk", devices, trackers);
    histAdd(H_BLE, t, devices, trackers);
    baseUpdate(M_BLE, (float)devices);
  }
}

// ---------------------------------------------------------------- settings accessors (Settings screen)
int  nxAiPersona() { return aiPersona; }
const char* nxAiPersonaName() { return AI_PERSONA[aiPersona]; }
void nxAiPersonaNext() { aiPersona = (aiPersona + 1) % 3; aiPrefs.putUChar("per", (uint8_t)aiPersona); }
void nxAiSetPersona(uint8_t p) { aiPersona = p % 3; aiPrefs.putUChar("per", (uint8_t)aiPersona); }
bool nxAiNight() { return aiNightSleep; }
void nxAiNightToggle() { aiNightSleep = !aiNightSleep; aiPrefs.putBool("night", aiNightSleep); }
void nxAiSetNight(bool on) { aiNightSleep = on; aiPrefs.putBool("night", aiNightSleep); }
bool nxAiLearnOn() { return aiLearn; }
void nxAiLearnToggle() { aiLearn = !aiLearn; aiPrefs.putBool("learn", aiLearn); }
void nxAiSetLearn(bool on) { aiLearn = on; aiPrefs.putBool("learn", aiLearn); }
int  nxAiMemCount() { return histCount; }

String nxAiMemText() {
  if (aiMemArm && millis() - aiMemArm < 4000) return String("tap again");
  return String(histCount) + " events";
}

bool nxAiMemClear() {                                          // two taps within 4 s wipe memory and learning
  const uint32_t now = millis();
  if (aiMemArm && now - aiMemArm < 4000) {
    memset(histRing, 0, sizeof(histRing));
    histHead = histCount = 0;
    memset(aiBase, 0, sizeof(aiBase));
    histSave();
    aiBaseSave();
    aiUserName[0] = 0;
    aiPrefs.remove("uname");
    aiMemArm = 0;
    return true;
  }
  aiMemArm = now;
  return false;
}

bool nxAiReplyWasSecret() { return aiSecretFlag; }
void nxAiMarkSecret(size_t idx) { aiSecretIdx = idx; aiSecretWipeAt = millis() + 15000UL; }

// ---------------------------------------------------------------- language: tokens and intents
static int aiTok(const String& q, char tok[][16], int maxN) {
  int nt = 0, len = 0;
  for (unsigned i = 0; i <= q.length() && nt < maxN; i++) {
    const char c = (i < q.length()) ? q[i] : ' ';
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { if (len < 15) tok[nt][len++] = c; }
    else if (c >= 'A' && c <= 'Z') { if (len < 15) tok[nt][len++] = (char)(c + 32); }
    else if (len > 0) { tok[nt][len] = 0; nt++; len = 0; }
  }
  return nt;
}

static bool aiEdit1(const char* a, int la, const char* b, int lb) {      // edit distance <= 1
  int i = 0, j = 0, diff = 0;
  while (i < la && j < lb) {
    if (a[i] == b[j]) { i++; j++; continue; }
    if (++diff > 1) return false;
    if (la == lb) { i++; j++; } else if (la > lb) i++; else j++;
  }
  diff += (la - i) + (lb - j);
  return diff <= 1;
}

static bool aiTokMatch(const char* tok, const char* kw, int kl) {
  const int tl = (int)strlen(tok);
  if (tl == kl && strncmp(tok, kw, (size_t)kl) == 0) return true;
  if (tl >= 4 && kl >= 4) {
    if (tl < kl && strncmp(tok, kw, (size_t)tl) == 0) return true;                       // a typed prefix
    if (kl >= 5 && abs(tl - kl) <= 1 && aiEdit1(tok, tl, kw, kl)) return true;           // one typo
  }
  return false;
}

enum AiId : uint8_t {
  I_NONE, I_PASS, I_WIFILAST, I_CHANNEL, I_STRONG, I_SEC, I_CLIENTS, I_BLE, I_ENV, I_MOOD, I_STATUS, I_DETECT,
  I_TIME, I_UPTIME, I_WEATHER, I_SYS, I_SNIFF, I_SCANNOW, I_RECALL, I_FORGET, I_WIFINOW, I_HELP, I_WHO,
  I_ABOUTAI, I_GREET, I_THANKS, I_JOKE, I_BYE
};
struct AiIntent { uint8_t id; const char* kw; };
// a keyword ending in '*' is a strong signal (3 points), the others count 1 point
static const AiIntent AI_TABLE[] = {
  {I_PASS,     "password* passcode* pass* secret reveal wifi key"},
  {I_STRONG,   "strongest* closest* nearest* loudest* top"},
  {I_CHANNEL,  "channel* channels* congestion* congested* interference* overlap free quiet best"},
  {I_WIFILAST, "last* previous* earlier* recent before history joined connected wifi network ssid"},
  {I_SEC,      "security* deauth* twin* evil* attack* alerts* alert* threat* danger safe secure risk open"},
  {I_CLIENTS,  "clients* client* stations* users people devices connected"},
  {I_BLE,      "bluetooth* ble* tracker* trackers* airtag* beacon beacons"},
  {I_ENV,      "analyze* analysis* surroundings* around* environment* aps* nearby air crowd crowded networks wifis many count signals look"},
  {I_MOOD,     "mood* feeling* face* feel emotion happy sad bored excited sleepy angry why"},
  {I_DETECT,   "detector* detectors* drone* drones* spoof* spoofing* spoofed* spam* arp* mitm*"},
  {I_STATUS,   "status* report* summary* overview* doing going update"},
  {I_TIME,     "time* date* clock* hour today"},
  {I_UPTIME,   "uptime* running boots awake long"},
  {I_WEATHER,  "weather* forecast* outside rain humidity"},
  {I_SYS,      "memory* ram* heap* cpu* chip* temp temperature board storage"},
  {I_SNIFF,    "sniff* sniffing* monitor* capture listen packets packet hop"},
  {I_SCANNOW,  "scan* rescan* refresh"},
  {I_RECALL,   "remember* recall* happened* events log yesterday"},
  {I_FORGET,   "forget* wipe* erase reset clear"},
  {I_WIFINOW,  "wifi network internet connection router online signal"},
  {I_HELP,     "help* commands* command menu options what can do"},
  {I_WHO,      "who* name* yourself nexus called creator"},
  {I_ABOUTAI,  "cloud* chatgpt* gpt* claude* gemini* openai* llm* model brain"},
  {I_GREET,    "hi* hello* hey* yo hola salam sup morning evening"},
  {I_THANKS,   "thanks* thank* thx* ty great awesome nice good"},
  {I_JOKE,     "joke* funny* laugh* fun sing story"},
  {I_BYE,      "bye* goodbye* later cya"}
};

static int aiScoreIntent(const char* kws, char tok[][16], int nt) {
  int score = 0;
  for (int t = 0; t < nt; t++) {
    const char* p = kws;
    int best = 0;
    while (*p) {
      while (*p == ' ') p++;
      const char* s = p;
      while (*p && *p != ' ') p++;
      int len = (int)(p - s);
      if (len <= 0) break;
      int pts = 1;
      if (s[len - 1] == '*') { pts = 3; len--; }
      if (len > 0 && aiTokMatch(tok[t], s, len) && pts > best) best = pts;
    }
    score += best;
  }
  return score;
}

static bool aiAnyTok(char tok[][16], int nt, const char* words) {
  for (int t = 0; t < nt; t++) {
    const char* p = words;
    while (*p) {
      while (*p == ' ') p++;
      const char* s = p;
      while (*p && *p != ' ') p++;
      const int len = (int)(p - s);
      if (len > 0 && (int)strlen(tok[t]) == len && strncmp(tok[t], s, (size_t)len) == 0) return true;
    }
  }
  return false;
}

static const char* aiPick(const char* const* arr, int n) { return arr[esp_random() % (uint32_t)n]; }

// ---------------------------------------------------------------- answers
static String aiWifiNow() {
  if (WiFi.status() == WL_CONNECTED) {
    const int r = WiFi.RSSI();
    const char* q = r >= -55 ? "excellent" : (r >= -67 ? "good" : (r >= -75 ? "fair" : "weak"));
    return String("Connected to ") + cfgSSID + " on channel " + WiFi.channel() + ", " + r + " dBm (" + q + ").";
  }
  if (wifiConnecting) return String("Connecting to ") + cfgSSID + "...";
  if (pktMonRunning) return String("Wi-Fi is paused while I sniff. It returns when I stop.");
  if (cfgSSID.length()) return String("Offline. Saved network: ") + cfgSSID + ".";
  return String("Offline and no network saved. Open the WIFI app to add one.");
}

static String aiWifiLast() {
  const HistRec* a = histNth(H_WIFI, 0);
  if (!a) {
    if (cfgSSID.length()) return String("No connection history yet. The saved network is ") + cfgSSID + ".";
    return String("No Wi-Fi history yet and no network saved.");
  }
  String r = String("Last Wi-Fi: ") + a->text + ", ch " + a->a + ", " + a->b + " dBm, " + aiAgo(a->up) + " ago.";
  const HistRec* b = histNth(H_WIFI, 1);
  if (b && strcmp(b->text, a->text) != 0) r += String(" Before that: ") + b->text + " (" + aiAgo(b->up) + " ago).";
  return r;
}

static String aiPass(bool remote) {
  if (remote) return String("For safety I only show Wi-Fi passwords on the device screen.");
  if (!cfgSSID.length()) return String("No Wi-Fi is saved on this device.");
  String r = String("Saved network: ") + cfgSSID + ". ";
  if (!cfgPass.length()) return r + "It has no password stored (open network?).";
  aiPend = 1;
  aiPendUntil = millis() + 20000UL;
  return r + "Say yes within 20 s and I will show its password here. It is never logged or sent anywhere.";
}

static String aiEnvAnswer() {
  const AiEnv& e = aiEnv();
  if (e.n == 0) {
    aiScanReq = true;
    aiScanFromChat = true;
    return String("I have not looked around yet. Scanning now, I will tell you what I find.");
  }
  String r = String(e.n) + " networks around (" + aiCrowd(e.n) + ")";
  if (e.open) r += ", " + String(e.open) + " open";
  if (e.hidden) r += ", " + String(e.hidden) + " hidden";
  r += String(". Strongest: ") + e.strongName + " " + e.strongRssi + " dBm ch" + e.strongCh + ".";
  r += String(" Quietest channel: ") + e.bestCh + ".";
  float z;
  if (baseZ(M_AP, (float)e.n, &z)) {
    if (z > 1.5f)       r += String(" That is busier than usual for the ") + AI_BLOCK[aiBlock()] + ".";
    else if (z < -1.5f) r += String(" That is quieter than usual for the ") + AI_BLOCK[aiBlock()] + ".";
    else                r += " That is normal for this time of day.";
  }
  if (e.twins) r += " Careful: " + String(e.twins) + " evil-twin hint(s).";
  return r;
}

static String aiChannelAnswer() {
  const AiEnv& e = aiEnv();
  if (e.n == 0) {
    aiScanReq = true;
    aiScanFromChat = true;
    return String("No channel data yet. Scanning now, ask me again in a moment.");
  }
  String r = String("Channel ") + e.bestCh + " looks quietest (load " + String(e.bestLoad, 1) + "). Busiest is ch " + e.worstCh +
             " (" + String(e.worstLoad, 1) + ").";
  if (e.curCh >= 1) {
    r += String(" You are on ch ") + e.curCh + " (load " + String(e.curLoad, 1) + ").";
    if (e.curLoad > e.bestLoad * 1.5f + 1.0f && e.curCh != e.bestCh) r += String(" Moving your router to ch ") + e.bestCh + " should cut interference.";
  }
  return r;
}

static String aiSecAnswer() {
  const AiEnv& e = aiEnv();
  String r = String("Threat check: ") + e.open + " open, " + e.legacy + " old WEP/WPA, " + e.twins + " evil-twin hints. Deauth frames seen: " +
             (unsigned long)nxDeauthTotal + ".";
  NxAlert a0;
  portENTER_CRITICAL(&nxMux);
  a0 = nxAlerts[0];
  portEXIT_CRITICAL(&nxMux);
  if (a0.ms) r += String(" Last alert: ") + a0.msg + " (" + String((unsigned long)((millis() - a0.ms) / 60000UL)) + " min ago).";
  else r += " No alerts so far.";
  if (e.n == 0) r += " (No scan data yet, say scan.)";
  return r;
}

static String aiClientsAnswer() {
  int best = -1, bestN = 0;
  portENTER_CRITICAL(&nxMux);
  for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used && nxAP[i].clients > bestN) { bestN = nxAP[i].clients; best = i; }
  char nm[20];
  nm[0] = 0;
  if (best >= 0) snprintf(nm, sizeof(nm), "%.19s", nxAP[best].ssid);
  const uint32_t seen = nxClientsSeen;
  portEXIT_CRITICAL(&nxMux);
  if (seen == 0) return String("No client data yet. Say sniff and I will count devices per network (hashed, never stored).");
  return String("I counted ") + (unsigned long)seen + " devices this session. Busiest network: " + nm + " with " + bestN + ".";
}

static String aiStrongAnswer() {
  const AiEnv& e = aiEnv();
  if (e.n == 0) { aiScanReq = true; aiScanFromChat = true; return String("No data yet. Scanning now."); }
  return String("Strongest network: ") + e.strongName + ", " + e.strongRssi + " dBm on ch " + e.strongCh + ".";
}

static String aiBleAnswer() {
  if (bleActive()) {
    int trk = 0;
    portENTER_CRITICAL(&bleMux);
    for (int i = 0; i < BLE_MAX; i++) if (bleDev[i].used && bleDev[i].cls == BC_TRACKER) trk++;
    portEXIT_CRITICAL(&bleMux);
    return String("Bluetooth right now: ") + bleCount + " devices, " + trk + " tracker-like.";
  }
  if (aiBleAt == 0) return String("I have not scanned Bluetooth yet. Open the BLE app and I will remember what it saw.");
  return String("Last Bluetooth look: ") + aiBleN + " devices, " + aiBleTrk + " tracker-like, " + String((unsigned long)((millis() - aiBleAt) / 60000UL)) + " min ago.";
}

static String aiMoodAnswer() {
  FaceId f;
  char msg[48];
  pwMood(&f, msg, sizeof(msg));
  String r = String("I feel ") + aiFaceName(f) + ". ";
  const AiEnv& e = aiEnv();
  portENTER_CRITICAL(&nxMux);
  const bool ev = (int32_t)(nxEventUntil - millis()) > 0;
  portEXIT_CRITICAL(&nxMux);
  if (ev) r += "Something just happened around me.";
  else if (pktMonRunning) r += String("I am sniffing, ") + nxApUsed + " networks so far.";
  else if (!wifiOK) r += "There is no Wi-Fi link, which makes me lonely.";
  else if (e.n >= 20) r += String("The air is crowded (") + e.n + " networks).";
  else if (e.n > 0 && e.n <= 2) r += "Almost nobody is around.";
  else if (e.open > 0) r += String(e.open) + " open networks make me watchful.";
  else r += "Nothing special: all systems normal.";
  return r;
}

static String aiStatusAnswer() {
  FaceId f;
  char msg[48];
  pwMood(&f, msg, sizeof(msg));
  const AiEnv& e = aiEnv();
  return (WiFi.status() == WL_CONNECTED ? String("Wi-Fi ") + cfgSSID : String("Wi-Fi off")) + ". " + e.n +
         " networks around. Mood: " + aiFaceName(f) + ". RAM " + (unsigned long)(ESP.getFreeHeap() / 1024UL) + "K.";
}

static String aiTimeAnswer() {
  if (!timeIsSet()) return String("The clock is not synced yet. Connect to Wi-Fi first.");
  const struct tm t = localNow();
  char b[40];
  snprintf(b, sizeof(b), "It is %02d:%02d on %02d/%02d.", t.tm_hour, t.tm_min, t.tm_mday, t.tm_mon + 1);
  return String(b);
}

static String aiUptimeAnswer() {
  const uint32_t s = millis() / 1000UL, tot = nxUpTotal();
  return String("Up ") + (unsigned long)(s / 3600) + " h " + (unsigned long)((s / 60) % 60) + " min this boot, " + (unsigned long)(tot / 3600) + " h in total.";
}

static String aiWeatherAnswer() {
  if (!wxHas) return String("No weather data yet. Choose a city in the Weather app.");
  return String("Outside it is ") + (int)lroundf(wxTemp) + " C with " + wxHum + "% humidity.";
}

static String aiSysAnswer() {
  return String("Free RAM ") + (unsigned long)(ESP.getFreeHeap() / 1024UL) + "K, PSRAM " + (unsigned long)(ESP.getFreePsram() / 1048576UL) + "M, chip " +
         (int)temperatureRead() + " C. SD card " + (sdOK ? "ok" : "missing") + ".";
}

static String aiRecallAnswer() {
  if (histCount == 0) return String("My memory is empty so far. Connect, sniff or open the BLE app and I will remember.");
  String r = "Recently: ";
  for (int i = 0; i < 4; i++) {
    const HistRec* h = histNth(H_NONE, i);
    if (!h) break;
    if (i) r += "; ";
    if (h->type == H_WIFI)       r += String("joined ") + h->text;
    else if (h->type == H_SNIFF) r += String("sniff ") + h->text;
    else if (h->type == H_ALERT) r += String("alert ") + h->text;
    else if (h->type == H_BLE)   r += String("BLE ") + h->text;
    else                         r += String("level ") + h->a;
    r += String(" (") + aiAgo(h->up) + ")";
  }
  return r + ".";
}

static String aiSniffAnswer(char tok[][16], int nt) {
  if (aiAnyTok(tok, nt, "stop end halt cancel off")) {
    if (!pktMonRunning) return String("I am not sniffing right now.");
    stopChannelPacketMonitor();
    aiSniffUntil = 0;
    return String("Stopped. Wi-Fi is reconnecting.");
  }
  if (pktMonRunning) return String("Already sniffing: ") + nxApUsed + " networks so far.";
  aiSniffReq = 45;
  aiSniffFromChat = true;
  return String("Okay, sniffing for 45 s. Wi-Fi drops now and comes back by itself. I will report when done.");
}

static String aiHelp() {
  return String("Ask me: status, analyze, best channel, last wifi, wifi password, alerts, clients, bluetooth, level, why is your face sad, "
                "what happened, weather, scan, sniff. I run fully on this chip.");
}

static String aiSmallTalk(int id) {
  static const char* const GREET[4] = {"Hello! Ask me about the air around us.", "Hi! I am listening to the airwaves.", "Hey! Want a status report?", "Hello, friend!"};
  static const char* const THANKS[3] = {"Anytime!", "Happy to help.", "That is what I am here for."};
  static const char* const JOKES[5] = {
    "Why did the router go to therapy? Too many unresolved connections.",
    "I would tell you a UDP joke, but you might not get it.",
    "There are 10 kinds of devices: those that sniff binary and those that do not.",
    "My Wi-Fi password is a secret. So is my sense of humor.",
    "Why was the packet sad? It lost its header."};
  static const char* const BYE[3] = {"Bye! I will keep watching the air.", "See you!", "Goodbye. I will be here."};
  switch (id) {
    case I_GREET:  return (aiUserName[0] ? String("Hello, ") + aiUserName + "! " : String("")) + String(aiPick(GREET, 4)) + (aiPersona == 0 && timeIsSet() ? String(" It is ") + AI_BLOCK[aiBlock()] + "." : String(""));
    case I_THANKS: return String(aiPick(THANKS, 3));
    case I_JOKE:   return String(aiPick(JOKES, 5));
    case I_BYE:    return String(aiPick(BYE, 3));
    case I_WHO:    return String("I am NEXUS, a tiny pocket creature. I live on this ESP32-S3, listen to Wi-Fi and Bluetooth, and remember things.");
    case I_ABOUTAI: return String("No cloud, no account, no API key. I am a small on-device brain: language rules, memory and learning. Fast and private.");
    default: return String("");
  }
}

static String aiFallback() {
  static const char* const F[3] = {"I did not get that. Try: status, analyze, best channel, last wifi or help.",
                                   "Hmm, not sure what you mean. Type help to see what I can do.",
                                   "I only know my own world: Wi-Fi, Bluetooth, my memory and my mood. Try help."};
  String r = String(aiPick(F, 3));
  if (aiUserName[0] && (esp_random() % 3) == 0) r = String("Sorry ") + aiUserName + ", I did not get that. Type help to see what I know.";
  return r;
}

// ---------------------------------------------------------------- dispatcher
uint32_t nxAiThinkMs(const String& q) {
  uint32_t l = q.length();
  if (l > 40) l = 40;
  return 250UL + l * 10UL + (esp_random() % 200UL);
}

// the name after "my name is" / "call me" / "i am" / "im" (nullptr when there is none)
static const char* aiNameFrom(char tok[][16], int nt) {
  static const char* const NOT = " tired sleepy sad bored lonely happy fine good ok okay great sure here back new not just so very hungry angry sick stressed upset exhausted excited ";
  for (int i = 0; i < nt; i++) {
    int j = -1;
    if (!strcmp(tok[i], "name") && i + 2 < nt && !strcmp(tok[i + 1], "is")) j = i + 2;
    else if (!strcmp(tok[i], "call") && i + 2 < nt && !strcmp(tok[i + 1], "me")) j = i + 2;
    else if (!strcmp(tok[i], "im")) j = i + 1;
    else if (!strcmp(tok[i], "i") && i + 2 < nt && !strcmp(tok[i + 1], "am")) j = i + 2;
    if (j < 0 || j >= nt) continue;
    const int L = (int)strlen(tok[j]);
    if (L < 2 || L > 12) continue;
    bool alpha = true;
    for (int k = 0; k < L; k++) if (tok[j][k] < 'a' || tok[j][k] > 'z') alpha = false;
    if (!alpha) continue;
    char key[20];
    snprintf(key, sizeof(key), " %s ", tok[j]);
    if (strstr(NOT, key)) continue;
    return tok[j];
  }
  return nullptr;
}

// a follow-up like "more" or "why" goes one step deeper than the last answer
static uint8_t aiFollowUp(uint8_t last) {
  switch (last) {
    case I_ENV: return I_CHANNEL;
    case I_CHANNEL: return I_STRONG;
    case I_STRONG: return I_CLIENTS;
    case I_SEC: return I_CLIENTS;
    case I_CLIENTS: return I_BLE;
    case I_BLE: return I_ENV;
    case I_STATUS: return I_ENV;
    case I_WIFILAST: return I_WIFINOW;
    case I_WIFINOW: return I_CHANNEL;
    default: return last;
  }
}

// small talk about you and about the creature: feelings, praise, rudeness, your name. true = answered in `out`
static bool aiPersonal(char tok[][16], int nt, String& out) {
  const bool me = aiAnyTok(tok, nt, "i im ive feel feeling am");
  const bool you = aiAnyTok(tok, nt, "you u your ur nexus");
  if (const char* nm = aiNameFrom(tok, nt)) {
    snprintf(aiUserName, sizeof(aiUserName), "%s", nm);
    aiUserName[0] = (char)toupper((unsigned char)aiUserName[0]);
    aiPrefs.putString("uname", aiUserName);
    aiHint = NXM_HAPPY;
    out = String("Nice to meet you, ") + aiUserName + "! I will remember your name (only on this chip).";
    return true;
  }
  if ((aiAnyTok(tok, nt, "who") && aiAnyTok(tok, nt, "am") && aiAnyTok(tok, nt, "i")) || (aiAnyTok(tok, nt, "my") && aiAnyTok(tok, nt, "name"))) {
    aiHint = aiUserName[0] ? NXM_LOVE : NXM_SURPRISED;
    out = aiUserName[0] ? String("You are ") + aiUserName + ". I do not forget friends." : String("I do not know your name yet. Say: my name is ... and I will remember it.");
    return true;
  }
  if (aiAnyTok(tok, nt, "stupid dumb useless hate idiot ugly annoying suck sucks worthless trash shut")) {
    static const char* const R[4] = {"Ouch. That hurt my feelings.", "I am doing my best, you know.", "Rude! ...but I forgive you.", "Hey! Be nice to the little guy."};
    aiHint = (++aiRudeCount % 3 == 0) ? NXM_ANGRY : NXM_SAD;
    out = String(aiPick(R, 4));
    return true;
  }
  if (aiAnyTok(tok, nt, "love") && you) {
    aiHint = NXM_LOVE;
    out = String("I love you too. In a binary kind of way: 1.");
    return true;
  }
  if (aiAnyTok(tok, nt, "smart cute clever amazing beautiful genius adorable") && (you || nt <= 3)) {
    static const char* const R[3] = {"Aww, you are making me blush.", "Thank you! You are not bad yourself.", "I will remember that. Seriously."};
    aiHint = NXM_LOVE;
    out = String(aiPick(R, 3));
    return true;
  }
  if (me && !you) {
    if (aiAnyTok(tok, nt, "tired sleepy exhausted sleepless")) {
      static const char* const R[3] = {"You sound tired. Rest a bit, I will keep watch.", "Long day? I will guard the air while you rest.", "Sleep is good. I will wake you if something happens."};
      aiHint = NXM_SLEEP; out = String(aiPick(R, 3)); return true;
    }
    if (aiAnyTok(tok, nt, "sad lonely depressed upset stressed anxious down")) {
      static const char* const R[3] = {"I am here. Want to hear a joke?", "That sounds rough. I am listening.", "You are not alone. I am right here on your desk."};
      aiHint = NXM_LOVE; out = String(aiPick(R, 3)); return true;
    }
    if (aiAnyTok(tok, nt, "bored boring")) {
      static const char* const R[3] = {"Bored? Ask me to analyze the air or tell a joke.", "Let us do something: try scan, or sniff.", "Tap me a few times. I react."};
      aiHint = NXM_ACTIVE; out = String(aiPick(R, 3)); return true;
    }
    if (aiAnyTok(tok, nt, "happy excited great fine good")) {
      static const char* const R[3] = {"Glad to hear it!", "Nice! That makes me happy too.", "Good. Let us keep it that way."};
      aiHint = NXM_HAPPY; out = String(aiPick(R, 3)); return true;
    }
  }
  return false;
}

// the face that goes with an answer (shown on the home screen for a few seconds)
static int aiMoodForId(uint8_t id) {
  switch (id) {
    case I_GREET: case I_WHO: case I_STATUS: case I_JOKE: case I_HELP: return NXM_HAPPY;
    case I_DETECT: return detAlarm() ? NXM_WARNING : NXM_COOL;
    case I_THANKS: return NXM_LOVE;
    case I_BYE: case I_ABOUTAI: case I_PASS: return NXM_COOL;
    case I_SEC: return aiEnv().twins > 0 ? NXM_WARNING : NXM_COOL;
    case I_ENV: { const int n = aiEnv().n; return n >= 20 ? NXM_DIZZY : (n <= 2 ? NXM_SAD : NXM_IDLE); }
    case I_CHANNEL: case I_CLIENTS: case I_BLE: case I_SNIFF: case I_SCANNOW: return NXM_ACTIVE;
    case I_STRONG: case I_FORGET: return NXM_SURPRISED;
    case I_NONE: return NXM_DIZZY;                       // did not understand
    default: return -1;
  }
}

static String aiAnswerCore(const String& q, bool remote) {
  aiSecretFlag = false;
  char tok[14][16];
  const int nt = aiTok(q, tok, 14);
  if (nt == 0) return String("Say something and I will try to help. Type help for ideas.");

  // answer to a question I asked a moment ago (password reveal, forget memory)
  if (aiPend && millis() < aiPendUntil) {
    const bool yes = aiAnyTok(tok, nt, "yes yeah yep ok okay sure confirm show reveal");
    const bool no = aiAnyTok(tok, nt, "no nope cancel stop nevermind");
    if (yes && !no) {
      const int p = aiPend;
      aiPend = 0;
      if (p == 1 && !remote) {
        aiSecretFlag = true;
        return String("Password for ") + cfgSSID + ": " + cfgPass + "   (hides in 15 s)";
      }
      if (p == 2) {
        memset(histRing, 0, sizeof(histRing));
        histHead = histCount = 0;
        memset(aiBase, 0, sizeof(aiBase));
        histSave();
        aiBaseSave();
        aiUserName[0] = 0;
        aiPrefs.remove("uname");
        return String("Done. I forgot everything I knew.");
      }
    } else if (no) {
      aiPend = 0;
      return String("Okay, cancelled.");
    }
    aiPend = 0;
  }

  // you, your feelings, your name, praise and rudeness
  { String personal; if (aiPersonal(tok, nt, personal)) { aiIdNow = 254; return personal; } }

  // "more", "why", "details": one step deeper than the last answer
  uint8_t forced = 0;
  if (nt <= 3 && aiLastId && millis() - aiLastAt < 90000UL && aiAnyTok(tok, nt, "more details detail again elaborate explain further else")) forced = aiFollowUp(aiLastId);

  // small talk that the keyword table would miss
  if (aiAnyTok(tok, nt, "how") && aiAnyTok(tok, nt, "are") && aiAnyTok(tok, nt, "you")) return aiStatusAnswer();

  int bestId = I_NONE, bestScore = 0;
  for (unsigned i = 0; i < sizeof(AI_TABLE) / sizeof(AI_TABLE[0]); i++) {
    const int s = aiScoreIntent(AI_TABLE[i].kw, tok, nt);
    if (s > bestScore) { bestScore = s; bestId = AI_TABLE[i].id; }
  }
  // "last wifi and its password" and similar: a password word always wins
  if (aiAnyTok(tok, nt, "password passcode")) bestId = I_PASS;
  if (bestScore < 1) bestId = I_NONE;
  if (forced) bestId = forced;
  aiIdNow = (uint8_t)bestId;
  if (bestId != I_NONE) { aiLastId = (uint8_t)bestId; aiLastAt = millis(); }

  switch (bestId) {
    case I_PASS:     return aiPass(remote);
    case I_WIFILAST: return aiWifiLast();
    case I_WIFINOW:  return aiWifiNow();
    case I_CHANNEL:  return aiChannelAnswer();
    case I_STRONG:   return aiStrongAnswer();
    case I_SEC:      return aiSecAnswer();
    case I_CLIENTS:  return aiClientsAnswer();
    case I_BLE:      return aiBleAnswer();
    case I_ENV:      return aiEnvAnswer();
    case I_MOOD:     return aiMoodAnswer();
    case I_STATUS:   return aiStatusAnswer();
    case I_DETECT:   return detSummary();
    case I_TIME:     return aiTimeAnswer();
    case I_UPTIME:   return aiUptimeAnswer();
    case I_WEATHER:  return aiWeatherAnswer();
    case I_SYS:      return aiSysAnswer();
    case I_SNIFF:    return aiSniffAnswer(tok, nt);
    case I_SCANNOW:
      if (pktMonRunning) return String("I am sniffing already, so I see everything. Stop it first if you want a plain scan.");
      aiScanReq = true;
      aiScanFromChat = true;
      return String("Looking around... I will tell you what I find in a few seconds.");
    case I_RECALL:   return aiRecallAnswer();
    case I_FORGET:
      aiPend = 2;
      aiPendUntil = millis() + 20000UL;
      return String("That wipes my memory and everything I learned. Say yes within 20 s to confirm.");
    case I_HELP:     return aiHelp();
    case I_GREET: case I_THANKS: case I_JOKE: case I_BYE: case I_WHO: case I_ABOUTAI:
      return aiSmallTalk(bestId);
    default:         return aiFallback();
  }
}

String nxAiAnswer(const String& q, bool remote) {
  aiHint = -1;
  aiIdNow = 255;
  String r = aiAnswerCore(q, remote);
  if (!remote && !aiSecretFlag) {                                   // the character shows how the answer feels
    const int m = (aiHint >= 0) ? aiHint : (aiIdNow == 255 || aiIdNow == 254 ? -1 : aiMoodForId(aiIdNow));
    if (m >= 0) { nxChatMood = (NxMood)m; nxChatMoodUntil = millis() + 9000UL; }
  }
  return r;
}

// ---------------------------------------------------------------- mood brain (called from nxMoodOverride)
static bool aiEnvNote(FaceId* face, char* msg, int n) {
  const AiEnv& e = aiEnv();
  float z = 0;
  const bool haveData = (e.n > 0);
  if (haveData && e.twins > 0)                                  { *face = FACE_INTENSE;  snprintf(msg, n, "%d evil-twin hint! Stay careful.", e.twins); return true; }
  if (haveData && baseZ(M_AP, (float)e.n, &z) && z > 1.5f)      { *face = FACE_EXCITED;  snprintf(msg, n, "Busier than usual for the %s!", AI_BLOCK[aiBlock()]); return true; }
  if (haveData && baseZ(M_AP, (float)e.n, &z) && z < -1.5f)     { *face = FACE_BORED;    snprintf(msg, n, "Quieter than usual for the %s.", AI_BLOCK[aiBlock()]); return true; }
  if (haveData && e.n >= 20)                                    { *face = FACE_EXCITED;  snprintf(msg, n, "So many networks here! (%d)", e.n); return true; }
  if (haveData && e.open > 0 && aiPersona == 0)                 { *face = FACE_SMART;    snprintf(msg, n, "%d open networks near me.", e.open); return true; }
  if (haveData && e.n <= 2 && aiScanDoneAt)                     { *face = FACE_SAD;      snprintf(msg, n, "Almost nobody around... (%d)", e.n); return true; }
  if (aiBleAt && millis() - aiBleAt < 1800000UL && aiBleN >= 15) { *face = ((millis() / 700) % 2) ? FACE_LOOK_R : FACE_LOOK_L; snprintf(msg, n, "So many Bluetooth devices!"); return true; }
  if (wxHas && wxTemp >= 33.0f)                                 { *face = FACE_SAD;      snprintf(msg, n, "Hot outside: %d C", (int)lroundf(wxTemp)); return true; }
  if (wxHas && wxTemp <= 3.0f)                                  { *face = FACE_DEMOTIVATED; snprintf(msg, n, "Brr, cold outside: %d C", (int)lroundf(wxTemp)); return true; }
  if (WiFi.status() == WL_CONNECTED && WiFi.RSSI() < -80)       { *face = FACE_SAD;      snprintf(msg, n, "Weak Wi-Fi signal (%d dBm)", (int)WiFi.RSSI()); return true; }
  if (aiNewApAt && millis() - aiNewApAt > 1800000UL)            { *face = FACE_BORED;    snprintf(msg, n, "Nothing new for a while..."); return true; }
  return false;
}

bool nxBrainMood(FaceId* face, char* msg, int n) {
  const uint32_t t = millis();
  // hardware worries first
  if (ESP.getFreeHeap() < 45000) { *face = FACE_DEMOTIVATED; snprintf(msg, n, "I am low on memory..."); return true; }
  const int tc = (int)temperatureRead();
  if (tc >= 75) { *face = FACE_SAD; snprintf(msg, n, "I am hot! (%d C)", tc); return true; }
  // a friend just arrived
  const int fr = nxFriendFresh();
  if (fr >= 0 && t - nxFriends[fr].last < 7000UL) {
    *face = FACE_HAPPY;
    snprintf(msg, n, "Hi %.11s!", nxFriends[fr].name);
    return true;
  }
  // night: sleep (unless something is going on)
  if (aiNightSleep && timeIsSet() && localNow().tm_hour < 6) {
    *face = ((t / 5000) % 2) ? FACE_SLEEP : FACE_SLEEP;
    snprintf(msg, n, "Zzz... (night mode)");
    return true;
  }
  // commentary on the surroundings, in a window that repeats (Chatty: 6 s every 20 s, Calm: 6 s every 45 s, Quiet: never)
  if (aiPersona < 2) {
    const uint32_t period = (aiPersona == 0) ? 20000UL : 45000UL;
    if (t % period < 6000UL && aiEnvNote(face, msg, n)) return true;
  }
  return false;
}

// ---------------------------------------------------------------- init + tick
void nxAiInit() {
  aiPrefs.begin("nxai", false);
  aiPersona = constrain((int)aiPrefs.getUChar("per", 0), 0, 2);
  aiNightSleep = aiPrefs.getBool("night", true);
  aiLearn = aiPrefs.getBool("learn", true);
  { String un = aiPrefs.getString("uname", ""); snprintf(aiUserName, sizeof(aiUserName), "%s", un.c_str()); }
  memset(histRing, 0, sizeof(histRing));
  memset(aiBase, 0, sizeof(aiBase));
  if (aiPrefs.getBytesLength("hist") == sizeof(histRing)) aiPrefs.getBytes("hist", histRing, sizeof(histRing));
  histHead = aiPrefs.getUChar("hh", 0) % HIST_N;
  histCount = aiPrefs.getUChar("hc", 0);
  if (histCount > HIST_N) histCount = 0;
  if (aiPrefs.getBytesLength("base") == sizeof(aiBase)) aiPrefs.getBytes("base", aiBase, sizeof(aiBase));
  aiScanNextAt = millis() + 25000UL;                            // first ambient look 25 s after boot
  aiNewApAt = millis();
  aiBleGlanceNext = millis() + 60000UL;                         // first glance a minute after boot
}

void nxAiTick() {
  static uint32_t t1s = 0;
  const uint32_t now = millis();

  aiScanPoll();
  bleGlanceTick();

  // requests made in the chat run after the AI is done "thinking"
  if (!aiBusy) {
    if (aiScanReq) {
      aiScanReq = false;
      if (aiScanAllowed()) aiScanStart();
      else if (aiScanFromChat) { aiScanFromChat = false; pushAi("I cannot scan right now (busy). Try again in a moment."); if (screen == SCR_CHAT) redraw(); }
    }
    if (aiSniffReq > 0) {
      const int secs = aiSniffReq;
      aiSniffReq = 0;
      if (startChannelPacketMonitor()) aiSniffUntil = now + (uint32_t)secs * 1000UL;
      else { aiSniffFromChat = false; pushAi(String("I could not start sniffing: ") + pktMonMessage); if (screen == SCR_CHAT) redraw(); }
    }
  }
  if (aiSniffUntil) {
    if (!pktMonRunning) aiSniffUntil = 0;
    else if ((int32_t)(now - aiSniffUntil) >= 0) { aiSniffUntil = 0; stopChannelPacketMonitor(); }
  }

  // wipe a revealed password from the chat
  if (aiSecretWipeAt && (int32_t)(now - aiSecretWipeAt) >= 0) {
    aiSecretWipeAt = 0;
    if (aiSecretIdx < chat.size() && !chat[aiSecretIdx].user && chat[aiSecretIdx].text.startsWith("Password for ")) chat[aiSecretIdx].text = "[password hidden]";
    if (screen == SCR_CHAT) redraw();
  }

  if (now - t1s >= 1000) {
    t1s = now;
    // Wi-Fi connections -> memory
    const bool up = (WiFi.status() == WL_CONNECTED);
    if (up && !aiWifiWas && cfgSSID.length()) {
      const HistRec* last = histNth(H_WIFI, 0);
      if (!last || strcmp(last->text, cfgSSID.c_str()) != 0 || nxUpTotal() - last->up > 600) histAdd(H_WIFI, cfgSSID.c_str(), WiFi.channel(), WiFi.RSSI());
    }
    aiWifiWas = up;
    // alerts -> memory
    NxAlert a0;
    portENTER_CRITICAL(&nxMux);
    a0 = nxAlerts[0];
    portEXIT_CRITICAL(&nxMux);
    if (a0.ms && a0.ms != aiLastNxAlertMs) { aiLastNxAlertMs = a0.ms; histAdd(H_ALERT, a0.msg, 0, 0); }
    portENTER_CRITICAL(&bleMux);
    const uint32_t bms = bleAlertCount ? bleAlerts[0].ms : 0;
    portEXIT_CRITICAL(&bleMux);
    if (bms && bms != aiLastBleAlertMs) { aiLastBleAlertMs = bms; histAdd(H_ALERT, "BLE tracker near", 0, 0); }
    // new APs: reset the boredom timer
    if (nxNewApSession != aiNewApCount) { aiNewApCount = nxNewApSession; aiNewApAt = now; }
    // background scan on the idle home screen
    if (!nxSystemSafeModeOn() && nxScanMode != 0 && now >= aiScanNextAt && screen == SCR_HOME && !homeMenuOpen && !touchPressed() && aiScanAllowed()) aiScanStart();
    // Normal mode: a short Bluetooth glance every 2 minutes, only on the idle home screen with enough RAM
    if (!nxSystemSafeModeOn() && nxScanMode == 2 && now >= aiBleGlanceNext && screen == SCR_HOME && !homeMenuOpen && !touchPressed() &&
        !aiBusy && !pktMonRunning && !wxFetchBusy && !nxPeersOn && !bleActive() && ESP.getFreeHeap() > 90000) {
      aiBleGlanceNext = now + 120000UL;
      bleGlanceStart();
    }
    // saves
    if (histDirty && now - histSavedAt > 120000UL) histSave();
    if (aiBaseDirty && now - aiBaseSavedAt > 600000UL) aiBaseSave();
  }
}
