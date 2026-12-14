# ESP32 Smart Home

Control lights, fans, pumps and other loads with an ESP32 and a relay board from your phone, over **Wi-Fi** or **Bluetooth**.
Every output can be renamed, given an icon, moved to another GPIO pin, added or deleted right from the app.
The setup is stored on the ESP32, so every phone sees the same buttons.

**App:** https://haquemdnazmul.github.io/esp32-smart-home/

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
NAME <i> <text>              ICON <i> <key>              PIN <i> <gpio>
INV <i> 0|1                  ADD    DEL <i>    MOVE <i> -1|1
SCAN   WIFISSID <ssid>   WIFIPASS <pass>   WIFISAVE   WIFIRESET   REBOOT
```
Terminal-friendly extras: `LIGHT ON`, `2 OFF`, `STATUS`, `HELP`.

## Files

```
index.html               the app (GitHub Pages + embedded in the firmware)
manifest.webmanifest     home-screen app info
icon-*.png               app icons
firmware/                ESP32 Arduino sketch
tools/embed_app.py       copies index.html into the firmware
tools/make_icons.py      draws the icons
```
