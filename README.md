# ESP8266 Smart Gate Controller & Environmental Sensor

Fault-tolerant **ESP8266** IoT firmware in **C++** that turns a microcontroller into an RF automatic gate controller and real-time temperature/humidity monitor, integrated with **Google Home** through **SinricPro**.

Built with a strong focus on **24/7 unattended reliability**, diagnosing and mitigating common embedded IoT failure modes such as zombie TCP/WebSocket sockets, heap fragmentation, momentary-switch cloud race conditions, and per-device Google Home timeouts.

---

## Architecture Overview

```text
Google Home / App
        │
        ▼ (Cloud WebSocket)
    SinricPro
        │
        ▼ (Multi-AP Wi-Fi Failover)
   ESP8266 Node
   ├── GPIO4  (D2) ──► RF Transmitter (RCSwitch) ──► Automatic Gate
   ├── GPIO14 (D5) ◄── DHT22 Sensor              ──► Temp & Humidity Telemetry
   └── Reliability Layer
        ├── Two-Tier Cloud Watchdog (Disconnect + Zombie TCP Detection)
        ├── Heap & Fragmentation Watchdog (Free Heap + Max Contiguous Block)
        ├── Wi-Fi Rate-Limited Reconnect & Timeout Watchdog
        ├── Atomic Momentary Switch Callback + Retry Auto-OFF
        ├── Per-Device Switch Heartbeat Sync (15 min)
        └── NTP-Synced Daily Maintenance Reboot (04:00 WET/WEST)
```

---

## Key Reliability & Engineering Highlights

- **Two-Tier Cloud Watchdog (Zombie Socket Detection):**
  - **Tier 1 (Confirmed Disconnect):** Monitors `SinricPro.isConnected()` state transitions; if the SDK auto-reconnect fails for more than `RECONN_TIMEOUT` (2 min), triggers a clean restart.
  - **Tier 2 (Silent Zombie Connection):** Tracks `tempoUltimaCloudOK` *only* on verified end-to-end cloud I/O (`onConnected`, `onPowerState`, or successful `send*Event()`). If no verified cloud activity occurs within `CLOUD_TIMEOUT` (10 min), recovers automatically via safe restart.
- **Atomic Momentary-Switch Race-Condition Fix:**
  - Mutates `state = false` by reference inside `onPowerStatePortao()` before returning to the SinricPro SDK, ensuring the server receives a single atomic `OFF` acknowledgment immediately after firing the RF pulse—eliminating `ON`/`OFF` ordering races—backed by a rate-limit-aware retry auto-OFF fallback.
- **Per-Device Google Home Presence Sync:**
  - Periodically syncs switch state every 15 minutes (`SWITCH_SYNC_INTERVALO`) so Google Home keeps the gate switch online alongside the more chatty temperature sensor.
- **Heap & Fragmentation Protection:**
  - Uses `SINRICPRO_NOSSL` and `WEBSOCKETS_SAVE_RAM`, and checks both `ESP.getFreeHeap()` (`< 6 KB`) and `ESP.getMaxFreeBlockSize()` (`< 4 KB`) every 30 seconds to prevent silent OOM crashes.
- **Multi-AP Wi-Fi Failover & Rate-Limited Reconnection:**
  - Uses `ESP8266WiFiMulti` across primary and backup access points with `WIFI_NONE_SLEEP`, non-blocking reconnect intervals, and a 2-minute Wi-Fi watchdog.
- **Threshold-Based DHT22 Telemetry + Keepalive:**
  - Reads temperature/humidity every 1 minute and publishes only when deltas exceed thresholds (`±0.3 °C` / `±0.7%`) or every 5 minutes as a keepalive.
- **NTP Scheduled Maintenance:**
  - Syncs local time via NTP (`WET0WEST`) and performs a clean daily restart at `04:00 AM` when idle.

---

## Hardware & Pinout

| Component | ESP8266 Pin | GPIO | Purpose |
| :--- | :---: | :---: | :--- |
| RF Transmitter (433 MHz) | `D2` | `GPIO4` | Sends RF pulse to trigger the automatic gate |
| DHT22 Sensor | `D5` | `GPIO14` | Measures ambient temperature and humidity |
| Status LED | `LED_BUILTIN` | Built-in | Visual feedback when RF command is transmitted |

---

## Dependencies

Install the following libraries in the Arduino IDE (or PlatformIO):

- **ESP8266 Arduino Core** (`ESP8266WiFi`, `ESP8266WiFiMulti`)
- **SinricPro** (`SinricPro`, `SinricProSwitch`, `SinricProTemperaturesensor`)
- **rc-switch** (`RCSwitch`)
- **DHT sensor library** (`DHT`)

---

## Setup & Usage

1. Clone the repository:
   ```bash
   git clone https://github.com/Sampaiozao/esp8266_HOME.git
   cd esp8266_HOME/esp8266_HOME
   ```
2. Create your local credentials file from the template:
   ```bash
   cp secrets.example.h secrets.h
   ```
3. Edit `secrets.h` with your Wi-Fi SSIDs/passwords, SinricPro `APP_KEY` / `APP_SECRET` / device IDs, and RF gate parameters (`secrets.h` is excluded by `.gitignore`).
4. Open `esp8266_HOME/esp8266_HOME.ino` in the Arduino IDE, select your ESP8266 board, and flash.
5. Open the Serial Monitor at **`115200` baud** to inspect boot diagnostics, RF triggers, telemetry updates, and periodic `[STATUS]` lines (`uptime`, `heap`, `maxBlock`, `RSSI`, `cloud`).

---

## Security Note

Never commit `secrets.h` or hardcode Wi-Fi passwords, SinricPro keys, or real RF gate codes in public repositories. If credentials were ever exposed, rotate your SinricPro App Key/Secret and Wi-Fi passwords.
