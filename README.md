<div align="center">

# DialogMachine ESP32-S3 Firmware

### A voice-first edge device for DialogMachine AI agents.

Capture speech, send it to your DialogMachine host, and play the agent's response through an I2S DAC — with a compact status UI and local GPIO control.

<p>
  <img src="https://img.shields.io/badge/PlatformIO-ESP32--S3-orange?style=for-the-badge&logo=platformio&logoColor=white" alt="PlatformIO ESP32-S3" />
  <img src="https://img.shields.io/badge/Framework-Arduino-00979D?style=for-the-badge&logo=arduino&logoColor=white" alt="Arduino Framework" />
  <img src="https://img.shields.io/badge/Voice-INMP441%20%2B%20PCM5102A-7C3AED?style=for-the-badge" alt="INMP441 and PCM5102A" />
  <img src="https://img.shields.io/badge/Display-ST7735%20128%C3%97128-2563EB?style=for-the-badge" alt="ST7735 128 by 128 display" />
  <img src="https://img.shields.io/badge/Transport-Device%20JWT-059669?style=for-the-badge&logo=jsonwebtokens&logoColor=white" alt="Device JWT" />
</p>

<p>
  <a href="https://www.youtube.com/watch?v=xQChYK3Qhdg">
    <img src="https://img.youtube.com/vi/xQChYK3Qhdg/maxresdefault.jpg" alt="Watch the DialogMachine Device demo on YouTube" width="560" />
  </a>
</p>

[DialogMachine Console host](https://github.com/Muhammad-Yunus/DialogMachineConsole)

</div>

---

## What it does

- Captures push-to-talk audio from an **INMP441** microphone.
- Sends voice turns and periodic device heartbeats to a DialogMachine Console host.
- Plays returned speech through a **PCM5102A** I2S DAC.
- Shows `READY`, `LISTENING`, `THINKING`, or `ERROR` on a 128×128 ST7735 TFT.
- Supports a GPIO2 microphone-to-speaker loopback test and a configured relay output.

## Pin mapping

| ESP32-S3 GPIO | Signal | Connected component | Notes |
| --- | --- | --- | --- |
| GPIO1 | PTT button | Push-to-talk switch | Active-low; connect switch to GND; internal pull-up |
| GPIO2 | Audio-test button | Test switch | Active-low; connect switch to GND; falling-edge interrupt |
| GPIO4 | I2S mic BCLK | INMP441 | Microphone bit clock |
| GPIO5 | I2S mic WS | INMP441 | Word select / LR clock |
| GPIO6 | I2S mic SD | INMP441 | Microphone data out |
| GPIO9 | TFT DC | ST7735 | Data / command |
| GPIO10 | TFT CS | ST7735 | Chip select |
| GPIO11 | TFT MOSI | ST7735 | SPI data |
| GPIO12 | TFT SCLK | ST7735 | SPI clock |
| GPIO13 | TFT RST | ST7735 | Display reset |
| GPIO14 | Relay 1 | Relay module | Configured IoT digital output |
| GPIO15 | I2S DAC BCLK | PCM5102A | DAC bit clock |
| GPIO16 | I2S DAC LRCK | PCM5102A | DAC left/right clock |
| GPIO17 | I2S DAC DOUT | PCM5102A | Audio data out |
| GPIO21 | TFT BL | ST7735 | Backlight |
| GPIO48 | Status LED | LED | Firmware status indicator |

Audio configuration: **INMP441 at 16 kHz mono** and **PCM5102A at 24 kHz**. The target board is the ESP32-S3 DevKit C1 (`esp32-s3-devkitc-1`).

The firmware enables QSPI PSRAM in `platformio.ini`; use a module variant with PSRAM fitted. The tested module is marked **M0N8R2** (8 MB flash, 2 MB PSRAM).

## Project structure

```text
DialogMachineFirmware/
├── platformio.ini       # ESP32-S3 target, Arduino framework, libraries, PSRAM settings
├── .vscode/             # VS Code / PlatformIO workspace settings
├── src/
│   ├── main.cpp         # Setup, main loop, buttons and subsystem orchestration
│   ├── audio_manager.h  # Audio subsystem interface
│   ├── audio_manager.cpp # I2S capture/playback, WAV handling and audio tests
│   ├── device_client.h  # Backend/device-client interface
│   ├── device_client.cpp # HTTP, device config, heartbeat and voice-turn responses
│   ├── display_manager.h # Display subsystem interface and shared UI state
│   ├── display_manager.cpp # ST7735 initialization and status rendering
│   ├── config.h         # Board pins, Wi-Fi, host URL and device token
│   ├── ui_layout.h      # Status mapping and ST7735 layout/rendering
│   └── ui_icons.h       # READY / ERROR / THINKING / LISTENING RGB565 icons
├── include/             # PlatformIO public-header directory
├── lib/                 # PlatformIO project-local library directory
├── test/                # PlatformIO test directory
└── .gitignore
```

## Firmware system architecture

```mermaid
flowchart LR
  Mic[INMP441<br/>I2S · 16 kHz] -->|PTT capture| ESP[ESP32-S3 firmware]
  Button[PTT · GPIO1] --> ESP
  ESP -->|Wi-Fi · Device Bearer JWT<br/>POST /api/device/voice-turn| Host[DialogMachine Console]
  Host -->|STT → Agent / LLM<br/>optional IoT commands → TTS| Host
  Host -->|transcript, commands,<br/>WAV audio response| ESP
  ESP -->|I2S · 24 kHz| DAC[PCM5102A → speaker]
  ESP -->|SPI status UI| TFT[ST7735 · 128×128]
  ESP -->|GET config / POST heartbeat<br/>every 30 seconds| Host
  ESP -->|configured output| Relay[Relay · GPIO14]
  Test[Audio test button · GPIO2] -->|mic loopback| ESP
```

### Voice-turn flow

1. Press and hold the active-low PTT button on GPIO1. The firmware captures up to three seconds of 16 kHz mono audio.
2. The WAV audio is sent to `POST /api/device/voice-turn` with the device-specific bearer token.
3. DialogMachine handles speech recognition, the configured agent turn, optional IoT commands, and speech synthesis.
4. The firmware decodes the Base64 WAV in place inside the PSRAM-backed response buffer, avoiding a second full-size allocation, then plays it through the PCM5102A.
5. The device reads its linked-agent configuration from `GET /api/device/config` and sends `POST /api/device/heartbeat` every 30 seconds.

The GPIO2 test button records microphone audio locally and plays it back through the DAC; it does not call the host.

## Tech stack

| Layer | Technologies |
| --- | --- |
| MCU and framework | ESP32-S3, Arduino framework, PlatformIO |
| Connectivity | Arduino `WiFi`, `HTTPClient`, `WiFiClientSecure`, JSON over HTTP(S) |
| Device authorization | Per-device JWT sent as an HTTP Bearer token |
| Audio | I2S driver, INMP441 capture, WAV/Base64 encoding, PCM5102A playback |
| Display | Adafruit GFX, Adafruit ST7735, RGB565 status icons |
| JSON and encoding | ArduinoJson 7, mbedTLS Base64 |
| Memory | QSPI PSRAM for large audio/HTTP buffers |
| Host | [DialogMachine Console](https://github.com/Muhammad-Yunus/DialogMachineConsole) |

## Setup

### 1. Set up the DialogMachine host

Follow the current [DialogMachine Console README](https://github.com/Muhammad-Yunus/DialogMachineConsole) for host deployment details. For a local development host, the documented flow is:

1. Install **Node.js 20+**, **PostgreSQL 15+**, and a reachable **RustFS/S3-compatible** storage service. Have a Gemini API key ready.
2. Clone and configure the Console:

   ```powershell
   git clone https://github.com/Muhammad-Yunus/DialogMachineConsole.git
   Set-Location DialogMachineConsole
   Copy-Item .env.example .env
   ```

3. Edit `.env` and configure `GEMINI_API_KEY`, `APP_URL`, PostgreSQL (`DB_*`), RustFS (`RUSTFS_*`), and `CREDENTIAL_ENCRYPTION_KEY`. Use a strong private encryption key.
4. Set `APP_URL` to the host's current LAN IP or a DNS name reachable by the ESP32, such as `http://<YOUR_HOST_LAN_IP>:3000`. Do not use `localhost` as the device's host address; replace the placeholder with your actual host address.
5. Install dependencies, initialize the database schema, and start the host:

   ```powershell
   npm install
   npx drizzle-kit push
   npm run dev
   ```

6. Open the Console, register/sign in, select or configure an agent, and use its **Devices** manager to add/bind the ESP32-S3. Obtain the **device-specific JWT** from the Console's device/firmware workflow. The firmware needs this device token, not a Console user session token.

Ensure the host is reachable from the board over the network and that its firewall allows the configured server port (3000 by default).

### 2. Install PlatformIO and configure the firmware

1. Install **Visual Studio Code** and the **PlatformIO IDE** extension, or install PlatformIO Core (`pio`) on your command line.
2. Open this firmware folder in VS Code. PlatformIO reads `platformio.ini` and installs the declared libraries on the first build.
3. Create a private config from the sanitized template:

   ```powershell
   Copy-Item src/config.example.h src/config.h
   ```

4. Edit `src/config.h` and set these values to your own network and Console device:

   ```cpp
   #define WIFI_SSID       "YOUR_WIFI_SSID"
   #define WIFI_PASSWORD   "YOUR_WIFI_PASSWORD"
   #define DM_BACKEND_URL  "http://<YOUR_HOST_LAN_IP>:3000"
   #define DM_DEVICE_JWT   "PASTE_DEVICE_JWT_FROM_DIALOGMACHINE"
   ```

   Replace `<YOUR_HOST_LAN_IP>` with the host's current LAN IP or DNS name. `DM_BACKEND_URL` is the host origin only: do not append `/api` or a trailing slash. The device JWT is sent in the `Authorization: Bearer ...` header.

> **Credential safety:** `src/config.h` is local and excluded from Git. Keep real Wi-Fi credentials and device JWTs out of commits; commit the sanitized `src/config.example.h` instead. Rotate/revoke a device token if it is exposed.

### 3. Build

From the firmware project directory:

```powershell
pio run -e esp32-s3-devkitc-1
```

The PlatformIO environment is configured for the ESP32-S3 DevKit C1, Arduino, QSPI PSRAM, and a 115200 baud serial monitor.

### 4. Flash and monitor

Connect the ESP32-S3 to USB, then upload:

```powershell
pio run -e esp32-s3-devkitc-1 -t upload
```

If PlatformIO cannot identify the serial port, specify it explicitly (replace `COM5`):

```powershell
pio run -e esp32-s3-devkitc-1 -t upload --upload-port COM5
pio device monitor --port COM5 --baud 115200
```

After upload, open the serial monitor at **115200 baud**. On boot, the board connects to Wi-Fi, initializes audio/display, fetches device configuration, and sends a heartbeat.

For a quick hardware check, press the active-low GPIO2 button to run the local microphone-to-speaker loopback. The serial monitor also accepts `ping` to send a heartbeat and `talk <message>` to send a text turn.

## Network and security notes

- `DM_BACKEND_URL` must be reachable from the ESP32; `localhost` refers to the board itself, not the host computer.
- HTTP is suitable only for a trusted local network. The firmware accepts HTTPS URLs, but its current `WiFiClientSecure` setup disables certificate verification. Do not treat that mode as secure for an untrusted/public network.
- Keep the device JWT private. Create/rotate it through the Console's device-management workflow rather than reusing a user login token.

## Troubleshooting

| Symptom | Check |
| --- | --- |
| Wi-Fi never connects | Verify `WIFI_SSID` and `WIFI_PASSWORD`; confirm the board is in Wi-Fi range. |
| Host requests fail | Set `DM_BACKEND_URL` to the host's LAN-reachable address and check the host/firewall port. |
| Unauthorized device | Provision the matching device-specific JWT from the Console; do not use a user session token. |
| No microphone signal | Check INMP441 power/GND, GPIO4/5/6 wiring, and its L/R channel-select connection. |
| No speaker output | Check PCM5102A power/GND and GPIO15/16/17 I2S wiring. |
| Audio-test button does nothing | Connect the active-low button between GPIO2 and GND. |
| PSRAM is not detected | Confirm the module includes PSRAM and keep the QSPI settings/build flag in `platformio.ini`. |
