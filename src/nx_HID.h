#pragma once
/*
 * NEXUS-S3 HID subsystem
 * ESP32-S3 native Bad USB keyboard + mouse, SD script storage and bounded
 * DuckyScript-style interpreter/editor core.
 *
 * Include after the Arduino/ESP32 core headers. Call nxHIDInit() from setup,
 * nxHIDTick() from loop, and route the HID page's touch events to nxHIDTap().
 * The renderer is deliberately self-contained and uses the sketch's existing
 * LovyanGFX objects/macros: tft, SW, SH, C_BG, C_ACC, C_FG, C_DIM, C_KEY.
 */

#include <USB.h>
#include <USBHIDKeyboard.h>
#include <USBHIDMouse.h>
#include <SD.h>

#ifndef NX_HID_DIR
#define NX_HID_DIR "/BadUSB"
#endif
#ifndef NX_HID_SCRIPT_DIR
#define NX_HID_SCRIPT_DIR "/BadUSB/Scripts"
#endif

static USBHIDKeyboard nxHidKeyboard;
static USBHIDMouse nxHidMouse;

namespace NXHID {
  enum Page : uint8_t { PAGE_SCRIPTS, PAGE_EDITOR, PAGE_KEYBOARD, PAGE_MOUSE };
  enum RunState : uint8_t { IDLE, RUNNING, PAUSED, FINISHED, ERROR_STATE };
  static Page page = PAGE_SCRIPTS;
  static RunState state = IDLE;
  static bool initialized = false;
  static bool usbStarted = false;
  static bool mouseLeft = false, mouseRight = false;
  static int mousePrevX = -1, mousePrevY = -1;
  static int tapX0 = 0, tapY0 = 0;          // a short, still touch on the pad is a left click
  static uint32_t tapT0 = 0;
  static bool tapPending = false;
  static bool caps = false, shift = false;
  static String selected = "";
  static String editor = "";
  static String editorName = "NewScript.txt";
  static String status = "Bad USB idle";
  static File scriptFile;
  static uint32_t lineNo = 0, runAt = 0, delayUntil = 0;
  static uint16_t scriptCount = 0;
  static String names[32];
  static const size_t MAX_SCRIPT_BYTES = 8192;
  static const size_t MAX_LINE_BYTES = 180;

  static void setStatus(const String& s) { status = s; }
  static void ensureDirs() {
    if (!SD.exists(NX_HID_DIR)) SD.mkdir(NX_HID_DIR);
    if (!SD.exists(NX_HID_SCRIPT_DIR)) SD.mkdir(NX_HID_SCRIPT_DIR);
  }
  static String cleanName(String n) {
    n.trim(); n.replace("/", "_"); n.replace("\\", "_");
    if (!n.endsWith(".txt")) n += ".txt";
    return n;
  }
  static void refreshList() {
    scriptCount = 0;
    if (!sdOK) { setStatus("SD unavailable"); return; }
    ensureDirs();
    File dir = SD.open(NX_HID_SCRIPT_DIR);
    if (!dir || !dir.isDirectory()) { setStatus("Scripts folder error"); return; }
    File f = dir.openNextFile();
    while (f && scriptCount < 32) {
      if (!f.isDirectory()) {
        String n = String(f.name());
        int slash = n.lastIndexOf('/'); if (slash >= 0) n = n.substring(slash + 1);
        if (n.endsWith(".txt") || n.endsWith(".TXT")) names[scriptCount++] = n;
      }
      f.close(); f = dir.openNextFile();
    }
    dir.close();
    if (selected.length() == 0 && scriptCount) selected = names[0];
    setStatus(String(scriptCount) + " scripts on SD");
  }
  static String fullPath(const String& name) { return String(NX_HID_SCRIPT_DIR) + "/" + name; }

  static bool saveEditor() {
    if (!sdOK) { setStatus("SD unavailable"); return false; }
    ensureDirs();
    if (editor.length() > MAX_SCRIPT_BYTES) { setStatus("Script too large"); return false; }
    String n = editorName; n.trim(); n.replace("/", "_"); n.replace("\\", "_");
    if (!n.endsWith(".txt")) n += ".txt";
    if (!n.length() || n.length() > 40) { setStatus("Invalid filename"); return false; }
    if (SD.exists(fullPath(n))) SD.remove(fullPath(n));
    File f = SD.open(fullPath(n), FILE_WRITE);
    if (!f) { setStatus("Cannot save file"); return false; }
    f.print(editor); f.flush(); f.close(); editorName = n;
    editorName = n; selected = n;
    refreshList(); setStatus("Saved: " + n); return true;
  }
  static void newEditorFile() {
    editor = "";
    for (int i=1; i<=99; ++i) {
      String candidate = "Script_";
      if (i < 10) candidate += "0";
      candidate += String(i) + ".txt";
      if (!SD.exists(fullPath(candidate))) { editorName = candidate; setStatus("New: " + editorName); page = PAGE_EDITOR; return; }
    }
    editorName = "NewScript.txt"; setStatus("Name limit reached"); page = PAGE_EDITOR;
  }
  static bool loadEditor(const String& name) {
    File f = SD.open(fullPath(name), FILE_READ);
    if (!f) { setStatus("Cannot open script"); return false; }
    if (f.size() > MAX_SCRIPT_BYTES) { f.close(); setStatus("File exceeds 8 KB"); return false; }
    editor = ""; while (f.available()) editor += (char)f.read(); f.close();
    editorName = name; selected = name; page = PAGE_EDITOR; setStatus("Loaded " + name); return true;
  }
  static void editorInsert(char c) {
    if (editor.length() < MAX_SCRIPT_BYTES) editor += c;
  }
  static void editorBackspace() { if (editor.length()) editor.remove(editor.length()-1); }
  static void editorNewLine() { editorInsert('\n'); }

  static bool parseNumber(const String& s, long& v) {
    if (!s.length()) return false;
    char* endp = nullptr; v = strtol(s.c_str(), &endp, 10);
    return endp && *endp == 0;
  }
  static void releaseAll() {
    nxHidKeyboard.releaseAll();
    if (mouseLeft) nxHidMouse.release(MOUSE_LEFT);
    if (mouseRight) nxHidMouse.release(MOUSE_RIGHT);
    mouseLeft = mouseRight = false;
  }
  static bool runLine(String line) {
    line.trim(); if (!line.length() || line.startsWith("REM") || line.startsWith("//")) return true;
    int sp = line.indexOf(' ');
    String cmd = sp < 0 ? line : line.substring(0, sp);
    String arg = sp < 0 ? "" : line.substring(sp + 1);
    cmd.toUpperCase();
    if (cmd == "STRING") { nxHidKeyboard.print(arg); return true; }
    if (cmd == "DELAY") {
      long ms; if (!parseNumber(arg, ms) || ms < 0 || ms > 10000) return false;
      delayUntil = millis() + (uint32_t)ms; return true;
    }
    if (cmd == "ENTER") nxHidKeyboard.write(KEY_RETURN);
    else if (cmd == "TAB") nxHidKeyboard.write(KEY_TAB);
    else if (cmd == "SPACE") nxHidKeyboard.write(' ');
    else if (cmd == "BACKSPACE" || cmd == "DELETE") nxHidKeyboard.write(KEY_BACKSPACE);
    else if (cmd == "ESC") nxHidKeyboard.write(KEY_ESC);
    else if (cmd == "UP") nxHidKeyboard.write(KEY_UP_ARROW);
    else if (cmd == "DOWN") nxHidKeyboard.write(KEY_DOWN_ARROW);
    else if (cmd == "LEFT") nxHidKeyboard.write(KEY_LEFT_ARROW);
    else if (cmd == "RIGHT") nxHidKeyboard.write(KEY_RIGHT_ARROW);
    else if (cmd == "F1") nxHidKeyboard.write(KEY_F1);
    else if (cmd == "F2") nxHidKeyboard.write(KEY_F2);
    else if (cmd == "F3") nxHidKeyboard.write(KEY_F3);
    else if (cmd == "F4") nxHidKeyboard.write(KEY_F4);
    else if (cmd == "F5") nxHidKeyboard.write(KEY_F5);
    else if (cmd == "F6") nxHidKeyboard.write(KEY_F6);
    else if (cmd == "F7") nxHidKeyboard.write(KEY_F7);
    else if (cmd == "F8") nxHidKeyboard.write(KEY_F8);
    else if (cmd == "F9") nxHidKeyboard.write(KEY_F9);
    else if (cmd == "F10") nxHidKeyboard.write(KEY_F10);
    else if (cmd == "F11") nxHidKeyboard.write(KEY_F11);
    else if (cmd == "F12") nxHidKeyboard.write(KEY_F12);
    else if (cmd == "CTRL") nxHidKeyboard.press(KEY_LEFT_CTRL);
    else if (cmd == "ALT") nxHidKeyboard.press(KEY_LEFT_ALT);
    else if (cmd == "SHIFT") nxHidKeyboard.press(KEY_LEFT_SHIFT);
    else if (cmd == "GUI") nxHidKeyboard.press(KEY_LEFT_GUI);
    else if (cmd == "RELEASE") nxHidKeyboard.releaseAll();
    else if (cmd == "MOUSEMOVE") {
      int comma = arg.indexOf(','); if (comma < 0) return false;
      long dx,dy; if (!parseNumber(arg.substring(0,comma),dx) || !parseNumber(arg.substring(comma+1),dy)) return false;
      nxHidMouse.move((int8_t)constrain(dx,-127,127),(int8_t)constrain(dy,-127,127),0); return true;
    }
    else if (cmd == "CLICK") nxHidMouse.click(MOUSE_LEFT);
    else if (cmd == "RIGHTCLICK") nxHidMouse.click(MOUSE_RIGHT);
    else if (cmd == "SCROLL") { long v; if (!parseNumber(arg,v)) return false; nxHidMouse.move(0,0,(int8_t)constrain(v,-127,127)); }
    else return false;
    return true;
  }
  static bool startScript(const String& name) {
    if (!usbStarted) { setStatus("Bad USB not started"); return false; }
    if (state == RUNNING) return false;
    scriptFile = SD.open(fullPath(name), FILE_READ);
    if (!scriptFile) { setStatus("Cannot open script"); return false; }
    if (scriptFile.size() > MAX_SCRIPT_BYTES) { scriptFile.close(); setStatus("Script exceeds 8 KB"); return false; }
    selected = name; lineNo = 0; delayUntil = 0; state = RUNNING;
    setStatus("Running " + name + " - confirm host authorization");
    return true;
  }
  static void stopScript() {
    if (scriptFile) scriptFile.close();
    releaseAll(); state = IDLE; delayUntil = 0; setStatus("Stopped");
  }
  static void tick() {
    if (state != RUNNING) return;
    if (delayUntil && (int32_t)(millis() - delayUntil) < 0) return;
    delayUntil = 0;
    // One line per tick keeps the UI responsive and makes STOP immediate.
    String line = scriptFile.readStringUntil('\n');
    if (!line.length() && !scriptFile.available()) {
      scriptFile.close(); releaseAll(); state = FINISHED; setStatus("Script complete"); return;
    }
    if (line.length() > MAX_LINE_BYTES) { stopScript(); state = ERROR_STATE; setStatus("Line too long"); return; }
    ++lineNo;
    if (!runLine(line)) { stopScript(); state = ERROR_STATE; setStatus("Unsupported/invalid command at line " + String(lineNo)); }
  }

  static void typeKey(char c) {
    if (!usbStarted) return;
    if (c >= 'A' && c <= 'Z') { nxHidKeyboard.press(KEY_LEFT_SHIFT); nxHidKeyboard.write((uint8_t)(c-'A'+'a')); nxHidKeyboard.release(KEY_LEFT_SHIFT); }
    else nxHidKeyboard.write((uint8_t)c);
  }
  static void drawButton(int x,int y,int w,int h,const char* label,bool active=false) {
    uiButton(x,y,w,h,label,active);
  }
  static void draw() {
    tft.fillScreen(C_BG);
    drawHeader("BAD USB", usbStarted ? "ready" : "off");
    tft.setFont(&lgfx::fonts::Font2);
    static const char* const tabNames[] = {"SCRIPTS","EDITOR","KEYBOARD","MOUSE"};
    tabsDraw(tabNames, 4, page, 25);
    tft.setTextColor(C_FG,C_BG);
    if(page==PAGE_SCRIPTS) {
      tft.drawString("SD SCRIPTS",8,51);
      int rows=min((int)scriptCount,5); for(int i=0;i<rows;i++) {
        int y=70+i*23; bool sel=names[i]==selected;
        tft.fillRect(6,y,SW-12,22,sel?C_KEY:C_BG); tft.setTextColor(sel?C_ACC:C_FG,sel?C_KEY:C_BG);
        tft.drawString(names[i].c_str(),12,y+3);
      }
      drawButton(6,SH-47,SW/3-8,25,"OPEN");
      drawButton(SW/3+2,SH-47,SW/3-8,25,"RUN");
      drawButton(2*SW/3+2,SH-47,SW/3-8,25,"STOP");
    } else if(page==PAGE_EDITOR) {
      tft.drawString(editorName.c_str(),8,51);
      tft.drawRect(5,69,SW-10,SH-101,C_LINE);
      {
        // last lines of the script; long lines are cut to the box width
        const int cols=max(1,(SW-20)/6), rows=max(1,(SH-108)/10);
        int start=editor.length(), seen=0;
        while(start>0){ if(editor[start-1]=='\n' && ++seen>=rows) break; --start; }
        tft.setFont(&lgfx::fonts::Font0); int y=74, from=start;
        while(from<(int)editor.length() && y<SH-38){
          int nl=editor.indexOf('\n',from); if(nl<0) nl=editor.length();
          tft.drawString(editor.substring(from,min(nl,from+cols)).c_str(),10,y); y+=10; from=nl+1;
        }
      }
      drawButton(4,SH-28,SW/3-6,24,"SAVE"); drawButton(SW/3+1,SH-28,SW/3-6,24,"NEW"); drawButton(2*SW/3-2,SH-28,SW/3-2,24,"EDIT");
    } else if(page==PAGE_KEYBOARD) {
      drawKeyboard();          // the same keyboard as every other screen
    } else {
      tft.drawString("Tap = click, drag = move",8,52);
      tft.drawRect(5,72,SW-10,SH-130,C_ACC);
      drawButton(6,SH-50,SW/4-8,27,mouseLeft?"RELEASE":"L HOLD"); drawButton(SW/4+2,SH-50,SW/4-8,27,"RIGHT");
      drawButton(SW/2+2,SH-50,SW/4-8,27,"SCROLL+"); drawButton(3*SW/4+2,SH-50,SW/4-8,27,"SCROLL-");
    }
    if (page != PAGE_EDITOR) {
      tft.setFont(&lgfx::fonts::Font2); tft.setTextColor(C_DIM,C_BG);
      String st=status; if(state==RUNNING) st="RUN line "+String(lineNo)+"  "+selected;
      tft.drawString(st.c_str(),6,page==PAGE_KEYBOARD?52:SH-13);
    }
  }

  static void tap(int x,int y) {
    tapPending = false;
    const int hit=(y>=24 && y<47)?tabsHit(x,y):-1;
    if(y>=24 && y<47){ if(hit<0) return; page=(Page)hit; if(page==PAGE_KEYBOARD){kbPage=0;shiftState=0;buildKeyboard();} if(page==PAGE_SCRIPTS)refreshList(); draw();return;}
    if(page==PAGE_SCRIPTS){
      if(y>=70 && y<185){int i=(y-70)/23;if(i<scriptCount)selected=names[i];}
      else if(y>=SH-47){int b=x/(SW/3);if(b==0)loadEditor(selected);else if(b==1){ if(selected.length())startScript(selected);}else stopScript();}
    } else if(page==PAGE_EDITOR){
      if(y>=SH-28){ int b=x/(SW/3); if(b==0) saveEditor(); else if(b==1) newEditorFile(); else nxHIDOpenEditorKeyboard(); }
    } else if(page==PAGE_KEYBOARD){
      const int k=hitKey(x,y);
      if(k>=0){
        const char c=keys[k].code;
        if(c==KC_SHIFT) shiftState=shiftState?0:1;
        else if(c==KC_MODE){ kbPage=(kbPage+1)%3; buildKeyboard(); }
        else if(c==KC_DEL){ if(usbStarted) nxHidKeyboard.write(KEY_BACKSPACE); }
        else if(c==KC_SPACE) typeKey(' ');
        else if(c==KC_SEND) typeKey('\n');
        else { typeKey((shiftState && c>='a' && c<='z') ? (char)(c-32) : c); shiftState=0; }
      }
    } else {
      if(y>=72 && y<SH-55){ mousePrevX=x; mousePrevY=y; tapX0=x; tapY0=y; tapT0=millis(); tapPending=true; }
      else if(y>=SH-50){int b=x/(SW/4);if(b==0){ if(!mouseLeft){nxHidMouse.press(MOUSE_LEFT);mouseLeft=true;}else{nxHidMouse.release(MOUSE_LEFT);mouseLeft=false;} }else if(b==1)nxHidMouse.click(MOUSE_RIGHT);else nxHidMouse.move(0,0,b==2?1:-1);}
    }
    draw();
  }
}

// Public integration API
static inline void nxHIDTouchMove(int x, int y) {
  if (!NXHID::usbStarted || NXHID::page != NXHID::PAGE_MOUSE) return;
  if (y < 72 || y >= SH-55) { NXHID::tapPending = false; return; }
  if (NXHID::tapPending) {                  // hold the pointer still until it is clearly a drag
    if (abs(x - NXHID::tapX0) <= 6 && abs(y - NXHID::tapY0) <= 6 && millis() - NXHID::tapT0 < 250) return;
    NXHID::tapPending = false;
  }
  if (NXHID::mousePrevX >= 0 && NXHID::mousePrevY >= 0) {
    int dx = constrain(x - NXHID::mousePrevX, -127, 127);
    int dy = constrain(y - NXHID::mousePrevY, -127, 127);
    if (dx || dy) nxHidMouse.move((int8_t)dx, (int8_t)dy, 0);
  }
  NXHID::mousePrevX=x; NXHID::mousePrevY=y;
}
static inline void nxHIDReleaseAll() {
  if (!NXHID::usbStarted) return;
  nxHidKeyboard.releaseAll();
  nxHidMouse.release(MOUSE_LEFT | MOUSE_RIGHT | MOUSE_MIDDLE);
  NXHID::mouseLeft = false;
}
static inline void nxHIDTouchEnd() {
  // no click while L HOLD is on: a click would release the held button
  if (NXHID::tapPending && NXHID::usbStarted && NXHID::page == NXHID::PAGE_MOUSE &&
      millis() - NXHID::tapT0 < 250 && !NXHID::mouseLeft) nxHidMouse.click(MOUSE_LEFT);
  NXHID::tapPending = false;
  NXHID::mousePrevX=-1; NXHID::mousePrevY=-1;
}
static inline void nxHIDInit() {
  if (!NXHID::initialized) {
    nxHidKeyboard.begin(); nxHidMouse.begin();
    USB.begin(); NXHID::usbStarted = true;
    NXHID::initialized = true;
    NXHID::refreshList();
  }
}
static inline void nxHIDTick() { NXHID::tick(); }
static inline void nxHIDDraw() { NXHID::draw(); }
static inline void nxHIDTap(int x,int y) { NXHID::tap(x,y); }
static inline void nxHIDStop() { NXHID::stopScript(); }
static inline void nxHIDEditorInsert(char c) { NXHID::editorInsert(c); }
static inline void nxHIDEditorBackspace() { NXHID::editorBackspace(); }
static inline String nxHIDGetEditor() { return NXHID::editor; }
static inline void nxHIDSetEditor(const String& value) { NXHID::editor = value.substring(0, NXHID::MAX_SCRIPT_BYTES); NXHID::page = NXHID::PAGE_EDITOR; }
