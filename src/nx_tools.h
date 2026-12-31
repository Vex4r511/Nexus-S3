#pragma once
// WiFi > PING tab, and the Utilities app: timer, stopwatch, calculator, TOTP codes.
#include <ping/ping_sock.h>
#include "nx_logic.h"

// ============================================================ PING
static const int PING_N = 60;
static volatile int16_t pingMs[PING_N];             // -1 = lost
static volatile int      pingCount = 0;             // samples taken since start
static esp_ping_handle_t pingHandle = nullptr;
static uint8_t           pingTarget = 0;            // 0 router, 1 8.8.8.8, 2 1.1.1.1
static const char* const PING_NAME[3] = {"ROUTER", "8.8.8.8", "1.1.1.1"};

static void pingPush(int ms) { pingMs[pingCount % PING_N] = (int16_t)ms; pingCount = pingCount + 1; }
static void pingOk(esp_ping_handle_t h, void*) {
  uint32_t t = 0;
  esp_ping_get_profile(h, ESP_PING_PROF_TIMEGAP, &t, sizeof(t));
  pingPush((int)min(t, (uint32_t)9999));
}
static void pingLost(esp_ping_handle_t, void*) { pingPush(-1); }

static void pingStop() {
  if (!pingHandle) return;
  esp_ping_stop(pingHandle);
  esp_ping_delete_session(pingHandle);
  pingHandle = nullptr;
}
static void pingStart() {
  pingStop();
  pingCount = 0;
  const IPAddress ip = pingTarget == 0 ? WiFi.gatewayIP() : (pingTarget == 1 ? IPAddress(8, 8, 8, 8) : IPAddress(1, 1, 1, 1));
  esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
  ipaddr_aton(ip.toString().c_str(), &cfg.target_addr);
  cfg.count = ESP_PING_COUNT_INFINITE;
  cfg.interval_ms = 1000;
  cfg.timeout_ms = 900;
  esp_ping_callbacks_t cb = {};
  cb.on_ping_success = pingOk;
  cb.on_ping_timeout = pingLost;
  if (esp_ping_new_session(&cfg, &cb, &pingHandle) != ESP_OK) { pingHandle = nullptr; return; }
  esp_ping_start(pingHandle);
}

void pingTick() {                                   // runs only while the tab is open
  const bool want = screen == SCR_WIFI && wifiTab == 7 && wifiOK;
  if (!want) { pingStop(); return; }
  static uint32_t at = 0;
  static int shown = -1;
  if (!pingHandle) { if (millis() - at > 2000UL) { at = millis(); pingStart(); shown = -1; } return; }
  if (shown != pingCount && !screenIsOff()) { shown = pingCount; redraw(); }
}

void pingDraw() {
  tft.setFont(&lgfx::fonts::Font2);
  if (!wifiOK) { centerText("Join a Wi-Fi network first", SW / 2, SH / 2, C_DIM, C_BG); return; }
  const int have = min((int)pingCount, PING_N);
  int lo = 9999, hi = 0, ok = 0; long sum = 0;
  for (int i = 0; i < have; i++) {
    const int v = pingMs[i];
    if (v < 0) continue;
    ok++; sum += v; if (v < lo) lo = v; if (v > hi) hi = v;
  }
  const int last = have ? pingMs[(pingCount - 1) % PING_N] : -1;
  tft.setTextColor(C_FG, C_BG);
  tft.drawString((String("now ") + (last < 0 ? String("--") : String(last) + " ms") + "   loss " +
                  String(have ? (have - ok) * 100 / have : 0) + "%").c_str(), 8, 48);
  tft.setTextColor(C_DIM, C_BG);
  tft.drawString((String("min ") + (ok ? lo : 0) + "  avg " + (ok ? (int)(sum / ok) : 0) + "  max " + hi).c_str(), 8, 66);
  const int top = 86, h = SH - 52 - top, w = (SW - 16) / PING_N;
  const int scale = max(50, hi);
  tft.drawRect(6, top - 2, w * PING_N + 4, h + 4, C_LINE);
  for (int i = 0; i < have; i++) {
    const int idx = (pingCount - have + i) % PING_N;
    const int v = pingMs[idx];
    const int bh = v < 0 ? h : max(1, v * h / scale);
    tft.fillRect(8 + i * w, top + h - bh, max(1, w - 1), bh, v < 0 ? nxRedUi() : C_ACC);
  }
  const String label = String("TARGET: ") + PING_NAME[pingTarget];
  uiButton(6, SH - 44, SW - 12, 24, label.c_str(), false);
}

bool pingTap(int, int y) {
  if (!wifiOK || y < SH - 44 || y >= SH - 20) return false;
  pingTarget = (pingTarget + 1) % 3;
  pingStart();
  return true;
}

// ============================================================ TOTP vault
// Secrets live in internal flash (not on SD), AES-GCM encrypted with a key derived from
// the device password. No password = no TOTP. Removing the password deletes them.
struct TotpEntry { char name[16]; uint8_t len; uint8_t key[40]; };
struct TotpVault { uint8_t count; TotpEntry e[5]; };
static TotpVault totp = {};
static uint8_t   vaultKey[32];
static bool      vaultOpen = false;

static bool vaultCrypt(bool enc, const uint8_t* iv, const uint8_t* in, size_t inLen, uint8_t* out, size_t outCap) {
  psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&a, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&a, 256);
  psa_set_key_usage_flags(&a, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
  psa_set_key_algorithm(&a, PSA_ALG_GCM);
  psa_key_id_t id = 0;
  if (psa_import_key(&a, vaultKey, 32, &id) != PSA_SUCCESS) return false;
  size_t n = 0;
  const psa_status_t s = enc ? psa_aead_encrypt(id, PSA_ALG_GCM, iv, 12, nullptr, 0, in, inLen, out, outCap, &n)
                             : psa_aead_decrypt(id, PSA_ALG_GCM, iv, 12, nullptr, 0, in, inLen, out, outCap, &n);
  psa_destroy_key(id);
  return s == PSA_SUCCESS;
}

bool vaultSave() {
  if (!vaultOpen) return false;
  static uint8_t blob[12 + sizeof(TotpVault) + 16];
  esp_fill_random(blob, 12);
  if (!vaultCrypt(true, blob, (const uint8_t*)&totp, sizeof(totp), blob + 12, sizeof(blob) - 12)) return false;
  return prefs.putBytes("totp", blob, sizeof(blob)) == sizeof(blob);
}

// called with the password right after it was verified (or newly set)
void vaultUnlock(const String& pw, const uint8_t* salt) {
  uint8_t s2[16];
  for (int i = 0; i < 16; i++) s2[i] = salt[i] ^ 0x5A;       // never equals the stored password hash
  lockDigest(pw, s2, vaultKey);
  vaultOpen = true;
  static uint8_t blob[12 + sizeof(TotpVault) + 16];
  if (prefs.getBytesLength("totp") != sizeof(blob)) return;
  prefs.getBytes("totp", blob, sizeof(blob));
  TotpVault t;
  if (vaultCrypt(false, blob, blob + 12, sizeof(blob) - 12, (uint8_t*)&t, sizeof(t))) totp = t;
}

// new password: entries are already decrypted in RAM, store them under the new key
void vaultRekey(const String& pw, const uint8_t* salt) {
  uint8_t s2[16];
  for (int i = 0; i < 16; i++) s2[i] = salt[i] ^ 0x5A;
  lockDigest(pw, s2, vaultKey);
  vaultOpen = true;
  vaultSave();
}

void vaultRemove() { prefs.remove("totp"); memset(&totp, 0, sizeof(totp)); memset(vaultKey, 0, 32); vaultOpen = false; }

static bool totpSha1(const uint8_t* d, size_t n, uint8_t out[20]) {
  size_t got = 0;
  psa_crypto_init();
  return psa_hash_compute(PSA_ALG_SHA_1, d, n, out, 20, &got) == PSA_SUCCESS;
}

// ============================================================ Utilities app
static uint8_t  utilTab = 0;                        // 0 timer, 1 stopwatch, 2 calculator, 3 TOTP
static uint32_t tmSet = 60000, tmLeft = 60000, tmFrom = 0;
static bool     tmRun = false, tmDone = false;
static uint32_t swAcc = 0, swFrom = 0, swLap[4];
static bool     swRun = false;
static int      swLaps = 0;
static char     calcText[40] = "";
static bool     calcShown = false;
static int      totpSel = -1;
static String   totpNote;

static uint32_t tmNow() { if (!tmRun) return tmLeft; const uint32_t d = millis() - tmFrom; return d >= tmLeft ? 0 : tmLeft - d; }
static uint32_t swNow() { return swAcc + (swRun ? millis() - swFrom : 0); }

static String clockText(uint32_t ms, bool tenths) {
  char b[20];
  const unsigned long s = ms / 1000UL;
  if (tenths) snprintf(b, sizeof(b), "%02lu:%02lu.%lu", s / 60, s % 60, (unsigned long)((ms % 1000) / 100));
  else snprintf(b, sizeof(b), "%02lu:%02lu", (s + (ms % 1000 ? 1 : 0)) / 60, (s + (ms % 1000 ? 1 : 0)) % 60);
  return String(b);
}

static const char* const CALC_KEYS[5][4] = {{"C", "(", ")", "/"}, {"7", "8", "9", "*"}, {"4", "5", "6", "-"},
                                            {"1", "2", "3", "+"}, {"DEL", "0", ".", "="}};

static void bigText(const String& s, int y, uint16_t col) {
  tft.setFont(&lgfx::fonts::Font4);
  tft.setTextSize(2);
  centerText(s, SW / 2, y, col, C_BG);
  tft.setTextSize(1);
}

void drawUtil() {
  tft.fillScreen(C_BG);
  drawHeader("UTILITIES", "");
  static const char* const TABS[4] = {"TIMER", "STOPWATCH", "CALCULATOR", "TOTP CODES"};
  tabsDraw(TABS, 4, utilTab, 26);
  const int bw = (SW - 12) / 4;

  if (utilTab == 0) {
    bigText(clockText(tmNow(), false), 88, tmDone ? nxRedUi() : C_FG);
    static const char* const ADD[4] = {"+10s", "+1m", "+5m", "+10m"};
    for (int i = 0; i < 4; i++) uiButton(6 + i * bw, 130, bw - 3, 30, ADD[i], false);
    uiButton(6, 170, SW / 2 - 9, 34, tmRun ? "PAUSE" : "START", tmRun);
    uiButton(SW / 2 + 3, 170, SW / 2 - 9, 34, "RESET", false);
    tft.setFont(&lgfx::fonts::Font0);
    centerText(tmDone ? "Time is up!" : "keeps running when you leave", SW / 2, 222, C_DIM, C_BG);
  } else if (utilTab == 1) {
    bigText(clockText(swNow(), true), 80, C_FG);
    const int w3 = (SW - 12) / 3;
    uiButton(6, 114, w3 - 3, 32, swRun ? "PAUSE" : "START", swRun);
    uiButton(6 + w3, 114, w3 - 3, 32, "LAP", false);
    uiButton(6 + 2 * w3, 114, w3 - 3, 32, "RESET", false);
    tft.setFont(&lgfx::fonts::Font2);
    for (int i = 0; i < min(swLaps, 4); i++) {
      const int n = swLaps - i;
      centerText("lap " + String(n) + "   " + clockText(swLap[(n - 1) % 4], true), SW / 2, 160 + i * 19, C_DIM, C_BG);
    }
  } else if (utilTab == 2) {
    tft.drawRect(6, 50, SW - 12, 28, C_LINE);
    tft.setFont(&lgfx::fonts::Font4);
    centerText(calcText[0] ? String(calcText) : String("0"), SW / 2, 64, C_FG, C_BG);
    for (int r = 0; r < 5; r++)
      for (int c = 0; c < 4; c++) uiButton(6 + c * bw, 82 + r * 31, bw - 3, 29, CALC_KEYS[r][c], r == 4 && c == 3);
  } else {
    tft.setFont(&lgfx::fonts::Font2);
    if (!lockIsSet() || !vaultOpen) {
      centerText("Set a password first:", SW / 2, 100, C_FG, C_BG);
      centerText("Settings > Lock & screen", SW / 2, 122, C_DIM, C_BG);
      return;
    }
    const bool timeOk = timeIsSet();
    const uint64_t now = (uint64_t)time(nullptr);
    for (int i = 0; i < totp.count; i++) {
      const int y = 50 + i * 30;
      tft.drawRect(6, y, SW - 12, 28, i == totpSel ? C_ACC : C_LINE);
      tft.setFont(&lgfx::fonts::Font2);
      tft.setTextColor(C_FG, C_BG);
      tft.drawString(totp.e[i].name, 12, y + 6);
      uint32_t code = 0;
      char b[12] = "------";
      if (timeOk && totpCode(totpSha1, totp.e[i].key, totp.e[i].len, now, &code)) snprintf(b, sizeof(b), "%06lu", (unsigned long)code);
      tft.setFont(&lgfx::fonts::Font4);
      tft.setTextColor(C_ACC, C_BG);
      tft.drawString(b, SW - 110, y + 3);
    }
    tft.setFont(&lgfx::fonts::Font0);
    const String note = totpNote.length() ? totpNote : (!timeOk ? String("Clock not synced: connect Wi-Fi") :
                        (totp.count ? String("new codes in ") + String(30 - (int)(now % 30)) + " s" : String("No accounts yet")));
    centerText(note, SW / 2, 204, C_DIM, C_BG);
    uiButton(6, 214, SW / 2 - 9, 24, "ADD", false);
    uiButton(SW / 2 + 3, 214, SW / 2 - 9, 24, "DELETE SELECTED", false);
  }
}

// "name SECRET": first word is the name, the rest is the base32 secret
void totpAdd(const String& text) {
  const int sp = text.indexOf(' ');
  totpNote = "Type: name SECRET";
  if (!vaultOpen || sp < 1) return;
  if (totp.count >= 5) { totpNote = "Maximum is 5 accounts"; return; }
  TotpEntry e = {};
  snprintf(e.name, sizeof(e.name), "%s", text.substring(0, sp).c_str());
  const int n = base32Decode(text.c_str() + sp + 1, e.key, sizeof(e.key));
  if (n < 10) { totpNote = "Secret is not valid base32"; return; }
  e.len = (uint8_t)n;
  totp.e[totp.count++] = e;
  totpNote = vaultSave() ? "" : "Could not save";
}

static void calcPress(const char* k) {
  const size_t n = strlen(calcText);
  if (!strcmp(k, "C") || !strcmp(calcText, "error")) { calcText[0] = 0; if (!strcmp(k, "C")) return; }
  if (!strcmp(k, "DEL")) { const size_t m = strlen(calcText); if (m) calcText[m - 1] = 0; calcShown = false; return; }
  if (!strcmp(k, "=")) {
    double v;
    if (calcEval(calcText, &v)) snprintf(calcText, sizeof(calcText), "%.10g", v);
    else snprintf(calcText, sizeof(calcText), "error");
    calcShown = true;
    return;
  }
  if (calcShown && ((k[0] >= '0' && k[0] <= '9') || k[0] == '.' || k[0] == '(')) calcText[0] = 0;   // a new sum after "="
  calcShown = false;
  (void)n;
  const size_t len = strlen(calcText);
  if (len < 20) { calcText[len] = k[0]; calcText[len + 1] = 0; }
}

void utilTap(int x, int y) {
  const int bw = (SW - 12) / 4;
  if (y >= 24 && y < 48) { const int t = tabsHit(x, y); if (t >= 0) { utilTab = (uint8_t)t; totpNote = ""; } }
  else if (utilTab == 0) {
    if (y >= 130 && y < 160) {
      static const uint32_t ADD[4] = {10000, 60000, 300000, 600000};
      const uint32_t add = ADD[constrain((x - 6) / bw, 0, 3)];
      const uint32_t cur = (tmDone || (!tmRun && tmLeft == tmSet && tmSet == 60000)) ? 0 : tmNow();   // first press replaces the default
      tmLeft = min(cur + add, (uint32_t)5940000UL); tmSet = tmLeft; tmFrom = millis(); tmDone = false;
    } else if (y >= 170 && y < 204) {
      if (x < SW / 2) {
        if (tmRun) { tmLeft = tmNow(); tmRun = false; }
        else { if (tmDone || !tmLeft) tmLeft = tmSet; tmDone = false; tmFrom = millis(); tmRun = tmLeft > 0; }
      } else { tmRun = tmDone = false; tmLeft = tmSet = 60000; }
    }
  } else if (utilTab == 1) {
    if (y >= 114 && y < 146) {
      const int b = constrain((x - 6) / ((SW - 12) / 3), 0, 2);
      if (b == 0) { if (swRun) { swAcc = swNow(); swRun = false; } else { swFrom = millis(); swRun = true; } }
      else if (b == 1) { if (swRun) { swLap[swLaps % 4] = swNow(); swLaps++; } }
      else { swRun = false; swAcc = 0; swLaps = 0; }
    }
  } else if (utilTab == 2) {
    if (y >= 82) calcPress(CALC_KEYS[constrain((y - 82) / 31, 0, 4)][constrain((x - 6) / bw, 0, 3)]);
  } else if (vaultOpen) {
    if (y >= 50 && y < 200) { const int i = (y - 50) / 30; totpSel = i < totp.count ? i : -1; }
    else if (y >= 214) {
      if (x < SW / 2) { openInput(IN_TOTP); return; }
      if (totpSel >= 0 && totpSel < totp.count) {
        for (int i = totpSel; i < totp.count - 1; i++) totp.e[i] = totp.e[i + 1];
        memset(&totp.e[--totp.count], 0, sizeof(TotpEntry));
        totpSel = -1;
        vaultSave();
      }
    }
  }
  redraw();
}

void utilTick() {
  if (tmRun && !tmNow()) {                          // timer finished, wherever you are
    tmRun = false; tmDone = true; tmLeft = 0;
    if (screenIsOff()) screenWake();
    portENTER_CRITICAL(&nxMux);
    nxEventLocked(FACE_EXCITED, "Time is up! Timer finished.", 15000);
    portEXIT_CRITICAL(&nxMux);
    if (screen == SCR_UTIL) utilTab = 0;
    redraw();
  }
  static uint32_t at = 0;
  if (screen != SCR_UTIL || screenIsOff()) return;
  const uint32_t every = (utilTab == 1 && swRun) ? 200 : ((utilTab == 0 && tmRun) || utilTab == 3 ? 500 : 0);
  if (every && millis() - at >= every) { at = millis(); redraw(); }
}
