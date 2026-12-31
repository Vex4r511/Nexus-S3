#pragma once
// Pure helpers (no Arduino types), so they can be tested on a PC.
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

// ---- calculator: + - * / with precedence, parentheses and unary minus
struct CalcP { const char* p; bool ok; int depth; };
static double calcSum(CalcP& c);
static double calcAtom(CalcP& c) {
  if (++c.depth > 32) { c.ok = false; return 0; }
  double v = 0;
  if (*c.p == '-') { c.p++; v = -calcAtom(c); }
  else if (*c.p == '(') { c.p++; v = calcSum(c); if (*c.p == ')') c.p++; else c.ok = false; }
  else {
    char* end = nullptr;
    if ((*c.p >= '0' && *c.p <= '9') || *c.p == '.') v = strtod(c.p, &end);
    if (!end || end == c.p) c.ok = false; else c.p = end;
  }
  c.depth--;
  return v;
}
static double calcTerm(CalcP& c) {
  double v = calcAtom(c);
  while (c.ok && (*c.p == '*' || *c.p == '/')) {
    const char op = *c.p++;
    const double r = calcAtom(c);
    if (op == '*') v *= r; else if (r != 0) v /= r; else c.ok = false;
  }
  return v;
}
static double calcSum(CalcP& c) {
  double v = calcTerm(c);
  while (c.ok && (*c.p == '+' || *c.p == '-')) {
    const char op = *c.p++;
    const double r = calcTerm(c);
    v = op == '+' ? v + r : v - r;
  }
  return v;
}
static bool calcEval(const char* text, double* out) {
  CalcP c{text, true, 0};
  const double v = calcSum(c);
  if (!c.ok || *c.p || !isfinite(v)) return false;
  *out = v;
  return true;
}

// ---- TOTP (RFC 6238, SHA-1, 30 s, 6 digits)
static int base32Decode(const char* in, uint8_t* out, int max) {
  uint32_t buf = 0; int bits = 0, n = 0;
  for (; *in; in++) {
    char ch = *in;
    if (ch == ' ' || ch == '-' || ch == '=') continue;
    if (ch >= 'a' && ch <= 'z') ch -= 32;
    int v;
    if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
    else if (ch >= '2' && ch <= '7') v = ch - '2' + 26;
    else return -1;
    buf = (buf << 5) | v; bits += 5;
    if (bits >= 8) { bits -= 8; if (n >= max) return -1; out[n++] = (uint8_t)(buf >> bits); }
  }
  return n;
}
typedef bool (*Sha1Fn)(const uint8_t* data, size_t len, uint8_t out[20]);
static bool totpCode(Sha1Fn sha1, const uint8_t* key, int keyLen, uint64_t unixTime, uint32_t* code) {
  if (keyLen < 1 || keyLen > 64) return false;
  uint8_t in[64 + 20] = {0}, outer[64 + 20] = {0}, mac[20];
  for (int i = 0; i < 64; i++) {
    const uint8_t k = i < keyLen ? key[i] : 0;
    in[i] = k ^ 0x36; outer[i] = k ^ 0x5C;
  }
  uint64_t step = unixTime / 30;
  for (int i = 7; i >= 0; i--) { in[64 + i] = (uint8_t)step; step >>= 8; }
  if (!sha1(in, 72, outer + 64) || !sha1(outer, 84, mac)) return false;
  const int o = mac[19] & 15;
  *code = ((uint32_t)(mac[o] & 0x7F) << 24 | (uint32_t)mac[o + 1] << 16 | (uint32_t)mac[o + 2] << 8 | mac[o + 3]) % 1000000UL;
  return true;
}
