// ============================================================================
// nx_voice.h  -  what the NEXUS says in its dialog box on the home screen
//
// Not canned chatter only: every sentence is picked from what the device knows right now (the air around it,
// time of day, weather, how long it has been awake, what it remembers, how it feels) and from lines that belong
// to its current mood. Recent sentences are not repeated. The persona setting (Settings > AI personality)
// decides how talkative it is: Chatty uses everything, Calm uses about half of the facts, Quiet only a few
// short lines of its mood.
//
// #included by Nexus-S3.ino after nx_ai.h (uses its environment analysis, baselines and memory).
// ============================================================================
#pragma once
#include <stdarg.h>

#define NXV_B(m) (1u << (m))
static const uint32_t NXV_ALL   = (1u << NXM_COUNT) - 1u;
static const uint32_t NXV_CHAT  = NXV_B(NXM_IDLE) | NXV_B(NXM_ACTIVE) | NXV_B(NXM_COOL) | NXV_B(NXM_HAPPY) | NXV_B(NXM_LOVE) | NXV_B(NXM_SURPRISED) | NXV_B(NXM_DIZZY);
static const uint32_t NXV_ENV   = NXV_B(NXM_IDLE) | NXV_B(NXM_ACTIVE) | NXV_B(NXM_COOL) | NXV_B(NXM_DIZZY) | NXV_B(NXM_SURPRISED) | NXV_B(NXM_SAD);
static const uint32_t NXV_GOOD  = NXV_B(NXM_IDLE) | NXV_B(NXM_HAPPY) | NXV_B(NXM_LOVE) | NXV_B(NXM_COOL);
static const uint32_t NXV_ALARM = NXV_B(NXM_WARNING) | NXV_B(NXM_ANGRY);
static const uint32_t NXV_LOW   = NXV_B(NXM_SAD) | NXV_B(NXM_IDLE);

// the mood's own lines (the first three are the ones the Quiet persona uses)
static const char* const NXV_BANK[NXM_COUNT][10] = {
  /* idle      */ {"Hi, I'm Nexus.", "All systems nominal.", "Need anything?", "I'm listening to the air.", "Just keeping watch.", "Tap me if you're bored.", "Nothing to report. Good.", "Ask me anything in chat.", nullptr},
  /* active    */ {"I'm on it!", "Packets incoming!", "New networks spotted!", "Looking around...", "Tracking signals now.", "Focus mode: on.", nullptr},
  /* warning   */ {"Warning! Something is off.", "Please check me!", "Stay alert.", "I don't like this...", "Trouble in the air.", nullptr},
  /* update    */ {"Hold on, working...", "Almost there...", "Talking to the router.", "One moment please...", nullptr},
  /* sleep     */ {"zzz... recharging.", "Wake me if needed.", "Shh... sleeping.", "Dreaming of 5 GHz...", "zzz... zzz...", nullptr},
  /* happy     */ {"Yay! You came back!", "Life is good!", "Great job today!", "Everything works. Nice!", "I like this.", nullptr},
  /* love      */ {"You're my favorite human.", "Aww, thank you!", "I feel all warm inside.", "Best day ever!", nullptr},
  /* sad       */ {"It's so quiet here...", "I feel a bit lonely.", "No networks around.", "Can we find a signal?", "Hmm... not great.", nullptr},
  /* angry     */ {"Grr! Too many errors!", "That was rude!", "Who touched my config?!", "I'm not amused.", nullptr},
  /* surprised */ {"Whoa! What was that?", "Did you see that?!", "Something new!", "Oh! A new one!", nullptr},
  /* cool      */ {"Stealth mode: on.", "Nothing to see here.", "Quietly watching.", "Cool. Calm. Passive.", "I see you, signals.", nullptr},
  /* dizzy     */ {"Too many packets...", "Everything is spinning.", "So much noise!", "Busy busy busy...", nullptr},
};

struct NxVoicePool {
  char     t[44][64];
  uint8_t  n;
  uint8_t  mood;
  uint8_t  gate;          // 0 no facts, 1 half of them, 2 all
};

static void nxvAdd(NxVoicePool& p, uint32_t mask, const char* fmt, ...) {            // a line of the mood itself
  if (!((mask >> p.mood) & 1u) || p.n >= 44) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p.t[p.n], 64, fmt, ap);
  va_end(ap);
  p.n++;
}
static void nxvFact(NxVoicePool& p, uint32_t mask, const char* fmt, ...) {           // a fact: gated by the persona
  if (!((mask >> p.mood) & 1u) || p.n >= 44 || p.gate == 0) return;
  if (p.gate == 1 && (esp_random() & 1u)) return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(p.t[p.n], 64, fmt, ap);
  va_end(ap);
  p.n++;
}
static uint32_t nxvHash(const char* s) { uint32_t h = 5381; while (*s) h = h * 33 + (uint8_t)*s++; return h; }

// writes one sentence for `mood` into out; false only if there is nothing to say
bool nxVoiceLine(int mood, uint32_t counter, char* out, int n) {
  (void)counter;
  if (mood < 0 || mood >= NXM_COUNT || n < 8) return false;
  static NxVoicePool& P = *reinterpret_cast<NxVoicePool*>(heap_caps_calloc_prefer(1, sizeof(NxVoicePool), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  static uint32_t recent[10];
  static uint8_t recentHead = 0;
  P.n = 0;
  P.mood = (uint8_t)mood;
  const int per = constrain(aiPersona, 0, 2);
  P.gate = (per == 0) ? 2 : (per == 1 ? 1 : 0);

  // 1) the mood's own lines
  const int cap = (per == 2) ? 3 : 9;
  for (int i = 0; i < cap && NXV_BANK[mood][i]; i++) nxvAdd(P, NXV_ALL, "%s", NXV_BANK[mood][i]);
  if (per < 2 && nxAiUserName()[0]) {                              // it knows your name (told in the chat)
    nxvAdd(P, NXV_B(NXM_IDLE) | NXV_B(NXM_HAPPY) | NXV_B(NXM_COOL), "Hi %s!", nxAiUserName());
    nxvAdd(P, NXV_B(NXM_LOVE), "%s, you're the best.", nxAiUserName());
    nxvAdd(P, NXV_B(NXM_SAD), "Stay with me, %s?", nxAiUserName());
    nxvAdd(P, NXV_B(NXM_SLEEP), "Good night, %s...", nxAiUserName());
  }

  if (P.gate) {
    // 2) time of day
    int hr = -1, mn = 0;
    if (timeIsSet()) { struct tm tm = localNow(); hr = tm.tm_hour; mn = tm.tm_min; }
    if (hr >= 0) {
      if (hr < 5)       nxvFact(P, NXV_ALL & ~NXV_B(NXM_SLEEP) & ~NXV_ALARM, "It's late. Shouldn't you sleep?");
      else if (hr < 12) nxvFact(P, NXV_CHAT, "Good morning! Ready for today?");
      else if (hr < 18) nxvFact(P, NXV_CHAT, "Good afternoon.");
      else if (hr < 23) nxvFact(P, NXV_CHAT, "Good evening. How was your day?");
      else              nxvFact(P, NXV_CHAT, "Almost midnight...");
      nxvFact(P, NXV_B(NXM_SLEEP), "It's %02d:%02d. Shh...", hr, mn);
    }
    // 3) weather
    if (wxHas) {
      const int t = (int)lroundf(wxTemp);
      String tx = wxText(wxCode);
      nxvFact(P, NXV_CHAT | NXV_B(NXM_SAD), "%dC and %s outside.", t, tx.c_str());
      if (t <= 3)        nxvFact(P, NXV_CHAT | NXV_B(NXM_SAD), "Brr! Take a jacket.");
      else if (t >= 32)  nxvFact(P, NXV_CHAT | NXV_B(NXM_SAD), "So hot out there. Drink water!");
      if ((wxCode >= 51 && wxCode <= 67) || (wxCode >= 80 && wxCode <= 82)) nxvFact(P, NXV_CHAT | NXV_B(NXM_SAD), "Rain outside. Take an umbrella?");
      else if ((wxCode >= 71 && wxCode <= 77) || wxCode == 85 || wxCode == 86) nxvFact(P, NXV_CHAT | NXV_B(NXM_SAD), "Snow outside! Stay warm.");
      else if (wxCode >= 95) nxvFact(P, NXV_CHAT | NXV_ALARM, "Thunder outside. Stay in!");
      else if (wxCode == 0 && hr >= 7 && hr < 19) nxvFact(P, NXV_GOOD, "Clear skies. Go outside a bit?");
    }
    // 4) the air around me
    const AiEnv& e = aiEnv();
    if (e.n > 0) {
      nxvFact(P, NXV_ENV, "I can hear %d networks.", e.n);
      if (e.strongName[0]) nxvFact(P, NXV_ENV, "Strongest: %.14s (%d dBm).", e.strongName, e.strongRssi);
      if (e.open > 0)   nxvFact(P, NXV_ENV | NXV_ALARM, "%d open network%s nearby. Careful!", e.open, e.open == 1 ? "" : "s");
      if (e.legacy > 0) nxvFact(P, NXV_ENV | NXV_ALARM, "%d network%s still use old WEP/WPA.", e.legacy, e.legacy == 1 ? "" : "s");
      if (e.twins > 0)  nxvFact(P, NXV_ALARM | NXV_B(NXM_SURPRISED), "%d network name%s look copied. Verify!", e.twins, e.twins == 1 ? "" : "s");
      if (e.hidden > 0) nxvFact(P, NXV_ENV, "%d hidden network%s around.", e.hidden, e.hidden == 1 ? "" : "s");
      if (wifiOK && e.curCh && e.bestCh != e.curCh && e.curLoad > e.bestLoad * 1.5f + 0.5f)
        nxvFact(P, NXV_CHAT, "Channel %d is crowded. Try %d?", e.curCh, e.bestCh);
      float z = 0;
      if (baseZ(M_AP, (float)e.n, &z)) {
        if (z > 1.5f)       nxvFact(P, NXV_B(NXM_DIZZY) | NXV_B(NXM_SURPRISED) | NXV_B(NXM_ACTIVE), "Busier than usual for the %s.", AI_BLOCK[aiBlock()]);
        else if (z < -1.5f) nxvFact(P, NXV_LOW, "Quieter than usual for the %s.", AI_BLOCK[aiBlock()]);
      }
    }
    // 5) my link
    if (wifiConnecting)   nxvFact(P, NXV_B(NXM_UPDATE), "Joining %.14s...", cfgSSID.c_str());
    else if (wifiOK) {
      nxvFact(P, NXV_GOOD, "Connected to %.16s.", cfgSSID.c_str());
      if (WiFi.RSSI() < -75) nxvFact(P, NXV_LOW | NXV_B(NXM_UPDATE), "Signal is weak (%d dBm).", (int)WiFi.RSSI());
    } else {
      nxvFact(P, NXV_LOW | NXV_B(NXM_ACTIVE), "No Wi-Fi link right now.");
      nxvFact(P, NXV_LOW, "Where did the router go?");
    }
    if (pktMonRunning) nxvFact(P, NXV_B(NXM_COOL) | NXV_B(NXM_ACTIVE), "Listening on channel %d. Silent as a mouse.", (int)pktCurCh);
    // 6) bluetooth
    if (aiBleAt) {
      nxvFact(P, NXV_CHAT, "Last Bluetooth look: %d device%s, %lu min ago.", aiBleN, aiBleN == 1 ? "" : "s", (unsigned long)((millis() - aiBleAt) / 60000UL));
      if (aiBleTrk > 0) nxvFact(P, NXV_ALARM | NXV_B(NXM_SURPRISED), "%d tracker-like device%s near me!", aiBleTrk, aiBleTrk == 1 ? "" : "s");
    }
    // 7) growing up and remembering
    if (nxApsEver > 0) nxvFact(P, NXV_GOOD | NXV_B(NXM_ACTIVE), "I know %lu networks so far.", (unsigned long)nxApsEver);
    if (nxBoots > 1)   nxvFact(P, NXV_B(NXM_LOVE) | NXV_B(NXM_HAPPY) | NXV_B(NXM_IDLE), "We have met %lu times.", (unsigned long)nxBoots);
    {
      const unsigned long mins = (unsigned long)(millis() / 60000UL);
      if (mins < 90) nxvFact(P, NXV_B(NXM_IDLE) | NXV_B(NXM_SLEEP) | NXV_B(NXM_COOL), "Awake for %lu min.", mins);
      else           nxvFact(P, NXV_B(NXM_IDLE) | NXV_B(NXM_SLEEP) | NXV_B(NXM_COOL), "Awake for %lu h.", mins / 60UL);
    }
    const HistRec* hs = histNth(H_SNIFF, 0);
    if (hs) { String ag = aiAgo(hs->up); nxvFact(P, NXV_CHAT, "Last sniff: %.14s, %s ago.", hs->text, ag.c_str()); }
    const HistRec* ha = histNth(H_ALERT, 0);
    if (ha) { String ag = aiAgo(ha->up); nxvFact(P, NXV_ALARM | NXV_LOW, "Last alert was %s ago.", ag.c_str()); }
    // 8) my body
    if (ESP.getFreeHeap() < 60000) nxvFact(P, NXV_B(NXM_SAD) | NXV_B(NXM_DIZZY) | NXV_ALARM, "My memory is getting tight.");
    const int tc = (int)temperatureRead();
    if (tc >= 65) nxvFact(P, NXV_B(NXM_SAD) | NXV_B(NXM_DIZZY) | NXV_ALARM, "I am a bit warm (%dC).", tc);
    // 9) a nudge now and then
    nxvFact(P, NXV_B(NXM_IDLE) | NXV_B(NXM_HAPPY), "Ask me 'status' in chat.");
    nxvFact(P, NXV_B(NXM_IDLE) | NXV_B(NXM_COOL), "Try asking: best channel?");
    nxvFact(P, NXV_B(NXM_IDLE) | NXV_B(NXM_HAPPY) | NXV_B(NXM_COOL), "Tap me. I dare you.");
    nxvFact(P, NXV_CHAT, "Tap this box for another thought.");
  }

  if (P.n == 0) return false;
  // pick one that was not said recently
  uint8_t ok[44];
  int nok = 0;
  for (int i = 0; i < P.n; i++) {
    const uint32_t h = nxvHash(P.t[i]);
    bool seen = false;
    for (int k = 0; k < 10; k++) if (recent[k] == h) { seen = true; break; }
    if (!seen) ok[nok++] = (uint8_t)i;
  }
  const int pick = nok ? ok[esp_random() % (uint32_t)nok] : (int)(esp_random() % P.n);
  snprintf(out, n, "%s", P.t[pick]);
  recent[recentHead] = nxvHash(P.t[pick]);
  recentHead = (recentHead + 1) % 10;
  return true;
}
