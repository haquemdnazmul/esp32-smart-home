/*
  ESP32 Smart Home Controller  (firmware v2)
  ------------------------------------------
  Controlled by the Smart Home web app over Wi-Fi or Bluetooth LE.
  Outputs (name, icon, GPIO pin, relay logic) are edited from the app
  and stored on the ESP32, so every phone sees the same setup.

  Wi-Fi : the ESP32 serves the app itself at http://esp32home.local (or its IP).
          First time: join the hotspot "ESP32-Home-Setup" (password smarthome123)
          and open http://192.168.4.1 , or set Wi-Fi from the app over Bluetooth.
  BLE   : Nordic UART service, device name "ESP32-Home".
          Online app: https://haquemdnazmul.github.io/esp32-smart-home/
          (iPhone: open it in the free "Bluefy" browser; Android: Chrome)

  The same text commands work over BLE, HTTP (POST /api/cmd) and USB serial (115200):
    GET                       -> full state as one JSON line
    SET <i> ON|OFF|TOGGLE     ALL ON|OFF
    NAME <i> <text>           ICON <i> <key>      PIN <i> <gpio>     INV <i> 0|1
    ADD                       DEL <i>             MOVE <i> -1|1
    SCAN    WIFISSID <ssid>   WIFIPASS <pass>     WIFISAVE           WIFIRESET   REBOOT
    STATUS  HELP              <name or number 1..n> ON|OFF|TOGGLE   (for terminal apps)
  (<i> is the 0-based output index used by the app.)

  Board: "ESP32 Dev Module", Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)".
  app_html.h is generated from ../../index.html by tools/embed_app.py — do not edit it by hand.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <BLE.h>
#include "app_html.h"

// ---------------- Settings ----------------
const char* DEVICE_NAME   = "ESP32-Home";        // Bluetooth name
const char* MDNS_NAME     = "esp32home";         // http://esp32home.local
const char* SETUP_AP_SSID = "ESP32-Home-Setup";  // setup hotspot
const char* SETUP_AP_PASS = "smarthome123";      // min 8 chars
const char* FW_VERSION    = "2.0";

const int MAX_OUT = 8;
// GPIOs that are safe to drive as outputs on an ESP32 DevKit
// (no flash pins 6-11, no UART 1/3, no input-only 34-39, no GPIO12 boot strap).
const int SAFE_PINS[] = {2, 4, 5, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33};
const int N_SAFE = sizeof(SAFE_PINS) / sizeof(SAFE_PINS[0]);
const int ADD_ORDER[] = {26, 25, 33, 32, 27, 14, 13, 4, 16, 17, 18, 19, 21, 22, 23, 5, 15, 2};
// ------------------------------------------

struct Out {
  String name;
  int pin;
  bool inv;    // true = relay switches ON when the pin is LOW
  bool on;
  String icon;
};

Out outs[MAX_OUT];
int nOut = 0;

WebServer server(80);
DNSServer dns;
Preferences prefs;
BLEStream ble(512);

bool apMode = false;
String pendingSsid, pendingPass;
unsigned long restartAt = 0;

// ---------------- helpers ----------------
bool isSafePin(int p) {
  for (int i = 0; i < N_SAFE; i++) if (SAFE_PINS[i] == p) return true;
  return false;
}
int pinUsedBy(int p, int except) {
  for (int i = 0; i < nOut; i++) if (i != except && outs[i].pin == p) return i;
  return -1;
}
bool isNumber(const String& s) {
  if (!s.length()) return false;
  for (size_t i = 0; i < s.length(); i++) if (!isDigit(s[i]) && !(i == 0 && s[i] == '-')) return false;
  return true;
}
String jsonEsc(const String& s) {
  String o;
  o.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}
// keep printable text, max 32 bytes without cutting a UTF-8 (e.g. Korean) character in half
String cleanName(const String& in) {
  String o;
  for (size_t i = 0; i < in.length(); i++) {
    uint8_t c = in[i];
    if (c >= 0x20 && c != 0x7f) o += (char)c;
  }
  o.trim();
  if (o.length() > 32) {
    size_t n = 32;
    while (n > 0 && ((uint8_t)o[n] & 0xC0) == 0x80) n--;
    o = o.substring(0, n);
  }
  return o;
}
bool validIcon(const String& k) {
  if (!k.length() || k.length() > 12) return false;
  for (size_t i = 0; i < k.length(); i++) if (k[i] < 'a' || k[i] > 'z') return false;
  return true;
}

// ---------------- outputs ----------------
void applyOut(int i) {
  pinMode(outs[i].pin, OUTPUT);
  digitalWrite(outs[i].pin, (outs[i].on != outs[i].inv) ? HIGH : LOW);
}
void releasePin(int p) {
  pinMode(p, INPUT);
}

void saveCfg() {
  prefs.begin("cfg", false);
  prefs.clear();
  prefs.putInt("n", nOut);
  char k[6];
  for (int i = 0; i < nOut; i++) {
    snprintf(k, sizeof(k), "n%d", i); prefs.putString(k, outs[i].name);
    snprintf(k, sizeof(k), "p%d", i); prefs.putInt(k, outs[i].pin);
    snprintf(k, sizeof(k), "v%d", i); prefs.putBool(k, outs[i].inv);
    snprintf(k, sizeof(k), "o%d", i); prefs.putBool(k, outs[i].on);
    snprintf(k, sizeof(k), "c%d", i); prefs.putString(k, outs[i].icon);
  }
  prefs.end();
}
void saveState(int i) {
  char k[6];
  snprintf(k, sizeof(k), "o%d", i);
  prefs.begin("cfg", false);
  prefs.putBool(k, outs[i].on);
  prefs.end();
}

void loadDefaults() {
  nOut = 5;
  outs[0] = {"Light", 26, true, false, "light"};
  outs[1] = {"Fan", 25, true, false, "fan"};
  outs[2] = {"TV", 33, true, false, "tv"};
  outs[3] = {"Pump", 32, true, false, "pump"};
  outs[4] = {"Board LED", 2, false, false, "led"};   // blue LED on the DevKit, for testing
}

void loadCfg() {
  prefs.begin("cfg", true);
  int n = prefs.getInt("n", -1);
  if (n < 0 || n > MAX_OUT) {
    prefs.end();
    loadDefaults();
    saveCfg();
    return;
  }
  nOut = 0;
  char k[6];
  for (int i = 0; i < n; i++) {
    Out o;
    snprintf(k, sizeof(k), "n%d", i); o.name = prefs.getString(k, "Output " + String(i + 1));
    snprintf(k, sizeof(k), "p%d", i); o.pin = prefs.getInt(k, -1);
    snprintf(k, sizeof(k), "v%d", i); o.inv = prefs.getBool(k, true);
    snprintf(k, sizeof(k), "o%d", i); o.on = prefs.getBool(k, false);
    snprintf(k, sizeof(k), "c%d", i); o.icon = prefs.getString(k, "plug");
    if (isSafePin(o.pin) && pinUsedBy(o.pin, -1) < 0) outs[nOut++] = o;
  }
  prefs.end();
}

void setOut(int i, bool on) {
  outs[i].on = on;
  applyOut(i);
  saveState(i);
}

// ---------------- state as JSON ----------------
String ipString() {
  return apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
}

String stateJson(bool ok, const String& msg) {
  String j;
  j.reserve(1200);
  j += "{\"ok\":"; j += ok ? "true" : "false";
  j += ",\"msg\":\""; j += jsonEsc(msg);
  j += "\",\"dev\":\""; j += DEVICE_NAME;
  j += "\",\"fw\":\""; j += FW_VERSION;
  j += "\",\"wifi\":{\"mode\":\""; j += apMode ? "ap" : "sta";
  j += "\",\"connected\":"; j += (!apMode && WiFi.status() == WL_CONNECTED) ? "true" : "false";
  j += ",\"ssid\":\""; j += jsonEsc(apMode ? String(SETUP_AP_SSID) : WiFi.SSID());
  j += "\",\"ip\":\""; j += ipString();
  j += "\",\"host\":\""; j += MDNS_NAME; j += ".local\"";
  j += ",\"rssi\":"; j += apMode ? 0 : WiFi.RSSI();
  j += "},\"max\":"; j += MAX_OUT;
  j += ",\"pins\":[";
  for (int i = 0; i < N_SAFE; i++) { if (i) j += ','; j += SAFE_PINS[i]; }
  j += "],\"outs\":[";
  for (int i = 0; i < nOut; i++) {
    if (i) j += ',';
    j += "{\"name\":\""; j += jsonEsc(outs[i].name);
    j += "\",\"pin\":"; j += outs[i].pin;
    j += ",\"inv\":"; j += outs[i].inv ? "true" : "false";
    j += ",\"on\":"; j += outs[i].on ? "true" : "false";
    j += ",\"icon\":\""; j += outs[i].icon; j += "\"}";
  }
  j += "]}";
  return j;
}

String statusText() {
  String s;
  for (int i = 0; i < nOut; i++)
    s += String(i + 1) + " " + outs[i].name + " (GPIO " + outs[i].pin + "): " + (outs[i].on ? "ON" : "OFF") + "\n";
  if (apMode) s += "WiFi: setup hotspot " + String(SETUP_AP_SSID) + "  http://" + ipString() + "\n";
  else s += "WiFi: " + WiFi.SSID() + "  http://" + ipString() + "  (http://" + MDNS_NAME + ".local)\n";
  return s;
}

String helpText() {
  return F("Commands:\n"
           "  <name or 1..n> ON|OFF|TOGGLE    e.g. LIGHT ON, 2 OFF\n"
           "  ALL ON | ALL OFF | STATUS | HELP\n"
           "  App commands: GET, SET i ON, NAME i text, ICON i key, PIN i gpio,\n"
           "  INV i 0|1, ADD, DEL i, MOVE i -1|1, SCAN, WIFISSID x, WIFIPASS x,\n"
           "  WIFISAVE, WIFIRESET, REBOOT\n");
}

String scanJson() {
  int n = WiFi.scanNetworks();
  String j = "{\"ok\":true,\"msg\":\"\",\"nets\":[";
  int shown = 0;
  for (int i = 0; i < n && shown < 20; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (int k = 0; k < i; k++) if (WiFi.SSID(k) == s) { dup = true; break; }
    if (dup) continue;
    if (shown++) j += ',';
    j += "{\"ssid\":\""; j += jsonEsc(s);
    j += "\",\"rssi\":"; j += WiFi.RSSI(i);
    j += ",\"lock\":"; j += (WiFi.encryptionType(i) == WIFI_AUTH_OPEN) ? "false" : "true";
    j += "}";
  }
  j += "]}";
  WiFi.scanDelete();
  return j;
}

// ---------------- command handler (BLE, HTTP, USB) ----------------
String handleCommand(String line) {
  line.trim();
  if (!line.length()) return "";

  int sp = line.indexOf(' ');
  String cmd = sp < 0 ? line : line.substring(0, sp);
  String rest = sp < 0 ? "" : line.substring(sp + 1);
  String CMD = cmd; CMD.toUpperCase();
  String restTrim = rest; restTrim.trim();

  String a1, a2;
  int sp2 = restTrim.indexOf(' ');
  if (sp2 < 0) a1 = restTrim;
  else { a1 = restTrim.substring(0, sp2); a2 = restTrim.substring(sp2 + 1); a2.trim(); }
  String A2 = a2; A2.toUpperCase();
  int idx = isNumber(a1) ? a1.toInt() : -1;
  bool idxOk = idx >= 0 && idx < nOut;

  if (CMD == "GET") return stateJson(true, "");
  if (CMD == "HELP" || CMD == "?") return helpText();
  if (CMD == "STATUS") return statusText();

  if (CMD == "SET") {
    if (!idxOk) return stateJson(false, "Unknown output");
    if (A2 == "ON") setOut(idx, true);
    else if (A2 == "OFF") setOut(idx, false);
    else if (A2 == "TOGGLE") setOut(idx, !outs[idx].on);
    else return stateJson(false, "Use ON, OFF or TOGGLE");
    return stateJson(true, "");
  }

  if (CMD == "ALL") {
    String a = a1; a.toUpperCase();
    if (a != "ON" && a != "OFF") return stateJson(false, "Use ALL ON or ALL OFF");
    for (int i = 0; i < nOut; i++) setOut(i, a == "ON");
    return stateJson(true, "");
  }

  if (CMD == "NAME") {
    if (!idxOk) return stateJson(false, "Unknown output");
    String nm = cleanName(a2);
    if (!nm.length()) return stateJson(false, "Name is empty");
    outs[idx].name = nm;
    saveCfg();
    return stateJson(true, "Renamed");
  }

  if (CMD == "ICON") {
    if (!idxOk) return stateJson(false, "Unknown output");
    String k = a2; k.toLowerCase();
    if (!validIcon(k)) return stateJson(false, "Bad icon");
    outs[idx].icon = k;
    saveCfg();
    return stateJson(true, "");
  }

  if (CMD == "PIN") {
    if (!idxOk) return stateJson(false, "Unknown output");
    if (!isNumber(a2) || !isSafePin(a2.toInt())) return stateJson(false, "That GPIO can't be used as an output");
    int p = a2.toInt();
    int other = pinUsedBy(p, idx);
    if (other >= 0) return stateJson(false, "GPIO " + String(p) + " is already used by " + outs[other].name);
    if (p != outs[idx].pin) {
      releasePin(outs[idx].pin);
      outs[idx].pin = p;
      applyOut(idx);
      saveCfg();
    }
    return stateJson(true, "Pin changed");
  }

  if (CMD == "INV") {
    if (!idxOk) return stateJson(false, "Unknown output");
    outs[idx].inv = (a2 == "1" || A2 == "TRUE" || A2 == "ON");
    applyOut(idx);
    saveCfg();
    return stateJson(true, "");
  }

  if (CMD == "ADD") {
    if (nOut >= MAX_OUT) return stateJson(false, "Maximum " + String(MAX_OUT) + " outputs");
    int p = -1;
    for (int k = 0; k < (int)(sizeof(ADD_ORDER) / sizeof(ADD_ORDER[0])); k++)
      if (pinUsedBy(ADD_ORDER[k], -1) < 0) { p = ADD_ORDER[k]; break; }
    if (p < 0) return stateJson(false, "No free GPIO left");
    outs[nOut] = {"Output " + String(nOut + 1), p, true, false, "plug"};
    applyOut(nOut);
    nOut++;
    saveCfg();
    return stateJson(true, "Added");
  }

  if (CMD == "DEL") {
    if (!idxOk) return stateJson(false, "Unknown output");
    releasePin(outs[idx].pin);
    for (int i = idx; i < nOut - 1; i++) outs[i] = outs[i + 1];
    nOut--;
    saveCfg();
    return stateJson(true, "Deleted");
  }

  if (CMD == "MOVE") {
    if (!idxOk || !isNumber(a2)) return stateJson(false, "Unknown output");
    int j = idx + (a2.toInt() < 0 ? -1 : 1);
    if (j < 0 || j >= nOut) return stateJson(true, "");
    Out t = outs[idx]; outs[idx] = outs[j]; outs[j] = t;
    saveCfg();
    return stateJson(true, "");
  }

  if (CMD == "SCAN") return scanJson();

  if (CMD == "WIFISSID") {
    pendingSsid = rest.substring(0, 32);
    return stateJson(true, "");
  }
  if (CMD == "WIFIPASS") {
    pendingPass = rest.substring(0, 64);
    return stateJson(true, "");
  }
  if (CMD == "WIFISAVE") {
    if (!pendingSsid.length()) return stateJson(false, "Wi-Fi name is empty");
    prefs.begin("wifi", false);
    prefs.putString("ssid", pendingSsid);
    prefs.putString("pass", pendingPass);
    prefs.end();
    restartAt = millis() + 1500;
    return stateJson(true, "Saved. ESP32 restarts and joins " + pendingSsid);
  }
  if (CMD == "WIFIRESET" || (CMD == "WIFI" && a1.equalsIgnoreCase("RESET"))) {
    prefs.begin("wifi", false); prefs.clear(); prefs.end();
    restartAt = millis() + 1500;
    return stateJson(true, "Wi-Fi forgotten. ESP32 restarts as setup hotspot");
  }
  if (CMD == "REBOOT") {
    restartAt = millis() + 1000;
    return stateJson(true, "Restarting");
  }

  // Terminal style: "<name or number> ON|OFF|TOGGLE"
  int last = line.lastIndexOf(' ');
  if (last > 0) {
    String target = line.substring(0, last); target.trim();
    String act = line.substring(last + 1); act.toUpperCase();
    if (act == "ON" || act == "OFF" || act == "TOGGLE") {
      int ch = -1;
      if (isNumber(target) && target.toInt() >= 1 && target.toInt() <= nOut) ch = target.toInt() - 1;
      for (int i = 0; i < nOut && ch < 0; i++) if (outs[i].name.equalsIgnoreCase(target)) ch = i;
      if (ch < 0) return "Unknown output: " + target + "\n";
      setOut(ch, act == "ON" ? true : act == "OFF" ? false : !outs[ch].on);
      return statusText();
    }
  }
  return "Unknown command. Type HELP\n";
}

// ---------------- Wi-Fi setup page (setup hotspot) ----------------
String htmlEsc(const String& in) {
  String o;
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '<') o += "&lt;"; else if (c == '>') o += "&gt;";
    else if (c == '&') o += "&amp;"; else if (c == '"') o += "&quot;";
    else o += c;
  }
  return o;
}

void pageWifi() {
  int n = WiFi.scanNetworks();
  String opts;
  for (int i = 0; i < n; i++) {
    String s = htmlEsc(WiFi.SSID(i));
    if (s.length()) opts += "<option value=\"" + s + "\">" + s + " (" + WiFi.RSSI(i) + " dBm)</option>";
  }
  WiFi.scanDelete();
  String h = F("<!DOCTYPE html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
               "<title>Wi-Fi setup</title><style>body{font-family:system-ui;background:#0f1318;color:#eee;padding:16px;max-width:420px;margin:auto}"
               "select,input,button{width:100%;font-size:17px;padding:12px;margin:6px 0 14px;border-radius:10px;border:0;box-sizing:border-box}"
               "button{background:#2fb35a;color:#fff;font-weight:700}a{color:#7ab8ff}</style></head><body>"
               "<h2>Connect ESP32 to your Wi-Fi</h2><form method='POST' action='/savewifi'>"
               "<label>Network</label><select name='ssid'>");
  h += opts;
  h += F("</select><label>Or type network name</label><input name='ssid2' placeholder='(optional)'>"
         "<label>Password</label><input name='pass' type='password'>"
         "<button type='submit'>Save &amp; connect</button></form>"
         "<p>The ESP32 works with 2.4 GHz Wi-Fi only.</p><p><a href='/'>Open the Smart Home app</a></p></body></html>");
  server.send(200, "text/html", h);
}

void saveWifiForm() {
  String ssid = server.arg("ssid2"); ssid.trim();
  if (!ssid.length()) ssid = server.arg("ssid");
  prefs.begin("wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", server.arg("pass"));
  prefs.end();
  server.send(200, "text/html",
    "<meta name='viewport' content='width=device-width,initial-scale=1'><body style='font-family:system-ui;padding:20px'>"
    "<h2>Saved. Restarting…</h2><p>Reconnect your phone to <b>" + htmlEsc(ssid) + "</b>, then open "
    "<b>http://" + String(MDNS_NAME) + ".local</b></p></body>");
  restartAt = millis() + 1500;
}

// ---------------- HTTP ----------------
void httpCmd() {
  String c = server.hasArg("plain") ? server.arg("plain") : server.arg("c");
  String r = handleCommand(c);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(200, r.startsWith("{") ? "application/json" : "text/plain", r);
}

void httpManifest() {
  server.send(200, "application/manifest+json",
    "{\"name\":\"Smart Home\",\"short_name\":\"Smart Home\",\"start_url\":\"/\",\"display\":\"standalone\","
    "\"background_color\":\"#0f1318\",\"theme_color\":\"#0f1318\","
    "\"icons\":[{\"src\":\"apple-touch-icon.png\",\"sizes\":\"180x180\",\"type\":\"image/png\"}]}");
}

// ---------------- Wi-Fi ----------------
void startSetupAP() {
  apMode = true;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(SETUP_AP_SSID, SETUP_AP_PASS);
  dns.start(53, "*", WiFi.softAPIP());
  Serial.printf("Setup hotspot '%s' (pass %s)  http://%s\n", SETUP_AP_SSID, SETUP_AP_PASS,
                WiFi.softAPIP().toString().c_str());
}

void startWifi() {
  prefs.begin("wifi", true);
  String ssid = prefs.getString("ssid", "");
  String pass = prefs.getString("pass", "");
  prefs.end();

  if (!ssid.length()) { Serial.println("No home Wi-Fi saved."); startSetupAP(); return; }

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(MDNS_NAME);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.printf("Connecting to %s", ssid.c_str());
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(500); Serial.print("."); }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    apMode = false;
    Serial.printf("Connected. IP: %s\n", WiFi.localIP().toString().c_str());
    if (MDNS.begin(MDNS_NAME)) MDNS.addService("http", "tcp", 80);
  } else {
    Serial.println("Could not join home Wi-Fi.");
    startSetupAP();
  }
}

// ---------------- setup / loop ----------------
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\nESP32 Smart Home firmware %s\n", FW_VERSION);

  loadCfg();
  for (int i = 0; i < nOut; i++) applyOut(i);

  BTStatus st = ble.begin(DEVICE_NAME);
  if (st) Serial.printf("Bluetooth LE ready: '%s'\n", DEVICE_NAME);
  else Serial.printf("Bluetooth LE failed: %s\n", st.toString());

  startWifi();

  server.on("/", [] { server.send_P(200, "text/html", APP_HTML); });
  server.on("/index.html", [] { server.send_P(200, "text/html", APP_HTML); });
  server.on("/api/cmd", httpCmd);
  server.on("/manifest.webmanifest", httpManifest);
  server.on("/apple-touch-icon.png", [] {
    server.sendHeader("Cache-Control", "max-age=86400");
    server.send_P(200, "image/png", (const char*)ICON_PNG, ICON_PNG_LEN);
  });
  server.on("/wifi", pageWifi);
  server.on("/savewifi", HTTP_POST, saveWifiForm);
  server.onNotFound([] {
    if (apMode) { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302); }
    else server.send(404, "text/plain", "Not found");
  });
  server.begin();

  Serial.print(statusText());
  Serial.print(helpText());
}

String bleBuf, serBuf;

void readLines(Stream& in, String& buf, Stream& out) {
  while (in.available()) {
    char c = in.read();
    if (c == '\n' || c == '\r') {
      if (buf.length()) {
        String r = handleCommand(buf);
        buf = "";
        if (r.length()) { out.print(r); if (!r.endsWith("\n")) out.print("\n"); }
      }
    } else if (buf.length() < 300) buf += c;
  }
}

void loop() {
  if (apMode) dns.processNextRequest();
  server.handleClient();
  readLines(ble, bleBuf, ble);
  readLines(Serial, serBuf, Serial);

  if (restartAt && millis() > restartAt) ESP.restart();

  static unsigned long lastCheck = 0;
  if (!apMode && millis() - lastCheck > 10000) {
    lastCheck = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }
  delay(2);
}
