// ============================================================================
// nx_wifitools_common.h  -  shared UI bits for the NEXUS-S3 Wi-Fi tool screens
//
//   Small helpers reused by nx_wifiscan.h, nx_wpsscanner.h, nx_arpscanner.h,
//   nx_deauthdetect.h and nx_firmwareupdate.h, so the paged-list look (header,
//   rows, Prev/Next/Scan button row) stays identical across all of them.
//
// #included by Nexus-S3.ino right before the Wi-Fi tool screens that use it.
// Relies on the sketch's own pwText / centerText / wifiButton / C_* / SW / SH
// / WIFI_LIST_TOP.
// ============================================================================
#pragma once

// ---------------------------------------------------------------- geometry shared by every paged list
static constexpr int NXWT_ROW_H        = 22;
static constexpr int NXWT_FIRST_ROW_Y  = WIFI_LIST_TOP + 20;

static int nxwtListBottom() { return SH - 60; }                               // room left for the button row
static int nxwtRowsPerPage() { return max(1, (nxwtListBottom() - NXWT_FIRST_ROW_Y) / NXWT_ROW_H); }
static void nxwtClearBody() { tft.fillRect(0, WIFI_LIST_TOP - 6, SW, SH - 16 - (WIFI_LIST_TOP - 6), C_BG); }

// three evenly spaced buttons on the bottom row (Scan / Prev / Next, or similar)
static void nxwtTriButtons(const char* a, bool aOff, const char* b, bool bOff, const char* c, bool cOff) {
  const int by = SH - 52, gap = 4, bw = (SW - 8 - gap * 2) / 3;
  wifiButton(4, by, bw, a, aOff);
  wifiButton(4 + (bw + gap), by, bw, b, bOff);
  wifiButton(4 + (bw + gap) * 2, by, bw, c, cOff);
}

// a single full-width button on the bottom row (e.g. "BACK", "START")
static void nxwtSoloButton(const char* label, bool hot) {
  wifiButton(4, SH - 52, SW - 8, label, hot);
}

static void nxwtMessage(const String& msg) {
  if (msg.length()) centerText(msg, SW / 2, SH - 52 - 11, C_DIM, C_BG);
}

// short auth-mode label, same abbreviations across every list
static const char* nxwtAuthShort(wifi_auth_mode_t mode) {
  switch (mode) {
    case WIFI_AUTH_OPEN:            return "OPEN";
    case WIFI_AUTH_WEP:             return "WEP";
    case WIFI_AUTH_WPA_PSK:         return "WPA";
    case WIFI_AUTH_WPA2_PSK:        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA*";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "ENT";
    case WIFI_AUTH_WPA3_PSK:        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA3*";
    default:                        return "?";
  }
}

// copies at most maxChars of src into dst (dst must hold maxChars+1), always NUL-terminated
static void nxwtTruncCopy(char* dst, size_t dstSz, const char* src, size_t maxChars) {
  if (!dst || dstSz == 0) return;
  if (!src) { dst[0] = 0; return; }
  size_t n = strlen(src);
  if (n > maxChars) n = maxChars;
  if (n >= dstSz) n = dstSz - 1;
  memcpy(dst, src, n);
  dst[n] = 0;
}

// generic paged-list drawer: draws header + "page x/y" + rows via drawRow(i, y, selected)
static void nxwtDrawPagedList(const char* header, int count, int& page, int sel,
                               void (*drawRow)(int i, int y, bool sel)) {
  nxwtClearBody();
  tft.drawFastHLine(0, WIFI_LIST_TOP - 8, SW, C_LINE);

  if (count <= 0) return;             // caller draws the "nothing found" message itself

  const int perPage = nxwtRowsPerPage();
  const int totalPages = (count + perPage - 1) / perPage;
  if (page >= totalPages) page = max(0, totalPages - 1);
  const int start = page * perPage;

  char hdr[40];
  snprintf(hdr, sizeof(hdr), "%s (%d/%d)", header, page + 1, totalPages);
  pwText(hdr, 6, WIFI_LIST_TOP, C_FG, 1, true);

  int y = NXWT_FIRST_ROW_Y;
  const int end = min(start + perPage, count);
  for (int i = start; i < end; i++) { drawRow(i, y, i == sel); y += NXWT_ROW_H; }
}
