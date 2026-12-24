/*
  Agape - a desktop message board for 2 to 8 people
  Hosyond 3.5" ESP32-S3 touchscreen (model ES3C35P)

  All boards run exactly the same program. Everything personal (WiFi, names,
  shared code) is typed in on the screen (or a phone) and stored on
  the board, so nothing private is kept in this file or on GitHub.

  Updates: once an hour the board asks GitHub for the newest release of the
  repo it was built from, and installs it if the number is higher than its own.
*/

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <LGFX_ES3C35P.hpp>

// Filled in automatically when GitHub builds the program (tools/version.py)
#ifndef FW_VERSION
#define FW_VERSION 0
#endif
#ifndef GITHUB_REPO
#define GITHUB_REPO ""
#endif

// ================== SETTINGS YOU MAY WANT TO CHANGE ==================
const int  SCREEN_ROTATION = 1;               // picture upside down? use 3
const char* MQTT_HOST  = "broker.hivemq.com";
const int   MQTT_PORT  = 1883;
const char* SETUP_AP   = "Agape-Setup";   // WiFi name shown during setup
const char* FW_ASSET   = "agape.bin";     // file name inside each release

const unsigned long UPDATE_EVERY_MS = 60UL * 60UL * 1000UL;   // 1 hour
const unsigned long FIRST_CHECK_MS  = 60UL * 1000UL;          // 1 minute after power-on

const char* QUICK_MSGS[4]   = { "I love you!", "Miss you", "Big hugs!", "<3" };
const char* QUICK_LABELS[4] = { "Love you", "Miss you", "Hugs", "Heart" };
// =====================================================================

LGFX lcd;
LGFX_Sprite tft(&lcd);      // everything is drawn here, then copied to the screen
WiFiClient net;
PubSubClient mqtt(net);
WebServer web(80);
DNSServer dns;
Preferences prefs;

// ---------- color themes ----------
// Add your own: name, background, main (header/buttons), deep (accents), card, text
struct Theme { const char* name; uint8_t bg[3], main[3], deep[3], card[3], text[3]; };
const Theme THEMES[] = {
  { "Pink",     {255,228,236}, {240, 98,146}, {173, 20, 87}, {255,255,255}, { 80, 30, 50} },
  { "Lavender", {237,231,246}, {149,117,205}, { 81, 45,168}, {255,255,255}, { 49, 27, 90} },
  { "Mint",     {224,242,233}, { 77,182,172}, {  0,121,107}, {255,255,255}, { 20, 60, 50} },
  { "Ocean",    {227,242,253}, { 66,165,245}, { 21,101,192}, {255,255,255}, { 20, 45, 80} },
  { "Sunset",   {255,236,219}, {255,138,101}, {216, 67, 21}, {255,255,255}, { 90, 40, 20} },
  { "Night",    { 25, 25, 35}, {120, 90,170}, {230,120,200}, { 50, 50, 68}, {240,230,250} },
};
const int NUM_THEMES = sizeof(THEMES) / sizeof(THEMES[0]);

uint16_t C_BG, C_MAIN, C_DEEP, C_CARD, C_TEXT;
int themeIdx = 0;

uint16_t rgb(const uint8_t c[3]) { return tft.color565(c[0], c[1], c[2]); }

String hexColor(const uint8_t c[3]) {
  char buf[8];
  snprintf(buf, sizeof(buf), "#%02x%02x%02x", c[0], c[1], c[2]);
  return String(buf);
}

void applyTheme(int i) {
  if (i < 0 || i >= NUM_THEMES) i = 0;
  themeIdx = i;
  C_BG   = rgb(THEMES[i].bg);
  C_MAIN = rgb(THEMES[i].main);
  C_DEEP = rgb(THEMES[i].deep);
  C_CARD = rgb(THEMES[i].card);
  C_TEXT = rgb(THEMES[i].text);
}

// ---------- state ----------
enum Screen { SCREEN_HOME, SCREEN_MENU, SCREEN_WIFI_SETUP, SCREEN_UPDATE, SCREEN_PICK,
              SCREEN_SETUP, SCREEN_NETS, SCREEN_BOARD, SCREEN_KEYS };
Screen screen = SCREEN_HOME;

// Boards are numbered 1 to MAX_BOARDS. The newest note from each person is kept.
const int MAX_BOARDS = 8;         // 9 is the most the topics allow, 8 fit on screen
struct Note { String id, from, text; bool toAll = true, unread = false; };
Note notes[MAX_BOARDS + 1];        // notes[2] = newest note from board 2
String names[MAX_BOARDS + 1];      // names[2] = who has board 2 ("" = not heard from)
int me = 1;                        // this board's number
int shown = 0;                     // whose note is on screen (0 = none yet)
int target = 0;                    // who we send to: 0 = everyone, else a board number
String baseTopic, statusText;
String savedSsid, savedPass, networkOptions;
String myName, pairCode, apPass;
String updateMsg = "Not checked yet";
bool forgetArmed = false, wasConnected = false;
bool dirty = false, touching = false, firstCheckDone = false, confirmedGood = false;
unsigned long lastTouch = 0, statusUntil = 0, lastMqttTry = 0,
              lastWifiTry = 0, forgetArmedAt = 0, lastUpdateCheck = 0;

// Copy the finished picture to the display
void flush() { tft.pushSprite(0, 0); dirty = false; }

// The touch panel reports portrait positions; turn them into landscape ones
bool readTouch(int& x, int& y) {
  int32_t tx, ty;
  if (!lcd.getTouch(&tx, &ty)) return false;
  if (SCREEN_ROTATION == 1) { x = ty;       y = 319 - tx; }
  else                      { x = 479 - ty; y = tx; }
  return true;
}

// ---------- drawing helpers ----------
void drawHeart(int x, int y, int s, uint16_t color) {
  tft.fillCircle(x - s / 2, y, s / 2, color);
  tft.fillCircle(x + s / 2, y, s / 2, color);
  tft.fillTriangle(x - s, y + s / 6, x + s, y + s / 6, x, y + s + s / 3, color);
}

// Draws text over several lines and returns how many. draw=false only counts.
int drawWrapped(const String& text, int cx, int y, int maxW, int lineH, bool draw = true) {
  int lines = 0;
  String line, word;
  for (int i = 0; i <= (int)text.length(); i++) {
    char c = i < (int)text.length() ? text[i] : ' ';
    if (c == ' ') {
      String test = line.length() ? line + " " + word : word;
      if (tft.textWidth(test.c_str()) > maxW && line.length()) {
        if (draw) tft.drawString(line.c_str(), cx, y);
        lines++;
        y += lineH;
        line = word;
      } else {
        line = test;
      }
      word = "";
    } else {
      word += c;
    }
  }
  if (line.length()) { if (draw) tft.drawString(line.c_str(), cx, y); lines++; }
  return lines;
}

// Header bar with a title on the left and a pill button on the right
void drawTitleBar(const String& title, const char* button) {
  tft.fillRect(0, 0, 480, 40, C_MAIN);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(TFT_WHITE, C_MAIN);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(title.c_str(), 12, 20);
  if (!button[0]) return;
  tft.fillRoundRect(390, 6, 80, 28, 14, C_DEEP);
  tft.setTextColor(TFT_WHITE, C_DEEP);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(button, 430, 20);
}

void drawButton(int x, int y, int w, int h, const String& label, uint16_t fill) {
  tft.fillRoundRect(x, y, w, h, 12, fill);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(TFT_WHITE, fill);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(label.c_str(), x + w / 2, y + h / 2);
}

// ---------- home screen ----------
void drawHeader() {
  if (screen != SCREEN_HOME) return;
  dirty = true;
  tft.fillRect(0, 0, 480, 40, C_MAIN);
  tft.setTextColor(TFT_WHITE, C_MAIN);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextDatum(ML_DATUM);
  String title = shown ? "From " + notes[shown].from : String("Agape");
  tft.drawString(title.c_str(), 12, 20);

  String right = statusText;
  if (!WiFi.isConnected()) right = "No WiFi";
  else if (!mqtt.connected()) right = "Connecting...";
  tft.setTextDatum(MR_DATUM);
  tft.drawString(right.c_str(), 430, 20);

  // menu icon (3 lines)
  for (int i = 0; i < 3; i++) tft.fillRoundRect(444, 11 + i * 8, 24, 3, 1, TFT_WHITE);
}

int unreadCount() {
  int n = 0;
  for (int b = 1; b <= MAX_BOARDS; b++) if (notes[b].unread) n++;
  return n;
}

void drawMessage() {
  if (screen != SCREEN_HOME) return;
  dirty = true;
  tft.fillRoundRect(10, 48, 460, 140, 14, C_CARD);
  tft.drawRoundRect(10, 48, 460, 140, 14, C_MAIN);

  if (!shown) {
    drawHeart(240, 88, 28, C_MAIN);
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setTextDatum(TC_DATUM);
    tft.drawString("No messages yet - send one!", 240, 146);
    return;
  }

  const Note& note = notes[shown];
  if (note.text == "<3") {
    drawHeart(240, 104, 38, C_DEEP);
  } else {
    tft.setFont(&FreeSansBold12pt7b);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setTextDatum(TC_DATUM);
    int lineH = 30, lines = drawWrapped(note.text, 240, 0, 420, lineH, false);
    if (lines > 2) {                            // long note: smaller letters
      tft.setFont(&FreeSansBold9pt7b);
      lineH = 22;
      lines = drawWrapped(note.text, 240, 0, 420, lineH, false);
    }
    drawWrapped(note.text, 240, 127 - lines * lineH / 2, 420, lineH);
  }

  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C_MAIN, C_CARD);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(note.toAll ? "to everyone" : "just to you", 24, 67);

  int waiting = unreadCount();
  if (waiting) {
    String badge = waiting > 1 ? String(waiting) + " NEW" : String("NEW");
    tft.fillRoundRect(386, 54, 74, 26, 13, C_DEEP);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(TFT_WHITE, C_DEEP);
    tft.setTextDatum(MC_DATUM);
    tft.drawString(badge.c_str(), 423, 67);
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_MAIN, C_CARD);
    tft.drawString(waiting > 1 ? "tap for the next note" : "tap to mark as read", 240, 175);
  }
}

// ---------- who to send to ----------
// Fills list with the choices in order (0 = everyone) and returns how many
int listTargets(int list[MAX_BOARDS]) {
  int n = 0;
  list[n++] = 0;
  for (int b = 1; b <= MAX_BOARDS; b++) if (b != me && names[b].length()) list[n++] = b;
  return n;
}

String targetName(int b) { return b ? names[b] : String("Everyone"); }

String cutTo(const String& s, unsigned int n) { return s.length() > n ? s.substring(0, n - 1) + "." : s; }

// Name in a rounded button, shortened until it fits
void drawChip(int x, int y, int w, int h, int b) {
  bool on = b == target;
  uint16_t fill = on ? C_DEEP : C_CARD;
  tft.fillRoundRect(x, y, w, h, 19, fill);
  if (!on) tft.drawRoundRect(x, y, w, h, 19, C_MAIN);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(on ? (uint16_t)TFT_WHITE : C_TEXT, fill);
  tft.setTextDatum(MC_DATUM);
  String label = targetName(b);
  while (label.length() > 3 && tft.textWidth(label.c_str()) > w - 18) label = cutTo(label, label.length() - 1);
  tft.drawString(label.c_str(), x + w / 2, y + h / 2);
}

// Full-screen list, used when there are too many names for one row
void drawPicker() {
  screen = SCREEN_PICK;
  dirty = true;
  tft.fillScreen(C_BG);
  drawTitleBar("Send to", "Cancel");
  int list[MAX_BOARDS], n = listTargets(list);
  for (int i = 0; i < n; i++) drawChip(10 + (i % 2) * 235, 50 + (i / 2) * 66, 225, 58, list[i]);
}

void drawTargets() {
  if (screen == SCREEN_PICK) { drawPicker(); return; }
  if (screen != SCREEN_HOME) return;
  dirty = true;
  tft.fillRect(0, 190, 480, 50, C_BG);
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextDatum(ML_DATUM);
  tft.drawString("To", 14, 215);

  int list[MAX_BOARDS], n = listTargets(list);
  if (n <= 3) {
    for (int i = 0; i < n; i++) drawChip(46 + i * 142, 196, 136, 38, list[i]);
  } else {
    drawChip(46, 196, 278, 38, target);
    drawButton(330, 196, 136, 38, "Change", C_MAIN);
  }
}

void drawButtons() {
  if (screen != SCREEN_HOME) return;
  dirty = true;
  for (int i = 0; i < 4; i++) drawButton(6 + i * 94, 244, 90, 68, QUICK_LABELS[i], C_MAIN);
  drawButton(6 + 4 * 94, 244, 92, 68, "Write", C_DEEP);
}

void redrawAll() {
  screen = SCREEN_HOME;
  tft.fillScreen(C_BG);
  drawHeader();
  drawMessage();
  drawTargets();
  drawButtons();
}

void heartAnimation() {
  for (int round = 0; round < 3; round++) {
    for (int s = 8; s <= 48; s += 8) {
      drawHeart(240, 100, s, C_DEEP);
      flush();
      delay(15);
    }
    tft.fillRoundRect(10, 48, 460, 140, 14, C_CARD);
  }
}

void setStatus(const String& s, unsigned long ms = 0) {
  statusText = s;
  statusUntil = ms ? millis() + ms : 0;
  drawHeader();
}

// ---------- settings menu ----------
String signalWord(int rssi) {
  if (rssi > -60) return "strong";
  if (rssi > -72) return "OK";
  return "weak";
}

String shortName(const String& s) { return s.length() > 18 ? s.substring(0, 17) + "..." : s; }

void drawMenuButtons() {
  drawButton(10, 264, 148, 48, "Setup", C_MAIN);
  drawButton(166, 264, 148, 48, forgetArmed ? "Tap again" : "Forget WiFi", forgetArmed ? C_DEEP : C_MAIN);
  drawButton(322, 264, 148, 48, "Check updates", C_MAIN);
  dirty = true;
}

void drawMenu() {
  dirty = true;
  screen = SCREEN_MENU;
  tft.fillScreen(C_BG);
  drawTitleBar("Settings", "Done");

  // --- colors ---
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextDatum(TL_DATUM);
  tft.drawString("Colors", 12, 50);

  for (int i = 0; i < NUM_THEMES; i++) {
    const Theme& t = THEMES[i];
    int x = 10 + i * 77;
    tft.fillRoundRect(x, 72, 70, 50, 10, rgb(t.bg));
    tft.drawRoundRect(x, 72, 70, 50, 10, rgb(t.main));
    drawHeart(x + 35, 90, 12, rgb(t.main));
    if (i == themeIdx) {                       // selected ring
      tft.drawRoundRect(x - 3, 69, 76, 56, 12, C_TEXT);
      tft.drawRoundRect(x - 2, 70, 74, 54, 11, C_TEXT);
    }
    tft.setTextFont(2);
    tft.setTextColor(C_TEXT, C_BG);
    tft.setTextDatum(TC_DATUM);
    tft.drawString(t.name, x + 35, 130);
  }

  // --- wifi ---
  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextDatum(TL_DATUM);
  tft.drawString("WiFi", 12, 152);

  String line1, line2;
  if (WiFi.isConnected()) {
    line1 = "Connected to " + shortName(WiFi.SSID()) + " (" + signalWord(WiFi.RSSI()) + " signal)";
    line2 = "Phone page: http://" + WiFi.localIP().toString();
  } else if (savedSsid.length()) {
    line1 = "Not connected - trying " + shortName(savedSsid);
    line2 = "Check the password, or move closer to the router";
  } else {
    line1 = "No network saved";
    line2 = "Tap Setup to connect";
  }
  tft.setFont(&FreeSans9pt7b);
  tft.drawString(line1.c_str(), 12, 172);
  tft.drawString(line2.c_str(), 12, 191);

  // --- updates ---
  tft.setFont(&FreeSansBold9pt7b);
  tft.drawString("Updates", 12, 216);
  tft.setFont(&FreeSans9pt7b);
  String line3 = "Version " + String(FW_VERSION) + " - " + updateMsg;
  tft.drawString(line3.c_str(), 12, 236);

  drawMenuButtons();
}

// ---------- wifi ----------
void connectWifi() {
  if (!savedSsid.length()) return;
  WiFi.mode(WIFI_STA);
  WiFi.begin(savedSsid.c_str(), savedPass.c_str());
  lastWifiTry = millis();
}

String htmlEsc(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;");
  s.replace(">", "&gt;");  s.replace("\"", "&quot;");
  return s;
}

void drawSetup();

void drawSetupScreen(const char* note) {
  dirty = true;
  screen = SCREEN_WIFI_SETUP;
  tft.fillScreen(C_BG);
  drawTitleBar("Setup with a phone", note ? "" : "Back");
  tft.fillRoundRect(10, 50, 460, 190, 14, C_CARD);
  tft.drawRoundRect(10, 50, 460, 190, 14, C_MAIN);

  if (note) {
    tft.setFont(&FreeSansBold12pt7b);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setTextDatum(MC_DATUM);
    tft.drawString(note, 240, 145);
    return;
  }

  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(C_TEXT, C_CARD);
  tft.setFont(&FreeSans9pt7b);
  tft.drawString("1. Scan with your phone camera,", 24, 62);
  tft.drawString("or join this WiFi yourself:", 42, 82);
  tft.drawString("2. If no page pops up, open:", 24, 158);
  tft.drawString("3. Fill it in and tap Save", 24, 212);

  tft.setFont(&FreeSansBold9pt7b);
  tft.setTextColor(C_DEEP, C_CARD);
  tft.drawString(SETUP_AP, 42, 106);
  String pw = "Password: " + apPass;
  tft.drawString(pw.c_str(), 42, 128);
  tft.drawString("http://192.168.4.1", 42, 182);

  String qr = String("WIFI:T:WPA;S:") + SETUP_AP + ";P:" + apPass + ";;";
  tft.fillRect(312, 68, 150, 150, TFT_WHITE);
  tft.qrcode(qr.c_str(), 320, 76, 134, 3);

  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextDatum(TC_DATUM);
  tft.drawString("Agape restarts by itself once it's saved.", 240, 270);
}

void enterWifiSetup() {
  drawSetupScreen("Looking for WiFi networks...");
  flush();
  mqtt.disconnect();
  WiFi.disconnect();
  WiFi.mode(WIFI_AP_STA);

  int n = WiFi.scanNetworks();
  networkOptions = "";
  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    String opt = "<option>" + htmlEsc(s) + "</option>";
    if (networkOptions.indexOf(opt) < 0) networkOptions += opt;   // skip duplicates
  }
  WiFi.scanDelete();

  // fresh password each time, shown only on the screen
  apPass = String(10000000UL + esp_random() % 90000000UL);
  WiFi.softAP(SETUP_AP, apPass.c_str());
  dns.start(53, "*", WiFi.softAPIP());   // makes the setup page pop up on phones
  drawSetupScreen(nullptr);
}

void exitWifiSetup() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  drawSetup();
}

// ---------- messaging ----------
// Topics, all under agape/<secret code>/ :
//   <from>/<to>        a note, kept on the server until the next one
//   <from>/name        who has that board, so the others can show a name
//   <from>/seen/<to>   "I read your note"
// Payload:  TYPE|id|name|text   A = note to everyone, P = note to one person,
//                               N = name, S = seen
bool sendNote(const String& text, int to) {
  if (!mqtt.connected()) { setStatus("Offline :(", 3000); return false; }
  String payload = String(to ? "P" : "A") + "|" + String(esp_random(), HEX) + "|" + myName + "|" + text;
  bool ok = true;
  for (int b = 1; b <= MAX_BOARDS; b++) {
    if (b == me || (to && b != to)) continue;
    String topic = baseTopic + String(me) + "/" + String(b);
    if (!mqtt.publish(topic.c_str(), payload.c_str(), true)) ok = false;
  }
  setStatus(ok ? "Sent to " + cutTo(to ? names[to] : String("everyone"), 10) : String("Not sent, try again"), 3000);
  return ok;
}

void saveNote(int b) {
  String n(b);
  prefs.putString(("id" + n).c_str(), notes[b].id);
  prefs.putString(("from" + n).c_str(), notes[b].from);
  prefs.putString(("text" + n).c_str(), notes[b].text);
  prefs.putBool(("all" + n).c_str(), notes[b].toAll);
  prefs.putBool(("new" + n).c_str(), notes[b].unread);
  prefs.putInt("shown", shown);
}

// Tap on the card: mark this note read, tell its sender, show the next new one
void readNote() {
  if (!shown || !unreadCount()) return;
  if (notes[shown].unread) {
    notes[shown].unread = false;
    String topic = baseTopic + String(me) + "/seen/" + String(shown);
    String payload = "S|" + notes[shown].id + "|" + myName + "|";
    mqtt.publish(topic.c_str(), payload.c_str(), false);
    saveNote(shown);
  }
  for (int b = 1; b <= MAX_BOARDS; b++) if (notes[b].unread) { shown = b; break; }
  prefs.putInt("shown", shown);
  drawHeader();
  drawMessage();
}

void onMqtt(char* topic, byte* data, unsigned int len) {
  // which board is it from?
  if (strncmp(topic, baseTopic.c_str(), baseTopic.length()) != 0) return;
  int b = topic[baseTopic.length()] - '0';
  if (b < 1 || b > MAX_BOARDS || b == me) return;

  String msg;
  for (unsigned int i = 0; i < len; i++) msg += (char)data[i];
  int p1 = msg.indexOf('|'), p2 = msg.indexOf('|', p1 + 1), p3 = msg.indexOf('|', p2 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0) return;
  String type = msg.substring(0, p1);
  String id   = msg.substring(p1 + 1, p2);
  String name = msg.substring(p2 + 1, p3);
  String text = msg.substring(p3 + 1);

  if (name.length() && !(names[b] == name)) {
    names[b] = name;
    prefs.putString(("name" + String(b)).c_str(), name);
    drawTargets();
  }

  if (type == "S") { setStatus("Seen by " + cutTo(name, 10), 5000); return; }

  if (type == "A" || type == "P") {
    if (id == notes[b].id) return;            // already have it (e.g. after reboot)
    notes[b].id = id; notes[b].from = name; notes[b].text = text;
    notes[b].toAll = type == "A"; notes[b].unread = true;
    // don't cover someone else's note that hasn't been read yet
    if (!shown || !notes[shown].unread) shown = b;
    saveNote(b);
    if (screen == SCREEN_HOME) {              // in the menu? it shows when you go back
      heartAnimation();
      drawHeader();
      drawMessage();
    }
  }
}

void mqttConnect() {
  if (mqtt.connected() || millis() - lastMqttTry < 5000) return;
  lastMqttTry = millis();
  String clientId = String("agape-") + String(me) + "-" + String(esp_random(), HEX);
  if (mqtt.connect(clientId.c_str())) {
    mqtt.subscribe((baseTopic + "+/" + String(me)).c_str());
    mqtt.subscribe((baseTopic + "+/name").c_str());
    mqtt.subscribe((baseTopic + "+/seen/" + String(me)).c_str());
    String hello = "N|0|" + myName + "|";
    mqtt.publish((baseTopic + String(me) + "/name").c_str(), hello.c_str(), true);
  }
  drawHeader();
}

// ---------- updates from GitHub ----------
// New programs start "on trial" until loop() confirms them. If one crashes
// before that, the ESP32 goes back to the previous version by itself.
extern "C" bool verifyRollbackLater() { return true; }

void drawUpdateScreen(int version, int percent) {
  screen = SCREEN_UPDATE;
  tft.fillScreen(C_BG);
  tft.fillRoundRect(10, 10, 460, 300, 14, C_CARD);
  tft.drawRoundRect(10, 10, 460, 300, 14, C_MAIN);
  drawHeart(240, 82, 36, C_DEEP);
  tft.setTextDatum(TC_DATUM);
  tft.setTextColor(C_TEXT, C_CARD);
  tft.setFont(&FreeSansBold12pt7b);
  String t = "Installing version " + String(version);
  tft.drawString(t.c_str(), 240, 160);
  tft.drawRoundRect(70, 205, 340, 24, 12, C_MAIN);
  int w = 332 * percent / 100;
  if (w >= 16) tft.fillRoundRect(74, 209, w, 16, 8, C_MAIN);
  tft.setFont(&FreeSans9pt7b);
  tft.drawString("Please keep Agape plugged in", 240, 252);
  flush();
}

// Returns "" when the new version is installed, otherwise what went wrong
String installUpdate(int version, const String& assetUrl, size_t size) {
  // GitHub answers with a one-time download address on another server.
  String location;
  {
    NetworkClientSecure tls;
    tls.useBuiltinCACertBundle();
    HTTPClient http;
    http.setTimeout(15000);
    if (!http.begin(tls, assetUrl)) return "download failed";
    http.addHeader("Accept", "application/octet-stream");
    int code = http.GET();
    location = http.getLocation();
    http.end();
    if (code < 300 || code >= 400 || !location.startsWith("https://")) return "download failed";
  }

  NetworkClientSecure tls;
  tls.useBuiltinCACertBundle();
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(tls, location)) return "download failed";
  int code = http.GET();
  if (code != 200 || http.getSize() != (int)size) { http.end(); return "download failed"; }
  if (!Update.begin(size)) { http.end(); return "update file doesn't fit"; }

  drawUpdateScreen(version, 0);
  int shown = 0;
  Update.onProgress([&](size_t done, size_t total) {
    int p = total ? (int)((uint64_t)done * 100 / total) : 0;
    if (p >= shown + 5) { shown = p; drawUpdateScreen(version, p); }
  });
  size_t written = Update.writeStream(*http.getStreamPtr());
  http.end();
  Update.onProgress(nullptr);
  if (written != size) { Update.abort(); return "download was interrupted"; }
  if (!Update.end()) return "update file was damaged";
  return "";
}

void checkForUpdate() {
  lastUpdateCheck = millis();
  firstCheckDone = true;
  if (!strlen(GITHUB_REPO) || FW_VERSION == 0) { updateMsg = "off (not built by GitHub)"; return; }
  if (!WiFi.isConnected()) { updateMsg = "no WiFi"; return; }

  int code;
  String body;
  {
    NetworkClientSecure tls;
    tls.useBuiltinCACertBundle();
    HTTPClient http;
    http.setTimeout(10000);
    if (!http.begin(tls, "https://api.github.com/repos/" GITHUB_REPO "/releases/latest")) {
      updateMsg = "couldn't reach GitHub"; return;
    }
    http.addHeader("Accept", "application/vnd.github+json");
    code = http.GET();
    if (code == 200) body = http.getString();
    http.end();
  }
  if (code == 404) { updateMsg = "no release published yet"; return; }
  if (code == 403 || code == 429) { updateMsg = "GitHub is busy, will try later"; return; }
  if (code != 200) { updateMsg = "couldn't reach GitHub"; return; }

  JsonDocument filter, doc;
  filter["tag_name"] = true;
  filter["assets"][0]["name"] = true;
  filter["assets"][0]["url"] = true;
  filter["assets"][0]["size"] = true;
  if (deserializeJson(doc, body.c_str(), DeserializationOption::Filter(filter))) {
    updateMsg = "couldn't read GitHub's answer"; return;
  }
  const char* tag = doc["tag_name"] | "";            // "v12" -> 12
  int latest = tag[0] == 'v' ? atoi(tag + 1) : 0;
  if (latest <= FW_VERSION) { updateMsg = "up to date"; return; }

  // Already tried this one and we're back on the old version? Then it
  // crashed. Don't install it again every hour, wait for a newer one.
  if (prefs.getInt("tried", 0) == latest) {
    updateMsg = "version " + String(latest) + " failed, skipped"; return;
  }

  String url;
  size_t size = 0;
  for (JsonObject a : doc["assets"].as<JsonArray>()) {
    if (strcmp(a["name"] | "", FW_ASSET) == 0) { url = a["url"] | ""; size = a["size"] | 0; }
  }
  if (!url.startsWith("https://api.github.com/") || !size) { updateMsg = "release has no " + String(FW_ASSET); return; }

  Screen before = screen;
  String problem = installUpdate(latest, url, size);
  if (!problem.length()) {
    prefs.putInt("tried", latest);
    drawUpdateScreen(latest, 100);
    delay(800);
    ESP.restart();
  }
  updateMsg = problem;
  if (screen == SCREEN_UPDATE) screen = before;
}

void redrawCurrent() { if (screen == SCREEN_MENU) drawMenu(); else redrawAll(); }

void updateTick() {
  // keep this version once it has run for 30 s and got online
  if (!confirmedGood && WiFi.isConnected() && millis() > 30000) {
    confirmedGood = true;
    esp_ota_mark_app_valid_cancel_rollback();
  }
  unsigned long wait = firstCheckDone ? UPDATE_EVERY_MS : FIRST_CHECK_MS;
  if (!confirmedGood || millis() - lastUpdateCheck < wait) return;
  if (lastTouch && millis() - lastTouch < 30000) return;       // someone is using it
  checkForUpdate();
  redrawCurrent();
}

// ---------- phone web pages ----------
const char PAGE[] PROGMEM = R"HTML(
<!doctype html><html><head><meta name=viewport content="width=device-width,initial-scale=1">
<title>Agape</title><style>
body{font-family:sans-serif;background:%BG%;display:flex;justify-content:center;padding:24px}
form{background:#fff;border-radius:16px;padding:20px;max-width:360px;width:100%;box-shadow:0 4px 16px #0001}
h2{color:%DEEP%;margin-top:0}textarea,input,select{width:100%;font-size:17px;border-radius:10px;border:1px solid %MAIN%;padding:10px;box-sizing:border-box;margin-top:8px}
textarea{height:110px}label{font-size:14px;color:#555;display:block;margin-top:12px}
button{margin-top:16px;width:100%;padding:14px;font-size:18px;border:0;border-radius:10px;background:%MAIN%;color:#fff}
</style></head><body>%BODY%</body></html>)HTML";

String page(const String& body) {
  String p = FPSTR(PAGE);
  const Theme& t = THEMES[themeIdx];
  p.replace("%BG%", hexColor(t.bg));
  p.replace("%MAIN%", hexColor(t.main));
  p.replace("%DEEP%", hexColor(t.deep));
  p.replace("%BODY%", body);
  return p;
}

void handleRoot() {
  if (screen == SCREEN_WIFI_SETUP) {
    String boards;
    for (int b = 1; b <= MAX_BOARDS; b++)
      boards += "<option value=" + String(b) + (b == me ? " selected>" : ">") + "Board " + String(b) + "</option>";
    String keep = " placeholder=\"Saved - leave blank to keep\"";
    web.send(200, "text/html", page(
      "<form method=POST action=/wifi><h2>Set up Agape</h2>"
      "<label>Your WiFi network</label><select name=s>" + networkOptions + "</select>"
      "<label>Not in the list? Type its name</label><input name=o>"
      "<label>WiFi password</label><input name=p type=password" + (savedSsid.length() ? keep : String("")) + ">"
      "<label>Your name (the others see this)</label><input name=n maxlength=16 required value=\"" + htmlEsc(myName) + "\">"
      "<label>Your board number (each of you picks a different one)</label><select name=b>" + boards + "</select>"
      "<label>Secret code (same on every board, 12+ letters or numbers)</label>"
      "<input name=c minlength=12 maxlength=40 pattern=\"[A-Za-z0-9]+\" autocapitalize=off" + (pairCode.length() ? keep : String(" required")) + ">"
      "<button>Save</button></form>"));
  } else {
    String to;
    int list[MAX_BOARDS], n = listTargets(list);
    for (int i = 0; i < n; i++)
      to += "<option value=" + String(list[i]) + (list[i] == target ? " selected>" : ">") + htmlEsc(targetName(list[i])) + "</option>";
    web.send(200, "text/html", page(
      "<form method=POST action=/send><h2>Send a love note</h2>"
      "<label>To</label><select name=to>" + to + "</select>"
      "<textarea name=msg maxlength=140 placeholder=\"Write something sweet...\"></textarea>"
      "<button>Send</button></form>"));
  }
}

void handleSend() {
  String m = web.arg("msg");
  // phones like to type curly quotes, which the screen font doesn't have
  m.replace("\u2019", "'"); m.replace("\u2018", "'");
  m.replace("\u201c", "\""); m.replace("\u201d", "\"");
  m.replace("\u2026", "..."); m.replace("\u2764\ufe0f", "<3"); m.replace("\u2764", "<3");
  m.replace("|", "/");
  m.trim();
  int to = atoi(web.arg("to").c_str());
  bool valid = to >= 0 && to <= MAX_BOARDS && to != me && (to == 0 || names[to].length());
  if (m.length() && valid) sendNote(m, to);
  web.sendHeader("Location", "/");
  web.send(303);
}

void saveSetup(const String& ssid, const String& pass, const String& name, int board, String code) {
  code.toLowerCase();                 // so capitals can't stop two boards from matching
  if (board < 1 || board > MAX_BOARDS) board = 1;
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("name", name);
  // new number or new code = different people, so forget the old notes and names
  if (board != me || !(code == pairCode)) {
    for (int b = 1; b <= MAX_BOARDS; b++) {
      notes[b] = Note();
      saveNote(b);
      prefs.putString(("name" + String(b)).c_str(), "");
    }
    prefs.putInt("shown", 0);
  }
  prefs.putInt("board", board);
  prefs.putString("code", code);
}

void goBack() { web.sendHeader("Location", "/"); web.send(303); }

void handleWifiSave() {
  if (screen != SCREEN_WIFI_SETUP) { goBack(); return; }
  String ssid = web.arg("o");
  ssid.trim();
  if (!ssid.length()) ssid = web.arg("s");
  String pass = web.arg("p"), name = web.arg("n"), code = web.arg("c");
  name.replace("|", "/"); name.trim(); code.trim();

  // blank = keep what was saved
  if (!pass.length() && ssid == savedSsid) pass = savedPass;
  if (!code.length()) code = pairCode;
  bool codeOk = code.length() >= 12;
  for (unsigned int i = 0; i < code.length(); i++) if (!isalnum((unsigned char)code[i])) codeOk = false;
  if (!ssid.length() || !name.length() || !codeOk) { goBack(); return; }

  saveSetup(ssid, pass, name, atoi(web.arg("b").c_str()), code);
  web.send(200, "text/html", page(
    "<form><h2>Saved!</h2><p>Agape is restarting and joining <b>" + htmlEsc(ssid) +
    "</b>. You can close this page.</p></form>"));
  drawSetupScreen("Saved! Restarting...");
  flush();
  delay(1500);
  ESP.restart();
}

void handleNotFound() {
  if (screen == SCREEN_WIFI_SETUP) {          // send phones to the setup page
    web.sendHeader("Location", "http://192.168.4.1/");
    web.send(302);
  } else {
    web.send(404, "text/plain", "Not found");
  }
}

// ---------- on-screen keyboard ----------
enum Field { FIELD_NOTE, FIELD_SSID, FIELD_PASS, FIELD_NAME, FIELD_CODE };
Field keyField;
String keyText, keyMsg, draft;        // draft = unsent note, kept if you cancel
int keyPage = 0, keyShift = 0;        // shift: 0 off, 1 next letter, 2 locked
unsigned long keyDownAt = 0, keyRepeatAt = 0;

const char* KEYS[3][3] = {
  { "qwertyuiop", "asdfghjkl",  "zxcvbnm" },
  { "1234567890", "-_.,!?@#$%", "&*+=/:;" },
  { "()[]{}<>^~", "'\"\\|`",    ""        },
};
const int KEY_SHIFT = 1, KEY_BACK = 2, KEY_PAGE = 3, KEY_DONE = 4;   // others = the letter

// what the setup screens are working on; nothing is saved until "Save"
String editSsid, editPass, editName, editCode, pickSsid, setupMsg;
bool pickSecure = true, wizard = false;
int editBoard = 0;

int keyRow(int r) { return 98 + r * 54; }

int keyAt(int x, int y) {
  if (y < 95) return 0;
  int r = min(3, (y - 95) / 54);
  if (r == 3) return x < 92 ? KEY_PAGE : x < 282 ? ' ' : x < 330 ? '.' : KEY_DONE;
  if (r == 2 && x < 72) return KEY_SHIFT;
  if (r == 2 && x >= 408) return KEY_BACK;
  const char* k = KEYS[keyPage][r];
  int n = strlen(k), left = (480 - n * 48) / 2;
  if (x < left || x >= left + n * 48) {          // a near miss counts as the end key
    if (!n || x < left - 24 || x >= left + n * 48 + 24) return 0;
    x = x < left ? left : left + n * 48 - 1;
  }
  char c = k[(x - left) / 48];
  return keyPage == 0 && keyShift ? toupper(c) : c;
}

void drawKey(int x, int y, int w, const char* label, bool special, bool down) {
  uint16_t fill = down ? C_DEEP : special ? C_MAIN : C_CARD;
  tft.fillRoundRect(x + 2, y, w - 4, 48, 8, fill);
  tft.setTextColor(down || special ? (uint16_t)TFT_WHITE : C_TEXT, fill);
  tft.setFont(special ? &FreeSansBold9pt7b : &FreeSansBold12pt7b);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(label, x + w / 2, y + 24);
}

String keyTitle() {
  if (keyMsg.length()) return keyMsg;
  switch (keyField) {
    case FIELD_NOTE: return "To " + targetName(target) + "  " + String((int)keyText.length()) + "/140";
    case FIELD_SSID: return "Name of your WiFi";
    case FIELD_PASS: return "Password for " + shortName(pickSsid);
    case FIELD_NAME: return "Your name";
    default:         return "Secret code, 12 or more (" + String((int)keyText.length()) + ")";
  }
}

void drawKeyboard(int pressed = 0) {
  screen = SCREEN_KEYS;
  dirty = true;
  tft.fillScreen(C_BG);
  drawTitleBar(keyTitle(), "Cancel");

  // what has been typed: the last two lines of it
  tft.fillRoundRect(6, 44, 468, 48, 8, C_CARD);
  tft.drawRoundRect(6, 44, 468, 48, 8, C_MAIN);
  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C_TEXT, C_CARD);
  tft.setTextDatum(ML_DATUM);
  String before, line;
  for (unsigned int i = 0; i < keyText.length(); i++) {
    String longer = line + keyText.substring(i, i + 1);
    if (tft.textWidth(longer.c_str()) > 440) { before = line; line = keyText.substring(i, i + 1); }
    else line = longer;
  }
  int y = before.length() ? 80 : 68;
  if (before.length()) tft.drawString(before.c_str(), 16, 57);
  tft.drawString(line.c_str(), 16, y);
  tft.fillRect(18 + tft.textWidth(line.c_str()), y - 9, 2, 18, C_DEEP);   // cursor

  for (int r = 0; r < 3; r++) {
    const char* k = KEYS[keyPage][r];
    int n = strlen(k), left = (480 - n * 48) / 2;
    for (int i = 0; i < n; i++) {
      char c = keyPage == 0 && keyShift ? toupper(k[i]) : k[i];
      char label[2] = { c, 0 };
      drawKey(left + i * 48, keyRow(r), 48, label, false, pressed == c);
    }
  }
  const char* shift = keyPage == 0 ? (keyShift == 2 ? "CAPS" : "Shift") : keyPage == 1 ? "#+=" : "123";
  drawKey(0, keyRow(2), 70, shift, true, pressed == KEY_SHIFT || (keyPage == 0 && keyShift));
  drawKey(410, keyRow(2), 70, "Del", true, pressed == KEY_BACK);
  drawKey(0, keyRow(3), 92, keyPage ? "abc" : "123", true, pressed == KEY_PAGE);
  drawKey(92, keyRow(3), 190, "space", false, pressed == ' ');
  drawKey(282, keyRow(3), 48, ".", false, pressed == '.');
  drawKey(330, keyRow(3), 150, keyField == FIELD_NOTE ? "Send" : "Done", true, pressed == KEY_DONE);
}

void openKeyboard(Field f, const String& text) {
  keyField = f;
  keyText = text;
  keyMsg = "";
  keyPage = 0;
  keyShift = (f == FIELD_NOTE || f == FIELD_NAME) && !text.length() ? 1 : 0;
  drawKeyboard();
}

void deleteLast() {
  int n = keyText.length();
  // letters typed on a phone, like e with an accent, can be more than one byte
  while (n > 1 && ((uint8_t)keyText[n - 1] & 0xC0) == 0x80) n--;
  if (n > 0) keyText = keyText.substring(0, n - 1);
}

// ---------- setup on the screen ----------
const int MAX_NETS = 20;
String netName[MAX_NETS];
bool netSecure[MAX_NETS];
int netRssi[MAX_NETS], netCount = 0, netPage = 0;

int firstMissing() {
  if (!editSsid.length()) return 0;
  if (!editName.length()) return 1;
  if (!editBoard) return 2;
  if (editCode.length() < 12) return 3;
  return -1;
}

void drawSetup() {
  screen = SCREEN_SETUP;
  dirty = true;
  tft.fillScreen(C_BG);
  drawTitleBar("Setup", pairCode.length() ? "Cancel" : "");
  const char* labels[4] = { "WiFi", "Your name", "Board number", "Secret code" };
  String values[4] = { editSsid, editName, editBoard ? String(editBoard) : String(""), editCode };
  for (int i = 0; i < 4; i++) {
    int y = 48 + i * 48;
    tft.fillRoundRect(10, y, 460, 43, 10, C_CARD);
    tft.drawRoundRect(10, y, 460, 43, 10, C_MAIN);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setTextDatum(ML_DATUM);
    tft.drawString(labels[i], 24, y + 21);
    String v = values[i].length() ? values[i] : String("tap to fill in");
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(values[i].length() ? C_TEXT : C_MAIN, C_CARD);
    while (v.length() > 3 && tft.textWidth(v.c_str()) > 280) v = cutTo(v, v.length() - 1);
    tft.setTextDatum(MR_DATUM);
    tft.drawString(v.c_str(), 456, y + 21);
  }
  tft.setFont(&FreeSans9pt7b);
  tft.setTextColor(C_DEEP, C_BG);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(setupMsg.length() ? setupMsg.c_str() : "Everyone uses the same code, but a different number", 240, 252);
  drawButton(10, 268, 225, 46, "Use a phone", C_MAIN);
  drawButton(245, 268, 225, 46, firstMissing() < 0 ? "Save" : "Next", C_DEEP);
}

void drawNets() {
  screen = SCREEN_NETS;
  dirty = true;
  tft.fillScreen(C_BG);
  drawTitleBar("Pick your WiFi", "Cancel");
  for (int i = 0; i < 5 && netPage * 5 + i < netCount; i++) {
    int k = netPage * 5 + i, y = 48 + i * 43;
    tft.fillRoundRect(10, y, 460, 38, 10, C_CARD);
    tft.drawRoundRect(10, y, 460, 38, 10, C_MAIN);
    tft.setFont(&FreeSansBold9pt7b);
    tft.setTextColor(C_TEXT, C_CARD);
    tft.setTextDatum(ML_DATUM);
    String v = netName[k];
    while (v.length() > 3 && tft.textWidth(v.c_str()) > 290) v = cutTo(v, v.length() - 1);
    tft.drawString(v.c_str(), 24, y + 19);
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_MAIN, C_CARD);
    tft.setTextDatum(MR_DATUM);
    String info = signalWord(netRssi[k]) + (netSecure[k] ? "" : ", no password");
    tft.drawString(info.c_str(), 456, y + 19);
  }
  if (!netCount) {
    tft.setFont(&FreeSans9pt7b);
    tft.setTextColor(C_TEXT, C_BG);
    tft.setTextDatum(MC_DATUM);
    tft.drawString("No networks found.", 240, 130);
    tft.drawString("Agape needs 2.4 GHz WiFi, not 5 GHz.", 240, 156);
  }
  drawButton(10, 268, 148, 46, "Scan again", C_MAIN);
  drawButton(166, 268, 148, 46, "Not listed", C_MAIN);
  if (netCount > 5) drawButton(322, 268, 148, 46, "More", C_MAIN);
}

void drawNotice(const String& a, const String& b) {
  dirty = true;
  tft.fillScreen(C_BG);
  drawHeart(240, 110, 36, C_DEEP);
  tft.setTextColor(C_TEXT, C_BG);
  tft.setTextDatum(MC_DATUM);
  tft.setFont(&FreeSansBold12pt7b);
  tft.drawString(a.c_str(), 240, 200);
  tft.setFont(&FreeSans9pt7b);
  tft.drawString(b.c_str(), 240, 235);
  flush();
}

void scanNets() {
  drawNotice("Looking for WiFi...", "This takes a few seconds");
  if (!WiFi.isConnected()) WiFi.disconnect();    // a scan can't run while it's trying to join
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks();
  netCount = netPage = 0;
  for (int i = 0; i < n && netCount < MAX_NETS; i++) {   // strongest first
    String s = WiFi.SSID(i);
    bool skip = !s.length();
    for (int k = 0; k < netCount; k++) if (netName[k] == s) skip = true;
    if (skip) continue;
    netName[netCount] = s;
    netRssi[netCount] = WiFi.RSSI(i);
    netSecure[netCount++] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  drawNets();
}

void drawBoards() {
  screen = SCREEN_BOARD;
  dirty = true;
  tft.fillScreen(C_BG);
  drawTitleBar("Pick a number nobody else has", "Cancel");
  for (int b = 1; b <= MAX_BOARDS; b++) {
    int x = 10 + (b - 1) % 4 * 117, y = 56 + (b - 1) / 4 * 128;
    drawButton(x, y, 109, 118, String(b), b == editBoard ? C_DEEP : C_MAIN);
    if (names[b].length() && b != me) {          // already taken by someone
      tft.setFont(&FreeSans9pt7b);
      tft.drawString(cutTo(names[b], 9).c_str(), x + 54, y + 88);
    }
  }
}

void openSetupItem(int i) {
  setupMsg = "";
  if (i == 0) scanNets();
  else if (i == 1) openKeyboard(FIELD_NAME, editName);
  else if (i == 2) drawBoards();
  else openKeyboard(FIELD_CODE, editCode);
}

// First time: go straight on to the next empty line
void setupItemDone() {
  int next = firstMissing();
  if (wizard && next >= 0) openSetupItem(next);
  else drawSetup();
}

void enterSetup() {
  mqtt.disconnect();
  editSsid = savedSsid; editPass = savedPass;
  editName = myName;    editCode = pairCode;
  editBoard = pairCode.length() ? me : 0;
  wizard = !pairCode.length();
  setupMsg = "";
  drawSetup();
}

void leaveSetup() {
  if (!WiFi.isConnected()) connectWifi();
  lastMqttTry = 0;
  redrawAll();
}

// Try the WiFi first, so a typo in the password shows up right here
void trySaveSetup() {
  if (!(editSsid == savedSsid && editPass == savedPass)) {
    drawNotice("Connecting...", shortName(editSsid));
    WiFi.mode(WIFI_STA);
    WiFi.disconnect();
    delay(300);
    WiFi.begin(editSsid.c_str(), editPass.c_str());
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) delay(100);
    if (WiFi.status() != WL_CONNECTED) {
      setupMsg = WiFi.status() == WL_NO_SSID_AVAIL ? "Can't find that WiFi. Is it 2.4 GHz and in range?"
                                                  : "Couldn't connect. Check the WiFi password.";
      WiFi.disconnect();
      drawSetup();
      return;
    }
  }
  saveSetup(editSsid, editPass, editName, editBoard, editCode);
  drawNotice("Saved!", "Agape is restarting");
  delay(1200);
  ESP.restart();
}

// Waiting on someone to finish setup? Then messages and updates can wait.
bool inSetup() {
  return screen == SCREEN_WIFI_SETUP || screen == SCREEN_SETUP || screen == SCREEN_NETS ||
         screen == SCREEN_BOARD || (screen == SCREEN_KEYS && keyField != FIELD_NOTE);
}

// "Done" or "Send" on the keyboard
void keyboardDone() {
  String t = keyText;
  if (keyField != FIELD_PASS) t.trim();
  if (keyField == FIELD_NOTE || keyField == FIELD_NAME) t.replace("|", "/");

  switch (keyField) {
    case FIELD_NOTE:
      if (!t.length()) { keyMsg = "Type something first"; break; }
      if (!mqtt.connected()) { keyMsg = "Offline, try again soon"; break; }
      if (!sendNote(t, target)) { keyMsg = "Not sent, try again"; break; }
      draft = "";
      redrawAll();
      return;
    case FIELD_SSID:
      if (!t.length()) { keyMsg = "Type the name first"; break; }
      pickSsid = t; pickSecure = false;          // unknown, so any password is allowed
      openKeyboard(FIELD_PASS, "");
      return;
    case FIELD_PASS:
      if (!t.length() && pickSsid == savedSsid) t = savedPass;   // left blank = no change
      if (pickSecure && t.length() < 8) { keyMsg = "WiFi passwords have 8 or more"; break; }
      editSsid = pickSsid; editPass = t;
      setupItemDone();
      return;
    case FIELD_NAME:
      if (!t.length()) { keyMsg = "Type your name first"; break; }
      editName = t;
      setupItemDone();
      return;
    case FIELD_CODE:
      if (t.length() < 12) { keyMsg = "Needs 12 or more, has " + String((int)t.length()); break; }
      editCode = t;
      setupItemDone();
      return;
  }
  drawKeyboard();
}

void keyboardTap(int x, int y) {
  if (y < 45) {
    if (x > 385) {                               // Cancel
      if (keyField == FIELD_NOTE) { draft = keyText; redrawAll(); }
      else drawSetup();
    }
    return;
  }
  int k = keyAt(x, y);
  if (!k) return;
  keyMsg = "";
  drawKeyboard(k);                               // show the key pressed
  flush();
  if (k == KEY_DONE) { keyboardDone(); return; }
  if (k == KEY_BACK) deleteLast();
  else if (k == KEY_PAGE) { keyPage = keyPage ? 0 : 1; keyShift = 0; }
  else if (k == KEY_SHIFT) {
    if (keyPage) keyPage = 3 - keyPage;
    else keyShift = (keyShift + 1) % 3;
  } else {
    unsigned int most = keyField == FIELD_NOTE ? 140 : keyField == FIELD_PASS ? 63 :
                        keyField == FIELD_NAME ? 16 : keyField == FIELD_CODE ? 40 : 32;
    if (keyField == FIELD_CODE && !isalnum(k)) keyMsg = "Letters and numbers only";
    else if (keyText.length() >= most) keyMsg = "That's the longest it can be";
    else keyText += (char)k;
    if (keyShift == 1) keyShift = 0;
  }
  drawKeyboard();
}

// ---------- touch ----------
void handleTouch() {
  int x, y;
  bool down = readTouch(x, y);
  bool tapped = down && !touching && millis() - lastTouch > 150;
  if (down && !touching) keyDownAt = millis();
  // holding Del keeps deleting
  if (down && touching && screen == SCREEN_KEYS && keyAt(x, y) == KEY_BACK &&
      millis() - keyDownAt > 500 && millis() - keyRepeatAt > 80) {
    keyRepeatAt = millis();
    deleteLast();
    drawKeyboard(KEY_BACK);
  }
  if (!down && touching && screen == SCREEN_KEYS) drawKeyboard();
  touching = down;
  if (down) lastTouch = millis();
  if (!tapped) return;                           // holding a finger down counts once

  if (screen == SCREEN_HOME) {
    if (y < 45 && x > 420) {                     // menu icon
      forgetArmed = false;
      drawMenu();
    } else if (y >= 190 && y < 240) {            // who to send to
      int list[MAX_BOARDS], n = listTargets(list), i = (x - 43) / 142;
      if (n > 3) drawPicker();
      else if (x >= 43 && i < n) { target = list[i]; drawTargets(); }
    } else if (y >= 240) {                       // quick-send buttons
      int i = max(0, x - 4) / 94;
      if (i >= 4) {
        openKeyboard(FIELD_NOTE, draft);
      } else {
        drawButton(6 + i * 94, 244, 90, 68, QUICK_LABELS[i], C_DEEP);   // pressed flash
        flush();
        sendNote(QUICK_MSGS[i], target);
        delay(120);
        drawButtons();
      }
    } else if (y > 46) {                         // the note itself
      readNote();
    }

  } else if (screen == SCREEN_PICK) {
    int list[MAX_BOARDS], n = listTargets(list), i = (y - 46) / 66 * 2 + (x >= 240 ? 1 : 0);
    if (y < 45) {
      if (x > 385) redrawAll();                  // Cancel
    } else if (y >= 46 && i < n) {
      target = list[i];
      redrawAll();
    }

  } else if (screen == SCREEN_MENU) {
    if (y < 45 && x > 385) {                     // Done
      redrawAll();
    } else if (y >= 65 && y < 150 && x >= 10) {  // color swatches
      int i = (x - 10) / 77;
      if (i < NUM_THEMES && (x - 10) % 77 < 70) {
        applyTheme(i);
        prefs.putInt("theme", i);
        drawMenu();                              // live preview
      }
    } else if (y >= 258) {
      if (x >= 318) {
        updateMsg = "checking...";
        drawMenu();
        flush();
        checkForUpdate();
        redrawCurrent();
      } else if (x < 162) {
        enterSetup();
      } else if (!forgetArmed) {                 // ask for a second tap
        forgetArmed = true;
        forgetArmedAt = millis();
        drawMenuButtons();
      } else {
        forgetArmed = false;
        savedSsid = ""; savedPass = "";
        prefs.putString("ssid", "");
        prefs.putString("pass", "");
        WiFi.disconnect(true);
        enterSetup();
      }
    }

  } else if (screen == SCREEN_WIFI_SETUP) {
    if (y < 45 && x > 385) exitWifiSetup();      // Back

  } else if (screen == SCREEN_KEYS) {
    keyboardTap(x, y);

  } else if (screen == SCREEN_SETUP) {
    if (y < 45) {
      if (x > 385 && pairCode.length()) leaveSetup();
    } else if (y < 240) {
      openSetupItem((y - 45) / 49);
    } else if (y >= 262) {
      if (x < 240) enterWifiSetup();
      else if (firstMissing() >= 0) openSetupItem(firstMissing());
      else trySaveSetup();
    }

  } else if (screen == SCREEN_NETS) {
    int k = netPage * 5 + (y - 46) / 43;
    if (y < 45) {
      if (x > 385) drawSetup();
    } else if (y < 261) {
      if (k < netCount) {
        pickSsid = netName[k];
        pickSecure = netSecure[k];
        if (pickSecure) openKeyboard(FIELD_PASS, "");
        else { editSsid = pickSsid; editPass = ""; setupItemDone(); }
      }
    } else if (y >= 264) {
      if (x < 162) scanNets();
      else if (x < 318) openKeyboard(FIELD_SSID, "");
      else if (netCount > 5) { netPage = (netPage + 1) * 5 < netCount ? netPage + 1 : 0; drawNets(); }
    }

  } else if (screen == SCREEN_BOARD) {
    if (y < 45) {
      if (x > 385) drawSetup();
    } else if (y >= 52) {
      editBoard = min(3, max(0, x - 6) / 117) + 1 + (y >= 180 ? 4 : 0);
      setupItemDone();
    }
  }
}

// ---------- setup / loop ----------
void setup() {
  Serial.begin(115200);

  lcd.init();
  lcd.setBrightness(200);
  tft.setPsram(true);
  tft.setColorDepth(16);
  tft.createSprite(320, 480);
  tft.setRotation(SCREEN_ROTATION);   // landscape 480x320

  prefs.begin("agape");
  applyTheme(prefs.getInt("theme", 0));
  me = prefs.getInt("board", 1);
  if (me < 1 || me > MAX_BOARDS) me = 1;
  for (int b = 1; b <= MAX_BOARDS; b++) {
    String n(b);
    notes[b].id     = prefs.getString(("id" + n).c_str(), "");
    notes[b].from   = prefs.getString(("from" + n).c_str(), "");
    notes[b].text   = prefs.getString(("text" + n).c_str(), "");
    notes[b].toAll  = prefs.getBool(("all" + n).c_str(), true);
    notes[b].unread = prefs.getBool(("new" + n).c_str(), false);
    names[b]        = prefs.getString(("name" + n).c_str(), "");
  }
  shown = prefs.getInt("shown", 0);
  if (shown < 0 || shown > MAX_BOARDS || !notes[shown].text.length()) shown = 0;
  savedSsid = prefs.getString("ssid", "");
  savedPass = prefs.getString("pass", "");
  myName    = prefs.getString("name", "");
  pairCode  = prefs.getString("code", "");

  baseTopic = "agape/" + pairCode + "/";

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setCallback(onMqtt);

  web.on("/", HTTP_GET, handleRoot);
  web.on("/send", HTTP_POST, handleSend);
  web.on("/wifi", HTTP_POST, handleWifiSave);
  web.onNotFound(handleNotFound);

  if (!savedSsid.length() || !pairCode.length()) {      // first boot
    WiFi.mode(WIFI_STA);          // web.begin() needs the network running
    enterSetup();
    flush();
    web.begin();
    return;
  }

  redrawAll();
  flush();
  connectWifi();
  unsigned long start = millis();
  while (!WiFi.isConnected() && millis() - start < 15000) delay(250);
  web.begin();

  wasConnected = WiFi.isConnected();
  if (wasConnected) {
    Serial.print("Board IP: "); Serial.println(WiFi.localIP());
    setStatus(WiFi.localIP().toString(), 8000);   // shows the IP for your phone
  } else {
    drawHeader();
  }
}

void loop() {
  web.handleClient();

  if (inSetup()) {
    if (screen == SCREEN_WIFI_SETUP) dns.processNextRequest();
    handleTouch();
    if (dirty) flush();
    return;
  }

  // keep WiFi up (retry every 15 s, not every loop)
  if (!WiFi.isConnected() && savedSsid.length() && millis() - lastWifiTry > 15000) {
    WiFi.disconnect();
    connectWifi();
  }

  bool connected = WiFi.isConnected();
  if (connected != wasConnected) {               // refresh status on change
    wasConnected = connected;
    if (screen == SCREEN_HOME) drawHeader();
    else if (screen == SCREEN_MENU) drawMenu();
  }

  if (connected) {
    mqttConnect();
    mqtt.loop();
  }

  if (statusUntil && millis() > statusUntil) { statusUntil = 0; statusText = ""; drawHeader(); }
  if (forgetArmed && millis() - forgetArmedAt > 3000) {
    forgetArmed = false;
    if (screen == SCREEN_MENU) drawMenuButtons();
  }

  handleTouch();
  if (screen == SCREEN_HOME || screen == SCREEN_MENU) updateTick();   // never while typing
  if (dirty) flush();
}
