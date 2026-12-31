// ============================================================================
// nx_arpscanner.h  -  NEXUS-S3 local-network host scanner (ARP)
//
//   * Works on the network NEXUS is already joined to (the one set up in the
//     Wi-Fi app / Settings > Wi-Fi) - it does not scan for or join networks
//     itself, so there's no separate password-entry flow here.
//   * Sweeps the local /24 (capped at 254 hosts) with standard ARP requests
//     via lwIP's etharp_request / etharp_find_addr - the same mechanism any
//     OS uses to resolve a neighbour's MAC address. Nothing is sent to hosts
//     outside your own subnet.
//   * Same paged-list look as the other wifi tools: header + page counter,
//     one row per host (IP left, MAC right), SCAN / PREV / NEXT buttons.
//
// #included by Nexus-S3.ino after nx_wifitools_common.h.
// ============================================================================
#pragma once
extern "C" {
#include "lwip/etharp.h"
#include "lwip/netif.h"
}

namespace ArpScanner {

static constexpr int ARP_MAX_HOSTS   = 64;
static constexpr int ARP_BATCH       = 8;
static constexpr int ARP_BATCH_WAIT_MS = 80;
static constexpr int ARP_MAX_SWEEP   = 254;

struct HostEntry { uint32_t ip; uint8_t mac[6]; };

static HostEntry s_hosts[ARP_MAX_HOSTS];
static int    s_count    = 0;
static int    s_sel      = 0;
static int    s_page     = 0;
static bool   s_scanning = false;
static bool   s_everScanned = false;
static bool   s_waitingWifi = false;
static uint32_t s_waitStarted = 0;
static String s_msg = "";

// ESP-IDF 6 checks lwIP thread safety: raw ARP calls need the TCP/IP core lock,
// otherwise the chip asserts and reboots.
static void arpAsk(struct netif* nif, uint32_t ip) {
  ip4_addr_t t; t.addr = ip;
  LOCK_TCPIP_CORE();
  etharp_request(nif, &t);
  UNLOCK_TCPIP_CORE();
}
static bool arpGet(struct netif* nif, uint32_t ip, uint8_t mac[6]) {
  ip4_addr_t t; t.addr = ip;
  struct eth_addr* eth = nullptr; const ip4_addr_t* tip = nullptr;
  LOCK_TCPIP_CORE();
  const bool ok = etharp_find_addr(nif, &t, &eth, &tip) >= 0 && eth;
  if (ok) memcpy(mac, eth->addr, 6);      // copy while the table is locked
  UNLOCK_TCPIP_CORE();
  return ok;
}

static struct netif* arpStaNetif() {
  if (netif_default && netif_is_up(netif_default) && !ip4_addr_isany_val(*netif_ip4_addr(netif_default))) {
    return netif_default;
  }
  for (struct netif* n = netif_list; n != nullptr; n = n->next) {
    if (netif_is_up(n) && !ip4_addr_isany_val(*netif_ip4_addr(n))) return n;
  }
  return netif_default;
}

static bool hostStored(uint32_t ip) {
  for (int i = 0; i < s_count; i++) if (s_hosts[i].ip == ip) return true;
  return false;
}
static void storeHost(uint32_t ip, const uint8_t mac[6]) {
  if (s_count >= ARP_MAX_HOSTS || hostStored(ip)) return;
  s_hosts[s_count].ip = ip;
  memcpy(s_hosts[s_count].mac, mac, 6);
  s_count++;
}
static int compareHostIp(const void* a, const void* b) {
  const uint32_t ia = lwip_ntohl(((const HostEntry*)a)->ip), ib = lwip_ntohl(((const HostEntry*)b)->ip);
  return (ia < ib) ? -1 : (ia > ib ? 1 : 0);
}

static void drawHostRow(int i, int y, bool sel) {
  char left[20], mac[18];
  IPAddress ip(s_hosts[i].ip);
  snprintf(left, sizeof(left), "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
  snprintf(mac, sizeof(mac), "%02X:%02X:%02X:%02X:%02X:%02X",
           s_hosts[i].mac[0], s_hosts[i].mac[1], s_hosts[i].mac[2], s_hosts[i].mac[3], s_hosts[i].mac[4], s_hosts[i].mac[5]);

  tft.fillRect(0, y - 2, SW, NXWT_ROW_H, sel ? C_ACC : C_BG);
  pwText(sel ? ">" : " ", 4, y, sel ? C_BG : C_FG, 1, true);
  pwText(left, 14, y, sel ? C_BG : C_FG, 1, false);
  pwText(mac, SW - 14 - pwTextW(mac, 1), y, sel ? C_BG : C_DIM, 1, false);
}

static void draw(bool full) {
  (void)full;
  if (!wifiOK) {
    nxwtClearBody();
    tft.drawFastHLine(0, WIFI_LIST_TOP - 8, SW, C_LINE);
    pwText(s_waitingWifi ? "Waiting for Wi-Fi reconnect..." : "Not connected.", 6, WIFI_LIST_TOP, C_DIM, 1, false);
    pwText(s_waitingWifi ? "Scanning starts when link is ready." : "Join a network in Wi-Fi settings first.", 6, WIFI_LIST_TOP + 16, C_DIM, 1, false);
    nxwtTriButtons("SCAN", s_waitingWifi, "PREV", true, "NEXT", true);
    return;
  }
  if (s_count <= 0) {
    nxwtClearBody();
    tft.drawFastHLine(0, WIFI_LIST_TOP - 8, SW, C_LINE);
    pwText(!s_everScanned ? "Tap SCAN to look." : "No hosts found.", 6, WIFI_LIST_TOP, C_DIM, 1, false);
    nxwtTriButtons("SCAN", s_scanning, "PREV", true, "NEXT", true);
    nxwtMessage(s_msg);
    return;
  }
  nxwtDrawPagedList("LAN hosts", s_count, s_page, s_sel, drawHostRow);
  const int perPage = nxwtRowsPerPage();
  const int totalPages = (s_count + perPage - 1) / perPage;
  nxwtTriButtons("SCAN", s_scanning, "PREV", s_page <= 0, "NEXT", s_page + 1 >= totalPages);
  nxwtMessage(s_msg);
}

static void runSweep() {
  if (!wifiOK) { draw(true); return; }

  s_scanning = true;
  s_count = 0; s_sel = 0; s_page = 0;
  s_msg = "scanning...";
  draw(true);

  struct netif* nif = arpStaNetif();
  if (!nif) { s_scanning = false; s_everScanned = true; s_msg = "no network interface"; draw(true); return; }

  const uint32_t localIp = (uint32_t)WiFi.localIP();
  const uint32_t mask    = (uint32_t)WiFi.subnetMask();
  const uint32_t network = localIp & mask;
  const uint32_t broadcast = network | (~mask);

  const uint32_t netH = lwip_ntohl(network), bcastH = lwip_ntohl(broadcast), meH = lwip_ntohl(localIp);
  uint32_t lo = netH + 1, hi = bcastH - 1;
  if (hi - lo + 1 > (uint32_t)ARP_MAX_SWEEP) {       // cap large subnets to the local /24
    lo = max((meH & 0xFFFFFF00u) + 1, netH + 1);
    hi = min((meH & 0xFFFFFF00u) + 254, bcastH - 1);
  }
  const uint32_t startHost = lwip_htonl(lo), endHost = lwip_htonl(hi);

  const uint32_t gw = (uint32_t)WiFi.gatewayIP();
  uint8_t found[6];
  if (gw && gw != localIp) {
    arpAsk(nif, gw);
    delay(ARP_BATCH_WAIT_MS);
    if (arpGet(nif, gw, found)) storeHost(gw, found);
  }

  // Addresses are walked in numeric order. WiFi.localIP() keeps them in network
  // byte order, so convert before counting and back before sending.
  const uint32_t first = lwip_ntohl(startHost), last = lwip_ntohl(endHost);
  uint32_t batch[ARP_BATCH];
  int bc = 0;
  for (uint32_t h = first; h <= last && h - first < (uint32_t)ARP_MAX_SWEEP; h++) {
    const uint32_t host = lwip_htonl(h);
    if (host != localIp) { batch[bc++] = host; arpAsk(nif, host); }
    if (bc >= ARP_BATCH || (h == last && bc > 0)) {
      delay(ARP_BATCH_WAIT_MS);
      for (int i = 0; i < bc; i++) if (arpGet(nif, batch[i], found)) storeHost(batch[i], found);
      bc = 0;
      s_msg = String(s_count) + " found so far...";
      draw(true);
    }
  }

  { uint8_t mac[6]; WiFi.macAddress(mac); storeHost(localIp, mac); }   // include ourselves

  if (s_count > 1) qsort(s_hosts, s_count, sizeof(HostEntry), compareHostIp);

  s_scanning = false;
  s_everScanned = true;
  s_msg = String(s_count) + " host" + (s_count == 1 ? "" : "s") + " found";
  draw(true);
}

void arpScannerSetup() {
  if (pktMonRunning) stopChannelPacketMonitor();
  s_count = 0; s_sel = 0; s_page = 0; s_everScanned = false; s_msg = "";
  s_waitingWifi = !wifiOK && cfgSSID.length() > 0;
  s_waitStarted = millis();
}

void arpScannerLoop() {
  if (!s_waitingWifi) return;
  if (wifiOK) { s_waitingWifi = false; runSweep(); return; }
  if (!wifiConnecting && millis() - s_waitStarted > 20000UL) {
    s_waitingWifi = false;
    s_msg = "Wi-Fi reconnect timed out";
    draw(true);
  }
}
void drawScreen() { draw(true); }   // body of the WiFi app LAN tab

bool arpScannerTap(int x, int y) {
  const int perPage = nxwtRowsPerPage();
  if (s_count > 0 && y >= NXWT_FIRST_ROW_Y && y < NXWT_FIRST_ROW_Y + perPage * NXWT_ROW_H) {
    const int row = (y - NXWT_FIRST_ROW_Y) / NXWT_ROW_H;
    const int i = s_page * perPage + row;
    if (i < s_count) { s_sel = i; draw(true); return true; }
  }
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 2) / 3;
  if (y >= by && y < by + 24) {
    const int b = (x - 4) / (bw + gap);
    if (b == 0) {
      if (pktMonRunning) stopChannelPacketMonitor();
      if (wifiOK) { s_waitingWifi = false; runSweep(); }
      else { s_waitingWifi = (cfgSSID.length() > 0); s_waitStarted = millis(); draw(true); }
    }
    else if (b == 1 && s_page > 0) { s_page--; draw(true); }
    else if (b == 2) {
      const int totalPages = max(1, (s_count + perPage - 1) / perPage);
      if (s_page + 1 < totalPages) { s_page++; draw(true); }
    }
    return true;
  }
  return false;
}

} // namespace ArpScanner
