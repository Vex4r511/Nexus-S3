// nx_home2.h  -  the "Hood" home screen (character style 0). Included from nx_ui.h just before drawHome().
//
//   landscape 320x240: time, date, weather and Wi-Fi/BT chips on the left, the hooded character on the right,
//   a speak bar (the sentence is typed out; tap it for the next one), and the bottom bar with POWER and MENU>.
//   portrait 240x320: the same pieces stacked.
// Moods are the twelve NxMood values of the engine; they only change the eye, the movement and a few props.
// Colours of both come from NX_LOOK (Mono, Dark, Color, Black-Red, White-Red).
#pragma once
// ---- the whole home screen ----
static void nxDrawHome2(NxMood m, const char* msg) {
  const bool land = SW >= SH;
  const bool alarm = (m == NXM_WARNING || m == NXM_ANGRY);
  const uint16_t tc = alarm ? nxRedUi() : C_FG;
  const int floorY = land ? 182 : SH - 76;
  const int speakY = floorY + 6, moodY = SH - 20;

  tft.fillScreen(C_BG);
  tft.drawRect(0, 2, SW, floorY, C_FG);
  tft.drawRect(1, 3, SW - 2, floorY - 2, C_FG);

  // clock, date
  char b[32];
  if (timeIsSet()) {
    struct tm nw = localNow();
    snprintf(b, sizeof(b), "%02d%c%02d", nw.tm_hour, ((millis() / 500) % 2) ? ':' : ' ', nw.tm_min);
  } else snprintf(b, sizeof(b), "--:--");
  pwText(b, 12, 10, C_FG, 3, true);
  if (timeIsSet()) {
    struct tm nw = localNow();
    static const char* const WD[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
    snprintf(b, sizeof(b), "%s %02d/%02d", WD[nw.tm_wday % 7], nw.tm_mon + 1, nw.tm_mday);
  } else snprintf(b, sizeof(b), "NO TIME");
  pwText(b, 12, 40, C_FG, 2, true);
  tft.fillRect(12, 60, 108, 2, C_FG);

  // weather
  int chipY;
  if (land) {
    if (wxHas) {
      wxIcon(wxCode, 32, 92, 2, C_FG);
      snprintf(b, sizeof(b), "%dC", (int)lroundf(wxTemp));
      pwText(b, 66, 74, C_FG, 2, true);
      String wt = wxText(wxCode);
      snprintf(b, sizeof(b), "%.11s", wt.c_str());
      pwText(b, 12, 114, C_DIM, 1, true);        // the character starts at x = 111
    } else pwText("no weather", 12, 84, C_DIM, 1, false);
    chipY = 146;
  } else {
    if (wxHas) {
      wxIcon(wxCode, SW - 36, 30, 1, C_FG);
      String wt = wxText(wxCode);
      snprintf(b, sizeof(b), "%dC %.5s", (int)lroundf(wxTemp), wt.c_str());
      pwText(b, SW - 8 - (int)strlen(b) * 12, 50, C_FG, 2, true);
    }
    chipY = 70;
  }
  // chips: Wi-Fi bars + name, Bluetooth, number of networks seen
  int lvl = 0;
  if (WiFi.status() == WL_CONNECTED) lvl = constrain((int)map(WiFi.RSSI(), -90, -50, 1, 4), 1, 4);
  for (int i = 0; i < 4; i++) {
    const int h = 4 + i * 3;
    tft.fillRect(12 + i * 6, chipY + 14 - h, 4, h, (i < lvl) ? C_FG : C_DIM);
  }
  if (wifiOK) snprintf(b, sizeof(b), "%.11s", cfgSSID.c_str());
  else snprintf(b, sizeof(b), "no Wi-Fi");
  pwText(b, 42, chipY + 3, C_FG, 1, true);
  if (land) {
    pwText(bleActive() ? "BT on" : "BT off", 12, chipY + 20, C_DIM, 1, false);
    snprintf(b, sizeof(b), "%d APs", (int)scanCount);
    pwText(b, 66, chipY + 20, C_DIM, 1, false);
  } else {
    snprintf(b, sizeof(b), "%s  %d APs", bleActive() ? "BT on" : "BT off", (int)scanCount);
    pwText(b, 42, chipY + 14, C_DIM, 1, false);
  }

  // floor, character, bubble
  // the right part of the 320x180 art. Its speech bubble (art x>=256, y<48) would cover the
  // weather in portrait, so that corner is clipped away there.
  const int cbx = land ? 0 : (SW - (NXA_W - NXA_SPLIT)) / 2 - NXA_SPLIT;
  const int top = floorY - NXA_H;
  if (land) {
    tft.setClipRect(0, 0, SW, floorY);
    nxDrawMood(m, cbx, top, false);
  } else {
    const int cut = cbx + 256;
    tft.setClipRect(0, 0, cut, floorY);
    nxDrawMood(m, cbx, top, false);
    tft.setClipRect(cut, top + 48, SW - cut, floorY - top - 48);
    nxDrawMood(m, cbx, top, false);
  }
  tft.clearClipRect();
  tft.fillRect(4, floorY, SW - 8, 2, C_FG);

  // speak bar
  nxSayUpdate(m, msg);
  tft.drawRect(0, speakY, SW, 30, C_FG);
  tft.drawRect(1, speakY + 1, SW - 2, 28, C_FG);
  char lines[2][40];
  const int maxc = (SW - 16) / 6;
  const int nl = nxWrap(nxSayBuf, maxc > 39 ? 39 : maxc, lines, 2);
  const int total = (int)strlen(nxSayBuf);
  int shown = (int)((millis() - nxSayT0) / 32);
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
    pwText(part, 8, speakY + 5 + i * 12, tc, 1, true);
    used += len + 1;
    if (shown >= total && i == nl - 1 && ((millis() / 400) % 2)) pwText("_", 8 + len * 6, speakY + 5 + i * 12, tc, 1, true);
  }

  // bottom bar: POWER (screen off) on the left, MENU on the right
  tft.drawRect(0, moodY - 2, SW, SH - moodY + 2, C_FG);
  tft.drawCircle(15, moodY + 9, 6, C_FG);
  tft.fillRect(12, moodY + 1, 7, 5, C_BG);      // gap at the top of the ring
  tft.fillRect(14, moodY + 1, 2, 9, C_FG);
  pwText("POWER", 28, moodY, C_FG, 2, true);
  pwText("MENU>", SW - 8 - 60, moodY, C_FG, 2, true);

  if (m == NXM_WARNING && (millis() % 833UL) < 458UL) {           // pulsing alert frame
    const uint16_t r = nxRedUi();
    tft.drawRect(0, 0, SW, SH, r);
    tft.drawRect(1, 1, SW - 2, SH - 2, r);
  }
}

// taps: the speak bar says the next sentence, the character gets petted
static bool nxHomeTap2(int x, int y) {
  const bool land = SW >= SH;
  const int floorY = land ? 182 : SH - 76;
  const int speakY = floorY + 6;
  if (y >= speakY && y < speakY + 30) { nxSayNext(); return true; }
  if (y >= 14 && y < floorY && x >= (land ? 124 : 36) && x < (land ? 300 : SW - 36)) { nxPet(); return true; }
  return false;
}

// ---- the face on the other screens (AI chat when empty, PWN stats) ----
// Not live: always the idle face of the character that is selected (Hood or Chibi), inside a border,
// so changing the character in Settings changes these faces too. (f and u are kept for the callers.)
void pwDrawFace(FaceId f, int cx, int cy, int u, uint16_t ink, uint16_t paper) {
  (void)f; (void)u;
  const int W = 88, H = 56;
  const int x0 = cx - W / 2, y0 = cy - H / 2;
  tft.fillRect(x0, y0, W, H, paper);
  tft.drawRect(x0, y0, W, H, ink);
  tft.drawRect(x0 + 1, y0 + 1, W - 2, H - 2, ink);
  lgfx::LovyanGFX* g = &nxGfx();
  g->setClipRect(x0 + 2, y0 + 2, W - 4, H - 4);
  {
    nxLoadMood((int)NXM_IDLE);
    if (nxSprOK) {
      const int ox = cx - (199 - NXA_SPLIT), oy = cy - 106;           // the face sits around (199,106) in the 320x180 art
      nxSprR.pushSprite(g, ox, oy, NX_KEY);
      const NxEyes& E = NXA_EYES[NXM_IDLE];                           // the little pupil of the idle eyes
      for (int i = 0; i < E.n; i++) {
        const NxEye& e = E.e[i];
        const int w = e.x1 - e.x0 + 1, h = e.y1 - e.y0 + 1;
        g->fillRect(e.x0 + (w - 1) / 2 - NXA_SPLIT + ox, e.y0 + (h - 1) / 2 + oy, 2, 2, nxCharInk());
      }
    }
  }
  g->clearClipRect();
}
