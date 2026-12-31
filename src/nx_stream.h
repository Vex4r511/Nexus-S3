// ============================================================================
// nx_stream.h  -  NEXUS-S3 live screen over Wi-Fi (WebSocket)
//
//   * Open http://<device-ip>/ in any browser on the same network (Android, iOS, Windows, Linux, Mac).
//   * The device sends the drawn frame (fbMain, 320x240 RGB565) as run-length encoded binary frames,
//     only when the picture changed, at most about 6 frames per second.
//   * Taps in the browser are sent back as "T x y" and run exactly like a touch on the device.
//   * D-pad / OK / ESC buttons (and the arrow keys, Enter, Esc, mouse wheel) are sent as "K u|d|l|r|o|e".
//   * It keeps running while the BLE app is open. With the live screen on, the packet monitor stays linked
//     to Wi-Fi and sniffs the AP channel only (no hopping), so the stream does not drop.
//   * Passive by design: it only sends pixels you already see. Nothing is written to the radio beyond
//     the normal Wi-Fi link.
//   * Enable it in PWN > SET > WEB SCREEN, pick WIFI or USB in WEB UI MODE.
//     WIFI: HTTP server once Wi-Fi is connected.  USB: same frames over the USB serial port to tools/nexus_usb.html
//     (Chrome / Edge, Web Serial; Tools > USB CDC On Boot = Enabled). In USB mode Wi-Fi stays free, so the packet
//     monitor may hop channels without cutting the stream.
//
// Frame format (binary, little endian):
//   [0..1]  'N' 'S'
//   [2..3]  frame id (u16)
//   [4..7]  payload length (u32)
//   [8..]   runs of 3 bytes: count (1..255), colour low byte, colour high byte  (RGB565)
//
// Address: http://nexus.local (mDNS) or the device IP. Change NX_MDNS_NAME if two devices share a network.
//
// Library needed (Arduino Library Manager or GitHub zip): ESPAsyncWebServer and AsyncTCP.
// For Arduino-ESP32 3.x use the maintained forks of both (mathieucarbou/ESPAsyncWebServer,
// mathieucarbou/AsyncTCP), since the original ones do not build on core 3.x.
// #included by Nexus-S3.ino after nx_ai.h. Needs fbOK / fbMain / onTap / redraw from the sketch.
// ============================================================================
#pragma once
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>

static const char NX_STREAM_PAGE[] = R"HTML(<!doctype html>
<html><head><meta name="viewport" content="width=device-width,initial-scale=1">
<title>NEXUS-S3 screen</title>
<style>
 body{background:#101114;color:#c9ced8;font:13px system-ui,sans-serif;margin:0;text-align:center}
 canvas{width:min(96vw,640px);height:auto;aspect-ratio:4/3;image-rendering:pixelated;
        background:#000;touch-action:none;margin-top:10px;border:1px solid #2a2e38;border-radius:6px}
 #s{padding:8px}
 #pad{display:grid;grid-template-columns:repeat(5,64px);gap:6px;justify-content:center;margin:12px auto 18px;
      user-select:none;-webkit-user-select:none}
 #pad button{height:48px;font-size:18px;background:#1b1e26;color:#c9ced8;border:1px solid #2a2e38;border-radius:8px;
      touch-action:manipulation}
 #pad button:active{background:#2c3140}
 #pad .e{color:#ff8a80} #pad .o{color:#8be28b}
</style></head>
<body>
<div id="s">connecting...</div>
<canvas id="c" width="320" height="240"></canvas>
<div id="pad">
 <button class="e" data-k="e">ESC</button><button data-k="l">&#9664;</button><button data-k="u">&#9650;</button><button data-k="r">&#9654;</button><button class="o" data-k="o">OK</button>
 <span></span><span></span><button data-k="d">&#9660;</button><span></span><span></span>
</div>
<script>
const c=document.getElementById('c'), x=c.getContext('2d'), st=document.getElementById('s');
const img=x.createImageData(320,240), d=img.data;
let ws=null, retryMs=500;
function connect(){
  ws=new WebSocket('ws://'+location.host+'/ws');
  ws.binaryType='arraybuffer';
  ws.onopen=()=>{st.textContent='live';retryMs=500;};
  ws.onclose=()=>{st.textContent='disconnected, retrying...'; setTimeout(connect,retryMs);retryMs=Math.min(3000,retryMs*1.5);};
  ws.onerror=()=>{try{ws.close();}catch(_){}};
  ws.onmessage=e=>{
    if(typeof e.data==='string'){ st.textContent=e.data; return; }
    const bytes=new Uint8Array(e.data);
    if(bytes.length<8||bytes[0]!==78||bytes[1]!==83) return;
    const len=(bytes[4]|(bytes[5]<<8)|(bytes[6]<<16)|(bytes[7]<<24))>>>0;
    if(len!==bytes.length-8||len%3!==0||len>320*240*3) return;
    let o=8, i=0; const end=8+len;
    while(o<end){
      const n=bytes[o], col=bytes[o+1]|(bytes[o+2]<<8); o+=3;
      if(n===0||i/4+n>320*240) return;
      const r=((col>>11)&31)*255/31|0, g=((col>>5)&63)*255/63|0, b=(col&31)*255/31|0;
      for(let k=0;k<n;k++,i+=4){ d[i]=r; d[i+1]=g; d[i+2]=b; d[i+3]=255; }
    }
    if(i!==320*240*4) return;
    x.putImageData(img,0,0);
  };
}
c.onpointerdown=e=>{
  if(!ws||ws.readyState!==1) return;
  const r=c.getBoundingClientRect();
  const px=Math.min(319,Math.max(0,Math.floor((e.clientX-r.left)*320/r.width)));
  const py=Math.min(239,Math.max(0,Math.floor((e.clientY-r.top)*240/r.height)));
  ws.send('T '+px+' '+py);
};
function key(k){ if(ws&&ws.readyState===1) ws.send('K '+k); }
document.querySelectorAll('#pad button').forEach(b=>{
  let t=null;
  const go=()=>key(b.dataset.k);
  b.onpointerdown=e=>{ e.preventDefault(); go(); if('udlr'.includes(b.dataset.k)) t=setTimeout(function rep(){go();t=setTimeout(rep,90);},380); };
  const stop=()=>{ if(t){clearTimeout(t);t=null;} };
  b.onpointerup=stop; b.onpointerleave=stop; b.onpointercancel=stop;
});
addEventListener('keydown',e=>{
  const m={ArrowUp:'u',ArrowDown:'d',ArrowLeft:'l',ArrowRight:'r',Enter:'o',Escape:'e',Backspace:'e'}[e.key];
  if(m){ e.preventDefault(); key(m); }
});
c.addEventListener('wheel',e=>{ e.preventDefault(); key(e.deltaY>0?'d':'u'); },{passive:false});
connect();
</script></body></html>
)HTML";

#ifndef NX_MDNS_NAME
#define NX_MDNS_NAME "nexus"
#endif
static bool            nxMdnsUp = false;
static AsyncWebServer  nxHttp(80);
static AsyncWebSocket  nxWsSock("/ws");
static bool            nxHttpUp = false, nxPausedNote = false;
static uint16_t        nxFid = 0;
static uint8_t*        nxOut = nullptr;
static size_t          nxOutCap = 0;
static uint32_t        nxLastSend = 0, nxLastHash = 0;
static portMUX_TYPE    nxTapMux = portMUX_INITIALIZER_UNLOCKED;
static int             nxTapPendX = -1, nxTapPendY = -1;
static volatile char   nxKeyPend = 0;
static const uint32_t  NX_STREAM_GAP_MS = 160;          // about 6 frames per second at most

// one command from the browser (WebSocket text or USB line): "T x y" = tap, "K c" = key
static void nxParseCmd(const char* in, size_t len) {
  while (len && (in[len - 1] == '\n' || in[len - 1] == '\r' || in[len - 1] == ' ')) len--;
  if (len < 3 || len > 24) return;
  char buf[25];
  memcpy(buf, in, len);
  buf[len] = 0;
  if (len == 3 && buf[0] == 'K' && buf[1] == ' ' && strchr("udlroe", buf[2])) {
    nxKeyPend = buf[2];                          // one pending key is enough; the loop picks it up
    return;
  }
  if (len < 5) return;
  int x = -1, y = -1;
  if (sscanf(buf, "T %d %d", &x, &y) != 2) return;
  if (x < 0 || x >= 320 || y < 0 || y >= 240) return;
  portENTER_CRITICAL(&nxTapMux);
  nxTapPendX = x;
  nxTapPendY = y;
  portEXIT_CRITICAL(&nxTapMux);
}

// browser -> device over Wi-Fi
static void nxWsEvent(AsyncWebSocket* srv, AsyncWebSocketClient* cl, AwsEventType type,
                      void* arg, uint8_t* data, size_t len) {
  (void)srv; (void)cl;
  if (type == WS_EVT_CONNECT || type == WS_EVT_DISCONNECT) { nxLastHash = 0; return; }
  if (type != WS_EVT_DATA) return;
  AwsFrameInfo* info = (AwsFrameInfo*)arg;
  if (!info->final || info->index != 0 || info->len != len || info->opcode != WS_TEXT) return;
  nxParseCmd((const char*)data, len);
}

// RGB565 pixels -> runs (count, lo, hi). Returns the payload length, 0 if it does not fit.
static size_t nxEncode(const uint16_t* px, size_t n, uint8_t* out, size_t cap) {
  size_t o = 0, i = 0;
  while (i < n) {
    const uint16_t raw = px[i];                      // LovyanGFX sprites store RGB565 byte-swapped (big-endian)
    const uint16_t c = (uint16_t)((raw >> 8) | (raw << 8));
    size_t run = 1;
    while (i + run < n && run < 255 && px[i + run] == raw) run++;
    if (o + 3 > cap) return 0;
    out[o] = (uint8_t)run;
    out[o + 1] = (uint8_t)(c & 0xFF);
    out[o + 2] = (uint8_t)(c >> 8);
    o += 3;
    i += run;
  }
  return o;
}

// Encodes the screen into nxOut. Returns the bytes to send (header + payload), 0 if nothing changed.
static size_t nxBuildFrame() {
  if (!fbOK) return 0;
  const uint16_t* px = (const uint16_t*)fbMain.getBuffer();
  const size_t n = (size_t)fbMain.width() * (size_t)fbMain.height();
  if (!nxOut) {
    nxOutCap = (size_t)fbMain.width() * (size_t)fbMain.height() * 3; // worst case: every pixel is a one-pixel run
    nxOut = (uint8_t*)ps_malloc(nxOutCap + 8);
    if (!nxOut) return 0;
  }
  const size_t payload = nxEncode(px, n, nxOut + 8, nxOutCap);
  if (payload == 0) return 0;                      // capacity is sized for worst-case RLE
  uint32_t h = 2166136261u;
  for (size_t k = 0; k < payload; k++) { h ^= nxOut[8 + k]; h *= 16777619u; }
  if (h == nxLastHash) return 0;                   // nothing changed on screen
  nxLastHash = h;
  nxFid++;
  nxOut[0] = 'N';
  nxOut[1] = 'S';
  nxOut[2] = (uint8_t)(nxFid & 0xFF);
  nxOut[3] = (uint8_t)(nxFid >> 8);
  nxOut[4] = (uint8_t)(payload & 0xFF);
  nxOut[5] = (uint8_t)((payload >> 8) & 0xFF);
  nxOut[6] = (uint8_t)((payload >> 16) & 0xFF);
  nxOut[7] = (uint8_t)((payload >> 24) & 0xFF);
  return payload + 8;
}

static void nxSendFrame() {
  if (nxWsSock.count() == 0) return;
  const size_t total = nxBuildFrame();
  if (total) nxWsSock.binaryAll(nxOut, total);
}

// ---- USB mode: the same frames over the USB serial port, read by nexus_usb.html (Web Serial) ----
static size_t   nxUsbLen = 0, nxUsbOff = 0;
static bool     nxUsbWasUp = false;
static char     nxUsbLine[26];
static uint8_t  nxUsbLineN = 0;

static void nxUsbTick(uint32_t now) {
  const bool up = (bool)Serial;                     // true while a program has the port open
  if (!up) { nxUsbWasUp = false; nxUsbLen = nxUsbOff = 0; return; }
  if (!nxUsbWasUp) { nxUsbWasUp = true; nxLastHash = 0; nxUsbLen = nxUsbOff = 0; nxUsbLineN = 0; }

  while (Serial.available() > 0) {                  // commands: one line each
    const int ch = Serial.read();
    if (ch == '\n') { nxParseCmd(nxUsbLine, nxUsbLineN); nxUsbLineN = 0; }
    else if (ch != '\r') { if (nxUsbLineN < sizeof(nxUsbLine) - 1) nxUsbLine[nxUsbLineN++] = (char)ch; else nxUsbLineN = 0; }
  }

  if (nxUsbOff < nxUsbLen) {                        // finish the frame in flight, never block the loop
    int room = Serial.availableForWrite();
    if (room > 0) {
      size_t n = nxUsbLen - nxUsbOff;
      if (n > (size_t)room) n = (size_t)room;
      nxUsbOff += Serial.write(nxOut + nxUsbOff, n);
    }
    return;
  }
  nxUsbLen = nxUsbOff = 0;
  if (now - nxLastSend >= 40) {                     // up to about 25 frames per second
    nxLastSend = now;
    nxUsbLen = nxBuildFrame();
  }
}

bool nxStreamIsOn() { return nxStreamOn; }

void nxStreamSetMode(uint8_t m) {
  nxStreamMode = m ? 1 : 0;
  nxWsSock.closeAll();
  nxLastHash = 0;
  nxUsbLen = nxUsbOff = 0;
  nxPrefs.putUChar("webm", nxStreamMode);
  nxPausedNote = false;
}

void nxStreamToggle() {
  nxStreamOn = !nxStreamOn;
  if (!nxStreamOn) nxWsSock.closeAll();
  nxPrefs.putBool("stream", nxStreamOn);
  nxPausedNote = false;
}

// called from loop(): starts the server, applies browser taps, sends frames
static void nxStreamTick() {
  if (!nxStreamOn) { pktKeepLinkReq = false; return; }
  const uint32_t now = millis();

  // taps from the browser are played back as device touches
  int tx = -1, ty = -1;
  portENTER_CRITICAL(&nxTapMux);
  tx = nxTapPendX; ty = nxTapPendY;
  nxTapPendX = -1; nxTapPendY = -1;
  portEXIT_CRITICAL(&nxTapMux);
  if (tx >= 0) {
    onTap(tx, ty);
    redraw();
  }
  const char key = nxKeyPend;
  nxKeyPend = 0;
  if (key) nxKey(key);

  if (nxStreamMode == 1) {                               // USB: Wi-Fi is free, so the packet monitor may hop and drop the link
    pktKeepLinkReq = false;
    nxUsbTick(now);
    return;
  }
  pktKeepLinkReq = (WiFi.status() == WL_CONNECTED);      // the packet monitor then keeps the link (see nx_pktmon.h)
  static bool sleepOff = false;
  if (!sleepOff && WiFi.status() == WL_CONNECTED) { WiFi.setSleep(false); sleepOff = true; }   // modem sleep makes the stream stutter
  if (WiFi.status() != WL_CONNECTED) sleepOff = false;

  if (WiFi.status() != WL_CONNECTED) {
    if (nxMdnsUp) { MDNS.end(); nxMdnsUp = false; }      // restarted after the link returns
    if (!nxPausedNote) { nxWsSock.textAll("paused: no Wi-Fi"); nxPausedNote = true; }
    return;
  }
  if (!nxMdnsUp) {                                       // http://nexus.local, so nobody has to look up the IP
    if (MDNS.begin(NX_MDNS_NAME)) { MDNS.addService("http", "tcp", 80); nxMdnsUp = true; }
  }
  if (!nxHttpUp) {
    nxWsSock.onEvent(nxWsEvent);
    nxHttp.addHandler(&nxWsSock);
    nxHttp.on("/", HTTP_GET, [](AsyncWebServerRequest* req) { req->send(200, "text/html", NX_STREAM_PAGE); });
    nxHttp.begin();
    nxHttpUp = true;
  }
  nxPausedNote = false;
  nxWsSock.cleanupClients();
  const uint32_t gap = bleActive() ? 320 : NX_STREAM_GAP_MS;   // BLE scanning shares the radio: send a bit less often
  if (now - nxLastSend >= gap) {
    nxLastSend = now;
    nxSendFrame();
  }
}
