# ESP32 Smart Home

Control lights, fans, pumps and other loads with an ESP32 and a relay board from your phone, over **Wi-Fi** or **Bluetooth**.
Every output can be renamed, given an icon, moved to another GPIO pin, added or deleted right from the app.
The setup is stored on the ESP32, so every phone sees the same buttons.

**App:** https://haquemdnazmul.github.io/esp32-smart-home/

## Features

- **🏠 Home** – tap to switch outputs, ⏱ timers (*ON for 15 min*, *OFF in 1 h*, *ON in 30 min*), All on / All off
- **📡 Sensors** – up to 8 input sensors with live values and automations
  (e.g. *motion → Light ON, back OFF 60 s after the motion stops*, *temperature above 30 °C → Fan ON*)
- **⏰ Schedules** – up to 16 entries: output ON/OFF at a time on chosen days
- **📌 Pins** – every usable GPIO, what uses it, and what each free pin can do (output / input / analog)

### Supported sensors

| Group | Sensors |
|---|---|
| Digital | PIR motion, door/window reed, button, IR obstacle, flame, rain, sound, vibration, tilt, float switch, water leak, Hall/magnet, TTP223 touch, any 3.3 V digital signal |
| Analog (ADC1: GPIO 32–36, 39) | light (LDR), soil moisture, gas/smoke (MQ-x), water level, potentiometer, any 0–3.3 V signal |
| Temperature / humidity | DHT11, DHT22/AM2302, DS18B20 |
| Distance | HC-SR04 ultrasonic (ECHO needs a 5 V → 3.3 V divider) |

The ESP32's built-in capacitive touch is not available with esp32 core 4.0 — use a TTP223 module instead.
The clock for schedules is set from the phone whenever the app connects, and from the internet when the ESP32 is on Wi-Fi.

## How to connect

| | Android | iPhone |
|---|---|---|
| **Bluetooth** | Open the app link in **Chrome** → *Connect with Bluetooth* | Open the app link in the free **Bluefy** browser (App Store) → *Connect with Bluetooth* |
| **Wi-Fi** | Open `http://esp32home.local` (or the ESP32's IP) | Open `http://esp32home.local` in Safari |

Add the page to your home screen (Share → *Add to Home Screen*) and it opens like a normal app.

### First-time Wi-Fi setup
Either
- connect by **Bluetooth**, tap ⚙︎ → *Scan for networks* → pick your Wi-Fi → password → *Save & restart ESP32*, or
- join the Wi-Fi hotspot **ESP32-Home-Setup** (password `smarthome123`) and open `http://192.168.4.1`.

The ESP32 only supports **2.4 GHz** Wi-Fi.

## Board model and supported boards

The firmware reads the chip from the ESP32 itself. In the app, open ⚙︎ Settings → **Device details** to see:
- the module (best guess), chip, revision, CPU, flash, PSRAM and MAC addresses
- the firmware version, and whether a newer one is published
- whether this board is supported, plus the full list of supported boards

Each board advertises over Bluetooth as `ESP32-Home-XXXX` (the end of its MAC address), so several boards can be told apart.

| Supported (original ESP32, 4 MB flash or more) | Not supported yet |
|---|---|
| ESP32-WROOM-32E/32UE (recommended), -32D/-32U, -32 · WROVER (PSRAM unused) · PICO-D4 / PICO-V3 / MINI-1 · DevKitC V4, DOIT DevKit V1, NodeMCU-32S, LOLIN D32 | ESP32-S3 / C3 / C6 (need their own build) · S2 (no Bluetooth) · H2 (no Wi-Fi) · ESP8266 · 2 MB flash boards |

## Backup, new ESP32, new laptop

**Install or update the firmware — no software needed:**
open **https://haquemdnazmul.github.io/esp32-smart-home/install.html** in Chrome or Edge on any laptop,
plug in the ESP32, click **Install / update**.
- New ESP32: answer *Yes* to erase. Then restore your setup (below) and set its Wi-Fi.
- Updating: answer *No* to erase — outputs, sensors, schedules and Wi-Fi are kept.
- No COM port? Install the USB driver (CP210x for most DevKits, CH340/CH9102 for others).

**Back up your setup:** app → ⚙︎ Settings → **Download backup file** (`smart-home-backup-YYYY-MM-DD.json`).
**Restore:** app → ⚙︎ Settings → **Restore from backup file…** — replaces the outputs, sensors, automations and schedules on the connected ESP32.
The Wi-Fi password is never stored in the backup.

**Build it yourself on another laptop:** install Arduino IDE 2 → Boards Manager → *esp32 by Espressif Systems* →
clone this repo → `powershell -ExecutionPolicy Bypass -File tools\build_release.ps1 -Upload COM5`
(or open `firmware/ESP32_Smart_Home` in Arduino IDE: board *ESP32 Dev Module*, partition *Huge APP*). No extra libraries are needed.

## Hardware

ESP32 DevKit (ESP32-WROOM-32) + relay module. Default outputs:

| Output | GPIO | Notes |
|---|---|---|
| Light | 26 | relay IN1 |
| Fan | 25 | relay IN2 |
| TV | 33 | relay IN3 |
| Pump | 32 | relay IN4 |
| Board LED | 2 | the blue LED on the DevKit, for testing |

Relay module VCC → 5V/VIN, GND → GND. Most relay boards switch ON when the input is LOW; this can be changed per output in the app.
Usable pins: 2, 4, 5, 13–19, 21–23, 25–27, 32, 33 (max 8 outputs).

> ⚠️ Relays switching 220 V mains must be wired with the power off and housed in a closed enclosure.

## Firmware

`firmware/ESP32_Smart_Home/` — Arduino sketch (esp32 core 3.3+ / 4.x).
Board **ESP32 Dev Module**, Partition Scheme **Huge APP (3MB No OTA/1MB SPIFFS)**.

The ESP32 serves the same app (`index.html`) itself for Wi-Fi use. After changing `index.html`, run

```
python tools/embed_app.py
```

to regenerate `firmware/ESP32_Smart_Home/app_html.h`, then re-upload the sketch.

### Command protocol
The app talks to the ESP32 with one-line text commands — over BLE (Nordic UART service), HTTP `POST /api/cmd`, or USB serial at 115200.
Each app command returns the full state as one JSON line.

```
GET                          SET <i> ON|OFF|TOGGLE       ALL ON|OFF
TIMER <i> <seconds> ON|OFF   (0 seconds = cancel)
NAME <i> <text>              ICON <i> <key>              PIN <i> <gpio>
INV <i> 0|1                  ADD    DEL <i>    MOVE <i> -1|1
SENSET <k|new> <type> <kind> <pin> <pin2> <inv> <pull> [name]
SENRULE <k> <en> <metric> <op 0:above 1:below> <limit> <output> <action> <undo> <hold s>
SENDEL <k>
SCHSET <k|new> <en> <output> <hour> <min> <days bitmask, bit0 = Sun> <action>
SCHDEL <k>                   TIME <unix seconds> <utc offset minutes>
SCAN   WIFISSID <ssid>   WIFIPASS <pass>   WIFISAVE   WIFIRESET   REBOOT
```
Terminal-friendly extras: `LIGHT ON`, `2 OFF`, `STATUS`, `HELP`.

## Files

```
index.html               the app (GitHub Pages + embedded in the firmware)
install.html             one-click web installer (ESP Web Tools)
firmware/bin/, firmware/manifest.json   ready-to-flash firmware for the installer
tools/build_release.ps1  build + refresh firmware/bin (+ optional upload)
manifest.webmanifest     home-screen app info
icon-*.png               app icons
firmware/                ESP32 Arduino sketch
tools/embed_app.py       copies index.html into the firmware
tools/make_icons.py      draws the icons
```
