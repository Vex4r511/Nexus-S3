// nx_ui.h  -  NEXUS display: mood character, home screen, dialog box, boot / loading screen
//
// Two looks only: Mono (dark ink on light paper) and Dark. Included from Nexus-S3.ino after the drawing helpers
// (pwText, wxIcon, c565 ...) and the globals, so everything here can use tft, C_BG / C_FG, SW / SH, the weather and Wi-Fi state.
//
// Home screen (320x240 landscape):
//   top bar     NEXUS, time, weather, BT (when the BLE app is on), Wi-Fi bars
//   under it    the date
//   left        the dialog box: the device talks (typed out letter by letter); tap it for the next sentence
//   middle      the character in one of twelve moods: blinks, looks around, talks; tap it to pet it
//   footer      MOOD: xxx and the MENU button
// Portrait: the same pieces, stacked (dialog box above the character).
// What it says comes from nx_voice.h (facts about the air, time, weather, memory), or from the engines (alerts, new APs ...).
#pragma once
#include "nx_art.h"

void pwDrawDrawer();          // defined in Nexus-S3.ino (the app menu)

enum NxMood : uint8_t { NXM_IDLE = 0, NXM_ACTIVE, NXM_WARNING, NXM_UPDATE, NXM_SLEEP, NXM_HAPPY,
                        NXM_LOVE, NXM_SAD, NXM_ANGRY, NXM_SURPRISED, NXM_COOL, NXM_DIZZY, NXM_COUNT };
static const char* const NXM_NAME[NXM_COUNT] = {"IDLE", "ACTIVE", "WARNING", "UPDATE", "SLEEP", "HAPPY",
                                                "LOVE", "SAD", "ANGRY", "SURPRISED", "COOL", "DIZZY"};
// the six drawn sprites are the base; the other moods re-draw eyes and mouth (and a speech bubble) on top of one of them
static inline NxMood nxBase(NxMood m) {
  switch (m) {
    case NXM_LOVE: case NXM_SAD: case NXM_SURPRISED: case NXM_COOL: case NXM_DIZZY: return NXM_IDLE;
    case NXM_ANGRY: return NXM_WARNING;
    default: return m;
  }
}
static inline bool nxProc(NxMood m) { return m == NXM_LOVE || m == NXM_SAD || m == NXM_SURPRISED || m == NXM_COOL || m == NXM_DIZZY; }

bool nxVoiceLine(int mood, uint32_t counter, char* out, int n);     // nx_voice.h: a sentence that fits the mood and the situation
int  nxAiPersona();                                                 // nx_ai.h: 0 chatty, 1 calm, 2 quiet

// ============================ colours ============================
// The character keeps the same colours in both looks (black ink, white face, red eyes); only the
// screen behind it changes. In the Dark look it also gets a one pixel white outline (baked into the art).
static inline uint16_t nxRedUi()   { return c565(NX_LOOK[nxTheme].acc); }            // alerts, warning border
static inline uint16_t nxCharInk() { return c565(NX_LOOK[nxTheme].si); }
static inline uint16_t nxCharSkin(){ return c565(NX_LOOK[nxTheme].sk); }
static inline uint16_t nxCharRed() { return c565(NX_LOOK[nxTheme].sa); }
static inline bool     nxCharOl()  { return NX_LOOK[nxTheme].ol != 0; }              // Chibi gets an outline (and a filled face) in this look
static inline uint16_t nxFaceCol() { return nxCharOl() ? nxCharSkin() : C_BG; }      // what the face looks like (blink / mouth patches)

// ============================ mood selection ============================
// FaceId comes from the engines (nx_pwn.h, nx_ai.h); NxMood is what the character shows.
static bool nxHas(const char* msg, const char* part) { return strstr(msg, part) != nullptr; }

static bool nxRogueMsg(const char* m) {                 // impersonation / rogue access point hints
  return nxHas(m, "ARP spoof") || nxHas(m, "UNKNOWN AP") || nxHas(m, "KARMA") || nxHas(m, "CLONE") || nxHas(m, "PROFILE") || nxHas(m, "twin") ||
         nxHas(m, "Unknown AP") || nxHas(m, "security profile") || nxHas(m, "many network names") || nxHas(m, "different hardware");
}

static NxMood nxMoodFromFace(FaceId f, const char* msg) {
  switch (f) {
    case FACE_HAPPY:
      return NXM_HAPPY;
    case FACE_EXCITED:
      return (nxHas(msg, "Busy") || nxHas(msg, "So many") || nxHas(msg, "Busier")) ? NXM_DIZZY : NXM_SURPRISED;
    case FACE_SLEEP:
      return NXM_SLEEP;
    case FACE_COOL:
      return NXM_COOL;
    case FACE_SAD: case FACE_DEMOTIVATED:
      return NXM_SAD;
    case FACE_LOOK_R: case FACE_LOOK_L: case FACE_SMART:
      return NXM_ACTIVE;
    case FACE_INTENSE:                                   // alerts are INTENSE; plain listening is not
      if (nxHas(msg, "Listening")) return NXM_COOL;      // passive sniffing: stealth mode
      return nxRogueMsg(msg) ? NXM_ANGRY : NXM_WARNING;
    default:
      return NXM_IDLE;
  }
}

// touch reactions (the home screen calls these from onTap, nxGestLong, nxGestSwipe)
static uint32_t nxPetUntil = 0, nxComebackUntil = 0, nxLastTouch = 0, nxSayForce = 0, nxWakeUntil = 0;
static char     nxPetMsg[48] = "";
static uint32_t nxPetCount = 0;
static NxMood   nxPetMood = NXM_LOVE;
static NxMood   nxChatMood = NXM_IDLE;                // set by the chat (nx_ai.h): the face that goes with its last answer
static uint32_t nxChatMoodUntil = 0;
static bool     nxForceSleep = false;                     // long press on the character puts it to sleep (and wakes it)
static uint32_t nxPetTimes[8] = {0};
static uint8_t  nxPetTi = 0;
static int8_t   nxPetLast = -1;

void nxTouchNote() {                                    // every tap anywhere: was the device left alone for a while?
  const uint32_t now = millis();
  if (nxLastTouch && now - nxLastTouch > 900000UL) nxComebackUntil = now + 7000UL;
  nxLastTouch = now;
}

// petting: the reaction depends on how often and when you do it (many quick taps = dizzy, then angry)
static void nxPet() {
  static const char* const LOVE[]  = {"Hehe, that tickles!", "Aww, thank you!", "You're warm. I like it.", "Do it again!", "Best. Day. Ever."};
  static const char* const HAPPY[] = {"Yay! Pets!", "I feel great!", "Keep going, keep going!", "That's the spot!"};
  static const char* const SURP[]  = {"Whoa! Where did you come from?", "Oh! You startled me.", "Hm? Did you touch me?"};
  static const char* const COOL[]  = {"Smooth. Very smooth.", "I'm cool. You're cool.", "Respect."};
  static const char* const DIZZ[]  = {"Too fast... I'm dizzy.", "Everything is spinning..."};
  static const char* const ANGR[]  = {"Hey! Stop poking me!", "Okay, that's enough!", "I will bite. Maybe."};
  static const char* const LATE[]  = {"Shh... it's late. Go to sleep.", "Still up? It's night time."};
  const uint32_t now = millis();
  if (nxForceSleep) {                                    // a tap on a sleeping character wakes it gently
    nxForceSleep = false;
    nxPetMood = NXM_SURPRISED;
    snprintf(nxPetMsg, sizeof(nxPetMsg), "Mm? ...I'm up, I'm up.");
    nxPetUntil = now + 3000UL;
    return;
  }
  nxPetTimes[nxPetTi++ & 7] = now;
  int recent = 0;
  for (int i = 0; i < 8; i++) if (nxPetTimes[i] && now - nxPetTimes[i] < 6000UL) recent++;
  const char* const* bank = LOVE;
  int nb = 5;
  NxMood mood = NXM_LOVE;
  uint32_t dur = 3200;
  if (recent >= 6)      { mood = NXM_ANGRY; bank = ANGR; nb = 3; dur = 2600; }
  else if (recent >= 4) { mood = NXM_DIZZY; bank = DIZZ; nb = 2; dur = 2600; }
  else {
    const bool night = timeIsSet() && localNow().tm_hour < 5;
    const int r = (int)random(100);
    if (night && r < 50)  { mood = NXM_SURPRISED; bank = LATE; nb = 2; }
    else if (r < 38)      { mood = NXM_LOVE;      bank = LOVE; nb = 5; }
    else if (r < 62)      { mood = NXM_HAPPY;     bank = HAPPY; nb = 4; }
    else if (r < 80)      { mood = NXM_SURPRISED; bank = SURP; nb = 3; }
    else                  { mood = NXM_COOL;      bank = COOL; nb = 3; }
  }
  int k = (int)random(nb);
  if (k == nxPetLast) k = (k + 1) % nb;                  // never the same sentence twice in a row
  nxPetLast = (int8_t)k;
  nxPetCount++;
  snprintf(nxPetMsg, sizeof(nxPetMsg), "%s", bank[k]);
  nxPetMood = mood;
  nxPetUntil = now + dur;
}
static void nxSayNext() { nxSayForce = 1; }

// which mood to wear now, and what the engines have to say (msg stays empty when the voice may choose)
static NxMood nxPickMood(char* msg, int n) {
  msg[0] = 0;
  const uint32_t now = millis();
  if ((int32_t)(nxPetUntil - now) > 0) { snprintf(msg, n, "%s", nxPetMsg); return nxPetMood; }
  if ((int32_t)(nxWakeUntil - now) > 0) { snprintf(msg, n, "Good morning! I'm awake."); return NXM_HAPPY; }
  if (nxForceSleep) {                                                   // put to sleep by a long press; only a real alert wakes it
    FaceId f0 = FACE_AWAKE;
    if (nxMoodOverride(&f0, msg, n) && f0 == FACE_INTENSE && !nxHas(msg, "Listening")) { nxForceSleep = false; return nxMoodFromFace(f0, msg); }
    snprintf(msg, n, "zzz... hold me to wake up.");
    return NXM_SLEEP;
  }
  if ((int32_t)(nxComebackUntil - now) > 0) { snprintf(msg, n, "Hey, you're back! I missed you."); return NXM_HAPPY; }
  if (aiBusy) { snprintf(msg, n, "Thinking..."); return NXM_ACTIVE; }
  if ((int32_t)(nxChatMoodUntil - now) > 0) { msg[0] = 0; return nxChatMood; }
  FaceId f = FACE_AWAKE;
  if (nxMoodOverride(&f, msg, n)) return nxMoodFromFace(f, msg);     // sniffing, alerts, new APs, surroundings
  if (wifiScanState == WSCAN_RUNNING) { snprintf(msg, n, "Scanning... %d APs", scanCount); return NXM_ACTIVE; }
  if (wifiConnecting) { snprintf(msg, n, "Connecting to %.14s...", cfgSSID.c_str()); return NXM_UPDATE; }
  if (!wifiOK) {
    const uint32_t q = (now / 9000UL) % 4;                               // lonely most of the time, now and then bored or asleep
    return q == 3 ? NXM_SLEEP : (q == 2 ? NXM_IDLE : NXM_SAD);
  }
  const uint32_t p = now % 14000UL;
  if (p > 7000 && p < 9500) return NXM_HAPPY;                           // a small smile now and then
  if (p > 11000 && p < 12600) return NXM_COOL;
  return NXM_IDLE;
}

// Face + sentence for the places that talk about the mood (AI chat answers, PWN stats page).
static void pwMood(FaceId* face, char* msg, int n) {
  const uint32_t t = millis();
  if (aiBusy) { *face = ((t / 600) % 2) ? FACE_SMART : FACE_INTENSE; snprintf(msg, n, "Thinking..."); return; }
  if (nxMoodOverride(face, msg, n)) return;
  if (wifiScanState == WSCAN_RUNNING) { *face = FACE_LOOK_R; snprintf(msg, n, "Looking around... (%d APs)", scanCount); return; }
  if (wifiConnecting) { *face = FACE_INTENSE; snprintf(msg, n, "Connecting to %.14s...", cfgSSID.c_str()); return; }
  if (!wifiOK) { *face = FACE_SAD; snprintf(msg, n, "No Wi-Fi... I feel lonely."); return; }
  const uint32_t p = t % 14000UL;
  if (p > 7000 && p < 9500) { *face = FACE_HAPPY; snprintf(msg, n, "Life is good!"); return; }
  *face = FACE_AWAKE;
  snprintf(msg, n, "Hello, I'm NEXUS!");
}

// ============================ mood sprites ============================
// Two 16-bit sprites in PSRAM hold the current mood: the left part (cat, props) stands still, the
// right part (character, speech bubble) are drawn with the same bob offset (items cross the split). The art is run-length decoded when the mood or the look changes.
static lgfx::LGFX_Sprite nxSprL(&lcd), nxSprR(&lcd);
static bool nxSprOK = false;
static int  nxSprMood = -1, nxSprDark = -1;           // nxSprDark = the look (nxTheme) the sprites were decoded for
#define NXA_LEFT_KEEP 97                                  // left of this column the art holds only the cat
static const uint16_t NX_KEY = 0xF81F;                  // transparent colour inside the sprites

static void nxSprInit() {
  if (nxSprOK) return;
  nxSprL.setColorDepth(16);
  nxSprR.setColorDepth(16);
  nxSprL.setPsram(true);
  nxSprR.setPsram(true);
  nxSprOK = (nxSprL.createSprite(NXA_SPLIT, NXA_H) != nullptr) && (nxSprR.createSprite(NXA_W - NXA_SPLIT, NXA_H) != nullptr);
  if (!nxSprOK) { nxSprL.deleteSprite(); nxSprR.deleteSprite(); }
}

static void nxLoadMood(int m) {
  nxSprInit();
  if (!nxSprOK) return;
  if (m == nxSprMood && (int)nxTheme == nxSprDark) return;
  nxSprMood = m;
  nxSprDark = (int)nxTheme;
  nxSprL.fillScreen(NX_KEY);
  nxSprR.fillScreen(NX_KEY);
  const uint16_t cSkin = nxCharSkin();
  const uint16_t col[6] = { NX_KEY, nxCharInk(), nxCharRed(), cSkin,
                            nxCharOl() ? cSkin : NX_KEY,                    // 4 face fill  (Mono: the paper shows through)
                            nxCharOl() ? c565(NX_LOOK[nxTheme].ol) : NX_KEY };   // 5 outline    (Mono: none)
  const uint8_t* p = NXA_SPR[m];
  const int len = NXA_SPR_LEN[m];
  int x = 0, y = 0;
  for (int i = 0; i < len; i++) {
    const uint8_t b = pgm_read_byte(p + i);
    const uint8_t cls = b >> 5;
    int run = (b & 31) + 1;
    while (run > 0) {
      const int seg = min(run, NXA_W - x);
      if (col[cls] != NX_KEY) {
        const int a = x, e = x + seg;
        const int keep = (y < 131) ? NXA_LEFT_KEEP : NXA_LEFT_KEEP + 2;      // low rows hold the cat's own props
        if (a < NXA_SPLIT && e > keep) { const int s0 = max(a, keep); nxSprL.drawFastHLine(s0, y, min(e, NXA_SPLIT) - s0, col[cls]); }   // the cat is not drawn; only the strip next to the split, so things crossing it stay whole
        if (e > NXA_SPLIT) { const int s = max(a, NXA_SPLIT); nxSprR.drawFastHLine(s - NXA_SPLIT, y, e - s, col[cls]); }
      }
      x += seg;
      run -= seg;
      if (x >= NXA_W) { x = 0; y++; }
    }
  }
}

// small face patches (sprite coordinates): where the mouth is for each base sprite
static const int16_t NX_MOUTH[6][4] = {
  {197, 121, 6, 2},     // idle
  {197, 120, 7, 4},     // active
  {197, 121, 9, 3},     // warning
  {195, 122, 7, 4},     // update
  {0, 0, 0, 0},         // sleep (the face is hidden)
  {196, 118, 10, 6},    // happy
};

// ---- faces drawn on top of the idle / warning sprite: love, sad, surprised, cool, dizzy ----
static const char* const NXG_HEART[] = {"..##..##..", ".########.", "##########", "##########", ".########.", "..######..", "...####...", "....##...."};
static const char* const NXG_EX[]    = {"...##...", "...##...", "...##...", "...##...", "...##...", "........", "...##...", "...##..."};
static const char* const NXG_Q[]     = {"..####..", ".##..##.", "....##..", "...##...", "...##...", "........", "...##...", "...##..."};
static const char* const NXG_NOTE[]  = {"...###..", "...#.##.", "...#..#.", "...#....", "...#....", ".###....", "####....", ".##....."};
static const char* const NXG_SMALLH[] = {".#.#.", "#####", "#####", ".###.", "..#.."};
static const char* const NXG_M_LOVE[] = {"#......#", ".######."};
static const char* const NXG_E_SAD[] = {"......###.", "..####....", "##........", "..........", "..######..", ".#w######.", ".########.", ".########.", "..######..", ".........."};
static const char* const NXG_M_SAD[] = {"..####..", ".#....#."};
static const char* const NXG_E_SURP[] = {"..######..", ".#......#.", "#........#", "#...##...#", "#...##...#", "#........#", ".#......#.", "..######.."};
static const char* const NXG_M_SURP[] = {".####.", "#....#", "#....#", ".####."};
static const char* const NXG_M_COOL[] = {"........##", ".#######.."};
static const char* const NXG_E_DIZZY[] = {"##......##", ".##....##.", "..##..##..", "...####...", "...####...", "..##..##..", ".##....##.", "##......##"};
static const char* const NXG_M_DIZZY[] = {".#..#..#", "#.##.##."};

// draws a text bitmap: '#' ink, 'R' red, 'w' face colour; recolor='R' draws every '#' in red
static void nxBm(const char* const* rows, int nr, int x, int y, uint16_t K, uint16_t R, uint16_t F, bool flip, int sc, int ox, int oy, char recolor = 0) {
  const int w = (int)strlen(rows[0]);
  for (int j = 0; j < nr; j++) {
    for (int i = 0; i < w; i++) {
      const char ch = rows[j][i];
      if (ch == '.') continue;
      uint16_t col;
      if (ch == '#')      col = (recolor == 'R') ? R : K;
      else if (ch == 'R') col = R;
      else if (ch == 'w') col = F;
      else continue;
      tft.fillRect(ox + x + (flip ? w - 1 - i : i) * sc, oy + y + j * sc, sc, sc, col);
    }
  }
}

struct NxFaceCfg {
  const char* const* eye;   uint8_t eyeN;
  const char* const* mouth; uint8_t mouthN;
  const char* const* bub;   uint8_t bubN;
  int8_t dx, dy;
  int16_t mx, my;
  bool blink, tear, lens;
};

static void nxFaceOverlay(NxMood m, const NxEyes& E, int ox, int oy, bool closed, uint32_t now) {
  if (E.n < 2) return;
  NxFaceCfg c = {};
  c.mx = 196; c.my = 120;
  switch (m) {
    case NXM_LOVE:      c.eye = NXG_HEART; c.eyeN = 8; c.dx = 1; c.dy = 1; c.blink = true; c.mouth = NXG_M_LOVE; c.mouthN = 2; c.bub = NXG_HEART; c.bubN = 8; break;
    case NXM_SAD:       c.eye = NXG_E_SAD; c.eyeN = 10; c.blink = true; c.tear = true; c.mouth = NXG_M_SAD; c.mouthN = 2; c.my = 121; break;
    case NXM_SURPRISED: c.eye = NXG_E_SURP; c.eyeN = 8; c.dy = 1; c.mouth = NXG_M_SURP; c.mouthN = 4; c.mx = 197; c.bub = NXG_EX; c.bubN = 8; break;
    case NXM_COOL:      c.lens = true; c.mouth = NXG_M_COOL; c.mouthN = 2; c.my = 121; c.bub = NXG_NOTE; c.bubN = 8; break;
    case NXM_DIZZY:     c.eye = NXG_E_DIZZY; c.eyeN = 8; c.dx = 1; c.dy = 1; c.mouth = NXG_M_DIZZY; c.mouthN = 2; c.my = 121; c.bub = NXG_Q; c.bubN = 8; break;
    default: return;
  }
  const uint16_t K = nxCharInk(), F = nxFaceCol(), R = nxRedUi();
  const float s = (float)now / 1000.0f;
  for (int i = 0; i < 2; i++) {
    const NxEye& e = E.e[i];
    tft.fillRect(e.x0 - 2 + ox, e.y0 - 2 + oy, e.x1 - e.x0 + 5, e.y1 - e.y0 + 5, F);                 // wipe the base eye
    if (c.lens) {                                                                                      // sunglasses with a moving glint
      tft.fillRect(e.x0 - 2 + ox, e.y0 - 1 + oy, 12, 8, K);
      tft.fillRect(e.x0 - 1 + ox, e.y0 - 2 + oy, 10, 10, K);
      const int p = ((int)(s * 1.4f)) % 3;
      tft.fillRect(e.x0 - 1 + p * 3 + ox, e.y0 + oy, 2, 2, F);
      tft.fillRect(e.x0 + p * 3 + ox, e.y0 + 2 + oy, 1, 2, F);
    } else if (closed && c.blink) {
      tft.fillRect(e.x0 - 1 + ox, e.y0 + 3 + oy, 10, 2, K);
    } else {
      nxBm(c.eye, c.eyeN, e.x0 - 2 + c.dx, e.y0 - 2 + c.dy, K, R, F, i == 1, 1, ox, oy);
    }
    if (c.tear) {                                                                                      // a tear runs down now and then
      const float t = fmodf(s * 0.6f + i * 0.45f, 1.0f);
      const int cx = (e.x0 + e.x1) / 2;
      if (t < 0.85f) tft.fillRect(cx + ox, e.y1 + 3 + (int)(t * 14) + oy, 2, 3, K);
    }
  }
  if (c.lens) {                                                                                        // bridge and arms
    const NxEye& a = E.e[0]; const NxEye& b = E.e[1];
    tft.fillRect(a.x1 + 3 + ox, a.y0 + oy, b.x0 - a.x1 - 5, 2, K);
    tft.fillRect(a.x0 - 5 + ox, a.y0 + oy, 3, 2, K);
    tft.fillRect(b.x1 + 3 + ox, b.y0 + oy, 3, 2, K);
  }
  tft.fillRect(194 + ox, 119 + oy, 14, 7, F);                                                          // mouth
  nxBm(c.mouth, c.mouthN, c.mx, c.my, K, R, F, false, 1, ox, oy);
  if (c.bub) {                                                                                         // speech bubble with a symbol
    tft.fillRect(260 + ox, 5 + oy, 52, 36, C_BG);
    tft.fillRect(262 + ox, 8 + oy, 46, 26, K);
    tft.fillRect(264 + ox, 10 + oy, 42, 22, F);
    tft.fillRect(268 + ox, 34 + oy, 6, 4, K);
    tft.fillRect(270 + ox, 33 + oy, 2, 2, F);
    nxBm(c.bub, c.bubN, 277, 13, K, R, F, false, 2, ox, oy);
  }
  if (m == NXM_LOVE) {                                                                                 // hearts float up
    for (int i = 0; i < 3; i++) {
      const float t = fmodf(s * 0.35f + i / 3.0f, 1.0f);
      nxBm(NXG_SMALLH, 5, (int)(100 + i * 10 + sinf(s * 3 + i) * 4), (int)(120 - t * 85), K, R, F, false, 1, ox, oy, 'R');
    }
  } else if (m == NXM_DIZZY) {                                                                         // little stars circle the head
    for (int i = 0; i < 3; i++) {
      const float a = s * 3 + i * 2.09f;
      const int x = (int)(200 + cosf(a) * 34), y = (int)(26 + sinf(a) * 5);
      tft.fillRect(x - 1 + ox, y + oy, 3, 1, K);
      tft.fillRect(x + ox, y - 1 + oy, 1, 3, K);
    }
  }
}

// Draws the whole character (sprites + eyes + mouth) with its animation.
//   bx = x offset of the 320 px wide art, top = y of its first row.
static void nxDrawMood(NxMood m, int bx, int top, bool withCat) {
  const NxMood bs = nxBase(m);
  nxLoadMood((int)bs);
  if (!nxSprOK) return;
  const uint32_t now = millis();
  const bool wr = (m == NXM_WARNING || m == NXM_ANGRY), hp = (m == NXM_HAPPY);
  // bobbing: a square wave (1 px, happy 2 px, warning / angry tremble sideways)
  const uint32_t half = hp ? 520 : (m == NXM_SLEEP ? 2600 : 1430);
  const int b = (int)((now / half) % 2) * (hp ? 2 : 1);
  const int jx = wr ? (int)((now / 70) % 2) : 0;
  lgfx::LovyanGFX* g = &nxGfx();
  (void)withCat;
  nxSprL.pushSprite(g, bx + jx, top + b, NX_KEY);      // same offset as the right part, so items crossing the split move as one
  nxSprR.pushSprite(g, bx + NXA_SPLIT + jx, top + b, NX_KEY);

  const int ox = bx + jx, oy = top + b;
  const uint16_t faceC = nxFaceCol(), inkC = nxCharInk();

  // ---- eyes: blink, look around ----
  static uint32_t blNext = 2500, blUntil = 0, gzNext = 0;
  static int gzx = 0, gzy = 0;
  if (now > blNext) {
    blUntil = now + 140;
    blNext = now + (wr ? 4500 + random(3000) : 2200 + random(3300));
    if (random(5) == 0) blNext = now + 320;                // now and then a double blink
  }
  if (now > gzNext) {
    static const int8_t L[8][2] = {{0, 0}, {0, 0}, {-1, 0}, {1, 0}, {0, 1}, {1, 1}, {-1, 1}, {0, -1}};
    const int k = random(8);
    gzx = L[k][0];
    gzy = L[k][1];
    gzNext = now + (m == NXM_ACTIVE ? 500 + random(900) : 1400 + random(2600));
  }
  const bool closed = now < blUntil;
  const NxEyes& E = NXA_EYES[bs];
  if (nxProc(m)) {                                        // love, sad, surprised, cool, dizzy: their own eyes, mouth and bubble
    nxFaceOverlay(m, E, ox, oy, closed, now);
    return;
  }
  for (int i = 0; i < E.n; i++) {
    const NxEye& e = E.e[i];
    if (closed) {
      tft.fillRect(e.x0 - 2 + ox, e.y0 - 1 + oy, e.x1 - e.x0 + 5, e.y1 - e.y0 + 3, faceC);
      tft.fillRect(e.x0 - 2 + ox, e.y1 - 1 + oy, e.x1 - e.x0 + 5, 2, inkC);
    } else if (bs == NXM_IDLE || bs == NXM_ACTIVE) {     // red eye with a 2x2 pupil that moves inside it
      const int w = e.x1 - e.x0 + 1, h = e.y1 - e.y0 + 1;
      int px = e.x0 + (w - 2 + 1) / 2, py = e.y0 + (h - 2 + 1) / 2;
      const int tryX[4] = {gzx, gzx, 0, 0}, tryY[4] = {gzy, 0, gzy, 0};
      for (int t = 0; t < 4; t++) {
        const int qx = px + tryX[t], qy = py + tryY[t];
        bool ok = true;
        for (int yy = qy; yy <= qy + 1; yy++) {
          const int r = yy - e.y0;
          if (r < 0 || r >= 12 || qx < e.xa[r] || qx + 1 > e.xb[r]) { ok = false; break; }
        }
        if (ok) { px = qx; py = qy; break; }
      }
      tft.fillRect(px + ox, py + oy, 2, 2, inkC);
    }
  }

  // ---- mouth: talks in bursts (idle, active), grits its teeth (warning, angry), breathes (update), laughs (happy) ----
  int f = 0;
  if (bs == NXM_IDLE)         f = ((now % 7000) < 1400) ? (int)((now / 143) % 2) : 0;
  else if (bs == NXM_ACTIVE)  f = ((now % 3200) < 1300) ? (int)((now / 125) % 2) : 0;
  else if (bs == NXM_WARNING) f = (int)((now / 167) % 2);
  else if (bs == NXM_UPDATE)  f = (int)((now / 625) % 2);
  else if (bs == NXM_HAPPY)   f = (int)((now / 417) % 2);
  if (f && bs != NXM_SLEEP) {
    const int16_t* q = NX_MOUTH[bs];
    tft.fillRect(q[0] - 1 + ox, q[1] - 1 + oy, q[2] + 2, q[3] + 1, faceC);
    switch (bs) {
      case NXM_IDLE:    tft.fillRect(198 + ox, 120 + oy, 4, 4, inkC); tft.fillRect(199 + ox, 121 + oy, 2, 2, faceC); break;
      case NXM_ACTIVE:  tft.fillRect(197 + ox, 120 + oy, 7, 4, inkC); tft.fillRect(199 + ox, 121 + oy, 3, 2, faceC); break;
      case NXM_WARNING: tft.fillRect(198 + ox, 121 + oy, 7, 3, inkC); tft.fillRect(199 + ox, 122 + oy, 5, 1, faceC); break;
      case NXM_UPDATE:  tft.fillRect(198 + ox, 123 + oy, 3, 2, inkC); break;
      case NXM_HAPPY:   tft.fillRect(197 + ox, 119 + oy, 8, 2, inkC); tft.fillRect(196 + ox, 118 + oy, 1, 1, inkC); tft.fillRect(205 + ox, 118 + oy, 1, 1, inkC); break;
      default: break;
    }
  }
}

// face for the other screens (PWN stats, empty chat): the head of the mood the engine asks for
static NxMood nxMoodOfFace(FaceId f) {
  char none[2] = "";
  return nxMoodFromFace(f, none);
}
// pwDrawFace() lives in nx_home2.h: the same face for both characters, always the idle one

// ============================ home screen ============================
static const uint16_t NX_ORANGE = 0xFB60;                  // angry LED

static void nxWeatherSmall(int cx, int cy, uint16_t col) {    // weather icon that fits the 24 px bar
  wxIcon(wxCode, cx, cy, 1, col);
}

static void nxDrawTopBar(bool land) {
  tft.fillRect(0, 0, SW, 24, C_FG);
  pwText("NEXUS", 8, 5, C_BG, 2, true);
  char b[16];
  if (timeIsSet()) {
    struct tm nw = localNow();
    snprintf(b, sizeof(b), "%02d%c%02d", nw.tm_hour, ((millis() / 500) % 2) ? ':' : ' ', nw.tm_min);
  } else {
    snprintf(b, sizeof(b), "--:--");
  }
  pwText(b, 84, 5, C_BG, 2, true);
  if (land && wxHas) {
    nxWeatherSmall(166, 12, C_BG);
    snprintf(b, sizeof(b), "%dC", (int)lroundf(wxTemp));
    pwText(b, 184, 5, C_BG, 2, true);
  }
  const int rx = SW - 8;
  int lvl = 0;
  if (WiFi.status() == WL_CONNECTED) lvl = constrain((int)map(WiFi.RSSI(), -90, -50, 1, 4), 1, 4);
  const int x0 = rx - 19;
  for (int i = 0; i < 4; i++) {
    const int h = 4 + i * 3;
    tft.fillRect(x0 + i * 5, 19 - h, 3, h, (i < lvl) ? C_BG : C_DIM);
  }
  if (bleActive()) pwText("BT", x0 - 8 - 12, 8, C_BG, 1, true);
}

// date (and, in portrait, the temperature) under the bar
static void nxDrawInfo(bool land) {
  char b[24];
  if (timeIsSet()) {
    struct tm nw = localNow();
    static const char* const WD[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    snprintf(b, sizeof(b), "%s %02d/%02d", WD[nw.tm_wday % 7], nw.tm_mon + 1, nw.tm_mday);
  } else {
    snprintf(b, sizeof(b), "NO TIME");
  }
  pwText(b, 8, 29, C_FG, 2, true);
  if (wxHas) {
    String t = wxText(wxCode);
    char c[24];
    if (land) {
      snprintf(c, sizeof(c), "%.12s", t.c_str());
      pwText(c, 124, 33, C_DIM, 1, true);
    } else {
      snprintf(c, sizeof(c), "%dC %.5s", (int)lroundf(wxTemp), t.c_str());
      pwText(c, 124, 29, C_FG, 2, true);
    }
  }
}

// word wrap: up to maxl lines of maxc characters (a longer word is split)
static int nxWrap(const char* s, int maxc, char lines[][40], int maxl) {
  int nl = 0, pos = 0;
  const int len = (int)strlen(s);
  while (pos < len && nl < maxl) {
    while (s[pos] == ' ') pos++;
    if (pos >= len) break;
    int end = pos + maxc;
    if (end >= len) end = len;
    else {
      int k = end;
      while (k > pos && s[k] != ' ') k--;
      if (k > pos) end = k;
    }
    int n = end - pos;
    if (n > 39) n = 39;
    memcpy(lines[nl], s + pos, n);
    lines[nl][n] = 0;
    nl++;
    pos = end;
  }
  return nl;
}

// ---- the dialog box: the device talks; the sentence is typed out letter by letter ----
static uint32_t nxSayT0 = 0, nxSayChg = 0, nxSayKey = 0, nxSayCount = 0;
static int      nxSayMood = -1;
static char     nxSayBuf[80] = "";

static char nxHist[8][80];
static int  nxHistN = 0, nxHistView = -1;                   // last 8 sentences; view = -1 shows the live one
static void nxHistPush(const char* t) {
  if (!t[0]) return;
  if (nxHistN > 0 && strcmp(nxHist[(nxHistN - 1) & 7], t) == 0) return;
  snprintf(nxHist[nxHistN & 7], sizeof(nxHist[0]), "%s", t);
  nxHistN++;
  nxHistView = -1;
}

static void nxSayUpdate(NxMood m, const char* engine) {
  const uint32_t now = millis();
  if (engine[0]) {                                          // something real to report: show it as it is, for as long as it lasts
    uint32_t key = 5381;
    for (const char* p = engine; *p; p++) key = key * 33 + (uint8_t)*p;
    key |= 1;
    if (key != nxSayKey) {
      nxSayKey = key;
      snprintf(nxSayBuf, sizeof(nxSayBuf), "%s", engine);
      nxHistPush(nxSayBuf);
      nxSayT0 = nxSayChg = now;
      nxSayMood = (int)m;
    }
    return;
  }
  static const uint32_t GAP[3] = {9000, 12000, 20000};      // chatty, calm, quiet
  int per = nxAiPersona();
  if (per < 0 || per > 2) per = 0;
  const bool force = nxSayForce != 0;
  const bool moodChg = (nxSayMood != (int)m) && (now - nxSayChg >= 3500);
  if (force || nxSayKey != 0 || nxSayBuf[0] == 0 || moodChg || (now - nxSayChg > GAP[per])) {
    nxSayForce = 0;
    nxSayKey = 0;
    nxSayMood = (int)m;
    nxSayChg = nxSayT0 = now;
    if (!nxVoiceLine((int)m, ++nxSayCount, nxSayBuf, sizeof(nxSayBuf))) snprintf(nxSayBuf, sizeof(nxSayBuf), "...");
    nxHistPush(nxSayBuf);
  }
}

static void nxDrawDialog(bool land, NxMood m) {
  const uint32_t now = millis();
  const bool alarm = (m == NXM_WARNING || m == NXM_ANGRY);
  const uint16_t tc = alarm ? nxRedUi() : C_FG;
  int bx, by, bw, bh, maxc, maxl, ty;
  if (land) {                                               // left of the character, under the date
    bx = 8; by = 48; bw = 100; bh = 96;
    tft.fillRect(bx, by, bw, bh, C_FG);
    tft.fillRect(bx + 2, by + 2, bw - 4, bh - 4, C_BG);
    tft.fillRect(bx, by, bw, 18, C_FG);                      // title strip
    pwText("NEXUS", bx + 6, by + 5, C_BG, 1, true);
    tft.fillRect(bx + bw - 14, by + 4, 8, 8, m == NXM_WARNING ? nxRedUi() : (m == NXM_ANGRY ? NX_ORANGE : C_BG));   // status LED
    tft.fillRect(bx + bw, by + 44, 4, 12, C_FG);             // little tail towards the character
    tft.fillRect(bx + bw + 4, by + 46, 4, 8, C_FG);
    tft.fillRect(bx + bw + 8, by + 48, 2, 4, C_FG);
    maxc = 15; maxl = 5; ty = by + 24;
  } else {                                                   // portrait: a wide box above the character
    bx = 8; by = 44; bw = SW - 16; bh = 56;
    tft.fillRect(bx, by, bw, bh, C_FG);
    tft.fillRect(bx + 2, by + 2, bw - 4, bh - 4, C_BG);
    tft.fillRect(bx + bw - 14, by + 5, 8, 8, m == NXM_WARNING ? nxRedUi() : (m == NXM_ANGRY ? NX_ORANGE : C_FG));
    maxc = (bw - 24) / 6; maxl = 4; ty = by + 7;
  }
  char lines[5][40];
  const int nl = nxWrap(nxSayBuf, maxc, lines, maxl);
  const int total = (int)strlen(nxSayBuf);
  int shown = (int)((now - nxSayT0) / 32);                  // typewriter: one letter every 32 ms
  if (shown > total) shown = total;
  int used = 0;
  for (int i = 0; i < nl; i++) {
    const int len = (int)strlen(lines[i]);
    int take = shown - used;
    if (take < 0) take = 0;
    if (take > len) take = len;
    char part[40];
    memcpy(part, lines[i], take);
    part[take] = 0;
    pwText(part, bx + 7, ty + i * 12, tc, 1, true);
    used += len + 1;                                         // the space that was swallowed by the wrap
    if (shown >= total && i == nl - 1 && ((now / 400) % 2)) pwText("_", bx + 7 + len * 6, ty + i * 12, tc, 1, true);
  }
}

static void nxDrawFooter(NxMood m) {
  const int ly = pwBotLineY();
  tft.fillRect(0, ly, SW, SH - ly, C_BG);
  tft.fillRect(0, ly, SW, 2, C_FG);
  const uint16_t col = (m == NXM_WARNING) ? nxRedUi() : C_FG;
  const int areaW = SW - 8 - 66;                              // room left of the MENU> label
  const int mty = ly + (SH - ly - 16) / 2 + 1;
  char lab[32];
  snprintf(lab, sizeof(lab), "MOOD: %s", NXM_NAME[m]);
  const int maxc = areaW / 12;
  if ((int)strlen(lab) > maxc) snprintf(lab, sizeof(lab), "%s", NXM_NAME[m]);
  pwText(lab, 8, mty, col, 2, true);
  pwText("MENU>", SW - 8 - 60, mty, C_FG, 2, true);
}

#include "nx_home2.h"

// swipe on the speak bar: right = previous sentence, left = next (a new one when you are at the newest)
static void nxSayStep(int dir) {
  const int have = (nxHistN < 8) ? nxHistN : 8;
  if (dir < 0) {
    const int cur = (nxHistView < 0) ? nxHistN - 1 : nxHistView;
    const int tgt = cur - 1;
    if (tgt < nxHistN - have || tgt < 0) return;
    nxHistView = tgt;
  } else {
    if (nxHistView >= 0 && nxHistView < nxHistN - 1) nxHistView++;
    else { nxSayNext(); return; }
  }
  snprintf(nxSayBuf, sizeof(nxSayBuf), "%s", nxHist[nxHistView & 7]);
  nxSayT0 = nxSayChg = millis();
  if (nxHistView == nxHistN - 1) nxHistView = -1;
}

static bool nxInSpeakArea(int x, int y) {
  const bool land = SW >= SH;
  const int sy = (land ? 182 : SH - 76) + 6;
  return y >= sy && y < sy + 30;
}
static bool nxInCharArea(int x, int y) {
  const bool land = SW >= SH;
  return y >= 14 && y < (land ? 182 : SH - 76) && x >= (land ? 124 : 36) && x < (land ? 300 : SW - 36);
}

// gestures on the home screen (the main loop calls these)
bool nxGestLongOK(int x, int y) { return nxInCharArea(x, y); }
void nxGestLong() {                                       // hold the character: sleep / wake
  if (nxForceSleep) { nxForceSleep = false; nxWakeUntil = millis() + 3500UL; }
  else { nxForceSleep = true; nxPetUntil = 0; }
}
void nxGestSwipe(int x0, int y0, int dx, int dy) {
  if (abs(dx) < 28 || abs(dx) < 2 * abs(dy)) return;
  if (nxInSpeakArea(x0, y0)) nxSayStep(dx < 0 ? 1 : -1);
}

// y from which a tap opens the app menu (the MENU> label)
int nxHomeMenuY() { return SH - 24; }

// taps on the home screen: the dialog box says the next sentence, the character gets petted. true = handled
bool nxHomeTap(int x, int y) { return nxHomeTap2(x, y); }

void drawHome() {
  char msg[48];
  const NxMood m = nxPickMood(msg, sizeof(msg));
  nxDrawHome2(m, msg);                                      // nx_home2.h: Hood or Chibi, same screen
  if (homeMenuOpen) pwDrawDrawer();
}

void drawHomeClock() {}          // the home screen repaints itself ~15 times a second (pwHomeTick)
void drawHomeTop() {}

// called from the main loop while the home screen is showing
void pwHomeTick() {
  drawHome();
  present();
}

// ============================ boot / loading screen ============================
// One shared frame for the whole start-up: the N glitches in, the LED eye lights up, NEXUS is written,
// the bar follows the real start-up progress (0..1000). The animation clock starts with the first frame.
static uint32_t nxBootT0 = 0;

static uint32_t nxHash(uint32_t a, uint32_t b) {
  uint32_t x = a * 374761393UL + b * 668265263UL + 0x9E3779B9UL;
  x ^= x >> 13; x *= 1274126177UL; x ^= x >> 16;
  return x;
}

static void nxBootDraw(uint16_t progress, const char* stage) {
  if (!nxBootT0) nxBootT0 = millis();
  const int32_t t = (int32_t)(millis() - nxBootT0);
  tft.fillScreen(C_BG);

  const int mw = NXA_MARK_W, mh = NXA_MARK_H, ww = NXA_WORD_W, wh = NXA_WORD_H;
  const int mx = (SW - mw) / 2;
  const int my = max(6, (SH - 240) / 2 + 14);
  const int wx = (SW - ww) / 2, wy = my + mh + 14;
  const uint16_t red = c565(0xD8202A);

  // the N, glitching in from the top
  int rows = (int)(((int32_t)(t - 300) * mh) / 800);
  rows = constrain(rows, 0, mh);
  const int amp = (t < 1400) ? (int)(8L * (1400 - t) / 1100) : 0;
  const int bpr = (mw + 7) / 8;
  for (int y = 0; y < rows; y += 2) {
    const int j = amp ? (int)(nxHash(y, t / 42) % (2 * amp + 1)) - amp : 0;
    tft.drawBitmap(mx + j, my + y, NXA_MARK + y * bpr, mw, min(2, mh - y), C_FG);
  }

  // the LED eye: flickers on, then pulses while loading
  bool eyeOn = false, halo = false;
  if (t > 1150) {
    if (t < 1220) eyeOn = true;
    else if (t < 1300) eyeOn = false;
    else if (t < 1360) eyeOn = true;
    else if (t < 1480) eyeOn = false;
    else eyeOn = true;
    halo = eyeOn && (progress >= 1000 || ((t / 250) % 2) == 0);
  }
  if (eyeOn) {
    if (halo) {
      const uint16_t hc = c565(mixC(ACTIVE_THEME.bg, NX_LOOK[nxTheme].acc, 90));
      static const int8_t H[8][2] = {{-2, 0}, {2, 0}, {0, -2}, {0, 2}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
      for (int i = 0; i < 8; i++) tft.drawBitmap(mx + H[i][0], my + H[i][1], NXA_EYEMASK, mw, mh, hc);
    }
    tft.drawBitmap(mx, my, NXA_EYEMASK, mw, mh, red);
  }

  // NEXUS, written from left to right
  int vis = (int)(((int32_t)(t - 1500) * ww) / 700);
  vis = constrain(vis, 0, ww);
  if (vis > 0) {
    tft.setClipRect(wx, wy, vis, wh);
    tft.drawBitmap(wx, wy, NXA_WORD, ww, wh, C_FG);
    tft.clearClipRect();
    if (vis < ww) tft.fillRect(wx + vis, wy - 2, 2, wh + 4, red);
  }

  // progress bar (20 segments) and the stage text
  if (t > 1800) {
    const int bw = 200, bh = 14, bx = (SW - bw) / 2, by = wy + wh + 26;
    tft.drawRect(bx, by, bw, bh, C_FG);
    tft.drawRect(bx + 1, by + 1, bw - 2, bh - 2, C_FG);
    const int n = ((int)progress * 20 + 500) / 1000;
    for (int i = 0; i < n && i < 20; i++) tft.fillRect(bx + 4 + i * 9, by + 4, 7, bh - 8, C_FG);
    char lab[56];
    snprintf(lab, sizeof(lab), "%.30s  %d%%", stage ? stage : "", ((int)progress + 5) / 10);
    pwText(lab, (SW - pwTextW(lab, 1)) / 2, by + bh + 8, C_FG, 1, true);
    pwText(FIRMWARE_VERSION, 4, SH - 12, C_DIM, 1, true);
    pwText("ESP32-S3", SW - 4 - pwTextW("ESP32-S3", 1), SH - 12, C_DIM, 1, true);
  }
}

// start-up is over: reveal the home screen from the top (the panel still shows the last boot frame)
static void nxBootExit() {
  drawHome();
  if (fbOK) nxWipe(true);
}
