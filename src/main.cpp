/*
  Agape - a desktop message board for 2 to 8 people
  Hosyond 3.5" ESP32-S3 touchscreen (model ES3C35P)

  All boards run exactly the same program. Everything personal (WiFi, names,
  shared code) is typed in on a phone during setup and stored on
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
enum Screen { SCREEN_HOME, SCREEN_MENU, SCREEN_WIFI_SETUP, SCREEN_UPDATE, SCREEN_PICK };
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
  for (int i = 0; i < 4; i++) drawButton(8 + i * 118, 244, 110, 68, QUICK_LABELS[i], C_MAIN);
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

void drawSetupScreen(const char* note) {
  dirty = true;
  screen = SCREEN_WIFI_SETUP;
  tft.fillScreen(C_BG);
  drawTitleBar("Setup", "Cancel");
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
  connectWifi();
  redrawAll();
}

// ---------- messaging ----------
// Topics, all under agape/<secret code>/ :
//   <from>/<to>        a note, kept on the server until the next one
//   <from>/name        who has that board, so the others can show a name
//   <from>/seen/<to>   "I read your note"
// Payload:  TYPE|id|name|text   A = note to everyone, P = note to one person,
//                               N = name, S = seen
void sendNote(const String& text, int to) {
  if (!mqtt.connected()) { setStatus("Offline :(", 3000); return; }
  String payload = String(to ? "P" : "A") + "|" + String(esp_random(), HEX) + "|" + myName + "|" + text;
  bool ok = true;
  for (int b = 1; b <= MAX_BOARDS; b++) {
    if (b == me || (to && b != to)) continue;
    String topic = baseTopic + String(me) + "/" + String(b);
    if (!mqtt.publish(topic.c_str(), payload.c_str(), true)) ok = false;
  }
  setStatus(ok ? "Sent to " + cutTo(to ? names[to] : String("everyone"), 10) : String("Not sent, try again"), 3000);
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

  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("name", name);
  int board = atoi(web.arg("b").c_str());
  if (board < 1 || board > MAX_BOARDS) board = 1;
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

// ---------- touch ----------
void handleTouch() {
  int x, y;
  bool down = readTouch(x, y);
  bool tapped = down && !touching && millis() - lastTouch > 150;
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
      int i = (x - 8) / 118;
      if (i >= 0 && i < 4) {
        drawButton(8 + i * 118, 244, 110, 68, QUICK_LABELS[i], C_DEEP);   // pressed flash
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
        enterWifiSetup();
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
        enterWifiSetup();
      }
    }

  } else if (screen == SCREEN_WIFI_SETUP) {
    if (y < 45 && x > 385) exitWifiSetup();      // Cancel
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
    enterWifiSetup();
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

  if (screen == SCREEN_WIFI_SETUP) {
    dns.processNextRequest();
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
  if (screen != SCREEN_WIFI_SETUP) updateTick();
  if (dirty) flush();
}
