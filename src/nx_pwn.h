// ============================================================================
// nx_pwn.h  -  NEXUS-S3 passive "Pwnagotchi-style" engine + PWN app screen
//
//   While the packet monitor hops channels, every received frame also feeds this engine:
//     * access-point inventory (SSID, BSSID, channel, RSSI, WPA/WEP/open) from beacons
//     * continuous client counting per AP (client MACs are only kept as salted hashes)
//     * attack hints: per-channel rate floods (deauth, auth, assoc, probes, with an adaptive baseline), rogue / evil-twin
//       access points (security profile, hardware, unknown AP for your own network) and KARMA-like probe answering
//     * mood / face reactions, persistent stats in NVS
//   Optional (off by default, toggled on the PWN > SET tab):
//     * AUTO sniff on the home screen, ESP-NOW "friends", CSV log and PCAP log on the SD card
//
//   100% passive. Nothing here transmits Wi-Fi frames (ESP-NOW friends only broadcast a tiny
//   name/level hello on your own channel). No deauth, no handshake capture: the PCAP file only
//   gets beacons, probe responses and deauth/disassoc frames, cut to 128 bytes. Data frames,
//   probe requests and EAPOL are never written.
//
// #included by Nexus-S3.ino after nx_pktmon.h; it relies on the sketch's own drawing helpers.
// ============================================================================
#pragma once

// forward declarations (defined further down; used by the rate check above them)
static void nxEventLocked(FaceId f, const char* msg, uint32_t ms);
static void nxPushAlertLocked(const char* msg);
void nxStreamToggle();
void nxStreamSetMode(uint8_t m);                       // defined in nx_stream.h

// ---------------------------------------------------------------- types & constants
static const int NX_AP_MAX     = 48;
static const int NX_CLI_SLOTS  = 512;
static const int NX_ALERT_N    = 8;
static const int NX_FRIEND_N   = 4;
static const int NX_PCAP_SLOTS = 24;
static const int NX_PCAP_SNAP  = 128;

enum NxSec : uint8_t { SEC_OPEN, SEC_WEP, SEC_WPA, SEC_WPA2, SEC_WPA3, SEC_UNK };
static const char* const NX_SEC_NAME[6] = {"OPEN", "WEP", "WPA", "WPA2", "WPA3", "?"};

struct NxAP {
  uint8_t  bssid[6];
  char     ssid[33];
  uint8_t  ch;
  int8_t   rssi;
  uint8_t  sec;
  bool     used;
  bool     twin;
  uint8_t  flags;                 // bit0 802.1X (enterprise), bit1 OWE
  uint16_t bint;                  // beacon interval (TU)
  uint16_t clients;
  uint16_t beacons;
  uint32_t first, last, lastCap;
};

struct NxAlert  { char msg[44]; uint32_t ms; };
struct NxFriend { char name[12]; uint16_t aps; int8_t rssi; uint32_t last; };
struct NxPcapRec { uint32_t sec, usec, caplen, origlen; uint8_t data[NX_PCAP_SNAP]; };
struct __attribute__((packed)) NxHello { uint8_t magic[4]; char name[12]; uint16_t aps; };
struct __attribute__((packed)) NxPcapHdr { uint32_t magic; uint16_t vmaj, vmin; int32_t tz; uint32_t sig, snap, net; };

// ---------------------------------------------------------------- state
static portMUX_TYPE nxMux = portMUX_INITIALIZER_UNLOCKED;
NX_PSRAM_ARRAY(NxAP, nxAP, NX_AP_MAX);
static int      nxApUsed = 0;
NX_PSRAM_ARRAY(uint32_t, nxCli, NX_CLI_SLOTS);
static int      nxCliUsed = 0;
static uint32_t nxSalt = 0;
static uint32_t nxClientsSeen = 0, nxDeauthTotal = 0, nxNewApSession = 0, nxTwinTotal = 0;


static const char* nxMgmtName(uint8_t sub) {
  switch (sub) { case 0: return "ASSOC-REQ"; case 1: return "ASSOC-RESP";
    case 2: return "REASSOC-REQ"; case 3: return "REASSOC-RESP";
    case 4: return "PROBE-REQ"; case 5: return "PROBE-RESP";
    case 11: return "AUTH"; case 10: return "DEAUTH"; case 12: return "DISASSOC"; default: return "MGMT"; }
}

static NxAlert  nxAlerts[NX_ALERT_N];
static int      nxAlertCount = 0;

static uint32_t nxEventUntil = 0;
static FaceId   nxEventFace = FACE_AWAKE;
static char     nxEventMsg[40];

static NxFriend nxFriends[NX_FRIEND_N];

// persistent stats (NVS namespace "nxpwn")
static Preferences nxPrefs;
static uint32_t nxUpBase = 0, nxBoots = 0, nxApsEver = 0;
static uint8_t  nxBloom[512];
static bool     nxBloomDirty = false;
static bool     nxAutoOn = false, nxPeersOn = false, nxCsvOn = false, nxPcapOn = false;
static uint8_t  nxScanMode = 1;            // background look: 0 Off, 1 Light (Wi-Fi every 3 min), 2 Normal (Wi-Fi 90 s + BLE glance every 2 min)
static bool     nxStreamOn = false;        // live screen (nx_stream.h)
static uint8_t  nxStreamMode = 0;          // 0 = over Wi-Fi (browser), 1 = over USB (nexus_usb.html)
static const char* const NX_SCAN_NAME[3] = {"Off", "Light", "Normal"};
uint32_t nxScanGapMs() { return nxScanMode == 2 ? 90000UL : 180000UL; }

// auto-sniff
static bool     nxAutoRunning = false;
static uint32_t nxAutoT = 0;
static const uint32_t NX_AUTO_SNIFF_MS = 45000UL;
static const uint32_t NX_AUTO_REST_MS  = 120000UL;

// ESP-NOW friends
static bool     nxNowUp = false;
static uint32_t nxNowSentAt = 0, nxNowTry = 0;
static char     nxName[12] = "";
static const uint8_t NX_BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// logging
NX_PSRAM_ARRAY(NxPcapRec, nxPcapRing, NX_PCAP_SLOTS);
static int       nxPcapHead = 0, nxPcapTail = 0, nxPcapCount = 0;
static volatile bool nxPcapActive = false;
static File      nxPcapFile;
static uint32_t  nxPcapFlushAt = 0;
static uint32_t  nxCsvLastMs = 0;

// PWN screen
static int  pwnTab = 0, pwnApScroll = 0, pwnSort = 0, pwnNote = 0;
static char pwnMsg[44] = "";
NX_PSRAM_ARRAY(NxAP, nxView, NX_AP_MAX);
static int     nxViewN = 0;
static uint8_t nxOrder[NX_AP_MAX];

// ---------------------------------------------------------------- small helpers
static uint32_t nxFnv(const uint8_t* d, int n, uint32_t seed) {
  uint32_t h = 2166136261u ^ seed;
  for (int i = 0; i < n; i++) { h ^= d[i]; h *= 16777619u; }
  return h;
}


uint32_t nxUpTotal()    { return nxUpBase + millis() / 1000UL; }
int      nxApCountNow() { return nxApUsed; }
int      nxTopChannel() {
  if (pktMonRunning) return (int)pktCurCh;
  return (WiFi.status() == WL_CONNECTED) ? (int)WiFi.channel() : 0;
}

static void nxStamp(char* out, int n) {
  if (timeIsSet()) {
    struct tm t = localNow();
    snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
  } else {
    snprintf(out, n, "t+%lus", (unsigned long)(millis() / 1000UL));
  }
}

// event + alert helpers (the "Locked" ones expect nxMux to be held)
static void nxEventLocked(FaceId f, const char* msg, uint32_t ms) {
  nxEventFace = f;
  snprintf(nxEventMsg, sizeof(nxEventMsg), "%s", msg);
  nxEventUntil = millis() + ms;
}

static void nxPushAlertLocked(const char* msg) {
  memmove(&nxAlerts[1], &nxAlerts[0], sizeof(NxAlert) * (NX_ALERT_N - 1));
  snprintf(nxAlerts[0].msg, sizeof(nxAlerts[0].msg), "%s", msg);
  nxAlerts[0].ms = millis();
  if (nxAlertCount < NX_ALERT_N) nxAlertCount++;
}

// ---------------------------------------------------------------- beacon parsing
static void nxParseTags(const uint8_t* p, int len, char* ssid, uint8_t* dsch, uint8_t* sec, uint8_t* flags, uint16_t* bint) {
  ssid[0] = 0;
  *dsch = 0;
  *sec = SEC_UNK;
  *flags = 0;
  *bint = (uint16_t)(p[32] | (p[33] << 8));
  const bool privacy = (p[34] & 0x10) != 0;       // capability info, bit 4
  bool rsn = false, sae = false, wpa = false, haveSsid = false;
  int o = 36;
  while (o + 2 <= len) {
    const int id = p[o], l = p[o + 1];
    if (o + 2 + l > len) break;
    const uint8_t* d = p + o + 2;
    if (id == 0 && !haveSsid) {
      haveSsid = true;
      bool allZero = true;
      const int m = (l < 32) ? l : 32;
      for (int i = 0; i < m; i++) {
        if (d[i]) allZero = false;
        ssid[i] = (d[i] >= 32 && d[i] < 127) ? (char)d[i] : '?';
      }
      ssid[m] = 0;
      if (l == 0 || allZero) snprintf(ssid, 33, "<hidden>");
    } else if (id == 3 && l >= 1) {
      *dsch = d[0];
    } else if (id == 48 && l >= 8) {                // RSN element: look for SAE (WPA3) in the AKM list
      rsn = true;
      int q = 6;                                    // version(2) + group cipher(4)
      if (q + 2 <= l) {
        const int pc = d[q] | (d[q + 1] << 8);
        q += 2 + pc * 4;
        if (q + 2 <= l) {
          const int ac = d[q] | (d[q + 1] << 8);
          q += 2;
          for (int k = 0; k < ac && q + 4 <= l; k++, q += 4) {
            if (d[q] == 0x00 && d[q + 1] == 0x0F && d[q + 2] == 0xAC) {
              const uint8_t t = d[q + 3];
              if (t == 8 || t == 9) sae = true;
              else if (t == 1 || t == 3 || t == 5 || t == 11 || t == 12) *flags |= 1;     // 802.1X family
              else if (t == 18) *flags |= 2;                                             // OWE
            }
          }
        }
      }
    } else if (id == 221 && l >= 30 && d[0] == 0xFA && d[1] == 0x0B && d[2] == 0xBC && d[3] == 0x0D) {
      detFeedRid(d + 5, l - 5, 0);                  // drone Remote ID in a Wi-Fi beacon
    } else if (id == 221 && l >= 4 && d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 0x01) {
      wpa = true;
    }
    o += 2 + l;
  }
  if (rsn)          *sec = sae ? SEC_WPA3 : SEC_WPA2;
  else if (wpa)     *sec = SEC_WPA;
  else if (privacy) *sec = SEC_WEP;
  else              *sec = SEC_OPEN;
}

// ---------------------------------------------------------------- AP table (nxMux must be held)
static int nxFindAP(const uint8_t* bssid) {
  for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used && memcmp(nxAP[i].bssid, bssid, 6) == 0) return i;
  return -1;
}

static void nxCliClear() {
  memset(nxCli, 0, sizeof(nxCli));
  nxCliUsed = 0;
  for (int i = 0; i < NX_AP_MAX; i++) nxAP[i].clients = 0;
}

static int nxAllocAP() {
  for (int i = 0; i < NX_AP_MAX; i++) if (!nxAP[i].used) { nxApUsed++; return i; }
  int oldest = 0;
  for (int i = 1; i < NX_AP_MAX; i++) if ((int32_t)(nxAP[i].last - nxAP[oldest].last) < 0) oldest = i;
  nxCliClear();                                     // stale client keys point at slot indexes
  return oldest;
}

static bool nxCliAdd(int apIdx, const uint8_t* mac) {
  const uint32_t h = nxFnv(mac, 6, nxSalt);
  const uint32_t key = (h & 0x00FFFFFFu) | ((uint32_t)(apIdx + 1) << 24);
  const uint32_t start = (h >> 5) % NX_CLI_SLOTS;
  for (int k = 0; k < NX_CLI_SLOTS; k++) {
    const uint32_t s = (start + k) % NX_CLI_SLOTS;
    if (nxCli[s] == key) return false;
    if (nxCli[s] == 0) {
      if (nxCliUsed >= NX_CLI_SLOTS * 7 / 10) return false;       // table is nearly full: stop counting
      nxCli[s] = key;
      nxCliUsed++;
      return true;
    }
  }
  return false;
}

// "have we ever seen this BSSID" memory: a 4096-bit bloom filter kept in NVS
static bool nxBloomTestSet(const uint8_t* mac) {
  bool all = true;
  for (int k = 0; k < 3; k++) {
    const uint32_t h = nxFnv(mac, 6, 0x9E3779B1u * (uint32_t)(k + 1)) % 4096u;
    if (!(nxBloom[h >> 3] & (1u << (h & 7)))) { all = false; nxBloom[h >> 3] |= (uint8_t)(1u << (h & 7)); }
  }
  if (!all) nxBloomDirty = true;
  return all;
}

// ---- trusted BSSIDs of the network this device normally joins (learned while connected, kept in NVS)
static uint8_t  nxTrust[4][6];
static uint8_t  nxTrustN = 0, nxTrustNext = 0;
static uint32_t nxTrustH = 0;                       // hash of the SSID they belong to
static bool     nxTrustDirty = false;

static bool nxTrustHas(const uint8_t* b) {
  for (int i = 0; i < nxTrustN; i++) if (memcmp(nxTrust[i], b, 6) == 0) return true;
  return false;
}
static bool nxOuiEq(const uint8_t* a, const uint8_t* b) {          // vendor prefix, ignoring the locally-administered bit
  return ((a[0] ^ b[0]) & 0xFD) == 0 && a[1] == b[1] && a[2] == b[2];
}

// alert kinds share one cool-down table (each kind can fire every N ms, other kinds are not muted by it)
enum { NA_RATE0 = 0, NA_PROFILE = 5, NA_KARMA = 6, NA_UNKNOWN = 7, NA_CLONE = 8, NA_N = 9 };
static uint32_t nxAlertAt[NA_N];
static bool nxCool(int kind, uint32_t gapMs) {                      // nxMux must be held
  const uint32_t now = millis();
  if (nxAlertAt[kind] != 0 && now - nxAlertAt[kind] < gapMs) return false;
  nxAlertAt[kind] = now ? now : 1;
  return true;
}

// security family: 0 open, 1 legacy (WEP/WPA), 2 personal (WPA2/3-PSK/SAE), 3 enterprise (802.1X), 4 OWE
static uint8_t nxFamily(const NxAP& x) {
  if (x.flags & 2) return 4;
  if (x.sec == SEC_OPEN) return 0;
  if (x.sec == SEC_WEP || x.sec == SEC_WPA) return 1;
  return (x.flags & 1) ? 3 : 2;
}
static bool nxFamSame(uint8_t a, uint8_t b) { return a == b || (a <= 4 && b <= 4 && (a == 0 || a == 4) && (b == 0 || b == 4)); }

static void nxCheckTwinLocked(int idx) {
  NxAP& a = nxAP[idx];
  if (a.ssid[0] == 0 || strcmp(a.ssid, "<hidden>") == 0 || a.sec == SEC_UNK) return;
  const uint32_t now = millis();
  const uint8_t fa = nxFamily(a);

  // 1) an AP that carries the name of MY network but is not one of its known access points
  if (!a.twin && nxTrustN > 0 && cfgSSID.length() && strcmp(a.ssid, cfgSSID.c_str()) == 0 && !nxTrustHas(a.bssid)) {
    bool ouiKnown = false, famBad = false;
    for (int t = 0; t < nxTrustN; t++) {
      if (nxOuiEq(nxTrust[t], a.bssid)) ouiKnown = true;
      const int j = nxFindAP(nxTrust[t]);
      if (j >= 0 && nxAP[j].sec != SEC_UNK && !nxFamSame(nxFamily(nxAP[j]), fa)) famBad = true;
    }
    if (!ouiKnown || famBad) {
      a.twin = true;
      nxTwinTotal++;
      if (nxCool(NA_UNKNOWN, 60000UL)) {
        char m[48];
        snprintf(m, sizeof(m), "UNKNOWN AP %.14s ..%02X%02X %s", a.ssid, a.bssid[4], a.bssid[5], NX_SEC_NAME[a.sec]);
        nxPushAlertLocked(m);
        nxEventLocked(FACE_INTENSE, "Unknown AP uses my network name", 8000);
      }
      return;
    }
  }

  // 2) two APs with the same name that do not look like one network
  for (int j = 0; j < NX_AP_MAX; j++) {
    if (j == idx || !nxAP[j].used) continue;
    NxAP& b = nxAP[j];
    if (b.sec == SEC_UNK || strcmp(a.ssid, b.ssid) != 0) continue;
    if (now - b.last > 600000UL) continue;                           // not seen for 10 min: not around any more
    if (a.twin && b.twin) continue;
    const uint8_t fb = nxFamily(b);
    char m[48];
    if (!nxFamSame(fa, fb)) {                                         // same name, different security family
      a.twin = b.twin = true;
      nxTwinTotal++;
      snprintf(m, sizeof(m), "PROFILE %.16s %s/%s", a.ssid, NX_SEC_NAME[a.sec], NX_SEC_NAME[b.sec]);
      nxPushAlertLocked(m);
      nxEventLocked(FACE_INTENSE, "SSID security profile mismatch (verify)", 8000);
    } else if (!nxOuiEq(a.bssid, b.bssid) && a.bint && b.bint && a.bint != b.bint) {
      a.twin = b.twin = true;                                         // same name + security, other maker AND other beacon timing
      nxTwinTotal++;
      if (nxCool(NA_CLONE, 30000UL)) {
        snprintf(m, sizeof(m), "CLONE? %.16s ..%02X%02X/..%02X%02X", a.ssid, a.bssid[4], a.bssid[5], b.bssid[4], b.bssid[5]);
        nxPushAlertLocked(m);
        nxEventLocked(FACE_INTENSE, "Same name, different hardware (verify)", 8000);
      }
    }
  }
}

// ---- KARMA-like behaviour: ONE transmitter answers probe requests with many different network names
struct NxKarma { uint8_t bssid[6]; uint32_t h[6]; uint8_t n; uint32_t t0; bool used; };
static NxKarma nxKarma[4];
static void nxKarmaNote(const uint8_t* bssid, const char* ssid) {     // nxMux must be held
  if (!ssid[0] || strcmp(ssid, "<hidden>") == 0) return;
  const uint32_t now = millis();
  int k = -1, oldest = 0;
  for (int i = 0; i < 4; i++) {
    if (nxKarma[i].used && memcmp(nxKarma[i].bssid, bssid, 6) == 0) { k = i; break; }
    if (!nxKarma[i].used) { oldest = i; break; }
    if ((int32_t)(nxKarma[i].t0 - nxKarma[oldest].t0) < 0) oldest = i;
  }
  if (k < 0) { k = oldest; memset(&nxKarma[k], 0, sizeof(NxKarma)); memcpy(nxKarma[k].bssid, bssid, 6); nxKarma[k].used = true; nxKarma[k].t0 = now; }
  NxKarma& e = nxKarma[k];
  if (now - e.t0 > 30000UL) { e.n = 0; e.t0 = now; }
  const uint32_t h = nxFnv((const uint8_t*)ssid, (int)strlen(ssid), 0x5EED);
  for (int i = 0; i < e.n; i++) if (e.h[i] == h) return;
  if (e.n < 6) e.h[e.n++] = h;
  if (e.n >= 5 && nxCool(NA_KARMA, 60000UL)) {
    char m[48];
    snprintf(m, sizeof(m), "KARMA-LIKE ..%02X%02X %d SSIDs/30s", bssid[4], bssid[5], (int)e.n);
    nxPushAlertLocked(m);
    nxEventLocked(FACE_INTENSE, "One device answers many network names", 8000);
  }
}

// ---------------------------------------------------------------- pcap ring (beacons, probe responses, deauth only)
static void nxPcapPush(const uint8_t* p, int len) {
  if (!nxPcapActive) return;
  int origlen = len > 4 ? len - 4 : len;              // the driver includes the 4 FCS bytes
  int cap = origlen < NX_PCAP_SNAP ? origlen : NX_PCAP_SNAP;
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  uint32_t sec = (uint32_t)tv.tv_sec, usec = (uint32_t)tv.tv_usec;
  if (sec < 1700000000UL) { const uint32_t m = millis(); sec = m / 1000UL; usec = (m % 1000UL) * 1000UL; }
  portENTER_CRITICAL(&nxMux);
  if (nxPcapCount < NX_PCAP_SLOTS) {
    NxPcapRec& r = nxPcapRing[nxPcapHead];
    r.sec = sec; r.usec = usec; r.caplen = (uint32_t)cap; r.origlen = (uint32_t)origlen;
    memcpy(r.data, p, (size_t)cap);
    nxPcapHead = (nxPcapHead + 1) % NX_PCAP_SLOTS;
    nxPcapCount++;
  }
  portEXIT_CRITICAL(&nxMux);
}

static void nxHandleBeacon(const uint8_t* p, int len, int8_t rssi, int ch, bool isBeacon) {
  if (len < 40) return;
  const uint8_t* bssid = p + 16;
  char ssid[33];
  uint8_t dsch = 0, sec = SEC_UNK, fl = 0;
  uint16_t bint = 0;
  nxParseTags(p, len, ssid, &dsch, &sec, &fl, &bint);
  const uint32_t now = millis();
  bool capture = false;

  portENTER_CRITICAL(&nxMux);
  int idx = nxFindAP(bssid);
  bool isNew = false;
  if (idx < 0) {
    idx = nxAllocAP();
    NxAP& n = nxAP[idx];
    memset(&n, 0, sizeof(n));
    memcpy(n.bssid, bssid, 6);
    n.used = true;
    n.first = now;
    n.rssi = rssi;
    isNew = true;
  }
  NxAP& a = nxAP[idx];
  const uint8_t oldSec = a.sec;
  const uint8_t oldFl = a.flags;
  const bool hid = strcmp(ssid, "<hidden>") == 0;
  const bool aHid = (a.ssid[0] == 0) || strcmp(a.ssid, "<hidden>") == 0;
  if (!isBeacon) nxKarmaNote(bssid, ssid);                            // probe responses: does this one answer to everything?
  if (isNew) snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);
  else if (isBeacon && ssid[0] && !(hid && !aHid)) snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);     // a hidden beacon never erases a known name
  else if (!isBeacon && aHid && ssid[0] && !hid) snprintf(a.ssid, sizeof(a.ssid), "%s", ssid);       // a probe response only fills a gap
  if (isBeacon || isNew) {                                            // only beacons describe the AP (answers to probes can be forged per request)
    a.ch  = dsch ? dsch : (uint8_t)ch;
    a.sec = sec;
    a.flags = fl;
    a.bint = bint;
  }
  a.rssi = (int8_t)(((int)a.rssi * 3 + (int)rssi) / 4);
  a.last = now;
  if (isBeacon && a.beacons < 65535) a.beacons++;
  if (isNew) {
    nxNewApSession++;
    if (!nxBloomTestSet(bssid)) { nxApsEver++; }
    char m[40];
    snprintf(m, sizeof(m), "New AP: %.22s", a.ssid[0] ? a.ssid : "<hidden>");
    nxEventLocked(FACE_EXCITED, m, 3500);
  }
  if (isNew || (isBeacon && (oldSec != sec || oldFl != fl))) nxCheckTwinLocked(idx);
  if (nxPcapActive && (isNew || now - a.lastCap > 30000UL)) { a.lastCap = now; capture = true; }
  portEXIT_CRITICAL(&nxMux);

  if (capture) nxPcapPush(p, len);
}

// ---- rate engine: frames are counted per channel, and judged per channel against the time the radio really listened there.
// A hopping radio hears each channel only for a few % of the time, so "frames per 5 s" would hide a flood; "frames per
// second of listening" does not. Each channel also learns what is normal around it (slow average) and the alarm level
// is the larger of a fixed floor and 4x that average.
enum { NK_DEAUTH, NK_AUTH, NK_ASSOC, NK_PREQ, NK_PRESP, NK_N };
static const float    NK_FLOOR[NK_N]  = {4.0f, 6.0f, 6.0f, 25.0f, 10.0f};   // frames/s that are never normal
static const uint16_t NK_MINCNT[NK_N] = {8, 12, 12, 40, 20};               // and at least this many in the window
static const char* const NK_NAME[NK_N] = {"DEAUTH", "AUTH", "ASSOC", "PROBE-REQ", "PROBE-RESP"};
static const uint32_t NK_WINDOW_MS = 1500;                                  // listening time per verdict
struct NxChWin {
  uint32_t listenMs;
  uint16_t cnt[NK_N];
  uint16_t bcast;                                                           // deauths sent to everyone
  uint8_t  cand[6];                                                         // most frequent deauth BSSID (majority vote)
  uint8_t  candN, reason;
  float    base[NK_N];
};
static NxChWin nxWin[15];

static void nxRateNote(uint8_t sub, const uint8_t* p, int len, int ch) {
  int k;
  switch (sub) {
    case 10: case 12: k = NK_DEAUTH; break;
    case 11: k = NK_AUTH; break;
    case 0: case 2: k = NK_ASSOC; break;
    case 4: k = NK_PREQ; break;
    case 5: k = NK_PRESP; break;
    default: return;
  }
  if (ch < 1 || ch > 14) return;
  portENTER_CRITICAL(&nxMux);
  NxChWin& w = nxWin[ch];
  if (w.cnt[k] < 65535) w.cnt[k]++;
  if (k == NK_DEAUTH) {
    if (p[4] & 1) { if (w.bcast < 65535) w.bcast++; }
    if (w.candN == 0) { memcpy(w.cand, p + 16, 6); w.candN = 1; }
    else if (memcmp(w.cand, p + 16, 6) == 0) { if (w.candN < 255) w.candN++; }
    else w.candN--;
    if (len >= 26) w.reason = p[24];
  }
  portEXIT_CRITICAL(&nxMux);
}

// called by the hop task after every dwell: "the radio listened on `ch` for `ms`"
static void nxDwell(int ch, uint32_t ms) {
  if (ch < 1 || ch > 14) return;
  portENTER_CRITICAL(&nxMux);
  NxChWin& w = nxWin[ch];
  w.listenMs += ms;
  if (w.listenMs >= NK_WINDOW_MS) {
    const float sec = (float)w.listenMs / 1000.0f;
    for (int k = 0; k < NK_N; k++) {
      const float rate = (float)w.cnt[k] / sec;
      float thr = w.base[k] * 4.0f;
      if (thr < NK_FLOOR[k]) thr = NK_FLOOR[k];
      if (w.cnt[k] >= NK_MINCNT[k] && rate >= thr) {
        if (nxCool(NA_RATE0 + k, 30000UL)) {
          char m[48];
          if (k == NK_DEAUTH) {
            const int ai = w.candN ? nxFindAP(w.cand) : -1;
            snprintf(m, sizeof(m), "DEAUTH CH%d %d/s%s R%d %.10s", ch, (int)rate, (w.bcast * 2 > w.cnt[k]) ? " BC" : "", (int)w.reason,
                     ai >= 0 ? nxAP[ai].ssid : "");
          } else {
            snprintf(m, sizeof(m), "%s FLOOD CH%d %d/s", NK_NAME[k], ch, (int)rate);
          }
          nxPushAlertLocked(m);
          nxEventLocked(FACE_INTENSE, m, 8000);
        }
      } else {
        w.base[k] = w.base[k] * 0.8f + rate * 0.2f;                       // learn only from quiet windows
      }
    }
    memset(w.cnt, 0, sizeof(w.cnt));
    w.bcast = 0; w.candN = 0; w.listenMs = 0;
  }
  portEXIT_CRITICAL(&nxMux);
}

static void nxHandleDeauth(const uint8_t* p, int len, int ch) {
  (void)ch;
  portENTER_CRITICAL(&nxMux);
  nxDeauthTotal++;
  portEXIT_CRITICAL(&nxMux);
  nxPcapPush(p, len);
}

static void nxHandleData(const uint8_t* p) {
  const uint8_t fc1 = p[1];
  const bool toDS = (fc1 & 1) != 0, fromDS = (fc1 & 2) != 0;
  const uint8_t *bss, *sta;
  if (toDS && !fromDS)      { bss = p + 4;  sta = p + 10; }
  else if (fromDS && !toDS) { bss = p + 10; sta = p + 4;  }
  else return;
  if (sta[0] & 1) return;                            // multicast / broadcast
  portENTER_CRITICAL(&nxMux);
  const int idx = nxFindAP(bss);
  if (idx >= 0 && nxCliAdd(idx, sta)) {
    if (nxAP[idx].clients < 65535) nxAP[idx].clients++;
    nxClientsSeen++;
  }
  portEXIT_CRITICAL(&nxMux);
}

// An access point learned from a normal Wi-Fi scan (background scan of the local AI): same table, same events
void nxIngestAP(const uint8_t* bssid, const char* ssid, int ch, int rssi, uint8_t sec) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&nxMux);
  int idx = nxFindAP(bssid);
  bool isNew = false;
  if (idx < 0) {
    idx = nxAllocAP();
    NxAP& n = nxAP[idx];
    memset(&n, 0, sizeof(n));
    memcpy(n.bssid, bssid, 6);
    n.used = true;
    n.first = now;
    n.rssi = (int8_t)rssi;
    isNew = true;
  }
  NxAP& a = nxAP[idx];
  const uint8_t oldSec = a.sec;
  if (ssid && ssid[0]) snprintf(a.ssid, sizeof(a.ssid), "%.32s", ssid);
  else if (isNew)      snprintf(a.ssid, sizeof(a.ssid), "<hidden>");
  a.ch = (uint8_t)ch;
  if (!isNew) a.rssi = (int8_t)(((int)a.rssi * 3 + rssi) / 4);
  a.sec = sec;
  a.last = now;
  if (isNew) {
    nxNewApSession++;
    if (!nxBloomTestSet(bssid)) { nxApsEver++; }
    char m[40];
    snprintf(m, sizeof(m), "New AP: %.22s", a.ssid);
    nxEventLocked(FACE_EXCITED, m, 3500);
  }
  if (isNew || oldSec != sec) nxCheckTwinLocked(idx);
  portEXIT_CRITICAL(&nxMux);
}

// called by the packet monitor for every frame (Wi-Fi driver task)
static void nxSniff(const uint8_t* p, int len, int8_t rssi, int ch, uint8_t type) {
  (void)type;
  if (len < 24) return;
  detFeedFrame(p, len, rssi);
  const uint8_t ft = (p[0] >> 2) & 3, sub = (p[0] >> 4) & 15;
  if (ft == 0) {
    if (sub == 8 || sub == 5) nxHandleBeacon(p, len, rssi, ch, sub == 8);
    else if (sub == 10 || sub == 12) nxHandleDeauth(p, len, ch);
    nxRateNote(sub, p, len, ch);
  } else if (ft == 2) {
    nxHandleData(p);
  }
}

// ---------------------------------------------------------------- persistence
static void nxStatsSave() {
  nxPrefs.putUInt("up", nxUpTotal());
  nxPrefs.putUInt("aps", nxApsEver);
  if (nxBloomDirty) { nxPrefs.putBytes("bloom", nxBloom, sizeof(nxBloom)); nxBloomDirty = false; }
}

static void nxSaveFlags() {
  nxPrefs.putBool("auto", nxAutoOn);
  nxPrefs.putBool("peers", nxPeersOn);
  nxPrefs.putBool("csv", nxCsvOn);
  nxPrefs.putBool("pcap", nxPcapOn);
  nxPrefs.putUChar("scanm", nxScanMode);
}

// ---------------------------------------------------------------- SD logging
static void nxLogCsv() {
  if (!nxCsvOn || !sdOK) return;
  NX_PSRAM_ARRAY(NxAP, tmp, NX_AP_MAX);
  int n = 0;
  portENTER_CRITICAL(&nxMux);
  for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used && (int32_t)(nxAP[i].last - nxCsvLastMs) >= 0) tmp[n++] = nxAP[i];
  portEXIT_CRITICAL(&nxMux);
  if (n == 0) return;
  SD.mkdir("/nexus");
  const bool fresh = !SD.exists("/nexus/aps.csv");
  File f = SD.open("/nexus/aps.csv", FILE_APPEND);
  if (!f) { snprintf(pwnMsg, sizeof(pwnMsg), "cannot write aps.csv"); return; }
  if (fresh) f.println("time,ssid,bssid,channel,rssi,security,clients");
  char stamp[24];
  nxStamp(stamp, sizeof(stamp));
  for (int i = 0; i < n; i++) {
    char ss[34];
    snprintf(ss, sizeof(ss), "%s", tmp[i].ssid);
    for (char* c = ss; *c; c++) if (*c == '"' || *c == ',') *c = '\'';
    char line[160];
    snprintf(line, sizeof(line), "%s,\"%s\",%02X:%02X:%02X:%02X:%02X:%02X,%u,%d,%s,%u", stamp, ss,
             tmp[i].bssid[0], tmp[i].bssid[1], tmp[i].bssid[2], tmp[i].bssid[3], tmp[i].bssid[4], tmp[i].bssid[5],
             (unsigned)tmp[i].ch, (int)tmp[i].rssi, NX_SEC_NAME[tmp[i].sec], (unsigned)tmp[i].clients);
    f.println(line);
  }
  f.close();
  nxCsvLastMs = millis();
  snprintf(pwnMsg, sizeof(pwnMsg), "logged %d APs to aps.csv", n);
}

static void nxPcapOpen() {
  if (!sdOK) return;
  SD.mkdir("/nexus");
  SD.mkdir("/nexus/pcap");
  const uint32_t num = nxPrefs.getUInt("pcapn", 0) + 1;
  nxPrefs.putUInt("pcapn", num);
  char path[40];
  snprintf(path, sizeof(path), "/nexus/pcap/cap_%04lu.pcap", (unsigned long)num);
  nxPcapFile = SD.open(path, FILE_WRITE);
  if (!nxPcapFile) { snprintf(pwnMsg, sizeof(pwnMsg), "cannot open pcap file"); return; }
  NxPcapHdr h;
  h.magic = 0xA1B2C3D4u; h.vmaj = 2; h.vmin = 4; h.tz = 0; h.sig = 0; h.snap = NX_PCAP_SNAP; h.net = 105;   // 105 = IEEE 802.11
  nxPcapFile.write((const uint8_t*)&h, sizeof(h));
  portENTER_CRITICAL(&nxMux);
  nxPcapHead = nxPcapTail = nxPcapCount = 0;
  portEXIT_CRITICAL(&nxMux);
  nxPcapActive = true;
}

static void nxPcapPump(bool all) {
  if (!nxPcapActive || !nxPcapFile) return;
  int budget = all ? 1000 : 8;
  while (budget-- > 0) {
    NxPcapRec r;
    bool got = false;
    portENTER_CRITICAL(&nxMux);
    if (nxPcapCount > 0) {
      r = nxPcapRing[nxPcapTail];
      nxPcapTail = (nxPcapTail + 1) % NX_PCAP_SLOTS;
      nxPcapCount--;
      got = true;
    }
    portEXIT_CRITICAL(&nxMux);
    if (!got) break;
    nxPcapFile.write((const uint8_t*)&r, 16);          // sec, usec, caplen, origlen
    nxPcapFile.write(r.data, r.caplen);
  }
  if (all || millis() - nxPcapFlushAt > 2000) { nxPcapFile.flush(); nxPcapFlushAt = millis(); }
}

static void nxPcapClose() {
  if (!nxPcapActive) return;
  nxPcapPump(true);
  nxPcapActive = false;
  nxPcapFile.close();
}

// ---------------------------------------------------------------- ESP-NOW friends
static void nxNowHandle(const uint8_t* data, int len, int8_t rssi) {
  if (len != (int)sizeof(NxHello)) return;
  const NxHello* h = (const NxHello*)data;
  if (memcmp(h->magic, "NXS1", 4) != 0) return;
  if (strncmp(h->name, nxName, sizeof(h->name)) == 0) return;       // our own broadcast
  portENTER_CRITICAL(&nxMux);
  int slot = -1, oldest = 0;
  for (int i = 0; i < NX_FRIEND_N; i++) {
    if (strncmp(nxFriends[i].name, h->name, sizeof(h->name)) == 0 && nxFriends[i].last) { slot = i; break; }
    if ((int32_t)(nxFriends[i].last - nxFriends[oldest].last) < 0) oldest = i;
  }
  if (slot < 0) slot = oldest;
  memcpy(nxFriends[slot].name, h->name, sizeof(h->name));
  nxFriends[slot].name[sizeof(nxFriends[slot].name) - 1] = 0;
  nxFriends[slot].aps = h->aps;
  nxFriends[slot].rssi = rssi;
  nxFriends[slot].last = millis() ? millis() : 1;
  portEXIT_CRITICAL(&nxMux);
}

#if defined(ESP_ARDUINO_VERSION_MAJOR) && (ESP_ARDUINO_VERSION_MAJOR >= 3)
static void nxNowRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  nxNowHandle(data, len, (info && info->rx_ctrl) ? (int8_t)info->rx_ctrl->rssi : 0);
}
#else
static void nxNowRecv(const uint8_t* mac, const uint8_t* data, int len) {
  (void)mac;
  nxNowHandle(data, len, 0);
}
#endif

static void nxPeersStop() {
  if (!nxNowUp) return;
  esp_now_unregister_recv_cb();
  esp_now_deinit();
  nxNowUp = false;
}

static void nxPeersStart() {
  if (nxNowUp || nxName[0] == 0) return;
  if (esp_now_init() != ESP_OK) return;
  esp_now_register_recv_cb(nxNowRecv);
  esp_now_peer_info_t pi;
  memset(&pi, 0, sizeof(pi));
  memcpy(pi.peer_addr, NX_BCAST, 6);
  pi.channel = 0;
  pi.encrypt = false;
  esp_now_add_peer(&pi);
  nxNowUp = true;
}

int nxFriendCount() {
  int n = 0;
  const uint32_t now = millis();
  for (int i = 0; i < NX_FRIEND_N; i++) if (nxFriends[i].last && now - nxFriends[i].last < 20000UL) n++;
  return n;
}

static int nxFriendFresh() {
  const uint32_t now = millis();
  for (int i = 0; i < NX_FRIEND_N; i++) if (nxFriends[i].last && now - nxFriends[i].last < 20000UL) return i;
  return -1;
}

// ---------------------------------------------------------------- session hook + mood
static uint32_t nxSessT0 = 0, nxSessCli0 = 0, nxSessDeauth0 = 0, nxSessPkt0 = 0;

static void nxSession(bool started) {
  if (started) {
    nxSessT0 = millis();
    nxSessCli0 = nxClientsSeen;
    nxSessDeauth0 = nxDeauthTotal;
    nxSessPkt0 = pktTotal;
    portENTER_CRITICAL(&nxMux);
    memset(nxWin, 0, sizeof(nxWin));
    portEXIT_CRITICAL(&nxMux);
    nxPeersStop();                                   // ESP-NOW cannot share the radio with channel hopping
    if (nxPcapOn) nxPcapOpen();
    nxCsvLastMs = millis();
  } else {
    nxPcapClose();
    nxLogCsv();
    nxStatsSave();
    const uint32_t secs = (millis() - nxSessT0) / 1000UL;
    aiOnSniffEnd(nxApUsed, (int)(nxClientsSeen - nxSessCli0), (int)(nxDeauthTotal - nxSessDeauth0), secs,
                 secs ? (uint32_t)((pktTotal - nxSessPkt0) / secs) : 0);
  }
}

bool nxMoodOverride(FaceId* face, char* msg, int n) {
  const uint32_t t = millis();
  bool ev = false;
  portENTER_CRITICAL(&nxMux);
  if ((int32_t)(nxEventUntil - t) > 0) {
    *face = nxEventFace;
    snprintf(msg, n, "%s", nxEventMsg);
    ev = true;
  }
  portEXIT_CRITICAL(&nxMux);
  if (ev) return true;
  if (pktMonRunning) {
    if (pktRateNow > 250) {
      *face = FACE_EXCITED;
      snprintf(msg, n, "Busy air! %lu pkt/s", (unsigned long)pktRateNow);
    } else if (nxApUsed > 0) {
      *face = ((t / 700) % 2) ? FACE_LOOK_R : FACE_LOOK_L;
      snprintf(msg, n, "Sniffing CH%d... %d APs", (int)pktCurCh, nxApUsed);
    } else {
      *face = FACE_INTENSE;
      snprintf(msg, n, "Listening on CH%d...", (int)pktCurCh);
    }
    return true;
  }
  return nxBrainMood(face, msg, n);       // surroundings, memory and learning (nx_ai.h)
}

// the NET row on the home screen: link or sniff state, level, friend
void nxNetRow(char* out, int n, int maxPx) {
  char base[48];
  if (pktMonRunning)                       snprintf(base, sizeof(base), "SNIFF CH%02d %lu/s", (int)pktCurCh, (unsigned long)pktRateNow);
  else if (WiFi.status() == WL_CONNECTED)  snprintf(base, sizeof(base), "NET: %.20s  %ddBm", cfgSSID.c_str(), (int)WiFi.RSSI());
  else                                     snprintf(base, sizeof(base), "NET: none");
  snprintf(out, n, "%s", base);
  char add[24];
  add[0] = 0;
  if (pwTextW(out, 1) + pwTextW(add, 1) + 8 <= maxPx) {
    strncat(out, add, n - strlen(out) - 1);
    const int f = nxFriendFresh();
    if (f >= 0) {
      snprintf(add, sizeof(add), "  F:%.11s", nxFriends[f].name);
      if (pwTextW(out, 1) + pwTextW(add, 1) + 8 <= maxPx) strncat(out, add, n - strlen(out) - 1);
    }
  }
}

// ---------------------------------------------------------------- init + tick
void nxPwnInit() {
  nxPrefs.begin("nxpwn", false);
  nxUpBase  = nxPrefs.getUInt("up", 0);
  nxBoots   = nxPrefs.getUInt("boots", 0) + 1;
  nxPrefs.putUInt("boots", nxBoots);
  nxApsEver = nxPrefs.getUInt("aps", 0);
  if (nxPrefs.getBytesLength("bloom") == sizeof(nxBloom)) nxPrefs.getBytes("bloom", nxBloom, sizeof(nxBloom));
  nxAutoOn  = nxPrefs.getBool("auto", false);
  nxPeersOn = nxPrefs.getBool("peers", false);
  nxCsvOn   = nxPrefs.getBool("csv", false);
  nxPcapOn  = nxPrefs.getBool("pcap", false);
  nxScanMode  = constrain((int)nxPrefs.getUChar("scanm", 1), 0, 2);
  nxStreamOn  = nxPrefs.getBool("stream", false);
  nxStreamMode = nxPrefs.getUChar("webm", 0) ? 1 : 0;
  nxSalt    = esp_random();
  nxAutoT   = millis() - (NX_AUTO_REST_MS - 30000UL);       // first auto sniff about 30 s after boot
  memset(nxAP, 0, sizeof(nxAP));
  memset(nxFriends, 0, sizeof(nxFriends));
  pktSniffHook = nxSniff;
  pktDwellHook = nxDwell;
  nxTrustH = nxPrefs.getUInt("trusth", 0);
  nxTrustN = (uint8_t)constrain((int)nxPrefs.getUChar("trustn", 0), 0, 4);
  if (nxTrustN && nxPrefs.getBytesLength("trust") == sizeof(nxTrust)) nxPrefs.getBytes("trust", nxTrust, sizeof(nxTrust)); else nxTrustN = 0;
  nxTrustNext = nxTrustN & 3;
  pktSessionHook = nxSession;
}

static void nxEverySecond(uint32_t now) {
  (void)now;
  // device name from the MAC, once the radio is up
  if (nxName[0] == 0 && WiFi.getMode() != WIFI_MODE_NULL) {
    uint8_t mac[6];
    WiFi.macAddress(mac);
    if (mac[4] || mac[5]) snprintf(nxName, sizeof(nxName), "nx-%02X%02X", mac[4], mac[5]);
  }
  // learn the access points of my own network (only while connected, never one that is flagged)
  if (WiFi.status() == WL_CONNECTED && cfgSSID.length()) {
    const uint8_t* cb = WiFi.BSSID();
    if (cb) {
      uint8_t cur[6];
      memcpy(cur, cb, 6);
      const uint32_t h = nxFnv((const uint8_t*)cfgSSID.c_str(), (int)cfgSSID.length(), 7);
      portENTER_CRITICAL(&nxMux);
      if (h != nxTrustH) { nxTrustH = h; nxTrustN = 0; nxTrustNext = 0; nxTrustDirty = true; }   // another network: start over
      const int ai = nxFindAP(cur);
      if (!nxTrustHas(cur) && !(ai >= 0 && nxAP[ai].twin)) {
        memcpy(nxTrust[nxTrustNext], cur, 6);
        nxTrustNext = (nxTrustNext + 1) & 3;
        if (nxTrustN < 4) nxTrustN++;
        nxTrustDirty = true;
      }
      portEXIT_CRITICAL(&nxMux);
    }
  }
  if (nxTrustDirty) {
    nxTrustDirty = false;
    nxPrefs.putUInt("trusth", nxTrustH);
    nxPrefs.putUChar("trustn", nxTrustN);
    nxPrefs.putBytes("trust", nxTrust, sizeof(nxTrust));
  }
  // a twin flag expires when the AP has not been heard for 10 minutes
  static uint32_t lastClean = 0;
  if (millis() - lastClean > 10000UL) {
    lastClean = millis();
    portENTER_CRITICAL(&nxMux);
    for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used && nxAP[i].twin && millis() - nxAP[i].last > 600000UL) nxAP[i].twin = false;
    portEXIT_CRITICAL(&nxMux);
  }
  portENTER_CRITICAL(&nxMux);
  portEXIT_CRITICAL(&nxMux);
}

static void nxAutoTick(uint32_t now) {
  const bool homeIdle = ((screen == SCR_HOME && !homeMenuOpen));
  if (!nxAutoOn) {
    if (nxAutoRunning && pktMonRunning) stopChannelPacketMonitor();
    nxAutoRunning = false;
    return;
  }
  if (nxAutoRunning) {
    if (!pktMonRunning) { nxAutoRunning = false; nxAutoT = now; return; }       // stopped by hand
    if (now - nxAutoT >= NX_AUTO_SNIFF_MS || !homeIdle || aiBusy) {
      stopChannelPacketMonitor();
      nxAutoRunning = false;
      nxAutoT = now;
    }
    return;
  }
  if (!pktMonRunning && homeIdle && !aiBusy && !touchPressed() && now - nxAutoT >= NX_AUTO_REST_MS) {
    if (startChannelPacketMonitor()) { nxAutoRunning = true; nxAutoT = now; }
    else nxAutoT = now - (NX_AUTO_REST_MS - 30000UL);                           // try again in 30 s
  }
}

static void nxPeersTick(uint32_t now) {
  if (!nxPeersOn) { nxPeersStop(); return; }
  if (pktMonRunning) return;
  if (!nxNowUp) {
    if (now - nxNowTry > 5000UL && !wifiConnecting && WiFi.getMode() != WIFI_MODE_NULL) { nxNowTry = now; nxPeersStart(); }
    return;
  }
  if (now - nxNowSentAt >= 6000UL) {
    nxNowSentAt = now;
    NxHello h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "NXS1", 4);
    snprintf(h.name, sizeof(h.name), "%s", nxName);
    h.aps = (uint16_t)nxApUsed;
    esp_now_send(NX_BCAST, (const uint8_t*)&h, sizeof(h));
  }
}

// ---------------------------------------------------------------- PWN screen: generic tab bar (also used by the BLE screen)
static void nxDrawTabs(const char* const* labels, int n, int sel) { tabsDraw(labels, n, sel, 22); }
static int nxTabHit(int x, int y, int n) { const int t = tabsHit(x, y); return t < n ? t : -1; }

static const char* const PWN_TABS[4] = {"STATS", "ACCESS POINTS", "ALERTS", "SETTINGS"};
static const char* const PWN_SORTS[3] = {"signal", "clients", "newest"};

// stats column: the value column starts right after the widest label, and every value is
// cut to the space that is left, so it never runs off the panel (portrait or landscape)
static int pwnValX() {
  const int lw = max(pwTextW("RAM/TEMP", 1), pwTextW("CLIENTS", 1)) + 6;
  return 104 + lw;
}
static void nxRow(int y, const char* label, const char* value) {
  pwText(label, 104, y, C_DIM, 1, false);
  char v[48];
  snprintf(v, sizeof(v), "%s", value);
  const int maxW = SW - pwnValX() - 4;
  while (v[0] && pwTextW(v, 1) > maxW) v[strlen(v) - 1] = 0;
  pwText(v, pwnValX(), y, C_FG, 1, false);
}

static void pwnDrawStats() {
  FaceId f;
  char msg[48], b[64], v[40];
  pwMood(&f, msg, sizeof(msg));
  const int top = WIFI_LIST_TOP;
  pwDrawFace(f, 52, top + 36, 4, C_ACC, C_BG);
  int y = top;
  const uint32_t up = nxUpTotal();
  snprintf(v, sizeof(v), "%lu:%02lu:%02lu", (unsigned long)(up / 3600), (unsigned long)((up / 60) % 60), (unsigned long)(up % 60));
  nxRow(y, "UPTIME", v);                                   y += 12;
  snprintf(v, sizeof(v), "%lu boots", (unsigned long)nxBoots);
  nxRow(y, "RUNS", v);                                     y += 12;
  snprintf(v, sizeof(v), "%d now, %lu all", nxApUsed, (unsigned long)nxApsEver);
  nxRow(y, "APS", v);                                      y += 12;
  snprintf(v, sizeof(v), "%lu session", (unsigned long)nxClientsSeen);
  nxRow(y, "CLIENTS", v);                                  y += 12;
  snprintf(v, sizeof(v), "%lu dea %lu twin", (unsigned long)nxDeauthTotal, (unsigned long)nxTwinTotal);
  nxRow(y, "WATCH", v);                                    y += 12;
  snprintf(v, sizeof(v), "%d nearby", nxFriendCount());
  nxRow(y, "FRIENDS", v);                                  y += 12;
  snprintf(v, sizeof(v), "%luK  %luM  %dC", (unsigned long)(ESP.getFreeHeap() / 1024UL), (unsigned long)(ESP.getFreePsram() / 1048576UL), (int)temperatureRead());
  nxRow(y, "RAM/TEMP", v);
}

static void nxSnapAPs() {
  portENTER_CRITICAL(&nxMux);
  nxViewN = 0;
  for (int i = 0; i < NX_AP_MAX; i++) if (nxAP[i].used) nxView[nxViewN++] = nxAP[i];
  portEXIT_CRITICAL(&nxMux);
  for (int i = 0; i < nxViewN; i++) nxOrder[i] = (uint8_t)i;
  for (int i = 1; i < nxViewN; i++) {                     // insertion sort of the index list
    const uint8_t k = nxOrder[i];
    int j = i - 1;
    while (j >= 0) {
      const NxAP& a = nxView[nxOrder[j]];
      const NxAP& c = nxView[k];
      bool before;
      if (pwnSort == 0)      before = c.rssi > a.rssi;
      else if (pwnSort == 1) before = c.clients > a.clients;
      else                   before = (int32_t)(c.first - a.first) > 0;
      if (!before) break;
      nxOrder[j + 1] = nxOrder[j];
      j--;
    }
    nxOrder[j + 1] = k;
  }
}

static int pwnApRows() { return max(1, (SH - 64 - (WIFI_LIST_TOP + 12)) / 11); }

static void pwnDrawAps() {
  nxSnapAPs();
  const int colCh = SW - 146, colRssi = SW - 116, colSec = SW - 80, colCli = SW - 34;
  const int maxChars = (colCh - 10) / 6;
  int y = WIFI_LIST_TOP;
  pwText("SSID", 6, y, C_DIM, 1, false);
  pwText("CH", colCh, y, C_DIM, 1, false);
  pwText("dBm", colRssi, y, C_DIM, 1, false);
  pwText("SEC", colSec, y, C_DIM, 1, false);
  pwText("CLI", colCli, y, C_DIM, 1, false);
  tft.drawFastHLine(4, y + 9, SW - 8, C_LINE);
  y += 12;
  const int rows = pwnApRows();
  const int maxScroll = max(0, nxViewN - rows);
  if (pwnApScroll > maxScroll) pwnApScroll = maxScroll;
  if (nxViewN == 0) {
    centerText("no access points yet", SW / 2, y + 20, C_DIM, C_BG);
    centerText("open the WIFI app > PKT and press START", SW / 2, y + 34, C_DIM, C_BG);
    return;
  }
  char b[40];
  for (int r = 0; r < rows && pwnApScroll + r < nxViewN; r++) {
    const NxAP& a = nxView[nxOrder[pwnApScroll + r]];
    const int ry = y + r * 11;
    const bool hot = a.twin;
    if (hot) tft.fillRect(2, ry - 1, SW - 4, 11, C_ACC);
    const uint16_t fg = hot ? C_BG : C_FG;
    snprintf(b, sizeof(b), "%.*s", maxChars, a.ssid[0] ? a.ssid : "<hidden>");
    pwText(b, 6, ry, fg, 1, false);
    snprintf(b, sizeof(b), "%u", (unsigned)a.ch);        pwText(b, colCh, ry, fg, 1, false);
    snprintf(b, sizeof(b), "%d", (int)a.rssi);           pwText(b, colRssi, ry, fg, 1, false);
    pwText(NX_SEC_NAME[a.sec], colSec, ry, fg, 1, false);
    snprintf(b, sizeof(b), "%u", (unsigned)a.clients);   pwText(b, colCli, ry, fg, 1, false);
  }
  snprintf(b, sizeof(b), "%d-%d of %d  sort: %s", pwnApScroll + 1, min(nxViewN, pwnApScroll + rows), nxViewN, PWN_SORTS[pwnSort]);
  pwText(b, 6, SH - 62, C_DIM, 1, false);
}

static void pwnDrawAlerts() {
  NxAlert al[NX_ALERT_N];
  int n;
  portENTER_CRITICAL(&nxMux);
  n = nxAlertCount;
  memcpy(al, nxAlerts, sizeof(al));
  portEXIT_CRITICAL(&nxMux);
  int y = WIFI_LIST_TOP;
  char b[64];
  snprintf(b, sizeof(b), "deauth %lu   twins %lu   alerts %d", (unsigned long)nxDeauthTotal, (unsigned long)nxTwinTotal, n);
  pwText(b, 6, y, C_FG, 1, true);
  y += 14;
  if (n == 0) {
    centerText("no alerts yet", SW / 2, y + 16, C_DIM, C_BG);
    centerText("frame floods, rogue APs and evil-twin hints", SW / 2, y + 32, C_DIM, C_BG);
    centerText("show up here while the monitor is running", SW / 2, y + 44, C_DIM, C_BG);
    return;
  }
  const uint32_t now = millis();
  const int maxChars = (SW - 12 - 30) / 6;
  for (int i = 0; i < n; i++) {
    uint32_t age = (now - al[i].ms) / 1000UL;
    if (age > 9999) age = 9999;
    snprintf(b, sizeof(b), "%4lus %.*s", (unsigned long)age, maxChars, al[i].msg);
    pwText(b, 6, y + i * 12, C_FG, 1, false);
  }
}

static const int PWN_SET_N = 8;
static const char* const PWN_SET_LABEL[PWN_SET_N] = {"AUTO SNIFF", "FRIENDS (ESP-NOW)", "LOG APS TO SD", "PCAP TO SD", "BACKGROUND SCAN", "WEB SCREEN", "WEB UI MODE", "BACKGROUND DETECT"};
static const char* const PWN_SET_NOTE1[PWN_SET_N] = {
  "Home screen: drops Wi-Fi for 45 s every 3 min",
  "Broadcast a tiny hello to other NEXUS units",
  "Appends /nexus/aps.csv when a sniff ends",
  "Writes /nexus/pcap/cap_NNNN.pcap each sniff",
  "Looks around on the home screen, link stays up",
  "Live picture in a browser (see the mode below)",
  "Tap to switch: WIFI = nexus.local, USB = cable",
  "Detectors keep watching while on Home"
};
static const char* const PWN_SET_NOTE2[PWN_SET_N] = {
  "to sniff, then reconnects by itself.",
  "on your channel. Pauses while sniffing.",
  "SSID, BSSID, channel, RSSI, security.",
  "Beacons + deauth only, 128 B each. No data.",
  "Normal adds a short Bluetooth glance too.",
  "Keeps running while sniffing and BLE scans.",
  "USB: open nexus_usb.html in Chrome / Edge.",
  "(your Wi-Fi channel only, stays linked)."
};

static bool pwnSetValue(int i) {
  if (i == 7) return detBg;
  return i == 0 ? nxAutoOn : (i == 1 ? nxPeersOn : (i == 2 ? nxCsvOn : (i == 3 ? nxPcapOn : nxStreamOn)));
}

static void pwnDrawSet() {
  for (int i = 0; i < PWN_SET_N; i++) {
    const int y = WIFI_LIST_TOP + i * 20;
    sqFill(4, y, SW - 8, 18, 4, C_KEY);
    sqFrame(4, y, SW - 8, 18, 4, C_LINE);
    pwText(PWN_SET_LABEL[i], 12, y + 5, C_FG, 1, true);
    const int bw = 70;
    if (i == 4 || i == 6) {                        // the scan level / UI mode show their name
      const char* v = (i == 4) ? NX_SCAN_NAME[nxScanMode] : (nxStreamMode ? "USB" : "WIFI");
      sqFill(SW - 12 - bw, y + 1, bw, 16, 2, C_ACC);
      pwText(v, SW - 12 - bw / 2 - (int)strlen(v) * 3, y + 5, C_BG, 1, true);
      continue;
    }
    const bool on = pwnSetValue(i);
    const int bw2 = 42;
    if (on) { sqFill(SW - 12 - bw2, y + 1, bw2, 16, 2, C_ACC); pwText("ON", SW - 12 - bw2 / 2 - 6, y + 5, C_BG, 1, true); }
    else    { sqFrame(SW - 12 - bw2, y + 1, bw2, 16, 2, C_ACC); pwText("OFF", SW - 12 - bw2 / 2 - 9, y + 5, C_FG, 1, false); }
  }
  const int ny = WIFI_LIST_TOP + PWN_SET_N * 20 + 1;
  pwText(PWN_SET_NOTE1[pwnNote], 6, ny, C_DIM, 1, false);
  pwText(PWN_SET_NOTE2[pwnNote], 6, ny + 11, C_DIM, 1, false);
}

static void pwnDrawBody() {
  if (pwnTab == 0)      pwnDrawStats();
  else if (pwnTab == 1) pwnDrawAps();
  else if (pwnTab == 2) pwnDrawAlerts();
  else                  pwnDrawSet();
  if (pwnTab == 1 || pwnTab == 2) {
    const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
    if (pwnTab == 1) {
      wifiButton(4, by, bw, "UP", false);
      wifiButton(4 + (bw + gap), by, bw, "DOWN", false);
      wifiButton(4 + (bw + gap) * 2, by, bw, "SORT", false);
      wifiButton(4 + (bw + gap) * 3, by, bw, "CLEAR", false);
    } else {
      wifiButton(4, by, SW - 8, "CLEAR ALERTS", false);
    }
  }
  if (pwnMsg[0]) {
    tft.setFont(&lgfx::fonts::Font0);
    centerText(String(pwnMsg), SW / 2, SH - 26, C_ACC, C_BG);
  }
}

void drawPwnScreen() {
  tft.fillScreen(C_BG);
  drawHeader("PWN", String(nxApCountNow()) + " APs");
  nxDrawTabs(PWN_TABS, 4, pwnTab);
  pwnDrawBody();
  tft.setFont(&lgfx::fonts::Font0);
  const char* foot = pwnTab == 0 ? "passive stats from sniff sessions"
                   : pwnTab == 1 ? "red rows = evil-twin hint"
                   : pwnTab == 2 ? "newest first"
                   : "tap a row to switch it";
  centerText(String(foot), SW / 2, SH - 8, C_DIM, C_BG);
}

// refresh only the body (called from the tick, ~2 times a second)
static void pwnRefreshBody() {
  clearWifiBody();
  pwnDrawBody();
  presentRect(0, WIFI_LIST_TOP - 2, SW, (SH - 18) - (WIFI_LIST_TOP - 2));
}

bool pwnTap(int x, int y) {
  const int t = nxTabHit(x, y, 4);
  if (t >= 0) { pwnTab = t; pwnMsg[0] = 0; return true; }
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 3) / 4;
  if (pwnTab == 1 && y >= by && y < by + 24) {
    const int b = (x - 4) / (bw + gap);
    if (b == 0)      pwnApScroll = max(0, pwnApScroll - pwnApRows());
    else if (b == 1) pwnApScroll += pwnApRows();
    else if (b == 2) { pwnSort = (pwnSort + 1) % 3; pwnApScroll = 0; }
    else if (b == 3) {
      portENTER_CRITICAL(&nxMux);
      memset(nxAP, 0, sizeof(nxAP));
      nxApUsed = 0;
      nxCliClear();
      nxClientsSeen = 0;
      portEXIT_CRITICAL(&nxMux);
      pwnApScroll = 0;
      snprintf(pwnMsg, sizeof(pwnMsg), "AP list cleared");
    }
    return true;
  }
  if (pwnTab == 2 && y >= by && y < by + 24) {
    portENTER_CRITICAL(&nxMux);
    nxAlertCount = 0;
    memset(nxAlerts, 0, sizeof(nxAlerts));
    portEXIT_CRITICAL(&nxMux);
    return true;
  }
  if (pwnTab == 3) {
    for (int i = 0; i < PWN_SET_N; i++) {
      const int ry = WIFI_LIST_TOP + i * 20;
      if (y >= ry && y < ry + 18) {
        pwnNote = i;
        pwnMsg[0] = 0;
        if (i == 4) {
          nxScanMode = (nxScanMode + 1) % 3;
          nxSystemSetProfile(nxScanMode); // keep PWN background-scan choice and system profile in sync
        } else if (i == 0) {
          nxAutoOn = !nxAutoOn;
          if (!nxAutoOn && nxAutoRunning && pktMonRunning) stopChannelPacketMonitor();
        } else if (i == 1) {
          nxPeersOn = !nxPeersOn;
          if (!nxPeersOn) nxPeersStop();
        } else if (i == 2) {
          if (!nxCsvOn && !sdOK) snprintf(pwnMsg, sizeof(pwnMsg), "no SD card found");
          else nxCsvOn = !nxCsvOn;
        } else if (i == 5) {
          nxStreamToggle();
        } else if (i == 6) {
          nxStreamSetMode(nxStreamMode ? 0 : 1);
        } else if (i == 7) {
          detBg = !detBg;
          prefs.putBool("detbg", detBg);
          if (!detBg) detBgStop();
        } else {
          if (!nxPcapOn && !sdOK) snprintf(pwnMsg, sizeof(pwnMsg), "no SD card found");
          else nxPcapOn = !nxPcapOn;
        }
        nxSaveFlags();
        return true;
      }
    }
  }
  return false;
}

void nxPwnTick() {
  static uint32_t t1s = 0, tSave = 0, tUi = 0;
  const uint32_t now = millis();
  nxPcapPump(false);
  if (now - t1s >= 1000) { t1s = now; nxEverySecond(now); }
  nxAutoTick(now);
  nxPeersTick(now);
  if (screen == SCR_PWN && now - tUi >= 500) { tUi = now; pwnRefreshBody(); }
  if (now - tSave >= 300000UL) { tSave = now; nxStatsSave(); }
}
