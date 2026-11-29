# ESP8266 / ESP32 Sensor Node

Firmware for ESP8266- and ESP32-based sensor nodes that reads I2C climate/air-quality/light sensors plus an optional single-wire **DHT22/AM2302**, and publishes the measurements to **Home Assistant** and **OpenSenseMap**. Wi-Fi, sensor selection, pins, credentials, and intervals are configured at runtime from a built-in web page and stored on the device. The firmware image is board-specific; the deployment configuration is not.

## Features

- Runtime configuration over a local web page; no recompilation to change Wi-Fi, sensors, or integrations.
- Multiple sensors at once: one from each I2C address group, plus an independent BH1750 lux sensor and a DHT22/AM2302.
- Separate **Probe I2C** and **Probe DHT** actions.
- **No sensor is enabled by default**; a fresh device publishes nothing until you select what is wired.
- Per-sensor Home Assistant state publishing and per-sensor OpenSenseMap uploads.
- Captive-portal setup AP named **`Sensor-XXXX`** (last two MAC bytes), static across boots and flashes.
- Live sensor cards, board/mDNS identity, dark/light theme, and LittleFS-backed configuration.
- Automatic migration from the earlier single-sensor config format.

MQTT is **not** part of this firmware; it was replaced by the direct Home Assistant REST integration.

## Supported Boards

|  | PlatformIO env | Board |
|---|---|---|
| <img src="docs/images/d1_mini_v2.webp" width="240" alt="WEMOS D1 mini"> | `d1_mini` | WEMOS D1 mini / generic ESP8266 (ESP-12E) |
| <img src="docs/images/lolin_s2_mini_v2.webp" width="240" alt="WEMOS LOLIN S2 Mini"> | `lolin_s2_mini` | WEMOS LOLIN S2 Mini (ESP32-S2FN4R2) |
| <img src="docs/images/esp32_c6_devkitc_1.webp" width="240" alt="Espressif ESP32-C6-DevKitC-1"> | `esp32c6` | Espressif ESP32-C6-DevKitC-1 (16 MB) |

Board details:

- **D1 mini:** 4 MB flash, DIO, 80 MHz, 115200 upload. I2C defaults D3/D4, DHT GPIO14.
- **S2 Mini:** 4 MB flash, 2 MB PSRAM, 240 MHz, native USB. I2C GPIO33/GPIO35, DHT GPIO14.
- **ESP32-C6-DevKitC-1:** 16 MB flash, 160 MHz RISC-V, native USB Serial/JTAG (`Serial` is the USB CDC). I2C GPIO23/GPIO22, DHT GPIO14; 3 MB app / 12.5 MB LittleFS; needs the pioarduino Arduino core 3.x fork.

The board name comes from `BOARD_NAME` and appears in the page header, e.g. **“Sensor setup, D1 mini”**. Each board has its own PlatformIO environment; add more as described in [Adding a board](#adding-a-board).

The official PlatformIO `espressif32` platform ships Arduino core 2.x, which has no ESP32-C6 target. Both ESP32 environments pin the [pioarduino](https://github.com/pioarduino/platform-espressif32) fork with Arduino core 3.3.13; the ESP8266 environment stays on the official `espressif8266` platform. One shared core avoids PlatformIO's package-name collision between core 2 and core 3 when switching environments.

## Supported Sensors

|  | Sensor | Bus / address | Measures |
|---|---|---|---|
| <img src="docs/images/aht10.webp" width="120" alt="AHT10"> | AHT10 | I2C `0x38` | Temperature, humidity |
| <img src="docs/images/bmp180.webp" width="120" alt="BMP180"> | BMP180 | I2C `0x77` | Temperature, pressure |
| <img src="docs/images/bmp280.webp" width="120" alt="BMP280 sensor"> | BMP280 | I2C `0x76` or `0x77` | Temperature, pressure |
| <img src="docs/images/bme280.webp" width="120" alt="BME280"> | BME280 | I2C `0x76` or `0x77` | Temperature, humidity, pressure |
| <img src="docs/images/ens160.webp" width="120" alt="ENS160 + AHT21"> | ENS160+AHT21 combo | ENS160 `0x52`/`0x53`, AHT21 `0x38` | Temperature, humidity, eCO2, TVOC, AQI |
| <img src="docs/images/bh1750.webp" width="120" alt="BH1750"> | BH1750 | I2C `0x23` or `0x5C` | Illuminance (lux) |
| <img src="docs/images/dht22.webp" width="120" alt="DHT22 / AM2302"> | DHT22 / AM2302 | Single wire, one data GPIO | Temperature, humidity |

### Address groups

I2C sensors are grouped by address overlap:

- **AHT group:** `AHT10` and `ENS160+AHT21` both use `0x38` for the AHT part.
- **Pressure group:** `BMP180`, `BMP280`, and `BME280` can overlap at `0x76`/`0x77`.
- `BH1750` (`0x23`/`0x5C`) and the single-wire DHT22 do not conflict with either group.

Enable at most one sensor per group. The web UI enforces this by unchecking group-mates. Mixing groups is supported, for example `AHT10 + BME280 + BH1750 + DHT22`.

## Supported Integrations

| Integration | Transport | What it receives |
|---|---|---|
| **Home Assistant** | HTTP REST (`POST /api/states/...`) | One entity per sensor quantity; per-sensor name and interval. |
| **OpenSenseMap** | HTTP box API (`POST /boxes/...`) | Per-sensor SenseBox ID, quantity IDs, auth header, interval; one shared server. |
| MQTT | — | Removed. This firmware uses the direct Home Assistant REST path. |

Home Assistant and OpenSenseMap are **plain HTTP** in this firmware; TLS is not implemented. Treat both as LAN services.

## Wiring

- I2C sensors: **3.3 V**, **GND**, **SDA**, **SCL**; fit pull-ups as required by the module.
- SDA/SCL are runtime settings in **Hardware**:
  - D1 mini defaults: **D3 (GPIO0) / D4 (GPIO2)**
  - S2 Mini defaults: **GPIO33 / GPIO35**
  - ESP32-C6 defaults: **GPIO23 / GPIO22**
- BH1750: connect to the same I2C bus. `ADDR` low = `0x23`, high = `0x5C`.
- DHT22/AM2302: **3.3 V**, **GND**, and one data GPIO (default **GPIO14**). Fit a 10 kΩ pull-up from data to 3.3 V for a bare sensor; most breakouts include it.
- All GPIOs are **3.3 V only** and not 5 V tolerant.

## Tutorial: Flash, Monitor, Connect

### 0. Prerequisites

- PlatformIO Core 6.2 or newer; the first build installs the Espressif 8266 platform. Both ESP32 environments download the pioarduino platform and Arduino core 3.x.
- A data-capable USB cable. ESP8266 boards need a USB serial adapter/driver; the S2 Mini and ESP32-C6 use native USB.
- Python 3 and pyserial (PlatformIO ships pyserial; `monitor.sh` uses it).
- Optional: a 2.4 GHz Wi-Fi network; ESP8266 and ESP32 boards are 2.4 GHz only.

The repository root contains `platformio.ini`, `src/`, `web/`, `tools/`, `flash.sh`, and `monitor.sh`. There is no compile-time `.env` configuration.

### 1. Build the firmware

```bash
pio run -e d1_mini        # ESP8266 D1 mini / generic
pio run -e lolin_s2_mini  # ESP32-S2 Mini
pio run -e esp32c6        # ESP32-C6
```

Compilation is the only automated gate. There is no test suite, CI, or linter configuration.

### 2. Flash the board

`flash.sh` **requires an explicit board environment**; without `--env` it prints the supported list and exits with status 2.

```bash
# ESP8266 D1 mini on the detected serial port
./flash.sh --env d1_mini

# ESP32-S2 Mini on native USB
./flash.sh --env lolin_s2_mini

# ESP32-C6 on native USB
./flash.sh --env esp32c6

# Flash without opening the monitor
./flash.sh --env d1_mini --no-monitor

# Compile only
./flash.sh --env lolin_s2_mini --build-only

# Explicit port
./flash.sh --env d1_mini /dev/ttyUSB0
```

The supported-board list is generated from `platformio.ini`:

```text
Supported boards:
  d1_mini        d1_mini        D1 mini
  lolin_s2_mini  lolin_s2_mini  ESP32-S2 Mini
  esp32c6        esp32-c6-devkitc-1 ESP32-C6
```

**S2 Mini and ESP32-C6 upload notes:** they normally appear as `/dev/ttyACM0`. If the first upload cannot connect, hold **BOOT**, tap **RST**, release **BOOT**, then retry; press **RST** after flashing. On the C6, the boot button is GPIO9. `flash.sh` re-detects the port if USB re-enumerates.

### 3. Monitor the serial log

```bash
./monitor.sh                              # auto-detect the port
./monitor.sh /dev/ttyUSB0                 # explicit ESP8266 port
./monitor.sh /dev/ttyACM0                 # explicit S2 Mini / C6 port
./monitor.sh /dev/ttyACM0 --reset         # reset and show the boot log
./monitor.sh --baud 115200                # override baud
```

ESP8266 runs at **9600 baud**. The S2 Mini and ESP32-C6 native USB CDC ignores the baud rate; `monitor.sh` still opens it at 9600. If `--reset` has no effect on native USB, press the board's **RST** button.

Expected boot lines include `Starting up...`, `WiFi connected, IP ...` or `Access point Sensor-XXXX, IP 192.168.4.1`, and `Setup complete!`.

### 4. Connect to the device

**First boot / no saved Wi-Fi:** the device starts an open setup AP named **`Sensor-XXXX`**, where `XXXX` is the last two bytes of the factory MAC in hex (for example `Sensor-ABF0`). The name is static across boots and flashes.

1. Join the `Sensor-XXXX` Wi-Fi network from a phone or computer.
2. Open `http://192.168.4.1`.
3. Enter the network name and password under **Wi-Fi configuration** and save.
4. The device restarts and joins the network. Read the new IP from the serial log, or open `http://<device-name>.local` (mDNS).
5. The page header shows the board type, current IP, and theme switch.

The setup AP is open and the page has no authentication. Use it only on a trusted network; anyone on the same AP/LAN can change the device configuration.

**Already on the LAN:** open the IP printed in the log. `/api/status` includes `ip`, `board`, and `ap_name` for scripts.

### 5. Configure hardware and sensors

1. Open **Hardware**.
2. Enter SDA/SCL, or click **Probe I2C**. The probe tries the configured pins first, then board-specific pairs, and fills the fields with a message **“Pins detected, please save.”**
3. For a DHT22/AM2302, enter its data GPIO or click **Probe DHT**; it tests the configured pin, then exposed GPIOs, and reports **“Data pin detected, please save.”**
4. Click **Save and restart** so the new pins take effect.
5. Under **Sensors**, enable only the sensors you wired. Address-conflicting choices uncheck each other automatically. Save and reload.
6. The status cards show the detected readings. `GET /api/reading` returns the same data as JSON.

A fresh device starts with **no sensors enabled**; this is intentional. BH1750 and DHT22 are included in the sensor list and are not enabled until selected.

### 6. Configure integrations (optional)

**Home Assistant**

1. Create a long-lived access token in HA (*Profile → Security → Long-lived access tokens*).
2. Enable Home Assistant in its card, enter the `http://<ha-host>:8123` URL and token, and save.
3. Set each enabled sensor's entity name and publish interval in the per-sensor subsections.
4. HA creates `sensor.<name>_<quantity>` entities on the first successful push.

**OpenSenseMap**

1. Enter the shared server (default `ingress.opensensemap.org`).
2. For each sensor, enable OpenSenseMap, enter its SenseBox ID, the measurement IDs for the quantities it supports, the optional auth header, and the interval.
3. Save. Uploads succeed only on HTTP 201.

Integrations are disabled while the device is in setup AP mode because they cannot reach the network.

### 7. Verify

- Sensor card values update every few seconds (DHT22 is cached for 2.5 s).
- `/api/status` shows each sensor's `ok` state and last sink result.
- HA entity states update at each sensor's interval.
- OpenSenseMap accepts each mapped measurement with HTTP 201.

## Web Interface

The page is organized top to bottom:

1. **Hardware** — SDA/SCL with **Probe I2C**, and the DHT data pin with **Probe DHT**.
2. **Wi-Fi configuration** — SSID/password; saving restarts.
3. **Sensors** — one switch per supported type, grouped by address conflicts. No defaults.
4. **Sensor status cards** — readings and per-sink state for each enabled sensor.
5. **Home Assistant configuration** — one card with global connection fields and a per-sensor subsection.
6. **OpenSenseMap configuration** — one shared server field and a per-sensor card.

The header shows the board name, IP/setup-AP state, and a dark/light theme toggle. The theme defaults to dark and is stored in the browser.

### Save behavior

| Change | Result |
|---|---|
| Wi-Fi or Hardware pins | Saves SDA/SCL and the DHT data pin, reboots, and auto-reloads the page. |
| Sensor selection | Saves and re-initializes the I2C bus and DHT driver live; no reboot. |
| Home Assistant / OpenSenseMap | Saves and resets the affected timers so it publishes immediately. |

Passwords and the HA token are blank-to-keep: leaving the field empty preserves the stored value. `/api/config` never returns them; it exposes `*_set` booleans only.

### Setup AP lock

When `/api/status` reports `wifi:false`, the Home Assistant and OpenSenseMap fieldsets are disabled and a notice explains why. They unlock automatically when Wi-Fi is connected.

## Screenshots

Captured from a LOLIN S2 Mini with a DHT22; the same page runs on the ESP8266 build.

| Dark theme | Light theme |
|---|---|
| [<img src="docs/images/ui-dark.webp" width="420" alt="Sensor setup page, dark theme">](docs/images/ui-dark.webp) | [<img src="docs/images/ui-light.webp" width="420" alt="Sensor setup page, light theme">](docs/images/ui-light.webp) |

## Runtime Behavior

- Every enabled I2C sensor is sampled once per second.
- The DHT22/AM2302 is read at most every 2.5 s; its last sample is cached.
- Each sensor has independent HA and OpenSenseMap timers. Defaults: **60 s** HA, **300 s** OpenSenseMap; min 5 s, max 86400 s.
- I2C sensor initialization is retried every 30 s. DHT22 has no init acknowledgment; a missing sensor shows “Not available” until a valid read.
- Probe I2C tries configured pins, then board-specific pairs. Probe DHT tests the configured DHT pin, then exposed GPIOs. Neither probe saves automatically.
- HTTP calls use a 10 s timeout and run synchronously; a dead sink can pause the page for up to that long.
- The web server handles one connection at a time. Close extra tabs polling `/api/status` before loading the page.
- No OTA, no deep sleep, no hot-plug beyond the retry behavior.

```mermaid
flowchart LR
  I2C["I2C sensors (AHT/BMP/BME/ENS160/BH1750)"] --> FW["ESP8266 / ESP32 firmware"]
  DHT["DHT22/AM2302"] --> FW
  UI["Web UI"] --> CFG["/config.json (LittleFS)"]
  CFG --> FW
  FW --> HA["Home Assistant REST API"]
  FW --> OSM["OpenSenseMap HTTP API"]
```

## Configuration Storage

The device stores `/config.json` in LittleFS. It is not in this repository and must not be committed.

| Key | Purpose |
|---|---|
| `wifi_ssid`, `wifi_password` | Station network. |
| `sensor_name` | mDNS/device identity generated from the chip ID on first boot; not editable in the UI. |
| `sda_pin`, `scl_pin` | I2C GPIO numbers. |
| `dht_pin` | DHT22/AM2302 data GPIO. |
| `ha_enabled`, `ha_url`, `ha_token` | Global Home Assistant connection. |
| `osem_server` | Shared OpenSenseMap server. |
| `per` | Object keyed by `aht10`, `bmp180`, `bmp280`, `bme280`, `ens160`, `bh1750`, `dht22`. |

Each `per.<type>` block contains:

| Key | Purpose |
|---|---|
| `enabled` | Sensor selected. |
| `ha_name`, `ha_interval_s` | Per-sensor HA entity prefix and cadence. |
| `osem_enabled` | Per-sensor upload switch. |
| `box_id` | SenseBox ID. |
| `temp_id`, `hum_id`, `press_id`, `eco2_id`, `tvoc_id`, `aqi_id`, `lux_id` | SenseBox measurement IDs; unsupported quantities are ignored. |
| `auth`, `osem_interval_s` | Authorization header and cadence. |

`/api/config` returns `ha_token_set`, `wifi_password_set`, and other `*_set` booleans instead of secrets. An older top-level `sensor_type` config is migrated into `per.<type>` on first boot; MQTT keys are dropped.

## Integrations

### Home Assistant

- Global enable, URL, and long-lived token; per-sensor name and interval.
- Posts `POST <ha_url>/api/states/sensor.<name>_<quantity>` with nested attributes.
- Entity IDs are lowercased and sanitized to `[a-z0-9_]` (`-` becomes `_`).
- Quantities: temperature, humidity, pressure, eCO2, TVOC, AQI, illuminance (lux), depending on the sensor.
- **HTTP only** (`WiFiClient`, not `WiFiClientSecure`).
- HTTP 401 means the token was rejected; other codes are logged.

### OpenSenseMap

- Shared server (default `ingress.opensensemap.org`), per-sensor box/quantity IDs, auth header, interval, enable.
- Uploads `POST http://<osem_server>/boxes/<box_id>/<sensor_id>` with `{"value": ...}`.
- Success is **HTTP 201** only; the auth header is sent verbatim when non-empty.
- **HTTP only**, port 80.

### Intervals and failures

Each sink fires on the first loop after boot/save. A failure is retried at the next interval; one sink never blocks the other or the web server.

## HTTP API

No authentication; trusted LAN only.

| Method | Path | Behavior |
|---|---|---|
| `GET` | `/` | Configuration page + live status (polls `/api/status` every 5 s). |
| `GET` | `/chota.min.css` | Gzipped Chota stylesheet, cached 24 h. |
| `GET` | `/api/status` | Board, AP name, Wi-Fi mode/IP/RSSI/uptime, HA state, and `sensors.<type>` readings/sink state. |
| `GET` | `/api/config` | Saved config and pin labels; secrets only as `*_set`. |
| `GET` | `/api/reading` | Flat readings per enabled sensor; `503` if none are valid. |
| `POST` | `/api/probe` | I2C pin/address scan; `{ok, sda, scl, sda_label, scl_label, found[]}`. |
| `POST` | `/api/probe/dht` | DHT data-pin scan; `{ok, pin, pin_label}`. |
| `POST` | `/api/save/wifi` | Save Wi-Fi; `{ok, restart:true}`. |
| `POST` | `/api/save/hardware` | Save SDA/SCL/DHT pins; `{ok, restart:true}`. |
| `POST` | `/api/save/sensors` | Save enabled sensors; live. |
| `POST` | `/api/save/ha` | Save global HA connection; live. |
| `POST` | `/api/save/ha_sensor` | Per-sensor HA name/interval; takes `type`. |
| `POST` | `/api/save/osem_server` | Save shared OSeM server. |
| `POST` | `/api/save/osem` | Per-sensor OSeM block; takes `type`. |

Save endpoints accept `application/x-www-form-urlencoded` and reply `{"ok":true,"restart":true|false}` or an error object.

## Build System and Boards

`platformio.ini` separates shared settings from per-board settings:

- `[env]`: platform, framework, dependencies, asset script, upload/monitor speed.
- Each `[env:<name>]`: `board`, `BOARD_NAME`, and default SDA/SCL/DHT pins.

Current environments:

```ini
[env:d1_mini]
board = d1_mini
build_flags =
    -DBOARD_NAME='"D1 mini"'
    -DBOARD_DEFAULT_SDA=0
    -DBOARD_DEFAULT_SCL=2
    -DBOARD_DEFAULT_DHT_PIN=14

[env:lolin_s2_mini]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.313/platform-espressif32.zip
board = lolin_s2_mini
board_build.partitions = default.csv
lib_ldf_mode = chain
build_flags =
    -DBOARD_NAME='"ESP32-S2 Mini"'
    -DBOARD_DEFAULT_SDA=33
    -DBOARD_DEFAULT_SCL=35
    -DBOARD_DEFAULT_DHT_PIN=14

[env:esp32c6]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.313/platform-espressif32.zip
board = esp32-c6-devkitc-1
board_build.partitions = partitions_16mb.csv
board_upload.flash_size = 16MB
board_upload.maximum_size = 16777216
lib_ldf_mode = chain
build_flags =
    -DBOARD_NAME='"ESP32-C6"'
    -DBOARD_DEFAULT_SDA=23
    -DBOARD_DEFAULT_SCL=22
    -DBOARD_DEFAULT_DHT_PIN=14
    -DARDUINO_USB_CDC_ON_BOOT=1
    -DARDUINO_USB_MODE=1
```

Both ESP32 environments use the pioarduino release URL because the official `espressif32` platform does not provide an Arduino core for the C6, and PlatformIO cannot keep core 2 and core 3 installed under the same package name across environments. They override the base `lib_ldf_mode = chain+` with `chain`: core 3 hides `Network.h` behind `SOC_WIFI_SUPPORTED`, which PlatformIO's preprocessor-aware LDF otherwise drops. `partitions_16mb.csv` covers the full 16 MB flash with a 3 MB application slot and a 12.5 MB LittleFS partition; the firmware has no OTA. Libraries include AHTX0, BME280, BMP085, BMP280, ENS160, DHT, BH1750, Unified Sensor, and ArduinoJson.

### Adding a board

Add an environment with its platform, board, label, and defaults:

```ini
[env:nodemcuv2]
platform = espressif32
board = nodemcuv2
build_flags =
    -DBOARD_NAME='"NodeMCU"'
    -DBOARD_DEFAULT_SDA=21
    -DBOARD_DEFAULT_SCL=22
    -DBOARD_DEFAULT_DHT_PIN=14
```

Then `./flash.sh --env nodemcuv2`. `flash.sh` discovers the new environment automatically. Set a different upload speed, flash mode, or partition table in the environment if required. Pins remain runtime settings; the macros are defaults. New ESP32 environments should reuse the pinned pioarduino `platform` URL and `lib_ldf_mode = chain` from the existing ESP32 envs; adding an official-platform ESP32 env would overwrite the shared Arduino core.

`BOARD_NAME` must be a quoted C string. It is compiled into `/api/status` as `board` and shown in the page header. If omitted, the fallback is `ESP8266`.

## Project Layout

| Path | Purpose |
|---|---|
| `src/main.cpp` | All firmware: config, sensors, probes, sinks, web server, UI, Wi-Fi/AP, ESP8266/ESP32 conditionals. |
| `src/chota_css_gz.h` | Generated gzipped Chota stylesheet. Do not edit. |
| `web/chota.min.css` | Chota 0.9.2 source stylesheet. |
| `tools/embed_web_assets.py` | PlatformIO `pre:` script that gzips the stylesheet into the header. |
| `docs/images/` | README screenshots and board/sensor images. |
| `platformio.ini` | Shared build settings and per-board environments. |
| `partitions_16mb.csv` | ESP32-C6 16 MB flash layout: 3 MB app, 12.5 MB LittleFS. |
| `flash.sh` | Required-board flash wrapper; lists supported environments. |
| `monitor.sh` | pyserial monitor; `--reset` shows the boot log. |
| `include/`, `lib/`, `test/` | Stock PlatformIO stubs; no project code or tests. |
| `AGENTS.md` | Coding-agent conventions and gotchas. |

## Development

### Web assets

- Edit `web/chota.min.css` for framework changes.
- Edit the `<style>` and markup inside `src/main.cpp` for UI changes.
- The pre-script regenerates `src/chota_css_gz.h`; do not hand-edit it.
- Chota traps: `.col-12` is defined after `.col-6` (use plain `.col`); `.nav .brand` and `[type=text]:focus` outrank unqualified selectors; the max-width 480 px rule flips the nav to a column.

### Conventions

- 4 spaces, opening brace next line.
- `camelCase` functions, `snake_case` fields, `SCREAMING_SNAKE` constants.
- `snprintf`/`copyStr` for fixed buffers; never `sprintf`.
- Error handling is `bool` + `Serial.printf`; no exceptions.
- A failing sink must not block the other sink or the web server.
- HA state pushes use `POST((uint8_t*)payload, len)`.

### Adding a sensor

1. Add the type to `S_*`, `SENSOR_TYPES`, and `SENSOR_NAMES`.
2. Add include/object and initialization in `initializeSensors`.
3. Add reading logic in `getSensorReadings`; cache if the sensor has a minimum interval.
4. Update `hasTemperature`/`hasHumidity`/`hasPressure`/`hasAirq`/`hasLux` and `QUANTITIES` if needed.
5. Add probe detection in `handleProbe` (I2C) or `handleProbeDht`-style logic (non-I2C).
6. Add the UI `TYPES` entry, capabilities, OpenSenseMap fields, and conflict group.
7. Update HA/OSeM mappings and this README.

### Testing

`pio run -e d1_mini`, `pio run -e lolin_s2_mini`, and `pio run -e esp32c6` are the only automated checks. Behavior is hardware-in-the-loop: flash, open the page, watch the log.

## Troubleshooting

| Symptom | Check |
|---|---|
| `flash.sh` says **no board selected** | Pass `--env <board>`; run `./flash.sh` for the list. |
| **Port is busy** | A monitor holds the port; stop it, e.g. `pkill -f 'python3 - /dev/ttyUSB0'`. |
| No serial output | Check port/cable. ESP8266 is 9600 baud; S2 USB CDC ignores baud. Use `./monitor.sh`; press **RST** if `--reset` does nothing. |
| S2 Mini upload cannot connect | Hold **BOOT**, tap **RST**, release **BOOT**, retry; press **RST** after flashing. |
| ESP32-C6 upload cannot connect | Hold **BOOT** (GPIO9), tap **RST**, release **BOOT**, retry; press **RST** after flashing. |
| I2C sensor not detected | Check 3.3 V/GND/SDA/SCL, type, pins, and address conflicts. Use **Probe I2C**, save, restart. Retry is automatic every 30 s. |
| BH1750 shows nothing | Check `ADDR` (`0x23` low / `0x5C` high), 3.3 V/GND/SDA/SCL, and the selected sensor. Use **Probe I2C**. |
| DHT22 shows “Not available” | Check 3.3 V/GND, the DHT data pin (default GPIO14), and the 10 kΩ pull-up. Use **Probe DHT**; it needs 2.5 s between reads. |
| ENS160 reports no gas values | Warm-up hides zero/invalid eCO2/TVOC/AQI until usable. |
| Device starts `Sensor-XXXX` AP | Wi-Fi join failed. Join that AP, open `http://192.168.4.1`, save SSID/password, reboot. |
| HA token rejected | Create a new long-lived token; use an `http://` URL reachable from the device. |
| OpenSenseMap fails | Requires HTTP 201; check box ID, IDs, auth header, server. |
| Page load truncates with multiple tabs | The web server is single-connection; close extra tabs. |
| Board label is wrong | Set `BOARD_NAME` in the selected env and reflash. |

## Security and Limitations

- The page/API have **no authentication**; anyone with LAN/AP access can reconfigure the device.
- Wi-Fi credentials, HA token, and OSeM auth are stored in unencrypted flash.
- HA and OSeM traffic is **plain HTTP**; no TLS. Do not expose the device to the internet.
- The setup AP `Sensor-XXXX` is open; use it only on a trusted bench/network.
- One web connection at a time; no OTA; no deep sleep.
- 3.3 V GPIO only. Do not feed 5 V data into I2C or DHT pins.
- Publish only quantities the sensor provides; don't enable two sensors from one address group.
- Rotate the HA token if it is ever shared; `/api/config` never returns it.

## Image Credits

- D1 mini and LOLIN S2 Mini photos: WEMOS product images.
- ESP32-C6-DevKitC-1 photo: Espressif product image.
- Sensor photos: project author.
- UI screenshots: captured from a LOLIN S2 Mini build at the time of writing.

## Related Documentation

- [AGENTS.md](AGENTS.md) — repository conventions, boundaries, and implementation gotchas.
- [Chota documentation](https://jenil.github.io/chota/) — CSS framework used by the page.

## Support

Use the repository issue tracker. Include the board environment (`d1_mini`, `lolin_s2_mini`, `esp32c6`, or your added env), sensor(s), behavior, and relevant serial log lines. Never paste Wi-Fi passwords, HA tokens, or full `/config.json` dumps.
