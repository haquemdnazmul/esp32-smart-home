/*
  ESP32 Smart Home Controller  (firmware v3)
  ------------------------------------------
  Controlled by the Smart Home web app over Wi-Fi or Bluetooth LE.
  Everything is set up from the app and stored on the ESP32:
    - Outputs (relays/LEDs): name, icon, GPIO pin, relay logic, countdown timers
    - Schedules: turn an output ON/OFF at a time on chosen weekdays
    - Input sensors: digital (PIR, door, button, IR, flame, rain, sound, ...),
      analog (light, soil, gas, water, pot), DHT11/DHT22, DS18B20, HC-SR04, touch
    - Automations: when a sensor value crosses a limit -> turn an output ON/OFF

  Wi-Fi : the ESP32 serves the app itself at http://esp32home.local (or its IP).
          First time: join the hotspot "ESP32-Home-Setup" (password smarthome123)
          and open http://192.168.4.1 , or set Wi-Fi from the app over Bluetooth.
  BLE   : Nordic UART service, device name "ESP32-Home".
          Online app: https://haquemdnazmul.github.io/esp32-smart-home/
          (iPhone: open it in the free "Bluefy" browser; Android: Chrome)
  Clock : set from the phone when the app connects, and from the internet (NTP)
          when the ESP32 is on Wi-Fi with internet.

  Commands (BLE, HTTP POST /api/cmd, USB serial 115200). App commands reply with
  the full state as one JSON line. <i>/<k> are 0-based indexes.
    GET
    SET <i> ON|OFF|TOGGLE      ALL ON|OFF        TIMER <i> <seconds> ON|OFF  (0 s = cancel)
    NAME <i> <text>  ICON <i> <key>  PIN <i> <gpio>  INV <i> 0|1  ADD  DEL <i>  MOVE <i> -1|1
    SENSET <k|new> <type> <kind> <pin> <pin2> <inv> <pull> [name]
           type: digital analog dht11 dht22 ds18b20 ultrasonic touch
    SENRULE <k> <en> <metric 0|1> <op 0:> 1:<> <limit> <output> <action 0|1> <undo 0|1> <hold s>
    SENDEL <k>
    SCHSET <k|new> <en> <output> <hour> <min> <days bitmask, bit0=Sun> <action 0|1>
    SCHDEL <k>
    TIME <unix seconds> <utc offset minutes>
    SCAN  WIFISSID <ssid>  WIFIPASS <pass>  WIFISAVE  WIFIRESET  REBOOT
    STATUS  HELP  <name or number 1..n> ON|OFF|TOGGLE   (for terminal apps)

  Board: "ESP32 Dev Module", Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)".
  app_html.h is generated from ../../index.html by tools/embed_app.py — do not edit it by hand.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <BLE.h>
#include <time.h>
#include <sys/time.h>
#include "driver/gpio.h"
#include "esp_chip_info.h"
#include "esp_mac.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "esp_arduino_version.h"
#include "app_html.h"

// ---------------- Settings ----------------
const char* DEVICE_NAME   = "ESP32-Home";
const char* MDNS_NAME     = "esp32home";
const char* SETUP_AP_SSID = "ESP32-Home-Setup";
const char* SETUP_AP_PASS = "smarthome123";
const char* FW_VERSION    = "3.1";

const int MAX_OUT = 8;
const int MAX_SEN = 8;
const int MAX_SCH = 16;

// Output-capable GPIOs on an ESP32 DevKit (no flash 6-11, no UART 1/3, no GPIO12 boot strap).
const int SAFE_PINS[] = {2, 4, 5, 13, 14, 15, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33};
const int N_SAFE = sizeof(SAFE_PINS) / sizeof(SAFE_PINS[0]);
const int IN_ONLY[] = {34, 35, 36, 39};                 // input only, no internal pull-up
const int ADC_PINS[] = {32, 33, 34, 35, 36, 39};        // ADC1 (ADC2 can't be used with Wi-Fi)
const int TOUCH_PINS[] = {4, 13, 14, 15, 27, 32, 33};
const int ADD_ORDER[] = {26, 25, 27, 14, 13, 4, 16, 17, 18, 19, 21, 22, 23, 5, 15, 33, 32, 2};
// ------------------------------------------

#define COUNT(a) (int)(sizeof(a) / sizeof((a)[0]))

struct Out {
  String name;
  int pin;
  bool inv;            // true = relay switches ON when the pin is LOW
  bool on;
  String icon;
  unsigned long tEnd = 0;   // countdown timer end (millis), 0 = none
  bool tAct = false;        // state to set when the timer ends
};

enum { ST_NONE = 0, ST_DIGITAL, ST_ANALOG, ST_DHT11, ST_DHT22, ST_DS18B20, ST_ULTRA, ST_TOUCH, ST_COUNT };
const char* TYPE_NAMES[ST_COUNT] = {"", "digital", "analog", "dht11", "dht22", "ds18b20", "ultrasonic", "touch"};

struct SenCfg {            // stored as a blob in NVS — keep it plain data
  char name[33];
  char kind[13];           // preset key used by the app (motion, door, soil, ...)
  uint8_t type;
  int8_t pin, pin2;        // pin2 = echo pin for ultrasonic
  uint8_t inv;             // digital: active when LOW / analog: invert %
  uint8_t pull;            // digital: internal pull-up
  uint8_t ren;             // automation enabled
  uint8_t rm;              // metric: 0 = main value, 1 = second value (humidity)
  uint8_t rop;             // 0 = above, 1 = below
  float rth;               // limit
  int8_t rout;             // output index, -1 = none
  uint8_t ract;            // 1 = turn ON, 0 = turn OFF
  uint8_t rrev;            // undo when the condition clears
  uint16_t rhold;          // ... after this many seconds
};
struct SenRT {
  float v = NAN, v2 = NAN;
  bool ok = false;
  bool cond = false;
  unsigned long falseSince = 0, last = 0, change = 0;
  int lastLevel = -1;
  uint32_t touchBase = 0;
  uint8_t dsStage = 0, fail = 0;
};
struct Sch {
  uint8_t en;
  int8_t out;
  uint8_t h, m;
  uint8_t days;            // bit0 = Sunday ... bit6 = Saturday
  uint8_t act;
};
const uint8_t BLOB_VER = 1;

Out outs[MAX_OUT];
int nOut = 0;
SenCfg sens[MAX_SEN];
SenRT srt[MAX_SEN];
int nSen = 0;
Sch sch[MAX_SCH];
int nSch = 0;
int32_t tzMin = 540;       // UTC offset in minutes (Korea = +9 h); updated by the app

WebServer server(80);
DNSServer dns;
Preferences prefs;
BLEStream ble(512);

bool apMode = false;
String pendingSsid, pendingPass;
unsigned long restartAt = 0;
portMUX_TYPE wireMux = portMUX_INITIALIZER_UNLOCKED;

// ---------------- helpers ----------------
bool inList(const int* a, int n, int p) {
  for (int i = 0; i < n; i++) if (a[i] == p) return true;
  return false;
}
bool isSafePin(int p) { return inList(SAFE_PINS, N_SAFE, p); }
bool isInputPin(int p) { return isSafePin(p) || inList(IN_ONLY, COUNT(IN_ONLY), p); }

bool isNumber(const String& s) {
  if (!s.length()) return false;
  for (size_t i = 0; i < s.length(); i++)
    if (!isDigit(s[i]) && !(i == 0 && s[i] == '-') && s[i] != '.') return false;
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
String num(float v, int dec = 1) { return isnan(v) ? String("null") : String(v, dec); }

// printable text, max 32 bytes without cutting a UTF-8 (e.g. Korean) character in half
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
bool validKey(const String& k) {
  if (!k.length() || k.length() > 12) return false;
  for (size_t i = 0; i < k.length(); i++) if ((k[i] < 'a' || k[i] > 'z') && (k[i] < '0' || k[i] > '9')) return false;
  return true;
}
// split on spaces; the last part keeps the rest of the line
int splitArgs(const String& s, String* out, int maxParts) {
  int n = 0, i = 0, L = s.length();
  while (n < maxParts) {
    while (i < L && s[i] == ' ') i++;
    if (i >= L) break;
    if (n == maxParts - 1) { out[n++] = s.substring(i); break; }
    int j = s.indexOf(' ', i);
    if (j < 0) j = L;
    out[n++] = s.substring(i, j);
    i = j;
  }
  return n;
}

// who uses GPIO p (ignoring output exO and sensor exS); "" = free
String pinOwner(int p, int exO, int exS) {
  for (int i = 0; i < nOut; i++) if (i != exO && outs[i].pin == p) return outs[i].name;
  for (int k = 0; k < nSen; k++) {
    if (k == exS) continue;
    if (sens[k].pin == p || (sens[k].type == ST_ULTRA && sens[k].pin2 == p)) return String(sens[k].name);
  }
  return "";
}

// ---------------- outputs ----------------
void applyOut(int i) {
  pinMode(outs[i].pin, OUTPUT);
  digitalWrite(outs[i].pin, (outs[i].on != outs[i].inv) ? HIGH : LOW);
}
void releasePin(int p) {
  if (p >= 0) pinMode(p, INPUT);
}

void saveOutputs() {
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
void loadOutputs() {
  prefs.begin("cfg", true);
  int n = prefs.getInt("n", -1);
  if (n < 0 || n > MAX_OUT) {
    prefs.end();
    nOut = 5;
    outs[0] = {"Light", 26, true, false, "light"};
    outs[1] = {"Fan", 25, true, false, "fan"};
    outs[2] = {"TV", 33, true, false, "tv"};
    outs[3] = {"Pump", 32, true, false, "pump"};
    outs[4] = {"Board LED", 2, false, false, "led"};
    saveOutputs();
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
    if (isSafePin(o.pin) && pinOwner(o.pin, -1, -1) == "") outs[nOut++] = o;
  }
  prefs.end();
}

void setOut(int i, bool on) {
  if (i < 0 || i >= nOut) return;
  if (outs[i].on == on) return;
  outs[i].on = on;
  applyOut(i);
  saveState(i);
}

// ---------------- sensors / schedules storage ----------------
void saveSensors() {
  prefs.begin("sen", false);
  prefs.putUChar("ver", BLOB_VER);
  prefs.putInt("n", nSen);
  if (nSen) prefs.putBytes("d", sens, sizeof(SenCfg) * nSen); else prefs.remove("d");
  prefs.end();
}
void saveSchedules() {
  prefs.begin("sch", false);
  prefs.putUChar("ver", BLOB_VER);
  prefs.putInt("n", nSch);
  if (nSch) prefs.putBytes("d", sch, sizeof(Sch) * nSch); else prefs.remove("d");
  prefs.end();
}
template <typename T>
int loadBlob(const char* ns, T* arr, int maxN) {
  prefs.begin(ns, true);
  int n = prefs.getInt("n", 0);
  int got = 0;
  if (prefs.getUChar("ver", 0) == BLOB_VER && n > 0 && n <= maxN && prefs.getBytesLength("d") == sizeof(T) * n) {
    prefs.getBytes("d", arr, sizeof(T) * n);
    got = n;
  }
  prefs.end();
  return got;
}

// keep sensor rules and schedules pointing at the right output after DEL / MOVE
void outputDeleted(int i) {
  for (int k = 0; k < nSen; k++) {
    if (sens[k].rout == i) { sens[k].rout = -1; sens[k].ren = 0; }
    else if (sens[k].rout > i) sens[k].rout--;
  }
  int w = 0;
  for (int k = 0; k < nSch; k++) {
    if (sch[k].out == i) continue;
    if (sch[k].out > i) sch[k].out--;
    sch[w++] = sch[k];
  }
  nSch = w;
  saveSensors();
  saveSchedules();
}
void outputsSwapped(int a, int b) {
  for (int k = 0; k < nSen; k++) {
    if (sens[k].rout == a) sens[k].rout = b; else if (sens[k].rout == b) sens[k].rout = a;
  }
  for (int k = 0; k < nSch; k++) {
    if (sch[k].out == a) sch[k].out = b; else if (sch[k].out == b) sch[k].out = a;
  }
  saveSensors();
  saveSchedules();
}

// ---------------- sensor drivers ----------------
uint8_t typeFromName(String s) {
  s.toLowerCase();
  for (int t = 1; t < ST_COUNT; t++) if (s == TYPE_NAMES[t]) return t;
  return ST_NONE;
}
bool pinValidFor(uint8_t type, int p, bool second) {
  switch (type) {
    case ST_DIGITAL: return isInputPin(p);
    case ST_ANALOG:  return inList(ADC_PINS, COUNT(ADC_PINS), p);
    case ST_DHT11: case ST_DHT22: case ST_DS18B20: return isSafePin(p);
    case ST_ULTRA:   return second ? isInputPin(p) : isSafePin(p);
    case ST_TOUCH:   return inList(TOUCH_PINS, COUNT(TOUCH_PINS), p);
  }
  return false;
}
float hystFor(uint8_t type) {
  switch (type) {
    case ST_ANALOG: case ST_ULTRA: return 2.0;
    case ST_DHT11: case ST_DHT22: case ST_DS18B20: return 0.3;
  }
  return 0;
}

// wait while the line stays at `level`; returns microseconds or -1 on timeout
static inline int32_t waitWhile(gpio_num_t p, int level, uint32_t to) {
  uint32_t s = micros();
  while (gpio_get_level(p) == level) if (micros() - s > to) return -1;
  return micros() - s;
}

bool readDHT(int pin, bool dht22, float& t, float& h) {
  gpio_num_t p = (gpio_num_t)pin;
  uint8_t d[5] = {0};
  gpio_set_level(p, 0);
  delay(dht22 ? 2 : 20);
  bool ok = true;
  portENTER_CRITICAL(&wireMux);
  gpio_set_level(p, 1);
  delayMicroseconds(30);
  if (waitWhile(p, 1, 100) < 0 || waitWhile(p, 0, 100) < 0 || waitWhile(p, 1, 100) < 0) ok = false;
  for (int i = 0; ok && i < 40; i++) {
    if (waitWhile(p, 0, 80) < 0) { ok = false; break; }
    int32_t hi = waitWhile(p, 1, 100);
    if (hi < 0) { ok = false; break; }
    d[i / 8] <<= 1;
    if (hi > 40) d[i / 8] |= 1;
  }
  portEXIT_CRITICAL(&wireMux);
  gpio_set_level(p, 1);
  if (!ok || (uint8_t)(d[0] + d[1] + d[2] + d[3]) != d[4]) return false;
  if (dht22) {
    h = ((d[0] << 8) | d[1]) * 0.1f;
    t = (((d[2] & 0x7F) << 8) | d[3]) * 0.1f;
    if (d[2] & 0x80) t = -t;
  } else {
    h = d[0] + d[1] * 0.1f;
    t = d[2] + (d[3] & 0x7F) * 0.1f;
    if (d[3] & 0x80) t = -t;
  }
  return h >= 0 && h <= 100;
}

// minimal 1-Wire for a single DS18B20 on its own pin
bool owReset(gpio_num_t p) {
  gpio_set_level(p, 0);
  delayMicroseconds(480);
  portENTER_CRITICAL(&wireMux);
  gpio_set_level(p, 1);
  delayMicroseconds(70);
  bool present = gpio_get_level(p) == 0;
  portEXIT_CRITICAL(&wireMux);
  delayMicroseconds(410);
  return present;
}
void owWrite(gpio_num_t p, uint8_t v) {
  for (int i = 0; i < 8; i++) {
    bool b = v & 1;
    v >>= 1;
    portENTER_CRITICAL(&wireMux);
    gpio_set_level(p, 0);
    delayMicroseconds(b ? 6 : 60);
    gpio_set_level(p, 1);
    delayMicroseconds(b ? 64 : 10);
    portEXIT_CRITICAL(&wireMux);
  }
}
uint8_t owRead(gpio_num_t p) {
  uint8_t v = 0;
  for (int i = 0; i < 8; i++) {
    portENTER_CRITICAL(&wireMux);
    gpio_set_level(p, 0);
    delayMicroseconds(3);
    gpio_set_level(p, 1);
    delayMicroseconds(10);
    bool b = gpio_get_level(p);
    portEXIT_CRITICAL(&wireMux);
    delayMicroseconds(53);
    if (b) v |= (1 << i);
  }
  return v;
}
uint8_t crc8(const uint8_t* d, int n) {
  uint8_t c = 0;
  while (n--) {
    uint8_t b = *d++;
    for (int i = 0; i < 8; i++) {
      uint8_t mix = (c ^ b) & 1;
      c >>= 1;
      if (mix) c ^= 0x8C;
      b >>= 1;
    }
  }
  return c;
}

void releaseSensorPins(int k) {
  releasePin(sens[k].pin);
  if (sens[k].type == ST_ULTRA) releasePin(sens[k].pin2);
}

void setupSensor(int k) {
  SenCfg& s = sens[k];
  srt[k] = SenRT();
  switch (s.type) {
    case ST_DIGITAL:
      pinMode(s.pin, (s.pull && isSafePin(s.pin)) ? INPUT_PULLUP : INPUT);
      break;
    case ST_ANALOG:
      analogRead(s.pin);
      break;
    case ST_DHT11: case ST_DHT22: case ST_DS18B20:
      pinMode(s.pin, OUTPUT_OPEN_DRAIN | PULLUP);   // can drive LOW and read the line
      gpio_set_level((gpio_num_t)s.pin, 1);
      break;
    case ST_ULTRA:
      pinMode(s.pin, OUTPUT);
      digitalWrite(s.pin, LOW);
      pinMode(s.pin2, INPUT);
      break;
    case ST_TOUCH:
      touchRead(s.pin);      // starts the touch channel; first readings are 0, baseline is learned in readSensor()
      break;
  }
}

void readSensor(int k) {
  SenCfg& s = sens[k];
  SenRT& r = srt[k];
  unsigned long now = millis();
  switch (s.type) {
    case ST_DIGITAL: {
      int lv = digitalRead(s.pin);
      if (lv != r.lastLevel) { r.lastLevel = lv; r.change = now; }
      if (!r.ok || now - r.change >= 30) {           // 30 ms debounce
        bool active = s.inv ? (lv == LOW) : (lv == HIGH);
        r.v = active ? 1 : 0;
        r.ok = true;
      }
      break;
    }
    case ST_TOUCH: {
      if (now - r.last < 100) return;
      r.last = now;
      uint32_t raw = touchRead(s.pin);
      if (raw == 0) return;                          // touch filter still warming up
      if (r.touchBase == 0) r.touchBase = raw;        // first real reading = untouched baseline
      bool touched = raw < r.touchBase * 7 / 10;      // ESP32: value drops when touched
      if (!touched) r.touchBase = (r.touchBase * 15 + raw) / 16;   // follow slow drift
      r.v2 = raw;
      r.v = touched ? 1 : 0;
      r.ok = true;
      break;
    }
    case ST_ANALOG: {
      if (now - r.last < 300) return;
      r.last = now;
      uint32_t sum = 0;
      for (int i = 0; i < 8; i++) sum += analogRead(s.pin);
      int raw = sum / 8;
      float pct = raw * 100.0f / 4095.0f;
      if (s.inv) pct = 100.0f - pct;
      r.v = roundf(pct * 10) / 10;
      r.v2 = raw;
      r.ok = true;
      break;
    }
    case ST_DHT11: case ST_DHT22: {
      if (now - r.last < (s.type == ST_DHT11 ? 2000UL : 2500UL)) return;
      r.last = now;
      float t, h;
      if (readDHT(s.pin, s.type == ST_DHT22, t, h)) { r.v = t; r.v2 = h; r.ok = true; r.fail = 0; }
      else if (++r.fail >= 3) r.ok = false;
      break;
    }
    case ST_DS18B20: {
      gpio_num_t p = (gpio_num_t)s.pin;
      if (r.dsStage == 0) {
        if (now - r.last < 2000) return;
        r.last = now;
        if (owReset(p)) { owWrite(p, 0xCC); owWrite(p, 0x44); r.dsStage = 1; }
        else if (++r.fail >= 3) r.ok = false;
      } else if (now - r.last >= 800) {
        r.dsStage = 0;
        r.last = now;
        uint8_t d[9];
        bool ok = owReset(p);
        if (ok) {
          owWrite(p, 0xCC); owWrite(p, 0xBE);
          for (int i = 0; i < 9; i++) d[i] = owRead(p);
          ok = crc8(d, 8) == d[8] && !(d[0] == 0xFF && d[1] == 0xFF);
        }
        if (ok) { r.v = (int16_t)((d[1] << 8) | d[0]) / 16.0f; r.ok = true; r.fail = 0; }
        else if (++r.fail >= 3) r.ok = false;
      }
      break;
    }
    case ST_ULTRA: {
      if (now - r.last < 500) return;
      r.last = now;
      digitalWrite(s.pin, LOW); delayMicroseconds(2);
      digitalWrite(s.pin, HIGH); delayMicroseconds(10);
      digitalWrite(s.pin, LOW);
      unsigned long us = pulseIn(s.pin2, HIGH, 30000);
      if (us) { r.v = roundf(us / 5.8f) / 10.0f; r.ok = true; r.fail = 0; }
      else if (++r.fail >= 3) r.ok = false;
      break;
    }
  }
}

void evalRule(int k) {
  SenCfg& s = sens[k];
  SenRT& r = srt[k];
  if (!s.ren || s.rout < 0 || s.rout >= nOut || !r.ok) return;
  float val = s.rm ? r.v2 : r.v;
  if (isnan(val)) return;
  float hy = hystFor(s.type);
  bool c = (s.rop == 0) ? (r.cond ? val > s.rth - hy : val > s.rth)
                        : (r.cond ? val < s.rth + hy : val < s.rth);
  unsigned long now = millis();
  if (c) {
    r.falseSince = 0;
    if (!r.cond) { r.cond = true; setOut(s.rout, s.ract); }
  } else if (r.cond) {
    if (!s.rrev) { r.cond = false; return; }
    if (!r.falseSince) r.falseSince = now;
    if (now - r.falseSince >= (unsigned long)s.rhold * 1000UL) {
      r.cond = false;
      r.falseSince = 0;
      setOut(s.rout, !s.ract);
    }
  }
}

// ---------------- clock ----------------
bool timeValid() { return time(nullptr) > 1700000000; }
bool localTm(struct tm& t) {
  if (!timeValid()) return false;
  time_t n = time(nullptr) + (time_t)tzMin * 60;
  gmtime_r(&n, &t);
  return true;
}

// ---------------- state as JSON ----------------
String ipString() { return apMode ? WiFi.softAPIP().toString() : WiFi.localIP().toString(); }

void addPinList(String& j, const char* key, const int* a, int n) {
  j += ",\""; j += key; j += "\":[";
  for (int i = 0; i < n; i++) { if (i) j += ','; j += a[i]; }
  j += "]";
}

/* ---------------- Board identification ---------------- */
String devName = DEVICE_NAME;   // gets "-XXXX" (end of the MAC) at boot so several boards can be told apart
String boardInfo;               // JSON object, built once at boot

static const char* resetReasonText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "Power on";
    case ESP_RST_SW:       return "Restart (software)";
    case ESP_RST_PANIC:    return "Crash (panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "Watchdog";
    case ESP_RST_BROWNOUT: return "Brown-out (low power)";
    case ESP_RST_EXT:      return "Reset button";
    case ESP_RST_DEEPSLEEP:return "Wake from deep sleep";
    default:               return "Other";
  }
}

// Best guess of the module/board from the chip package, revision and flash/PSRAM size.
static String guessModule(const String& chip, int rev, uint32_t flashMB, bool psram) {
  if (chip.startsWith("ESP32-PICO-V3")) return "ESP32-PICO-V3 SiP / ESP32-MINI-1";
  if (chip.startsWith("ESP32-PICO-D4")) return "ESP32-PICO-D4 SiP (e.g. PICO-KIT, M5 Atom, TinyPICO)";
  if (chip.startsWith("ESP32-U4WDH"))   return "ESP32-MINI-1 / MINI-1U";
  if (chip.startsWith("ESP32-D2WD"))    return "ESP32-D2WD (2 MB flash inside the chip)";
  if (chip.startsWith("ESP32-D0WDR2"))  return "ESP32-WROVER-E (2 MB PSRAM inside the chip)";
  String fam = psram ? "ESP32-WROVER" : "ESP32-WROOM-32";
  String var;
  if (rev >= 300)                       var = psram ? "-E / -IE"  : "E / 32UE";
  else if (chip == "ESP32-D0WD")        var = psram ? "-B"        : "D / 32U";
  else                                  var = psram ? ""          : " (first version)";
  String m = fam + var;
  if (flashMB) m += ", " + String(flashMB) + " MB flash";
  return m;
}

void buildBoardInfo() {
  esp_chip_info_t ci; esp_chip_info(&ci);
  uint8_t mac[6]; esp_read_mac(mac, ESP_MAC_WIFI_STA);
  uint8_t bmac[6]; esp_read_mac(bmac, ESP_MAC_BT);
  char macS[18], bmacS[18], sfx[6];
  snprintf(macS, sizeof(macS), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  snprintf(bmacS, sizeof(bmacS), "%02X:%02X:%02X:%02X:%02X:%02X", bmac[0], bmac[1], bmac[2], bmac[3], bmac[4], bmac[5]);
  snprintf(sfx, sizeof(sfx), "%02X%02X", mac[4], mac[5]);
  devName = String(DEVICE_NAME) + "-" + sfx;

  uint32_t phys = 0;
  esp_flash_get_physical_size(NULL, &phys);
  uint32_t flashMB = phys / (1024 * 1024);
  uint32_t psram = ESP.getPsramSize();
  bool psramChip = psram > 0 || (ci.features & CHIP_FEATURE_EMB_PSRAM);
  String chip = ESP.getChipModel();
  int rev = ESP.getChipRevision();          // major*100 + minor
  char revS[12]; snprintf(revS, sizeof(revS), "v%d.%d", rev / 100, rev % 100);

  String j = "{";
  j += "\"chip\":\"" + chip + "\"";
  j += ",\"target\":\"" CONFIG_IDF_TARGET "\"";
  j += ",\"rev\":\""; j += revS; j += "\"";
  j += ",\"cores\":"; j += ci.cores;
  j += ",\"mhz\":"; j += ESP.getCpuFreqMHz();
  j += ",\"flash\":"; j += phys;
  j += ",\"flashSet\":"; j += ESP.getFlashChipSize();
  j += ",\"flashMHz\":"; j += ESP.getFlashChipSpeed() / 1000000;
  j += ",\"psram\":"; j += psram;
  j += ",\"psramChip\":"; j += psramChip ? "true" : "false";
  j += ",\"wifi\":"; j += (ci.features & CHIP_FEATURE_WIFI_BGN) ? "true" : "false";
  j += ",\"bt\":"; j += (ci.features & CHIP_FEATURE_BT) ? "true" : "false";
  j += ",\"ble\":"; j += (ci.features & CHIP_FEATURE_BLE) ? "true" : "false";
  j += ",\"module\":\"" + jsonEsc(guessModule(chip, rev, flashMB, psramChip)) + "\"";
  j += ",\"mac\":\""; j += macS; j += "\"";
  j += ",\"btmac\":\""; j += bmacS; j += "\"";
  j += ",\"sketch\":"; j += ESP.getSketchSize();
  j += ",\"sketchMax\":"; j += ESP.getFreeSketchSpace();
  j += ",\"core\":\"" ESP_ARDUINO_VERSION_STR "\"";
  j += ",\"idf\":\""; j += esp_get_idf_version(); j += "\"";
  j += ",\"build\":\"" __DATE__ " " __TIME__ "\"";
  j += ",\"reset\":\""; j += resetReasonText(esp_reset_reason()); j += "\"";
  j += "}";
  boardInfo = j;
}

String stateJson(bool ok, const String& msg) {
  String j;
  j.reserve(4096);
  unsigned long now = millis();
  j += "{\"ok\":"; j += ok ? "true" : "false";
  j += ",\"msg\":\""; j += jsonEsc(msg);
  j += "\",\"dev\":\""; j += devName;
  j += "\",\"fw\":\""; j += FW_VERSION;
  j += "\",\"wifi\":{\"mode\":\""; j += apMode ? "ap" : "sta";
  j += "\",\"connected\":"; j += (!apMode && WiFi.status() == WL_CONNECTED) ? "true" : "false";
  j += ",\"ssid\":\""; j += jsonEsc(apMode ? String(SETUP_AP_SSID) : WiFi.SSID());
  j += "\",\"ip\":\""; j += ipString();
  j += "\",\"host\":\""; j += MDNS_NAME; j += ".local\"";
  j += ",\"rssi\":"; j += apMode ? 0 : WiFi.RSSI();
  j += "}";
  j += ",\"board\":"; j += boardInfo;
  j += ",\"up\":"; j += (unsigned long)(millis() / 1000);
  j += ",\"heap\":"; j += ESP.getFreeHeap();

  struct tm t;
  j += ",\"time\":{\"set\":";
  if (localTm(t)) {
    char b[24];
    strftime(b, sizeof(b), "%Y-%m-%d %H:%M", &t);
    j += "true,\"local\":\""; j += b; j += "\",\"wday\":"; j += t.tm_wday;
  } else j += "false";
  j += ",\"tz\":"; j += tzMin; j += "}";

  j += ",\"max\":"; j += MAX_OUT;
  j += ",\"maxSen\":"; j += MAX_SEN;
  j += ",\"maxSch\":"; j += MAX_SCH;
  addPinList(j, "pins", SAFE_PINS, N_SAFE);
  addPinList(j, "inonly", IN_ONLY, COUNT(IN_ONLY));
  addPinList(j, "adc", ADC_PINS, COUNT(ADC_PINS));

  j += ",\"outs\":[";
  for (int i = 0; i < nOut; i++) {
    if (i) j += ',';
    j += "{\"name\":\""; j += jsonEsc(outs[i].name);
    j += "\",\"pin\":"; j += outs[i].pin;
    j += ",\"inv\":"; j += outs[i].inv ? "true" : "false";
    j += ",\"on\":"; j += outs[i].on ? "true" : "false";
    j += ",\"icon\":\""; j += outs[i].icon;
    long left = outs[i].tEnd ? (long)(outs[i].tEnd - now) : 0;
    j += "\",\"tl\":"; j += left > 0 ? left / 1000 + 1 : 0;
    j += ",\"ta\":"; j += outs[i].tAct ? "true" : "false";
    j += "}";
  }
  j += "],\"sensors\":[";
  for (int k = 0; k < nSen; k++) {
    SenCfg& s = sens[k];
    SenRT& r = srt[k];
    if (k) j += ',';
    j += "{\"name\":\""; j += jsonEsc(String(s.name));
    j += "\",\"type\":\""; j += TYPE_NAMES[s.type];
    j += "\",\"kind\":\""; j += s.kind;
    j += "\",\"pin\":"; j += s.pin;
    j += ",\"pin2\":"; j += s.pin2;
    j += ",\"inv\":"; j += s.inv ? "true" : "false";
    j += ",\"pull\":"; j += s.pull ? "true" : "false";
    j += ",\"ok\":"; j += r.ok ? "true" : "false";
    j += ",\"v\":"; j += r.ok ? num(r.v) : "null";
    j += ",\"v2\":"; j += r.ok ? num(r.v2, s.type == ST_ANALOG || s.type == ST_TOUCH ? 0 : 1) : "null";
    j += ",\"rule\":{\"en\":"; j += s.ren ? "true" : "false";
    j += ",\"m\":"; j += s.rm;
    j += ",\"op\":"; j += s.rop;
    j += ",\"th\":"; j += num(s.rth, 1);
    j += ",\"out\":"; j += s.rout;
    j += ",\"act\":"; j += s.ract;
    j += ",\"rev\":"; j += s.rrev ? "true" : "false";
    j += ",\"hold\":"; j += s.rhold;
    j += ",\"active\":"; j += r.cond ? "true" : "false";
    j += "}}";
  }
  j += "],\"sched\":[";
  for (int k = 0; k < nSch; k++) {
    if (k) j += ',';
    j += "{\"en\":"; j += sch[k].en ? "true" : "false";
    j += ",\"out\":"; j += sch[k].out;
    j += ",\"h\":"; j += sch[k].h;
    j += ",\"m\":"; j += sch[k].m;
    j += ",\"days\":"; j += sch[k].days;
    j += ",\"act\":"; j += sch[k].act;
    j += "}";
  }
  j += "]}";
  return j;
}

String statusText() {
  String s;
  for (int i = 0; i < nOut; i++)
    s += String(i + 1) + " " + outs[i].name + " (GPIO " + outs[i].pin + "): " + (outs[i].on ? "ON" : "OFF") + "\n";
  for (int k = 0; k < nSen; k++)
    s += String("S") + (k + 1) + " " + sens[k].name + " (" + TYPE_NAMES[sens[k].type] + ", GPIO " + sens[k].pin + "): " +
         (srt[k].ok ? num(srt[k].v) + (isnan(srt[k].v2) ? "" : " / " + num(srt[k].v2)) : "no reading") + "\n";
  struct tm t;
  if (localTm(t)) { char b[24]; strftime(b, sizeof(b), "%Y-%m-%d %H:%M", &t); s += String("Time: ") + b + "\n"; }
  else s += "Time: not set\n";
  if (apMode) s += "WiFi: setup hotspot " + String(SETUP_AP_SSID) + "  http://" + ipString() + "\n";
  else s += "WiFi: " + WiFi.SSID() + "  http://" + ipString() + "  (http://" + MDNS_NAME + ".local)\n";
  return s;
}

String helpText() {
  return F("Commands:\n"
           "  <name or 1..n> ON|OFF|TOGGLE    e.g. LIGHT ON, 2 OFF\n"
           "  ALL ON | ALL OFF | STATUS | HELP\n"
           "  App: GET, SET, TIMER, NAME, ICON, PIN, INV, ADD, DEL, MOVE,\n"
           "  SENSET, SENRULE, SENDEL, SCHSET, SCHDEL, TIME, SCAN,\n"
           "  WIFISSID, WIFIPASS, WIFISAVE, WIFIRESET, REBOOT\n");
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

  // ----- outputs -----
  if (CMD == "SET") {
    if (!idxOk) return stateJson(false, "Unknown output");
    outs[idx].tEnd = 0;
    if (A2 == "ON") setOut(idx, true);
    else if (A2 == "OFF") setOut(idx, false);
    else if (A2 == "TOGGLE") setOut(idx, !outs[idx].on);
    else return stateJson(false, "Use ON, OFF or TOGGLE");
    return stateJson(true, "");
  }
  if (CMD == "ALL") {
    String a = a1; a.toUpperCase();
    if (a != "ON" && a != "OFF") return stateJson(false, "Use ALL ON or ALL OFF");
    for (int i = 0; i < nOut; i++) { outs[i].tEnd = 0; setOut(i, a == "ON"); }
    return stateJson(true, "");
  }
  if (CMD == "TIMER") {
    String a[3];
    int n = splitArgs(restTrim, a, 3);
    if (!idxOk || n < 2 || !isNumber(a[1])) return stateJson(false, "Use TIMER <output> <seconds> ON|OFF");
    long secs = a[1].toInt();
    if (secs <= 0) { outs[idx].tEnd = 0; return stateJson(true, "Timer cancelled"); }
    if (secs > 7L * 24 * 3600) return stateJson(false, "Timer can be at most 7 days");
    String act = n > 2 ? a[2] : "OFF"; act.toUpperCase();
    outs[idx].tAct = (act == "ON");
    outs[idx].tEnd = millis() + (unsigned long)secs * 1000UL;
    if (!outs[idx].tEnd) outs[idx].tEnd = 1;
    return stateJson(true, "Timer set");
  }
  if (CMD == "NAME") {
    if (!idxOk) return stateJson(false, "Unknown output");
    String nm = cleanName(a2);
    if (!nm.length()) return stateJson(false, "Name is empty");
    outs[idx].name = nm;
    saveOutputs();
    return stateJson(true, "Renamed");
  }
  if (CMD == "ICON") {
    if (!idxOk) return stateJson(false, "Unknown output");
    String k = a2; k.toLowerCase();
    if (!validKey(k)) return stateJson(false, "Bad icon");
    outs[idx].icon = k;
    saveOutputs();
    return stateJson(true, "");
  }
  if (CMD == "PIN") {
    if (!idxOk) return stateJson(false, "Unknown output");
    if (!isNumber(a2) || !isSafePin(a2.toInt())) return stateJson(false, "That GPIO can't be used as an output");
    int p = a2.toInt();
    String who = pinOwner(p, idx, -1);
    if (who.length()) return stateJson(false, "GPIO " + String(p) + " is already used by " + who);
    if (p != outs[idx].pin) {
      releasePin(outs[idx].pin);
      outs[idx].pin = p;
      applyOut(idx);
      saveOutputs();
    }
    return stateJson(true, "Pin changed");
  }
  if (CMD == "INV") {
    if (!idxOk) return stateJson(false, "Unknown output");
    outs[idx].inv = (a2 == "1" || A2 == "TRUE" || A2 == "ON");
    applyOut(idx);
    saveOutputs();
    return stateJson(true, "");
  }
  if (CMD == "ADD") {
    if (nOut >= MAX_OUT) return stateJson(false, "Maximum " + String(MAX_OUT) + " outputs");
    int p = -1;
    for (int k = 0; k < COUNT(ADD_ORDER); k++)
      if (pinOwner(ADD_ORDER[k], -1, -1) == "") { p = ADD_ORDER[k]; break; }
    if (p < 0) return stateJson(false, "No free GPIO left");
    outs[nOut] = {"Output " + String(nOut + 1), p, true, false, "plug"};
    applyOut(nOut);
    nOut++;
    saveOutputs();
    return stateJson(true, "Added");
  }
  if (CMD == "DEL") {
    if (!idxOk) return stateJson(false, "Unknown output");
    releasePin(outs[idx].pin);
    for (int i = idx; i < nOut - 1; i++) outs[i] = outs[i + 1];
    nOut--;
    saveOutputs();
    outputDeleted(idx);
    return stateJson(true, "Deleted");
  }
  if (CMD == "MOVE") {
    if (!idxOk || !isNumber(a2)) return stateJson(false, "Unknown output");
    int j = idx + (a2.toInt() < 0 ? -1 : 1);
    if (j < 0 || j >= nOut) return stateJson(true, "");
    Out t = outs[idx]; outs[idx] = outs[j]; outs[j] = t;
    saveOutputs();
    outputsSwapped(idx, j);
    return stateJson(true, "");
  }

  // ----- sensors -----
  if (CMD == "SENSET") {
    String a[8];
    int n = splitArgs(restTrim, a, 8);
    if (n < 7) return stateJson(false, "Use SENSET <k|new> <type> <kind> <pin> <pin2> <inv> <pull> [name]");
    bool isNew = a[0].equalsIgnoreCase("new");
    int k = isNew ? nSen : a[0].toInt();
    if (!isNew && (!isNumber(a[0]) || k < 0 || k >= nSen)) return stateJson(false, "Unknown sensor");
    if (isNew && nSen >= MAX_SEN) return stateJson(false, "Maximum " + String(MAX_SEN) + " sensors");
    uint8_t type = typeFromName(a[1]);
    if (!type) return stateJson(false, "Unknown sensor type");
    // esp32 core 4.0 has no touch driver for the original ESP32 ("Touch sensor not available on this chip")
    if (type == ST_TOUCH) return stateJson(false, "Built-in touch isn't supported by this firmware. Use a TTP223 touch module (digital).");
    String kind = a[2]; kind.toLowerCase();
    if (!validKey(kind)) return stateJson(false, "Bad sensor kind");
    if (!isNumber(a[3]) || !pinValidFor(type, a[3].toInt(), false)) return stateJson(false, "GPIO " + a[3] + " can't be used for this sensor");
    int pin = a[3].toInt(), pin2 = -1;
    if (type == ST_ULTRA) {
      if (!isNumber(a[4]) || !pinValidFor(type, a[4].toInt(), true) || a[4].toInt() == pin) return stateJson(false, "Choose a different echo pin");
      pin2 = a[4].toInt();
    }
    String who = pinOwner(pin, -1, isNew ? -1 : k);
    if (who.length()) return stateJson(false, "GPIO " + String(pin) + " is already used by " + who);
    if (pin2 >= 0) {
      who = pinOwner(pin2, -1, isNew ? -1 : k);
      if (who.length()) return stateJson(false, "GPIO " + String(pin2) + " is already used by " + who);
    }
    SenCfg c;
    if (isNew) {
      memset(&c, 0, sizeof(c));
      c.rout = -1;
      c.rth = 0.5;
      c.rrev = 1;
      snprintf(c.name, sizeof(c.name), "Sensor %d", k + 1);
    } else {
      c = sens[k];
      releaseSensorPins(k);
    }
    c.type = type;
    strlcpy(c.kind, kind.c_str(), sizeof(c.kind));
    c.pin = pin;
    c.pin2 = pin2;
    c.inv = a[5] == "1";
    c.pull = a[6] == "1";
    String nm = n >= 8 ? cleanName(a[7]) : "";
    if (nm.length()) strlcpy(c.name, nm.c_str(), sizeof(c.name));
    sens[k] = c;
    if (isNew) nSen++;
    setupSensor(k);
    saveSensors();
    return stateJson(true, isNew ? "Sensor added" : "Sensor saved");
  }
  if (CMD == "SENRULE") {
    String a[9];
    int n = splitArgs(restTrim, a, 9);
    if (n < 9) return stateJson(false, "Use SENRULE <k> <en> <metric> <op> <limit> <output> <action> <undo> <hold>");
    int k = a[0].toInt();
    if (!isNumber(a[0]) || k < 0 || k >= nSen) return stateJson(false, "Unknown sensor");
    int out = a[5].toInt();
    bool en = a[1] == "1";
    if (en && (out < 0 || out >= nOut)) return stateJson(false, "Choose an output for the automation");
    SenCfg& s = sens[k];
    s.ren = en;
    s.rm = a[2] == "1";
    s.rop = a[3] == "1";
    s.rth = a[4].toFloat();
    s.rout = out;
    s.ract = a[6] == "1";
    s.rrev = a[7] == "1";
    s.rhold = constrain(a[8].toInt(), 0, 65535);
    srt[k].cond = false;
    srt[k].falseSince = 0;
    saveSensors();
    return stateJson(true, "Automation saved");
  }
  if (CMD == "SENDEL") {
    int k = a1.toInt();
    if (!isNumber(a1) || k < 0 || k >= nSen) return stateJson(false, "Unknown sensor");
    releaseSensorPins(k);
    for (int i = k; i < nSen - 1; i++) { sens[i] = sens[i + 1]; srt[i] = srt[i + 1]; }
    nSen--;
    saveSensors();
    return stateJson(true, "Sensor deleted");
  }

  // ----- schedules -----
  if (CMD == "SCHSET") {
    String a[7];
    int n = splitArgs(restTrim, a, 7);
    if (n < 7) return stateJson(false, "Use SCHSET <k|new> <en> <output> <hour> <min> <days> <action>");
    bool isNew = a[0].equalsIgnoreCase("new");
    int k = isNew ? nSch : a[0].toInt();
    if (!isNew && (!isNumber(a[0]) || k < 0 || k >= nSch)) return stateJson(false, "Unknown schedule");
    if (isNew && nSch >= MAX_SCH) return stateJson(false, "Maximum " + String(MAX_SCH) + " schedules");
    int out = a[2].toInt(), h = a[3].toInt(), m = a[4].toInt(), days = a[5].toInt();
    if (out < 0 || out >= nOut) return stateJson(false, "Choose an output");
    if (h < 0 || h > 23 || m < 0 || m > 59) return stateJson(false, "Bad time");
    if (days <= 0 || days > 127) return stateJson(false, "Choose at least one day");
    sch[k] = {(uint8_t)(a[1] == "1"), (int8_t)out, (uint8_t)h, (uint8_t)m, (uint8_t)days, (uint8_t)(a[6] == "1")};
    if (isNew) nSch++;
    saveSchedules();
    return stateJson(true, timeValid() ? "Schedule saved" : "Schedule saved — clock not set yet");
  }
  if (CMD == "SCHDEL") {
    int k = a1.toInt();
    if (!isNumber(a1) || k < 0 || k >= nSch) return stateJson(false, "Unknown schedule");
    for (int i = k; i < nSch - 1; i++) sch[i] = sch[i + 1];
    nSch--;
    saveSchedules();
    return stateJson(true, "Schedule deleted");
  }

  // ----- clock -----
  if (CMD == "TIME") {
    String a[2];
    int n = splitArgs(restTrim, a, 2);
    if (n < 1 || !isNumber(a[0])) return stateJson(false, "Use TIME <unix seconds> <utc offset minutes>");
    long long ep = atoll(a[0].c_str());
    if (ep > 1700000000LL) {
      struct timeval tv = {(time_t)ep, 0};
      settimeofday(&tv, nullptr);
    }
    if (n > 1 && isNumber(a[1])) {
      int tz = a[1].toInt();
      if (tz >= -14 * 60 && tz <= 14 * 60 && tz != tzMin) {
        tzMin = tz;
        prefs.begin("sys", false); prefs.putInt("tz", tzMin); prefs.end();
      }
    }
    return stateJson(true, "");
  }

  // ----- Wi-Fi / system -----
  if (CMD == "SCAN") return scanJson();
  if (CMD == "WIFISSID") { pendingSsid = rest.substring(0, 32); return stateJson(true, ""); }
  if (CMD == "WIFIPASS") { pendingPass = rest.substring(0, 64); return stateJson(true, ""); }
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
  if (CMD == "REBOOT") { restartAt = millis() + 1000; return stateJson(true, "Restarting"); }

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
      outs[ch].tEnd = 0;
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
    configTime(0, 0, "pool.ntp.org", "time.google.com");   // UTC; local offset is applied by tzMin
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
  buildBoardInfo();
  Serial.printf("Board: %s %s, %s\n", ESP.getChipModel(), devName.c_str(), boardInfo.c_str());

  prefs.begin("sys", true); tzMin = prefs.getInt("tz", 540); prefs.end();

  loadOutputs();
  int loaded = loadBlob("sen", sens, MAX_SEN);
  // drop any sensor whose pins are invalid or clash with something else
  int w = 0;
  for (int k = 0; k < loaded; k++) {
    SenCfg s = sens[k];
    bool ok = s.type > ST_NONE && s.type < ST_COUNT && s.type != ST_TOUCH && pinValidFor(s.type, s.pin, false) &&
              (s.type != ST_ULTRA || pinValidFor(s.type, s.pin2, true));
    s.name[sizeof(s.name) - 1] = 0;
    s.kind[sizeof(s.kind) - 1] = 0;
    sens[w] = s;
    nSen = w + 1;    // pinOwner() looks at sensors [0..w)
    if (ok && pinOwner(s.pin, -1, w) == "" && (s.type != ST_ULTRA || pinOwner(s.pin2, -1, w) == "")) w++;
  }
  nSen = w;
  nSch = loadBlob("sch", sch, MAX_SCH);

  for (int i = 0; i < nOut; i++) applyOut(i);
  for (int k = 0; k < nSen; k++) setupSensor(k);

  BTStatus st = ble.begin(devName.c_str());
  if (st) Serial.printf("Bluetooth LE ready: '%s'\n", devName.c_str());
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

void sendReply(Stream& out, const String& r, bool slow) {
  if (!slow) { out.print(r); return; }
  // BLE: hand the reply over in small pieces so the notification queue doesn't overflow
  for (size_t i = 0; i < r.length(); i += 160) {
    String part = r.substring(i, i + 160);
    out.write((const uint8_t*)part.c_str(), part.length());
    delay(8);
  }
}

void readLines(Stream& in, String& buf, Stream& out, bool slow) {
  while (in.available()) {
    char c = in.read();
    if (c == '\n' || c == '\r') {
      if (buf.length()) {
        String r = handleCommand(buf);
        buf = "";
        if (r.length()) { if (!r.endsWith("\n")) r += "\n"; sendReply(out, r, slow); }
      }
    } else if (buf.length() < 300) buf += c;
  }
}

void runTimersAndSchedules() {
  unsigned long now = millis();
  for (int i = 0; i < nOut; i++) {
    if (outs[i].tEnd && (long)(now - outs[i].tEnd) >= 0) {
      outs[i].tEnd = 0;
      setOut(i, outs[i].tAct);
    }
  }
  static int lastKey = -1;
  struct tm t;
  if (localTm(t)) {
    int key = t.tm_yday * 1440 + t.tm_hour * 60 + t.tm_min;
    if (key != lastKey) {
      lastKey = key;
      for (int k = 0; k < nSch; k++) {
        const Sch& s = sch[k];
        if (s.en && s.h == t.tm_hour && s.m == t.tm_min && ((s.days >> t.tm_wday) & 1))
          setOut(s.out, s.act);
      }
    }
  }
}

void loop() {
  if (apMode) dns.processNextRequest();
  server.handleClient();
  readLines(ble, bleBuf, ble, true);
  readLines(Serial, serBuf, Serial, false);

  for (int k = 0; k < nSen; k++) { readSensor(k); evalRule(k); }
  runTimersAndSchedules();

  if (restartAt && millis() > restartAt) ESP.restart();

  static unsigned long lastCheck = 0;
  if (!apMode && millis() - lastCheck > 10000) {
    lastCheck = millis();
    if (WiFi.status() != WL_CONNECTED) WiFi.reconnect();
  }
  delay(2);
}
