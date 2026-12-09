// ===========================================================================
// Stick-Launcher fuer den M5StickS3
// ===========================================================================
//
// Startet Apps (TV-Remote, Delfino, ...) und installiert bzw. aktualisiert sie
// per WLAN direkt von GitHub. Neue Apps kommen ueber die Liste apps.txt im
// Repo dazu, ohne den Launcher neu zu bauen.
//
// Speicher (8 MB, siehe partitions.csv):
//   factory  1,5 MB   dieser Launcher (bleibt immer drauf)
//   app0     2,25 MB  App-Platz 1
//   app1     2,25 MB  App-Platz 2
//   spiffs   1,9 MB   Daten der Apps (z.B. Makros der TV-Remote)
//   nvs      20 KB    Einstellungen aller Apps (WLAN, Spielstaende, ...)
//
// Erstes Flashen (einmalig per USB): Arduino IDE, Boardpaket "M5Stack", Board
// "M5StickS3", Bibliothek "M5Unified". Diesen Ordner MIT partitions.csv oeffnen
// (Repo als ZIP laden, nicht nur den Code kopieren!) und Hochladen.
// Danach kommen Apps und Updates nur noch ueber den Launcher.
//
// Bedienung:
//   A kurz : App starten (wird beim ersten Mal geladen)   A lang : Optionen
//   B kurz : weiter                                       Power  : aus
//   In jeder App fuehrt Einstellungen -> "Apps" zurueck hierher.
//   Notfall: beim Einschalten B gedrueckt halten -> Launcher.
// ===========================================================================

#include <Arduino.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_sleep.h>
#include <vector>
#include <functional>

#if __has_include("version.h")
#include "version.h"  // legt GitHub beim Bauen an
#endif
#ifndef FW_BUILD
#define FW_BUILD 0  // fortlaufende Build-Nummer (nur fuer den Update-Vergleich)
#endif
#ifndef FW_NAME
#define FW_NAME "dev"
#endif

// ---------------------------------------------------------------------------
// Einstellungen
// ---------------------------------------------------------------------------
// Updates des Launchers selbst (GitHub-Release: firmware.bin + version.txt)
static constexpr const char *LAUNCHER_URL = "https://github.com/Elitepole92/stick-launcher/releases/latest/download/";
// Liste der Apps (id|Name|Release-Adresse), wird bei "Nach Updates suchen" geholt
static constexpr const char *CATALOG_URL = "https://raw.githubusercontent.com/Elitepole92/stick-launcher/main/apps.txt";
// Eingebaute Liste, falls noch nie online
static constexpr const char *BUILTIN_CATALOG =
    "tvremote|TV-Remote|https://github.com/Elitepole92/tv-makro-remote/releases/latest/download/\n"
    "delfino|Delfino|https://github.com/Elitepole92/Games/releases/download/delfino-firmware/\n";

static constexpr const char *COPYRIGHT = "(c) 2026 Daniel Lassak";
static constexpr const char *SETUP_SSID = "Stick-Setup";
static constexpr uint32_t DIM_MS = 10000;     // Display dunkler nach 10 s
static constexpr uint32_t SLEEP_MS = 30000;   // nach 30 s: Tiefschlaf
static constexpr uint32_t SETUP_MAX_MS = 300000;  // Setup-WLAN spaetestens nach 5 min zu
static constexpr uint8_t BRIGHT_ON = 110;
static constexpr uint8_t BRIGHT_DIM = 20;
static constexpr int PIN_BTN_A = 11;  // Tasten des StickS3 (wecken aus dem Tiefschlaf)
static constexpr int PIN_BTN_B = 12;
static constexpr uint32_t CPU_MHZ = 80;
static constexpr size_t MAX_APPS = 8;
static constexpr const char *LAUNCHER_ID = "_launcher";  // Platz belegt durch ein Launcher-Update

// ---------------------------------------------------------------------------
// Typen
// ---------------------------------------------------------------------------
struct AppInfo {
  String id;
  String name;
  String url;           // Basis-Adresse: dort liegen firmware.bin und version.txt
  int32_t latest = -1;  // neueste Build-Nummer laut letzter Pruefung (-1 = unbekannt)
};

enum class Screen : uint8_t { List, Options, Confirm, Setup };
enum class Ask : uint8_t { Replace, Remove, Power, LauncherReplace };
enum class Item : uint8_t { App, LauncherUpdate, Check, Wifi, Power };

struct ListItem {
  Item kind;
  size_t app;
};

// ===========================================================================
namespace app {

M5Canvas canvas(&M5.Display);

std::vector<AppInfo> apps;
const esp_partition_t *factoryPart = nullptr;
const esp_partition_t *slotPart[2] = {nullptr, nullptr};
String slotId[2];
int32_t slotBuild[2] = {0, 0};
uint32_t slotUse[2] = {0, 0};
uint32_t useCounter = 0;
int32_t launcherLatest = -1;
bool layoutOk = false;

Screen screen = Screen::List;
size_t cursor = 0;
size_t optApp = 0;  // App, fuer die Optionen/Bestaetigung gelten
Ask ask = Ask::Remove;
int askSlot = -1;
bool askStart = false;

String flashMsg;
uint32_t flashUntil = 0;
uint32_t lastInput = 0;
uint32_t lastDraw = 0;
uint32_t bootMs = 0;
bool dimmed = false;
bool waitRelease = false;

// Setup-WLAN
WebServer server(80);
DNSServer dns;
bool setupOn = false;
bool setupSaved = false;
uint32_t setupSince = 0;
uint32_t setupSavedAt = 0;

constexpr uint16_t COL_ACC = 0x2C7F;
constexpr uint16_t COL_RED = 0xE8E4;
constexpr uint16_t COL_MUT = 0x9CF3;
constexpr uint16_t COL_OK = 0x2E8B;
constexpr uint16_t COL_WARN = 0xFC60;
constexpr uint16_t COL_SEL = 0x18E3;
constexpr int ROW_Y = 26;
constexpr int ROW_H = 28;
constexpr int ROWS = 5;
constexpr int FOOT_Y = 204;

// ------------------------------------------------------------------ Helfer
void flash(const String &m, uint32_t ms = 3000) {
  flashMsg = m;
  flashUntil = millis() + ms;
}

void wake() {
  lastInput = millis();
  dimmed = false;
  M5.Display.setBrightness(BRIGHT_ON);
}

// Umlaute fuer die Display-Schrift umschreiben
String ascii(const String &s) {
  String o;
  o.reserve(s.length() + 4);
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

// ------------------------------------------------------------ Speicher/Plaetze
void loadRegistry() {
  Preferences p;
  p.begin("launcher", true);
  for (int s = 0; s < 2; s++) {
    slotId[s] = p.getString(s ? "s1" : "s0", "");
    slotBuild[s] = p.getInt(s ? "b1" : "b0", 0);
    slotUse[s] = p.getUInt(s ? "u1" : "u0", 0);
  }
  useCounter = p.getUInt("use", 0);
  launcherLatest = p.getInt("llat", -1);
  String cat = p.getString("cat", "");
  String lat = p.getString("lat", "");
  p.end();

  // Katalog: zuletzt geladene Liste, sonst die eingebaute
  apps.clear();
  String src = cat.length() ? cat : String(BUILTIN_CATALOG);
  int start = 0;
  while (start < (int)src.length() && apps.size() < MAX_APPS) {
    int nl = src.indexOf('\n', start);
    if (nl < 0) nl = src.length();
    String line = src.substring(start, nl);
    start = nl + 1;
    line.trim();
    if (!line.length() || line[0] == '#') continue;
    int a = line.indexOf('|'), b = line.indexOf('|', a + 1);
    if (a <= 0 || b <= a + 1) continue;
    AppInfo ai;
    ai.id = line.substring(0, a);
    ai.name = line.substring(a + 1, b);
    ai.url = line.substring(b + 1);
    ai.id.trim();
    ai.name.trim();
    ai.url.trim();
    if (!ai.url.endsWith("/")) ai.url += "/";
    apps.push_back(ai);
  }
  // zuletzt gepruefte Versionen ("id=build;...")
  for (auto &a : apps) {
    int i = lat.indexOf(a.id + "=");
    if (i >= 0 && (i == 0 || lat[i - 1] == ';')) a.latest = lat.substring(i + a.id.length() + 1).toInt();
  }
  // Plaetze pruefen: steht dort wirklich eine gueltige App?
  for (int s = 0; s < 2; s++) {
    esp_app_desc_t d;
    if (slotId[s].length() && (!slotPart[s] || esp_ota_get_partition_description(slotPart[s], &d) != ESP_OK)) slotId[s] = "";
  }
}

void saveRegistry() {
  Preferences p;
  p.begin("launcher", false);
  p.putUChar("inst", 1);  // Kennung fuer die Apps: Launcher ist installiert
  for (int s = 0; s < 2; s++) {
    p.putString(s ? "s1" : "s0", slotId[s]);
    p.putInt(s ? "b1" : "b0", slotBuild[s]);
    p.putUInt(s ? "u1" : "u0", slotUse[s]);
  }
  p.putUInt("use", useCounter);
  p.putInt("llat", launcherLatest);
  String lat;
  for (auto &a : apps)
    if (a.latest >= 0) lat += a.id + "=" + String(a.latest) + ";";
  p.putString("lat", lat);
  p.end();
}

void saveCatalog(const String &cat) {
  Preferences p;
  p.begin("launcher", false);
  p.putString("cat", cat);
  p.end();
}

int slotOf(const String &id) {
  for (int s = 0; s < 2; s++)
    if (slotId[s] == id) return s;
  return -1;
}

// Platz fuer eine neue App: freier Platz, sonst -1
int freeSlot() {
  for (int s = 0; s < 2; s++)
    if (!slotId[s].length()) return s;
  return -1;
}

// am laengsten nicht benutzter Platz
int oldSlot() { return slotUse[0] <= slotUse[1] ? 0 : 1; }

String slotName(int s) {
  if (slotId[s] == LAUNCHER_ID) return "Launcher-Update";
  for (auto &a : apps)
    if (a.id == slotId[s]) return a.name;
  return slotId[s];
}

bool hasUpdate(const AppInfo &a) {
  int s = slotOf(a.id);
  return s >= 0 && a.latest > slotBuild[s];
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

// Hinweiszeilen unten (oder eine kurze Meldung)
void footer(const char *l1, const char *l2) {
  int w = canvas.width();
  canvas.drawFastHLine(6, FOOT_Y - 4, w - 12, 0x31A6);
  if (millis() < flashUntil) {
    canvas.setFont(&fonts::Font2);
    canvas.setTextColor(COL_WARN);
    wrapText(flashMsg, 2, FOOT_Y, w - 4, 17, 2, true);
    return;
  }
  canvas.setFont(&fonts::Font2);
  canvas.setTextDatum(top_center);
  canvas.setTextColor(TFT_WHITE);
  canvas.drawString(l1, w / 2, FOOT_Y + 2);
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(COL_MUT);
  canvas.drawString(l2, w / 2, FOOT_Y + 22);
}

std::vector<ListItem> listItems() {
  std::vector<ListItem> v;
  for (size_t i = 0; i < apps.size(); i++) v.push_back({Item::App, i});
  if (launcherLatest > FW_BUILD) v.push_back({Item::LauncherUpdate, 0});
  v.push_back({Item::Check, 0});
  v.push_back({Item::Wifi, 0});
  v.push_back({Item::Power, 0});
  return v;
}

size_t itemCount() {
  switch (screen) {
    case Screen::List: return listItems().size();
    case Screen::Options: return 4;
    case Screen::Confirm: return 2;
    default: return 0;
  }
}

// Eine Listenzeile: Text links, kleiner Hinweis rechts
void row(int r, bool sel, const String &text, const String &tag, uint16_t tagCol) {
  int w = canvas.width();
  int y = ROW_Y + r * ROW_H;
  if (sel) canvas.fillRoundRect(2, y + 1, w - 6, ROW_H - 3, 5, COL_SEL);
  int tagW = 0;
  if (tag.length()) {
    canvas.setFont(&fonts::Font0);
    canvas.setTextDatum(middle_right);
    canvas.setTextColor(tagCol);
    canvas.drawString(tag, w - 8, y + ROW_H / 2);
    tagW = canvas.textWidth(tag) + 6;
  }
  canvas.setFont(&fonts::FreeSans9pt7b);
  canvas.setTextDatum(middle_left);
  canvas.setTextColor(sel ? TFT_WHITE : COL_MUT);
  canvas.drawString(fit(text, w - 16 - tagW), 7, y + ROW_H / 2);
}

void drawRows(size_t n, std::function<void(int, size_t, bool)> fn, int rows) {
  if (cursor >= n) cursor = 0;
  size_t first = cursor >= (size_t)rows ? cursor - rows + 1 : 0;
  for (int r = 0; r < rows && first + r < n; r++) fn(r, first + r, first + r == cursor);
  if (n > (size_t)rows) {  // Scrollbalken
    int w = canvas.width();
    int h = rows * ROW_H;
    int bh = h * rows / n;
    int by = ROW_Y + (h - bh) * first / (n - rows);
    canvas.fillRect(w - 3, by, 2, bh, COL_MUT);
  }
}

void drawList() {
  int w = canvas.width();
  header("Apps", COL_ACC);
  auto items = listItems();
  drawRows(items.size(), [&](int r, size_t i, bool sel) {
    const ListItem &it = items[i];
    switch (it.kind) {
      case Item::App: {
        const AppInfo &a = apps[it.app];
        int s = slotOf(a.id);
        if (s < 0) row(r, sel, a.name, "laden", COL_MUT);
        else if (hasUpdate(a)) row(r, sel, a.name, "Update", COL_OK);
        else row(r, sel, a.name, "", 0);
        break;
      }
      case Item::LauncherUpdate: row(r, sel, "Launcher-Update", "neu", COL_OK); break;
      case Item::Check: row(r, sel, "Updates suchen", "", 0); break;
      case Item::Wifi: row(r, sel, "WLAN einrichten", "", 0); break;
      case Item::Power: row(r, sel, "Ausschalten", "", 0); break;
    }
  }, ROWS);
  canvas.setFont(&fonts::Font0);
  canvas.setTextDatum(top_center);
  canvas.setTextColor(COL_MUT);
  canvas.drawString(COPYRIGHT, w / 2, 172);
  canvas.drawString(String("Launcher ") + FW_NAME, w / 2, 185);
  footer("A: OK    B: weiter", "A lang: Optionen");
}

void drawOptions() {
  int w = canvas.width();
  const AppInfo &a = apps[optApp];
  header(a.name, COL_ACC);
  int s = slotOf(a.id);
  const char *t[] = {s >= 0 ? "Starten" : "Laden + Starten", "Aktualisieren", "Entfernen", "Abbrechen"};
  drawRows(4, [&](int r, size_t i, bool sel) { row(r, sel, t[i], "", 0); }, 4);
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(COL_MUT);
  String info = s >= 0 ? "Platz " + String(s + 1) + ", Build " + String(slotBuild[s]) : String("nicht geladen");
  if (a.latest >= 0) info += ", neu: " + String(a.latest);
  wrapText(info, 4, 150, w - 8, 11, 2, true);
  footer("A: OK    B: weiter", "");
}

void drawConfirm() {
  int w = canvas.width();
  String q;
  switch (ask) {
    case Ask::Replace: q = slotName(askSlot) + " wird ersetzt"; break;
    case Ask::LauncherReplace: q = "Fuer das Update wird " + slotName(askSlot) + " entfernt"; break;
    case Ask::Remove: q = apps[optApp].name + " entfernen?"; break;
    case Ask::Power: q = "Stick ausschalten?"; break;
  }
  header(ask == Ask::Power ? "Ausschalten?" : "Sicher?", COL_RED);
  const char *t[] = {"Nein", "Ja"};
  drawRows(2, [&](int r, size_t i, bool sel) { row(r, sel, t[i], "", 0); }, 2);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_WHITE);
  wrapText(q, 4, 100, w - 8, 17, 4, true);
  footer("A: OK    B: weiter", "");
}

void drawSetup() {
  int w = canvas.width();
  header("WLAN einrichten", COL_ACC);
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
  wrapText(setupSaved ? "Gespeichert!" : "Dort WLAN (z.B. iPhone-Hotspot) eintragen.", 4, y + 6, w - 8, 17, 3, true);
  footer("A: Schliessen", "");
}

// Fortschritt waehrend Laden/Installieren (zeichnet sofort)
void busy(const String &msg, int pct, bool cancellable) {
  int w = canvas.width();
  canvas.fillSprite(TFT_BLACK);
  header("Bitte warten", COL_WARN);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(TFT_WHITE);
  wrapText(msg, 4, 34, w - 8, 18, 4, true);
  if (pct >= 0) {
    canvas.setTextColor(COL_MUT);
    canvas.setTextDatum(top_center);
    canvas.drawString(String(pct) + " %", w / 2, 120);
    int bw = w - 16;
    canvas.drawRect(8, 140, bw, 12, COL_MUT);
    canvas.fillRect(9, 141, (bw - 2) * pct / 100, 10, COL_OK);
  }
  canvas.setFont(&fonts::Font2);
  canvas.setTextDatum(top_center);
  canvas.setTextColor(COL_WARN);
  canvas.drawString(cancellable ? "B: Abbrechen" : "Nicht ausschalten!", w / 2, FOOT_Y + 8);
  canvas.pushSprite(0, 0);
  lastInput = millis();
}

void draw() {
  canvas.fillSprite(TFT_BLACK);
  switch (screen) {
    case Screen::List: drawList(); break;
    case Screen::Options: drawOptions(); break;
    case Screen::Confirm: drawConfirm(); break;
    case Screen::Setup: drawSetup(); break;
  }
  if (!layoutOk) {
    canvas.fillRect(0, 22, canvas.width(), 60, COL_RED);
    canvas.setFont(&fonts::Font2);
    canvas.setTextColor(TFT_WHITE);
    wrapText("Falsche Speicheraufteilung: Launcher mit partitions.csv neu flashen", 4, 26, canvas.width() - 8, 17, 3, true);
  }
  canvas.pushSprite(0, 0);
}

// ------------------------------------------------------------------ Netzwerk
void readWifi(String &s, String &p) {
  Preferences pr;
  pr.begin("wifi", true);  // gemeinsam mit Delfino
  s = pr.getString("s", "");
  p = pr.getString("p", "");
  pr.end();
  if (s.length()) return;
  pr.begin("upd", true);  // von der TV-Remote eingetragen
  s = pr.getString("s", "");
  p = pr.getString("p", "");
  pr.end();
}

void wifiOff() {
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  setCpuFrequencyMhz(CPU_MHZ);
}

bool wifiConnect(String &err) {
  String s, p;
  readWifi(s, p);
  if (!s.length()) {
    err = "Erst WLAN einrichten";
    return false;
  }
  setCpuFrequencyMhz(240);  // fuer die verschluesselte Verbindung schneller
  busy("Verbinde mit " + s, -1, true);
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.begin(s.c_str(), p.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) {
    delay(100);
    M5.update();
    if (M5.BtnB.wasClicked()) {
      err = "Abgebrochen";
      wifiOff();
      return false;
    }
  }
  if (WiFi.status() != WL_CONNECTED) {
    err = "WLAN " + ascii(s) + " nicht gefunden";
    wifiOff();
    return false;
  }
  return true;
}

bool httpGet(const String &url, String &out) {
  WiFiClientSecure cli;
  cli.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  if (!http.begin(cli, url)) return false;
  int code = http.GET();
  bool ok = code == 200;
  if (ok) out = http.getString();
  http.end();
  return ok;
}

// version.txt: Zeile 1 = Build-Nummer
int32_t fetchBuild(const String &base) {
  String s;
  if (!httpGet(base + "version.txt", s)) return -1;
  int32_t b = s.toInt();
  return b > 0 ? b : -1;
}

// Firmware herunterladen und direkt in den App-Platz schreiben
bool download(const String &url, const esp_partition_t *part, size_t maxSize, const String &label, String &err) {
  static uint8_t buf[4096];
  WiFiClientSecure cli;
  cli.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  http.setTimeout(20000);
  if (!http.begin(cli, url)) {
    err = "Keine Verbindung";
    return false;
  }
  int code = http.GET();
  if (code != 200) {
    err = "Download-Fehler " + String(code);
    http.end();
    return false;
  }
  int len = http.getSize();  // -1 = unbekannt
  if (len > 0 && (size_t)len > maxSize) {
    err = "Datei zu gross fuer den App-Platz";
    http.end();
    return false;
  }
  esp_ota_handle_t h = 0;
  esp_err_t e = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h);
  if (e != ESP_OK) {
    err = String("Speicher: ") + esp_err_to_name(e);
    http.end();
    return false;
  }
  WiFiClient *s = http.getStreamPtr();
  size_t got = 0;
  uint32_t last = millis();
  int shown = -1;
  bool ok = true;
  busy(label, 0, true);
  while (len < 0 || got < (size_t)len) {
    M5.update();
    if (M5.BtnB.wasClicked()) {
      err = "Abgebrochen";
      ok = false;
      break;
    }
    size_t avail = s->available();
    if (!avail) {
      if (!http.connected()) {
        if (len > 0) {
          err = "Verbindung abgebrochen";
          ok = false;
        }
        break;
      }
      if (millis() - last > 20000) {
        err = "Zeitueberschreitung";
        ok = false;
        break;
      }
      delay(2);
      continue;
    }
    int r = s->readBytes(buf, avail > sizeof(buf) ? sizeof(buf) : avail);
    if (r <= 0) continue;
    if (got == 0 && buf[0] != 0xE9) {
      err = "Keine Firmware-Datei";
      ok = false;
      break;
    }
    if (got + r > maxSize) {
      err = "Datei zu gross fuer den App-Platz";
      ok = false;
      break;
    }
    if (esp_ota_write(h, buf, r) != ESP_OK) {
      err = "Schreibfehler";
      ok = false;
      break;
    }
    got += r;
    last = millis();
    if (len > 0) {
      int p = (int)((uint64_t)got * 100 / len);
      if (p != shown) {
        shown = p;
        busy(label, p, true);
      }
    }
  }
  http.end();
  if (ok && len > 0 && got != (size_t)len) {
    err = "Download unvollstaendig";
    ok = false;
  }
  if (!ok) {
    esp_ota_abort(h);
    return false;
  }
  e = esp_ota_end(h);  // prueft das Image (Format + Pruefsumme)
  if (e != ESP_OK) {
    err = e == ESP_ERR_OTA_VALIDATE_FAILED ? String("Datei beschaedigt") : String(esp_err_to_name(e));
    return false;
  }
  return true;
}

// ------------------------------------------------------------------ Aktionen
void startSlot(int s) {
  esp_app_desc_t d;
  if (!slotPart[s] || esp_ota_get_partition_description(slotPart[s], &d) != ESP_OK) {
    slotId[s] = "";
    saveRegistry();
    flash("App defekt, bitte neu laden");
    return;
  }
  useCounter++;
  slotUse[s] = useCounter;
  saveRegistry();
  busy("Starte " + slotName(s), -1, false);
  if (esp_ota_set_boot_partition(slotPart[s]) != ESP_OK) {
    flash("Start fehlgeschlagen");
    return;
  }
  delay(300);
  esp_restart();
}

// Laedt App ai in Platz s (und startet sie danach, wenn start)
void installApp(size_t ai, int s, bool start) {
  AppInfo &a = apps[ai];
  String err;
  if (!wifiConnect(err)) {
    flash(err, 5000);
    return;
  }
  busy("Pruefe " + a.name + " ...", -1, true);
  int32_t b = fetchBuild(a.url);
  if (b <= 0) {
    wifiOff();
    flash("Keine Version von " + a.name + " gefunden", 5000);
    return;
  }
  slotId[s] = "";  // Platz waehrend des Schreibens als leer markieren
  saveRegistry();
  bool ok = download(a.url + "firmware.bin", slotPart[s], slotPart[s]->size, "Lade " + a.name, err);
  wifiOff();
  if (!ok) {
    flash(err, 5000);
    return;
  }
  slotId[s] = a.id;
  slotBuild[s] = b;
  a.latest = b;
  saveRegistry();
  if (start) startSlot(s);
  else flash(a.name + " ist aktuell");
}

// Launcher-Update, Schritt 1: neue Version in einen App-Platz laden und dort starten.
// Schritt 2 (beim Start aus dem App-Platz, siehe selfInstall): sich nach "factory" kopieren.
void launcherUpdate(int s) {
  String err;
  if (!wifiConnect(err)) {
    flash(err, 5000);
    return;
  }
  int32_t b = fetchBuild(LAUNCHER_URL);
  if (b <= FW_BUILD) {
    wifiOff();
    flash(b > 0 ? "Launcher ist aktuell" : "Kein Launcher-Update gefunden", 5000);
    return;
  }
  slotId[s] = "";
  saveRegistry();
  bool ok = download(String(LAUNCHER_URL) + "firmware.bin", slotPart[s], factoryPart->size, "Lade Launcher-Update", err);
  wifiOff();
  if (!ok) {
    flash(err, 5000);
    return;
  }
  slotId[s] = LAUNCHER_ID;
  slotBuild[s] = b;
  saveRegistry();
  busy("Neustart ...", -1, false);
  esp_ota_set_boot_partition(slotPart[s]);
  delay(300);
  esp_restart();
}

// Launcher laeuft aus einem App-Platz (nach einem Update): sich in den festen Bereich kopieren
void selfInstall(const esp_partition_t *run) {
  static uint8_t buf[4096];
  size_t len = factoryPart->size;
  if (run->size < len) len = run->size;
  bool ok = true;
  for (size_t off = 0; off < len && ok; off += 65536) {
    busy("Launcher wird installiert", (int)((uint64_t)off * 50 / len), false);
    size_t n = len - off < 65536 ? len - off : 65536;
    ok = esp_partition_erase_range(factoryPart, off, (n + 4095) & ~4095u) == ESP_OK;
  }
  for (size_t off = 0; off < len && ok; off += sizeof(buf)) {
    size_t n = len - off < sizeof(buf) ? len - off : sizeof(buf);
    ok = esp_partition_read(run, off, buf, n) == ESP_OK && esp_partition_write(factoryPart, off, buf, n) == ESP_OK;
    if (off % 65536 == 0) busy("Launcher wird installiert", 50 + (int)((uint64_t)off * 50 / len), false);
  }
  uint8_t h1[32], h2[32];
  ok = ok && esp_partition_get_sha256(run, h1) == ESP_OK && esp_partition_get_sha256(factoryPart, h2) == ESP_OK &&
       memcmp(h1, h2, 32) == 0;
  if (!ok) {
    busy("Kopieren fehlgeschlagen. Launcher laeuft vorerst aus dem App-Platz.", -1, false);
    delay(4000);
    return;
  }
  for (int s = 0; s < 2; s++)
    if (slotPart[s] && slotPart[s]->address == run->address) slotId[s] = "";
  saveRegistry();
  busy("Fertig - Neustart", 100, false);
  esp_ota_set_boot_partition(factoryPart);
  delay(800);
  esp_restart();
}

void checkUpdates() {
  String err;
  if (!wifiConnect(err)) {
    flash(err, 5000);
    return;
  }
  busy("Suche Updates ...", -1, false);
  String cat;
  if (httpGet(CATALOG_URL, cat) && cat.indexOf('|') > 0) {
    saveCatalog(cat);
    std::vector<AppInfo> old = apps;
    loadRegistry();  // neue Liste einlesen
    for (auto &a : apps)
      for (auto &o : old)
        if (o.id == a.id && a.latest < 0) a.latest = o.latest;
  }
  int n = 0;
  for (size_t i = 0; i < apps.size(); i++) {
    busy("Pruefe " + apps[i].name + " ...", (int)(i * 100 / (apps.size() + 1)), false);
    int32_t b = fetchBuild(apps[i].url);
    if (b > 0) apps[i].latest = b;
    if (hasUpdate(apps[i])) n++;
  }
  int32_t lb = fetchBuild(LAUNCHER_URL);
  if (lb > 0) launcherLatest = lb;
  if (launcherLatest > FW_BUILD) n++;
  wifiOff();
  saveRegistry();
  flash(n ? String(n) + (n == 1 ? " Update verfuegbar" : " Updates verfuegbar") : String("Alles aktuell"), 4000);
}

// ------------------------------------------------------------------ Setup-WLAN
const char SETUP_PAGE[] PROGMEM =
    "<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Stick WLAN</title><style>body{font:17px -apple-system,sans-serif;margin:24px;max-width:420px}"
    "input,button{font:inherit;width:100%;padding:12px;margin:6px 0 14px;box-sizing:border-box;border-radius:10px;"
    "border:1px solid #bbb}button{background:#1f6feb;color:#fff;border:0;font-weight:600}</style>"
    "<h2>WLAN f&uuml;r den Stick</h2><p>Damit holt er sich Apps und Updates, z.B. &uuml;ber den iPhone-Hotspot "
    "(dort <i>Maximale Kompatibilit&auml;t</i> einschalten).</p>"
    "<form method=post action=/save><label>WLAN-Name</label><input name=s autocapitalize=none autocorrect=off required>"
    "<label>Passwort</label><input name=p type=password><button>Speichern</button></form>";

void setupStart() {
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(SETUP_SSID);
  dns.start(53, "*", WiFi.softAPIP());
  static bool routes = false;
  if (!routes) {
    routes = true;
    server.on("/", HTTP_GET, [] { server.send_P(200, "text/html", SETUP_PAGE); });
    server.on("/save", HTTP_POST, [] {
      Preferences p;
      p.begin("wifi", false);
      p.putString("s", server.arg("s"));
      p.putString("p", server.arg("p"));
      p.end();
      setupSaved = true;
      setupSavedAt = millis();
      server.send(200, "text/html",
                  "<meta charset=utf-8><meta name=viewport content='width=device-width'><h2>Gespeichert!</h2>"
                  "<p>Du kannst das WLAN am Handy jetzt wieder wechseln.</p>");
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
  screen = Screen::List;
}

// ------------------------------------------------------------------ Strom
template <class T>
auto imuSleep(T &i, int) -> decltype(i.sleep(), void()) {
  i.sleep();
}
template <class T>
void imuSleep(T &, long) {}

void deepSleep() {
  setupStop();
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
  deepSleep();  // am USB-Kabel: Tiefschlaf
}

// ------------------------------------------------------------------ Bedienung
void activate(size_t i) {
  switch (screen) {
    case Screen::List: {
      auto items = listItems();
      if (i >= items.size()) return;
      const ListItem &it = items[i];
      switch (it.kind) {
        case Item::App: {
          int s = slotOf(apps[it.app].id);
          if (s >= 0) {
            startSlot(s);
            return;
          }
          s = freeSlot();
          optApp = it.app;
          if (s < 0) {  // beide Plaetze belegt: nachfragen
            ask = Ask::Replace;
            askSlot = oldSlot();
            askStart = true;
            screen = Screen::Confirm;
            cursor = 0;
            return;
          }
          installApp(it.app, s, true);
          break;
        }
        case Item::LauncherUpdate: {
          int s = freeSlot();
          if (s < 0) {
            ask = Ask::LauncherReplace;
            askSlot = oldSlot();
            screen = Screen::Confirm;
            cursor = 0;
            return;
          }
          launcherUpdate(s);
          break;
        }
        case Item::Check: checkUpdates(); break;
        case Item::Wifi: setupStart(); break;
        case Item::Power:
          ask = Ask::Power;
          screen = Screen::Confirm;
          cursor = 0;
          break;
      }
      break;
    }
    case Screen::Options: {
      const AppInfo &a = apps[optApp];
      int s = slotOf(a.id);
      screen = Screen::List;
      cursor = optApp;
      if (i == 0) {
        activate(optApp);  // wie A kurz in der Liste
      } else if (i == 1) {
        if (s < 0) {
          flash(a.name + " ist noch nicht geladen");
        } else {
          installApp(optApp, s, false);
        }
      } else if (i == 2) {
        if (s < 0) {
          flash(a.name + " ist noch nicht geladen");
        } else {
          ask = Ask::Remove;
          askSlot = s;
          screen = Screen::Confirm;
          cursor = 0;
        }
      }
      break;
    }
    case Screen::Confirm: {
      Screen back = Screen::List;
      screen = back;
      cursor = 0;
      if (i != 1) break;
      switch (ask) {
        case Ask::Power: powerOff(); break;
        case Ask::Remove:
          slotId[askSlot] = "";
          saveRegistry();
          esp_partition_erase_range(slotPart[askSlot], 0, 4096);  // nicht mehr startbar
          flash(apps[optApp].name + " entfernt");
          break;
        case Ask::Replace: installApp(optApp, askSlot, askStart); break;
        case Ask::LauncherReplace: launcherUpdate(askSlot); break;
      }
      break;
    }
    default: break;
  }
}

void hold(size_t i) {
  if (screen != Screen::List) return;
  auto items = listItems();
  if (i < items.size() && items[i].kind == Item::App) {
    optApp = items[i].app;
    screen = Screen::Options;
    cursor = 0;
  }
}

void begin() {
  esp_ota_mark_app_valid_cancel_rollback();
  setCpuFrequencyMhz(CPU_MHZ);
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);
  bootMs = millis();
  waitRelease = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT1;
  canvas.setColorDepth(16);
  canvas.createSprite(M5.Display.width(), M5.Display.height());
  M5.Display.setBrightness(BRIGHT_ON);

  factoryPart = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, nullptr);
  slotPart[0] = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  slotPart[1] = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
  layoutOk = factoryPart && slotPart[0] && slotPart[1];
  loadRegistry();

  const esp_partition_t *run = esp_ota_get_running_partition();
  if (layoutOk && run && run->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY) selfInstall(run);
  if (layoutOk) saveRegistry();  // setzt auch die Kennung "Launcher installiert"
  lastInput = millis();
  draw();
}

void loop() {
  M5.update();
  if (setupOn) {
    dns.processNextRequest();
    server.handleClient();
    uint32_t m = millis();
    if ((setupSaved && m - setupSavedAt > 5000) || m - setupSince > SETUP_MAX_MS) {
      setupStop();
      if (setupSaved) flash("WLAN gespeichert");
    }
  }

  bool aClick = M5.BtnA.wasClicked(), aHold = M5.BtnA.wasHold();
  bool bClick = M5.BtnB.wasClicked();
  bool pwr = M5.BtnPWR.wasClicked();
  if (waitRelease) {  // weckende Taste nach dem Tiefschlaf ignorieren
    if (!M5.BtnA.isPressed() && !M5.BtnB.isPressed()) waitRelease = false;
    aClick = aHold = bClick = false;
  }
  if (millis() - bootMs < 3000) pwr = false;
  if (pwr) powerOff();

  if (aClick || aHold || bClick) {
    wake();
    if (screen == Screen::Setup) {
      if (aClick || aHold) setupStop();
    } else {
      size_t n = itemCount();
      if (bClick && n) cursor = (cursor + 1) % n;
      if (aClick) activate(cursor);
      if (aHold) hold(cursor);
    }
    lastDraw = 0;
  }

  uint32_t idle = millis() - lastInput;
  if (setupOn) lastInput = millis();
  if (!dimmed && idle > DIM_MS) {
    M5.Display.setBrightness(BRIGHT_DIM);
    dimmed = true;
  }
  if (idle > SLEEP_MS && !M5.BtnA.isPressed() && !M5.BtnB.isPressed()) deepSleep();

  if (millis() - lastDraw > 200) {
    lastDraw = millis();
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
  M5.Power.setExtOutput(false);  // 5-V-Ausgang (IR-LED) braucht der Launcher nicht
  M5.Display.setRotation(0);     // hochkant 135 x 240
  app::begin();
}

void loop() { app::loop(); }
