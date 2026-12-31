#pragma once
// Password lock.
//  - boot lock : after power-on nothing is shown until the password is entered
//  - app lock  : after N idle minutes the home screen stays visible, opening an app asks again
// Only a salted, iterated SHA-256 of the password is stored (NVS).
#include <psa/crypto.h>
#include <esp_random.h>

enum LockMode : uint8_t { LK_BOOT, LK_APP, LK_CHANGE, LK_REMOVE, LK_NEW, LK_CONFIRM, LK_RUN };

static const uint8_t  LOCK_MIN_CHOICES[] = {0, 1, 2, 5, 10, 30};   // 0 = app lock off
static const size_t   LOCK_PW_MIN = 4, LOCK_PW_MAX = 32;
static LockMode lockMode = LK_BOOT;
static bool     lockHas = false, lockApps = false;
static uint8_t  lockMin = 2, lockFails = 0;
static uint8_t  lockSalt[16], lockHash[32];
static String   lockInput, lockFirst, lockNote;
static int      lockPendingApp = -1;
static uint32_t lockLastUse = 0, lockWaitFrom = 0;
static bool     lockWaiting = false;
static bool     lockShow = false;                 // SHOW button: reveal what was typed
static int      lockLastKey = -1;
static uint32_t lockLastKeyAt = 0;
static const uint8_t SCREEN_OFF_CHOICES[] = {0, 1, 2, 5, 10, 30};   // minutes, 0 = never
static uint8_t  screenOffMin = 5;
static bool     screenDark = false;

bool screenIsOff() { return screenDark; }

bool lockIsSet() { return lockHas; }

static void lockDigest(const String& pw, const uint8_t* salt, uint8_t out[32]) {
  uint8_t buf[16 + LOCK_PW_MAX + 32];
  size_t len = 0, outLen = 0;
  memcpy(buf, salt, 16); len = 16;
  memcpy(buf + len, pw.c_str(), pw.length()); len += pw.length();
  psa_crypto_init();
  psa_hash_compute(PSA_ALG_SHA_256, buf, len, out, 32, &outLen);
  for (int i = 0; i < 2000; i++) {                // slows down guessing
    memcpy(buf + len, out, 32);
    psa_hash_compute(PSA_ALG_SHA_256, buf, len + 32, out, 32, &outLen);
  }
}

void lockInit() {
  lockHas = prefs.getBytesLength("lkhash") == 32 && prefs.getBytesLength("lksalt") == 16;
  if (lockHas) { prefs.getBytes("lkhash", lockHash, 32); prefs.getBytes("lksalt", lockSalt, 16); }
  lockMin   = prefs.getUChar("lkmin", 2);
  lockFails = prefs.getUChar("lkfail", 0);
  screenOffMin = prefs.getUChar("scroff", 5);
  if (lockFails >= 5) { lockWaiting = true; lockWaitFrom = millis(); }   // a reboot does not skip the wait
}

static void lockStore(const String& pw) {
  esp_fill_random(lockSalt, 16);
  lockDigest(pw, lockSalt, lockHash);
  prefs.putBytes("lksalt", lockSalt, 16);
  prefs.putBytes("lkhash", lockHash, 32);
  lockHas = true;
}

static void lockRemove() {
  prefs.remove("lkhash"); prefs.remove("lksalt");
  lockHas = false; lockApps = false;
}

void lockStart(LockMode m) {
  lockMode = m; lockInput = ""; lockNote = ""; lockShow = false;
  kbPage = 0; shiftState = 0; buildKeyboard();
  screen = SCR_LOCK;
}

void lockActivity() { lockLastUse = millis(); }

// called by openApp(): true = stop here, the password screen opens first
bool lockGate(int app) {
  if (!lockHas || !lockApps) return false;
  lockPendingApp = app;
  lockStart(LK_APP);
  redraw();
  return true;
}

// backlight off; with a password set, waking up asks for it
void screenOff() {
  screenDark = true;
  lcd.setBrightness(0);
  if (!lockHas) return;
  for (int i = 0; i < 10 && screen != SCR_HOME && screen != SCR_LOCK; i++) goBack();
  homeMenuOpen = false;
  lockPendingApp = -1;
  lockStart(LK_BOOT);
  redraw();
}

void screenWake() {
  screenDark = false;
  lockActivity();
  redraw();
  applyBrightness();
}

// called from loop(), before new input is counted
void lockIdleCheck() {
  if (screen == SCR_FWUPDATE || screen == SCR_DETECT) { lockActivity(); return; }        // never interrupt an update or a watch
  if (screenDark) return;
  if (screenOffMin && millis() - lockLastUse >= (uint32_t)screenOffMin * 60000UL) { screenOff(); return; }
  if (!lockHas || !lockMin || lockApps || screen == SCR_LOCK) return;
  if (millis() - lockLastUse < (uint32_t)lockMin * 60000UL) return;
  lockApps = true;
  if (screen != SCR_HOME) {                       // leave the open app the normal way
    for (int i = 0; i < 10 && screen != SCR_HOME; i++) goBack();
    homeMenuOpen = false;
    redraw();
  }
}

// header tap / BOOT while on the password screen
void lockCancel() {
  if (lockMode == LK_BOOT) return;                // no way around the boot lock
  screen = (lockMode == LK_APP) ? SCR_HOME : (lockMode == LK_RUN ? SCR_RUNBIN : SCR_SECURITY);
  lockInput = ""; lockFirst = ""; lockPendingApp = -1;
  redraw();
}

static const char* lockTitle() {
  switch (lockMode) {
    case LK_CHANGE: case LK_REMOVE: return "Current password";
    case LK_NEW:     return "New password (4+)";
    case LK_CONFIRM: return "Repeat new password";
    default:         return "Enter password";
  }
}

void drawLock() {
  tft.fillScreen(C_BG);
  drawHeader("LOCKED", "");
  tft.setFont(&lgfx::fonts::Font2);
  centerText(lockTitle(), SW / 2, 42, C_FG, C_BG);
  tft.drawRect(8, 58, SW - 72, 26, C_LINE);
  String shown = lockInput;
  if (!lockShow) for (size_t i = 0; i < shown.length(); i++) shown.setCharAt(i, '*');
  centerText(shown, 8 + (SW - 72) / 2, 71, C_ACC, C_BG);
  uiButton(SW - 58, 58, 50, 26, lockShow ? "HIDE" : "SHOW", lockShow);
  tft.setFont(&lgfx::fonts::Font0);
  centerText(String(lockInput.length()) + " characters", SW / 2, 108, C_DIM, C_BG);
  tft.setFont(&lgfx::fonts::Font0);
  centerText(lockNote, SW / 2, 98, C_BAD, C_BG);
  if (lockMode != LK_BOOT) centerText("tap the title bar to cancel", SW / 2, 118, C_DIM, C_BG);
  drawKeyboard();
}

void vaultRekey(const String& pw, const uint8_t* salt);

static void lockSubmit() {
  if (lockWaiting) {
    if (millis() - lockWaitFrom < 30000UL) { lockNote = "Too many tries. Wait 30 s."; return; }
    lockWaiting = false;
  }
  if (lockMode == LK_NEW) {
    if (lockInput.length() < LOCK_PW_MIN) { lockNote = "At least 4 characters"; return; }
    lockFirst = lockInput; lockStart(LK_CONFIRM); return;
  }
  if (lockMode == LK_CONFIRM) {
    if (lockInput != lockFirst) { lockStart(LK_NEW); lockNote = "Did not match, try again"; return; }
    lockStore(lockInput);
    vaultRekey(lockInput, lockSalt);
    lockInput = ""; lockFirst = "";
    screen = SCR_SECURITY; return;
  }
  uint8_t h[32];
  lockDigest(lockInput, lockSalt, h);
  const String typed = lockInput;
  lockInput = "";
  if (memcmp(h, lockHash, 32) != 0) {
    if (lockFails < 250) lockFails++;
    prefs.putUChar("lkfail", lockFails);
    lockNote = "Wrong password";
    if (lockFails >= 5) { lockWaiting = true; lockWaitFrom = millis(); lockNote = "Wrong. Wait 30 s."; }
    return;
  }
  lockFails = 0; prefs.putUChar("lkfail", 0);
  lockActivity();
  vaultUnlock(typed, lockSalt);
  switch (lockMode) {
    case LK_CHANGE: lockStart(LK_NEW); break;
    case LK_REMOVE: lockRemove(); vaultRemove(); screen = SCR_SECURITY; break;
    case LK_RUN: screen = SCR_RUNBIN; runInstall(); break;
    case LK_APP: {
      lockApps = false;
      const int app = lockPendingApp; lockPendingApp = -1;
      screen = SCR_HOME;
      if (app >= 0) openApp(app);
      break;
    }
    default: lockApps = false; screen = SCR_HOME; break;   // LK_BOOT
  }
}

void lockTap(int x, int y) {
  if (y < 24) { lockCancel(); return; }
  if (y >= 58 && y < 84 && x >= SW - 58) { lockShow = !lockShow; redraw(); return; }
  const int k = hitKey(x, y);
  if (k < 0) return;
  // a resistive panel can report one press twice: ignore the same key for a moment
  const bool bounce = (k == lockLastKey && millis() - lockLastKeyAt < 180UL);
  lockLastKey = k; lockLastKeyAt = millis();
  if (bounce) return;
  const char c = keys[k].code;
  lockNote = "";
  if (c == KC_SHIFT) shiftState = shiftState ? 0 : 1;
  else if (c == KC_MODE) { kbPage = (kbPage + 1) % 3; buildKeyboard(); }
  else if (c == KC_DEL) { if (lockInput.length()) lockInput.remove(lockInput.length() - 1); }
  else if (c == KC_SEND) lockSubmit();
  else if (lockInput.length() < LOCK_PW_MAX) {
    lockInput += (c == KC_SPACE) ? ' ' : ((shiftState && c >= 'a' && c <= 'z') ? (char)(c - 32) : c);
    shiftState = 0;
  }
  redraw();
}

// ---- Settings > Security
void drawSecurity() {
  tft.fillScreen(C_BG);
  drawHeader("LOCK & SCREEN", lockHas ? "locked" : "open");
  uiButton(10, 36, SW - 20, 32, lockHas ? "CHANGE PASSWORD" : "SET PASSWORD", false);
  if (lockHas) {
    const String t = lockMin ? "APP LOCK AFTER: " + String(lockMin) + " MIN" : String("APP LOCK: OFF");
    uiButton(10, 76, SW - 20, 32, t.c_str(), false);
    uiButton(10, 116, SW - 20, 32, "REMOVE PASSWORD", false);
  }
  const String off = screenOffMin ? "SCREEN OFF AFTER: " + String(screenOffMin) + " MIN" : String("SCREEN OFF: NEVER");
  uiButton(10, 156, SW - 20, 32, off.c_str(), false);
  tft.setFont(&lgfx::fonts::Font0);
  centerText("Password: at power-on and after screen off.", SW / 2, 204, C_DIM, C_BG);
  centerText("Forgotten? Erase flash from the PC.", SW / 2, 220, C_DIM, C_BG);
}

void securityTap(int x, int y) {
  (void)x;
  if (y >= 36 && y < 68) lockStart(lockHas ? LK_CHANGE : LK_NEW);
  else if (lockHas && y >= 76 && y < 108) {
    const int n = sizeof(LOCK_MIN_CHOICES);
    int i = 0;
    while (i < n && LOCK_MIN_CHOICES[i] != lockMin) i++;
    lockMin = LOCK_MIN_CHOICES[(i + 1) % n];
    if (!lockMin) lockApps = false;
    prefs.putUChar("lkmin", lockMin);
  }
  else if (lockHas && y >= 116 && y < 148) lockStart(LK_REMOVE);
  else if (y >= 156 && y < 188) {
    const int n = sizeof(SCREEN_OFF_CHOICES);
    int i = 0;
    while (i < n && SCREEN_OFF_CHOICES[i] != screenOffMin) i++;
    screenOffMin = SCREEN_OFF_CHOICES[(i + 1) % n];
    prefs.putUChar("scroff", screenOffMin);
  }
  else return;
  redraw();
}
