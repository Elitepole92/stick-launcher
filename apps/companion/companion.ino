// ===========================================================================
// Companion-Taste fuer den M5StickS3
// ===========================================================================
//
// Loest per Tastendruck Buttons in Bitfocus Companion aus (ueber WLAN).
//   A kurz  -> Companion-Button 1      B kurz -> Companion-Button 2
//   A lang  -> Companion-Button 3      B lang -> Menue
//   Power   -> aus
// Die Tasten wirken auch bei ausgeschaltetem Display sofort.
//
// Einrichten: B lang -> "Einrichten" -> am Handy ins WLAN "Companion-Setup",
// Seite oeffnet sich -> WLAN der Veranstaltung, IP des Companion-Rechners und die
// drei Buttons (Seite / Zeile / Spalte, wie in Companion angezeigt) eintragen.
//
// Companion: HTTP-API (Standard, Port 8000): POST /api/location/<Seite>/<Zeile>/<Spalte>/press
//            oder UDP (Port 51235):          "LOCATION <Seite>/<Zeile>/<Spalte> PRESS"
// HTTP ist in Companion normalerweise an; UDP muss unter Settings -> Protocols erst
// eingeschaltet werden (Standard-Port 51235).
//
// Gehoert zum Stick-Launcher (github.com/Elitepole92/stick-launcher):
// Menue -> "Apps" fuehrt zurueck. Notfall: beim Einschalten B gedrueckt halten.
// ===========================================================================

#include <Arduino.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_sleep.h>
#include <functional>

#if __has_include("version.h")
#include "version.h"  // legt GitHub beim Bauen an
#endif
#ifndef FW_BUILD
#define FW_BUILD 0
#endif
#ifndef FW_NAME
#define FW_NAME "dev"
#endif

// ---------------------------------------------------------------------------
// Einstellungen
// ---------------------------------------------------------------------------
static constexpr const char *COPYRIGHT = "(c) 2026 Daniel Lassak";
static constexpr const char *SETUP_SSID = "Companion-Setup";
static constexpr uint32_t DISPLAY_OFF_MS = 30000;     // Display aus nach 30 s (Tasten wirken weiter)
static constexpr uint32_t SLEEP_MS = 30UL * 60000;    // Tiefschlaf nach 30 min ohne Tastendruck
static constexpr uint32_t SETUP_MAX_MS = 600000;      // Setup-WLAN spaetestens nach 10 min zu
static constexpr uint8_t BRIGHT_ON = 110;
static constexpr int PIN_BTN_A = 11;
static constexpr int PIN_BTN_B = 12;
static constexpr int ACTIONS = 3;

struct Action {
  String label;
  int page = 1, row = 0, col = 0;
};

struct Config {
  String ssid, pass;  // WLAN der Veranstaltung (leer = WLAN aus dem Launcher)
  String host;        // IP des Companion-Rechners
  int port = 8000;
  bool udp = false;   // false = HTTP-API, true = UDP
  Action act[ACTIONS];
};

enum class Screen : uint8_t { Main, Menu, Setup, Confirm };

// ===========================================================================
// Stick-Launcher
// ===========================================================================
namespace launcher {

bool installed() {
  if (!esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr)) return false;
  Preferences p;
  if (!p.begin("launcher", true)) return false;
  bool ok = p.getUChar("inst", 0) == 1;
  p.end();
  return ok;
}

bool start() {
  const esp_partition_t *f = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  if (!f || esp_ota_set_boot_partition(f) != ESP_OK) return false;
  delay(100);
  esp_restart();
  return true;
}

// Notfall: B beim Einschalten 1,5 s gedrueckt halten -> Launcher
void checkBootKey() {
  if (esp_reset_reason() == ESP_RST_DEEPSLEEP || !installed()) return;
  M5.update();
  if (!M5.BtnB.isPressed()) return;
  uint32_t t0 = millis();
  while (millis() - t0 < 1500) {
    delay(20);
    M5.update();
    if (!M5.BtnB.isPressed()) return;
  }
  start();
}

}  // namespace launcher

// ===========================================================================
namespace app {

M5Canvas canvas(&M5.Display);
Config cfg;
Screen screen = Screen::Main;
size_t cursor = 0;
bool launcherMode = false;

// Anzeige der Kacheln: Ergebnis des letzten Drucks
int flashTile = -1;
bool flashOk = false;
uint32_t flashAt = 0;
String lastResult;
String flashMsg;
uint32_t flashUntil = 0;

uint32_t lastInput = 0;
uint32_t lastPress = 0;
uint32_t lastDraw = 0;
uint32_t bootMs = 0;
bool displayOff = false;
bool waitRelease = false;
bool wifiWanted = false;

// Setup-WLAN
WebServer server(80);
DNSServer dns;
bool setupOn = false;
bool setupSaved = false;
uint32_t setupSince = 0, setupSavedAt = 0;

constexpr uint16_t COL_ACC = 0x2C7F;
constexpr uint16_t COL_RED = 0xE8E4;
constexpr uint16_t COL_MUT = 0x9CF3;
constexpr uint16_t COL_OK = 0x2E8B;
constexpr uint16_t COL_WARN = 0xFC60;
constexpr uint16_t COL_SEL = 0x18E3;
constexpr uint16_t COL_TILE = 0x10A2;
constexpr int ROW_Y = 26;
constexpr int ROW_H = 28;
constexpr int FOOT_Y = 204;

// ------------------------------------------------------------------ Helfer
void flash(const String &m, uint32_t ms = 3000) {
  flashMsg = m;
  flashUntil = millis() + ms;
}

String ascii(const String &s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (c < 0x80) {
      o += (char)c;
      continue;
    }
    if (c == 0xC3 && i + 1 < s.length()) {
      uint8_t d = s[++i];
      switch (d) {
        case 0xA4: o += "ae"; break;
        case 0xB6: o += "oe"; break;
        case 0xBC: o += "ue"; break;
        case 0x84: o += "Ae"; break;
        case 0x96: o += "Oe"; break;
        case 0x9C: o += "Ue"; break;
        case 0x9F: o += "ss"; break;
        default: o += '?';
      }
      continue;
    }
    if ((c & 0xC0) == 0x80) continue;
    o += '?';
  }
  return o;
}

String fit(String s, int w) {
  s = ascii(s);
  if (canvas.textWidth(s) <= w) return s;
  while (s.length() > 1 && canvas.textWidth(s + "..") > w) s.remove(s.length() - 1);
  return s + "..";
}

String loc(const Action &a) { return String(a.page) + "/" + String(a.row) + "/" + String(a.col); }

// ------------------------------------------------------------------ Einstellungen
void loadConfig() {
  Preferences p;
  p.begin("companion", true);
  cfg.ssid = p.getString("ssid", "");
  cfg.pass = p.getString("pass", "");
  cfg.host = p.getString("host", "");
  cfg.port = p.getInt("port", 8000);
  cfg.udp = p.getBool("udp", false);
  for (int i = 0; i < ACTIONS; i++) {
    String k = String(i);
    cfg.act[i].label = p.getString(("l" + k).c_str(), i == 0 ? "Taste A" : (i == 1 ? "Taste B" : "A lang"));
    cfg.act[i].page = p.getInt(("p" + k).c_str(), 1);
    cfg.act[i].row = p.getInt(("r" + k).c_str(), 0);
    cfg.act[i].col = p.getInt(("c" + k).c_str(), i);
  }
  p.end();
}

void saveConfig() {
  Preferences p;
  p.begin("companion", false);
  p.putString("ssid", cfg.ssid);
  p.putString("pass", cfg.pass);
  p.putString("host", cfg.host);
  p.putInt("port", cfg.port);
  p.putBool("udp", cfg.udp);
  for (int i = 0; i < ACTIONS; i++) {
    String k = String(i);
    p.putString(("l" + k).c_str(), cfg.act[i].label);
    p.putInt(("p" + k).c_str(), cfg.act[i].page);
    p.putInt(("r" + k).c_str(), cfg.act[i].row);
    p.putInt(("c" + k).c_str(), cfg.act[i].col);
  }
  p.end();
}

// WLAN: eigenes (Veranstaltung), sonst das aus dem Launcher/Delfino
void wifiCredentials(String &s, String &pw) {
  s = cfg.ssid;
  pw = cfg.pass;
  if (s.length()) return;
  Preferences p;
  p.begin("wifi", true);
  s = p.getString("s", "");
  pw = p.getString("p", "");
  p.end();
}

void wifiStart() {
  String s, pw;
  wifiCredentials(s, pw);
  wifiWanted = s.length() > 0;
  if (!wifiWanted) return;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(s.c_str(), pw.c_str());
}

bool wifiOk() { return WiFi.status() == WL_CONNECTED; }

// ------------------------------------------------------------------ Companion
// Loest Button i aus. Liefert true bei Erfolg (UDP: gesendet).
bool press(int i, String &msg) {
  const Action &a = cfg.act[i];
  if (!cfg.host.length()) {
    msg = "Companion-IP fehlt";
    return false;
  }
  if (!wifiOk()) {
    msg = "Kein WLAN";
    return false;
  }
  WiFi.setSleep(false);  // nach einem Druck schnell reagieren
  if (cfg.udp) {
    WiFiUDP u;
    if (!u.beginPacket(cfg.host.c_str(), cfg.port)) {
      msg = "UDP-Fehler";
      return false;
    }
    u.print("LOCATION " + loc(a) + " PRESS");
    bool ok = u.endPacket();
    msg = ok ? "gesendet " + loc(a) : String("UDP-Fehler");
    return ok;
  }
  WiFiClient c;
  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(1500);
  String url = "http://" + cfg.host + ":" + String(cfg.port) + "/api/location/" + loc(a) + "/press";
  if (!http.begin(c, url)) {
    msg = "Adresse ungueltig";
    return false;
  }
  int code = http.POST("");
  http.end();
  if (code >= 200 && code < 300) {
    msg = "OK " + loc(a);
    return true;
  }
  if (code == 404) msg = "Button " + loc(a) + " unbekannt";
  else if (code < 0) msg = "Companion nicht erreichbar";
  else msg = "Fehler " + String(code);
  return false;
}

void doPress(int i) {
  String msg;
  flashOk = press(i, msg);
  flashTile = i;
  flashAt = millis();
  lastResult = msg;
  lastPress = millis();
  lastDraw = 0;
}

// Verbindung testen: antwortet Companion?
void testConnection() {
  if (!wifiOk()) {
    flash("Kein WLAN", 4000);
    return;
  }
  if (!cfg.host.length()) {
    flash("Companion-IP fehlt", 4000);
    return;
  }
  if (cfg.udp) {
    flash("UDP: keine Rueckmeldung moeglich. WLAN ok, IP " + WiFi.localIP().toString(), 5000);
    return;
  }
  WiFiClient c;
  HTTPClient http;
  http.setConnectTimeout(2000);
  http.setTimeout(2000);
  int code = -1;
  if (http.begin(c, "http://" + cfg.host + ":" + String(cfg.port) + "/")) {
    code = http.GET();
    http.end();
  }
  flash(code > 0 ? "Companion erreichbar" : "Companion nicht erreichbar", 4000);
}

// ------------------------------------------------------------------ Setup-WLAN
String htmlEsc(const String &s) {
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;";
    else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;";
    else if (c == '"') o += "&quot;";
    else o += c;
  }
  return o;
}

String setupPage() {
  String h =
      "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>Companion-Taste</title><style>body{font:16px -apple-system,sans-serif;margin:18px;max-width:440px}"
      "input,select,button{font:inherit;width:100%;padding:10px;margin:4px 0 10px;box-sizing:border-box;"
      "border-radius:9px;border:1px solid #bbb}button{background:#1f6feb;color:#fff;border:0;font-weight:600}"
      "fieldset{border:1px solid #ddd;border-radius:10px;margin:12px 0;padding:8px 12px}"
      ".r{display:flex;gap:6px}.r label{flex:1}small{color:#666}</style>"
      "<h2>Companion-Taste</h2><form method=post action=/save>"
      "<fieldset><legend>WLAN der Veranstaltung</legend>"
      "<label>WLAN-Name</label><input name=ssid autocapitalize=none autocorrect=off value=\"" + htmlEsc(cfg.ssid) + "\">"
      "<label>Passwort</label><input name=pass type=password placeholder='leer lassen = unveraendert'>"
      "<small>Leerer WLAN-Name = WLAN aus dem Launcher.</small></fieldset>"
      "<fieldset><legend>Companion</legend>"
      "<label>IP-Adresse des Companion-Rechners</label><input name=host autocapitalize=none placeholder='z.B. 192.168.1.20' value=\"" +
      htmlEsc(cfg.host) + "\">"
      "<div class=r><label>Protokoll<select name=proto><option value=http" + String(cfg.udp ? "" : " selected") +
      ">HTTP (8000)</option><option value=udp" + String(cfg.udp ? " selected" : "") +
      ">UDP (51235)</option></select></label>"
      "<label>Port<input name=port type=number value=" + String(cfg.port) + "></label></div></fieldset>";
  const char *keys[] = {"A kurz", "B kurz", "A lang"};
  for (int i = 0; i < ACTIONS; i++) {
    const Action &a = cfg.act[i];
    String k = String(i);
    h += "<fieldset><legend>" + String(keys[i]) + "</legend><label>Name (fuers Display)</label><input name=l" + k +
         " value=\"" + htmlEsc(a.label) + "\"><div class=r><label>Seite<input name=p" + k + " type=number value=" +
         String(a.page) + "></label><label>Zeile<input name=r" + k + " type=number value=" + String(a.row) +
         "></label><label>Spalte<input name=c" + k + " type=number value=" + String(a.col) + "></label></div></fieldset>";
  }
  h += "<button>Speichern</button></form><p><small>Seite/Zeile/Spalte stehen in Companion am Button "
       "(z.B. 1/0/3). Die API muss unter Settings &rarr; Protocols aktiv sein.</small></p>";
  return h;
}

void setupStart() {
  WiFi.disconnect(true);
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  static bool routes = false;
  if (!routes) {
    routes = true;
    server.on("/", HTTP_GET, [] { server.send(200, "text/html", setupPage()); });
    server.on("/save", HTTP_POST, [] {
      String oldSsid = cfg.ssid;
      cfg.ssid = server.arg("ssid");
      cfg.ssid.trim();
      if (server.arg("pass").length() || cfg.ssid != oldSsid) cfg.pass = server.arg("pass");
      cfg.host = server.arg("host");
      cfg.host.trim();
      cfg.udp = server.arg("proto") == "udp";
      int port = server.arg("port").toInt();
      if (port <= 0 || port > 65535) port = cfg.udp ? 51235 : 8000;
      if (cfg.udp && port == 8000) port = 51235;
      if (!cfg.udp && port == 51235) port = 8000;
      cfg.port = port;
      for (int i = 0; i < ACTIONS; i++) {
        String k = String(i);
        cfg.act[i].label = server.arg("l" + k);
        cfg.act[i].page = server.arg("p" + k).toInt();
        cfg.act[i].row = server.arg("r" + k).toInt();
        cfg.act[i].col = server.arg("c" + k).toInt();
        if (cfg.act[i].page < 1) cfg.act[i].page = 1;
      }
      saveConfig();
      setupSaved = true;
      setupSavedAt = millis();
      server.send(200, "text/html",
                  "<meta charset=utf-8><meta name=viewport content='width=device-width'><h2>Gespeichert!</h2>"
                  "<p>Der Stick verbindet sich jetzt mit dem WLAN. Du kannst das WLAN am Handy wieder wechseln.</p>");
    });
    server.onNotFound([] {
      server.sendHeader("Location", "http://192.168.4.1/");
      server.send(302, "text/plain", "");
    });
  }
  server.begin();
  setupOn = true;
  setupSaved = false;
  setupSince = millis();
  screen = Screen::Setup;
}

void setupStop() {
  if (!setupOn) return;
  server.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  setupOn = false;
  screen = Screen::Main;
  wifiStart();
}

// ------------------------------------------------------------------ Strom
template <class T>
auto imuSleep(T &i, int) -> decltype(i.sleep(), void()) {
  i.sleep();
}
template <class T>
void imuSleep(T &, long) {}

void displayOn() {
  if (displayOff) {
    M5.Display.wakeup();
    displayOff = false;
  }
  M5.Display.setBrightness(BRIGHT_ON);
  lastDraw = 0;
}

void deepSleep() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  M5.Display.setBrightness(0);
  M5.Display.sleep();
  imuSleep(M5.Imu, 0);
  int idleA = digitalRead(PIN_BTN_A), idleB = digitalRead(PIN_BTN_B);
  uint64_t mask = (1ULL << PIN_BTN_A) | (idleA == idleB ? (1ULL << PIN_BTN_B) : 0);
  esp_sleep_enable_ext1_wakeup(mask, idleA ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH);
  esp_deep_sleep_start();
}

void powerOff() {
  setupStop();
  M5.Display.setBrightness(0);
  M5.Display.sleep();
  M5.Power.powerOff();
  delay(500);
  deepSleep();
}

// ------------------------------------------------------------------ Zeichnen
void header(const String &t, uint16_t col) {
  int w = canvas.width();
  canvas.fillRect(0, 0, w, 22, col);
  canvas.setTextColor(TFT_WHITE);
  canvas.setFont(&fonts::Font2);
  int bat = M5.Power.getBatteryLevel();
  int right = w - 3;
  if (bat >= 0) {
    canvas.setTextDatum(middle_right);
    String b = String(bat) + "%";
    canvas.drawString(b, right, 11);
    right -= canvas.textWidth(b) + 4;
  }
  canvas.setFont(&fonts::FreeSansBold9pt7b);
  canvas.setTextDatum(middle_left);
  canvas.drawString(fit(t, right - 4), 3, 11);
}

int wrapText(const String &text, int x, int y, int w, int lineH, int maxLines, bool center) {
  String t = ascii(text) + " ";
  String line, word;
  int lines = 0;
  canvas.setTextDatum(center ? top_center : top_left);
  int cx = center ? x + w / 2 : x;
  for (size_t i = 0; i < t.length() && lines < maxLines; i++) {
    char c = t[i];
    if (c != ' ') {
      word += c;
      continue;
    }
    String test = line.length() ? line + " " + word : word;
    if (canvas.textWidth(test) > w && line.length()) {
      canvas.drawString(line, cx, y);
      y += lineH;
      lines++;
      line = word;
    } else {
      line = test;
    }
    word = "";
  }
  if (line.length() && lines < maxLines) {
    canvas.drawString(fit(line, w), cx, y);
    y += lineH;
  }
  return y;
}

void footer(const String &l1, const char *l2) {
  int w = canvas.width();
  canvas.drawFastHLine(6, FOOT_Y - 4, w - 12, 0x31A6);
  canvas.setFont(&fonts::Font2);
  if (millis() < flashUntil) {
    canvas.setTextColor(COL_WARN);
    wrapText(flashMsg, 2, FOOT_Y, w - 4, 17, 2, true);
    return;
  }
  canvas.setTextDatum(top_center);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString(fit(l1, w - 4), w / 2, FOOT_Y + 2);
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(COL_MUT);
  canvas.drawString(l2, w / 2, FOOT_Y + 22);
}

void drawMain() {
  int w = canvas.width();
  header("Companion", COL_ACC);
  // Verbindungsstatus
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(top_center);
  String st;
  uint16_t sc = COL_MUT;
  if (!wifiWanted) {
    st = "Kein WLAN eingerichtet";
    sc = COL_WARN;
  } else if (!wifiOk()) {
    st = "WLAN verbindet ...";
    sc = COL_WARN;
  } else if (!cfg.host.length()) {
    st = "Companion-IP fehlt";
    sc = COL_WARN;
  } else {
    st = "-> " + cfg.host + (cfg.udp ? " (UDP)" : "");
    sc = COL_OK;
  }
  canvas.setTextColor(sc);
  canvas.drawString(fit(st, w - 6), w / 2, 27);
  // Drei Kacheln
  const char *keys[] = {"A", "B", "A lang"};
  for (int i = 0; i < ACTIONS; i++) {
    int y = 40 + i * 52;
    bool fl = flashTile == i && millis() - flashAt < 700;
    uint16_t bg = fl ? (flashOk ? COL_OK : COL_RED) : COL_TILE;
    canvas.fillRoundRect(3, y, w - 6, 48, 7, bg);
    canvas.setFont(&fonts::Font0);
    canvas.setTextDatum(top_left);
    canvas.setTextColor(fl ? TFT_WHITE : COL_MUT);
    canvas.drawString(keys[i], 9, y + 5);
    canvas.setTextDatum(top_right);
    canvas.drawString(loc(cfg.act[i]), w - 9, y + 5);
    canvas.setFont(&fonts::FreeSansBold9pt7b);
    canvas.setTextColor(TFT_WHITE);
    wrapText(cfg.act[i].label, 6, y + 16, w - 12, 15, 2, true);
  }
  footer(lastResult.length() ? lastResult : String("Bereit"), "B lang: Menue");
}

size_t menuCount() { return launcherMode ? 5 : 4; }

String menuText(size_t i) {
  if (!launcherMode && i >= 2) i++;  // ohne Launcher kein "Apps"
  const char *t[] = {"Einrichten", "Verbindung testen", "Apps (Launcher)", "Ausschalten", "Schliessen"};
  return t[i];
}

void drawMenu() {
  int w = canvas.width();
  header("Menue", COL_ACC);
  size_t n = menuCount();
  if (cursor >= n) cursor = 0;
  for (size_t i = 0; i < n; i++) {
    int y = ROW_Y + i * ROW_H;
    bool sel = i == cursor;
    if (sel) canvas.fillRoundRect(2, y + 1, w - 6, ROW_H - 3, 5, COL_SEL);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextDatum(middle_left);
    canvas.setTextColor(sel ? TFT_WHITE : COL_MUT);
    canvas.drawString(fit(menuText(i), w - 16), 7, y + ROW_H / 2);
  }
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(top_center);
  canvas.setTextColor(COL_MUT);
  canvas.drawString(wifiOk() ? "IP " + WiFi.localIP().toString() : String("nicht verbunden"), w / 2, 170);
  canvas.drawString(COPYRIGHT, w / 2, 182);
  canvas.drawString(String("Version ") + FW_NAME, w / 2, 192);
  footer("A: OK    B: weiter", "B lang: schliessen");
}

void drawConfirm() {
  int w = canvas.width();
  header("Ausschalten?", COL_RED);
  const char *t[] = {"Nein", "Ja, ausschalten"};
  for (int i = 0; i < 2; i++) {
    int y = ROW_Y + i * ROW_H;
    bool sel = (size_t)i == cursor;
    if (sel) canvas.fillRoundRect(2, y + 1, w - 6, ROW_H - 3, 5, COL_SEL);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextDatum(middle_left);
    canvas.setTextColor(sel ? TFT_WHITE : COL_MUT);
    canvas.drawString(t[i], 7, y + ROW_H / 2);
  }
  footer("A: OK    B: weiter", "");
}

void drawSetup() {
  int w = canvas.width();
  header("Einrichten", COL_ACC);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_WHITE);
  int y = wrapText("Am Handy ins WLAN", 4, 30, w - 8, 17, 1, true);
  canvas.setTextColor(COL_OK);
  y = wrapText(SETUP_SSID, 4, y, w - 8, 17, 1, true);
  canvas.setTextColor(TFT_WHITE);
  y = wrapText("gehen. Die Seite oeffnet sich von selbst, sonst im Browser:", 4, y + 6, w - 8, 17, 4, true);
  canvas.setTextColor(COL_OK);
  y = wrapText("192.168.4.1", 4, y, w - 8, 17, 1, true);
  canvas.setTextColor(TFT_WHITE);
  wrapText(setupSaved ? "Gespeichert!" : "WLAN, Companion-IP und Buttons eintragen.", 4, y + 6, w - 8, 17, 3, true);
  footer("A: Schliessen", "");
}

void draw() {
  canvas.fillSprite(TFT_BLACK);
  switch (screen) {
    case Screen::Main: drawMain(); break;
    case Screen::Menu: drawMenu(); break;
    case Screen::Confirm: drawConfirm(); break;
    case Screen::Setup: drawSetup(); break;
  }
  canvas.pushSprite(0, 0);
}

// ------------------------------------------------------------------ Bedienung
void menuSelect(size_t i) {
  if (!launcherMode && i >= 2) i++;
  switch (i) {
    case 0: setupStart(); break;
    case 1:
      screen = Screen::Main;
      testConnection();
      break;
    case 2:
      if (!launcher::start()) flash("Launcher nicht gefunden");
      break;
    case 3:
      screen = Screen::Confirm;
      cursor = 0;
      break;
    default: screen = Screen::Main; break;
  }
}

void begin() {
  esp_ota_mark_app_valid_cancel_rollback();
  setCpuFrequencyMhz(80);
  bootMs = millis();
  waitRelease = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1;
  canvas.setColorDepth(16);
  canvas.createSprite(M5.Display.width(), M5.Display.height());
  M5.Display.setBrightness(BRIGHT_ON);
  launcherMode = launcher::installed();
  loadConfig();
  wifiStart();
  lastInput = lastPress = millis();
  draw();
}

void loop() {
  M5.update();
  if (setupOn) {
    dns.processNextRequest();
    server.handleClient();
    uint32_t m = millis();
    if ((setupSaved && m - setupSavedAt > 4000) || m - setupSince > SETUP_MAX_MS) {
      bool saved = setupSaved;
      setupStop();
      if (saved) flash("Gespeichert, verbinde ...");
    }
  }

  bool aClick = M5.BtnA.wasClicked(), aHold = M5.BtnA.wasHold();
  bool bClick = M5.BtnB.wasClicked(), bHold = M5.BtnB.wasHold();
  bool pwr = M5.BtnPWR.wasClicked();
  if (waitRelease) {
    if (!M5.BtnA.isPressed() && !M5.BtnB.isPressed()) waitRelease = false;
    aClick = aHold = bClick = bHold = false;
  }
  if (millis() - bootMs < 3000) pwr = false;
  if (pwr) powerOff();

  bool any = aClick || aHold || bClick || bHold;
  if (any) {
    lastInput = millis();
    displayOn();
    switch (screen) {
      case Screen::Main:
        // Tasten wirken immer sofort, auch wenn das Display aus war
        if (aClick) doPress(0);
        if (bClick) doPress(1);
        if (aHold) doPress(2);
        if (bHold) {
          screen = Screen::Menu;
          cursor = 0;
        }
        break;
      case Screen::Menu: {
        size_t n = menuCount();
        if (bClick) cursor = (cursor + 1) % n;
        if (bHold) screen = Screen::Main;
        if (aClick) menuSelect(cursor);
        break;
      }
      case Screen::Confirm:
        if (bClick) cursor = (cursor + 1) % 2;
        if (aClick) {
          if (cursor == 1) powerOff();
          screen = Screen::Menu;
          cursor = launcherMode ? 3 : 2;
        }
        break;
      case Screen::Setup:
        if (aClick || aHold) setupStop();
        break;
    }
  }

  // Strom: Display aus nach 30 s (Tasten bleiben aktiv), WLAN-Funk danach sparsam,
  // nach 30 min ohne Druck Tiefschlaf (A/B weckt)
  uint32_t now = millis();
  if (setupOn) lastInput = now;
  if (!displayOff && now - lastInput > DISPLAY_OFF_MS) {
    M5.Display.setBrightness(0);
    M5.Display.sleep();
    displayOff = true;
    if (wifiOk()) WiFi.setSleep(true);
  }
  if (!setupOn && now - lastInput > SLEEP_MS && now - lastPress > SLEEP_MS && !M5.BtnA.isPressed() &&
      !M5.BtnB.isPressed())
    deepSleep();

  if (!displayOff && (now - lastDraw > 250 || (flashTile >= 0 && now - flashAt < 800))) {
    lastDraw = now;
    draw();
  }
  delay(setupOn ? 2 : 10);
}

}  // namespace app

// ===========================================================================
void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Speaker.end();
  M5.Mic.end();
  M5.Power.setExtOutput(false);
  M5.Display.setRotation(0);  // hochkant 135 x 240
  launcher::checkBootKey();
  app::begin();
}

void loop() { app::loop(); }
