# Repository Guidelines

## Project Overview

Firmware for a sensor node built on an ESP8266 (ESP-12E), ESP32-S2 (LOLIN S2 Mini), or ESP32-C6 that reads up to two address-grouped I2C sensors, an independent BH1750 lux sensor, and an optional single-wire DHT22/AM2302, then pushes their readings to two independent sinks: OpenSenseMap and Home Assistant's REST API. MQTT was removed by request. One firmware image serves every deployment — all site configuration is runtime state stored on the device, never compiled in. There is no OTA, no deep sleep, and the device is always on.

## Commands

```bash
pio run -e d1_mini            # compile ESP8266 D1 mini (only automated gate)
pio run -e lolin_s2_mini      # compile ESP32-S2 Mini
pio run -e esp32c6            # compile ESP32-C6
./flash.sh --env d1_mini      # required: select the board, flash, then stream serial
./flash.sh --env lolin_s2_mini          # S2 Mini native USB
./flash.sh --env esp32c6                # ESP32-C6 native USB
./flash.sh --env d1_mini /dev/ttyUSB0   # explicit port
./flash.sh --env d1_mini --no-monitor   # flash only (use from scripts or automation)
./flash.sh --env d1_mini --build-only   # compile only
./flash.sh                    # prints the supported boards and exits
./monitor.sh                  # stream the log until Ctrl-C, no flashing
./monitor.sh --reset          # reset the board, then show its boot log
./monitor.sh --baud 115200    # override baud (default 9600)
pio run -e d1_mini -t clean
```

Build environments are per board. `[env]` in `platformio.ini` holds shared options (platform, dependencies, asset script, upload speed); each `[env:<id>]` sets `board`, a quoted `BOARD_NAME` macro, and `BOARD_DEFAULT_SDA` / `BOARD_DEFAULT_SCL` / `BOARD_DEFAULT_DHT_PIN` defaults. `BOARD_NAME` is compiled into `/api/status` and shown in the page header. Add one env block per board, then select it with `flash.sh --env <id>`; the flag is required, and omitting it prints the supported board list.

Current envs: `d1_mini` (ESP8266, 4 MB DIO, I2C D3/D4, DHT GPIO14), `lolin_s2_mini` (ESP32-S2FN4R2, 4 MB flash + 2 MB PSRAM, native USB, I2C GPIO33/35, DHT GPIO14), and `esp32c6` (ESP32-C6-DevKitC-1, 16 MB flash, 160 MHz RISC-V, native USB, I2C GPIO23/22, DHT GPIO14). `lolin_s2_mini` uses `default.csv`; `esp32c6` uses `partitions_16mb.csv` (3 MB app, 12.5 MB LittleFS) and overrides the board's 8 MB upload size to 16 MB. Both ESP32 envs pin pioarduino 55.03.313 (`platform = https://github.com/pioarduino/.../55.03.313/...zip`, Arduino core 3.3.13): the official `espressif32` platform has no C6 Arduino core, and PlatformIO cannot keep core 2 and core 3 under the same package name across envs. Both set `lib_ldf_mode = chain`; the base `[env]` still uses espressif8266 with `chain+`.

Both scripts drive the port through pyserial, because `pio device monitor` refuses to run without a TTY on stdin. `monitor.sh` opens the port exclusively, so only one monitor can run; `flash.sh` refuses a busy port instead of letting esptool fail cryptically. A monitor `exec`s Python, so its process is `python3 - /dev/ttyUSB0 …` — kill it with `pkill -f 'python3 - /dev/ttyUSB0'`, not by script name. `flash.sh`'s `grep -a` must stay: ESP boot noise at 9600 baud is non-UTF8 and plain `grep` discards the whole stream.

## Live Deployment (currently flashed)

| Fact | Value |
|---|---|
| Device | ESP-12E, MAC `24:d7:eb:fb:80:52`, serial `/dev/ttyUSB0` |
| LAN | `192.168.88.0/24`, gateway `192.168.88.1` |
| Address | `http://192.168.88.116` / `http://test-sensor1.local` |
| Sensor | AHT10 on SDA `D3` (GPIO0), SCL `D4` (GPIO2); reads ~23.4 °C / 39 % RH |
| Device name | `test-sensor1` (mDNS hostname; per-sensor HA names default to `<name>-<type>`) |
| Home Assistant | `http://192.168.88.101:8123` |
| HA entities | `sensor.test_sensor1_temperature`, `sensor.test_sensor1_humidity` |
| Sinks enabled | HA only; OpenSenseMap disabled |
| Intervals | per sensor: HA 60 s, OSeM 300 s |
| Provisioning AP | `Sensor-XXXX` (open, last two MAC bytes), page at `http://192.168.4.1` |

Device configuration lives in `/config.json` in LittleFS and is edited at the web page. It is **not** in the repo and has no build-time equivalent.

**Home Assistant access token:** stored only in the device's `/config.json`. It is never returned by `/api/config` (only `ha_token_set: true/false`), so it cannot be recovered from the device — create a new long-lived token in HA (*profile → Security → Long-lived access tokens*) and paste it into the device's page. Do not commit the token, dump `config.json` into the repo, or echo it in logs; rotate it if it ever lands somewhere shared. The token used during development was shared in a chat transcript and should be considered rotated.

## Architecture

Single translation unit `src/main.cpp` (~1450 lines) plus generated `src/chota_css_gz.h`. `web/chota.min.css` is the Chota source; `tools/embed_web_assets.py` (a `pre:` extra script) gzips it into that header on build. `include/`, `lib/`, `test/` are empty PlatformIO stubs.

`FIRMWARE_VERSION` (`src/main.cpp`, currently `1.0.1`) is bumped on every release. The compile-time `__DATE__`/`__TIME__` stamp is the build date. Both are exposed as `version` and `build_date` in `/api/status`, printed on the boot log, and shown in the page footer.

| Area | Responsibility |
|---|---|
| `main.cpp` config section | `struct Config` with `PerSensor per[7]`, `dht_pin`, `loadConfig` (v1 single-sensor migration) / `saveConfig` against LittleFS JSON |
| sensor section | `initializeSensors`, `getSensorReadings(t)`, capability predicates, BH1750 lux, DHT22 single-wire read cache, `handleProbe` I2C pin/address scan |
| sinks | `uploadToOpenSenseMap(t, …)`, `pushToHomeAssistant(t, …)` + global HA probe |
| web section | `INDEX_HTML` (Chota page) in PROGMEM, gzipped Chota at `/chota.min.css`, per-section form parsing, `/api/*` handlers |
| `setup`/`loop` | WiFi/AP boot, 1 s I2C sampling, 2.5 s DHT sampling, per-sensor sink timers, WiFi recovery |

Data contract is `SensorReadings { temperature, humidity, pressure, eco2, tvoc, aqi, lux, valid }` plus the `QUANTITIES` table and `hasTemperature(t)` / `hasHumidity(t)` / `hasPressure(t)` / `hasAirq(t)` / `hasLux(t)` — a sink must never publish a quantity its sensor lacks (`quantityUsable` also hides ENS160 warm-up zeros, DHT read failures, and negative BH1750 reads).

**HTTP API (no auth, LAN trust):**

| Route | Behaviour |
|---|---|
| `GET /` | config page (Chota) + live status (polls `/api/status` every 5 s) |
| `GET /chota.min.css` | gzipped Chota, `Content-Encoding: gzip`, cached 24 h |
| `POST /api/probe` | tries configured I2C pins first, then board-specific GPIO pairs × known addresses, identifies chips by ID register; `{ok, sda, scl, sda_label, scl_label, found[]}`. |
| `POST /api/probe/dht` | tests the configured DHT pin, then exposed GPIOs for a DHT22/AM2302; `{ok, pin, pin_label}`. Skips SDA/SCL. |
| `POST /api/save/<section>` | form-urlencoded: `wifi` (SSID, password, `sensor_name`), `hardware` (SDA/SCL/DHT), `sensors`, `ha`, `ha_sensor`, `osem_server`, `osem`; `ha_sensor` and `osem` take `type`; replies JSON `{ok, restart}` |
| `GET /api/status` | `version`, `build_date`, wifi + global `ha` probe block + `sensors.<type>` blocks: `ok`, usable readings, per-sensor `ha`/`osem` state |
| `GET /api/config` | saved config incl. `per.<type>` blocks and SDA/SCL/DHT pin labels; passwords and `ha_token` only as `*_set` booleans |
| `GET /api/reading` | flat readings keyed by enabled sensor type; `503` when none read valid |

**Sink cadences** are per sensor: `per[t].osem_interval_s` (default 300) and `per[t].ha_interval_s` (60), minimum 5 s. I2C sensors are sampled every 1 s; the DHT22 is read at most every 2.5 s and its last sample is cached. Each sink fires on its first loop pass after boot or save.

**Save semantics:** WiFi and hardware (SDA/SCL/DHT pins) saves reply `{restart:true}` and reboot ~0.5 s later; the page polls `/api/status` and reloads itself when the device answers. Everything else applies live (`{restart:false}`): sensor-set saves re-init the I2C bus and DHT driver, HA saves re-probe, and the affected sink timers reset so they fire right away.

## Conventions

- 4 spaces, opening brace on the next line, `#if` bodies indented. No formatter config — match the file.
- Functions `camelCase`, struct fields `snake_case`, constants `SCREAMING_SNAKE`, topics `<quantity>_config_topic`-style names.
- Every string that goes to a fixed buffer uses `snprintf`/`copyStr`; never `sprintf`.
- Error handling is `bool` + `Serial.printf`; no exceptions. A sink failure must not stop the other sinks or the web server.
- Home Assistant state pushes must use `POST((uint8_t*)payload, len)`: the `String` overload overrides `Content-Type` with `text/plain`.
- Required HA payload shape — attributes must be nested, top-level ones are silently ignored:

```cpp
JsonObject attrs = doc["attributes"].to<JsonObject>();
attrs["unit_of_measurement"] = unit;
attrs["device_class"] = deviceClass;
```

- HA entity IDs allow only `[a-z0-9_]`; a `-` returns `400 Invalid entity ID`, so `sanitizeEntityId` maps it to `_` (`test-sensor1` → `sensor.test_sensor1_*`).
- Web form semantics: a blank password/token field keeps the stored value; enable checkboxes are present-or-absent (`server.hasArg`), never `value="0"`.

## Boundaries

- NEVER add compile-time credentials, or reintroduce `.env`/`load_env.py`/`-D` config flags; config is runtime-only.
- NEVER print `wifi_password` or `ha_token` to serial, logs, or an HTTP response.
- NEVER let a missing config halt the device: a bad sensor or WiFi must leave the web page reachable.
- NEVER publish a quantity the configured sensor does not have (e.g. humidity on BMP280).
- REQUIRE HUMAN CONFIRMATION before changing the `Sensor-XXXX` AP-name format, the default port (80), or removing a sink type — all are relied on by existing deployments. (MQTT removal was explicitly requested and confirmed.)
- Do not hand-edit `.vscode/` (generated, gitignored) or commit `.pio/`.
- NEVER hand-edit `src/chota_css_gz.h` (generated); change `web/chota.min.css` and rebuild.

## Gotchas

- **Platform conditionals:** ESP8266 uses `ESP8266WiFi.h` / `ESP8266WebServer` / `ESP8266mDNS.h`; ESP32 uses `WiFi.h` / `WebServer` / `ESPmDNS.h`. `WebServerType` aliases the right server. `MDNS.update()` exists only on ESP8266; ESP32 runs mDNS in its own task. ESP32 mounts LittleFS with `LittleFS.begin(true)` (format on fail); ESP8266 uses `LittleFS.begin()` without arguments.
- **ESP32 WiFiClient timeout units differ:** ESP8266 `Stream::setTimeout` is milliseconds; ESP32 core 2.x `WiFiClient::setTimeout` is seconds, but core 3.x (both current ESP32 envs) inherits `Stream` and takes milliseconds. Always go through `setClientTimeout()`, which branches on `ESP_ARDUINO_VERSION_MAJOR`.
- **Core 3 needs `lib_ldf_mode = chain`:** core 3's `WiFiGeneric.h` includes `Network.h` only inside `#if SOC_WIFI_SUPPORTED`. With `chain+`, PlatformIO's LDF evaluates the condition without the SDK macro, drops the Network library, and every WiFi source fails with `Network.h: No such file or directory`. The two ESP32 envs override `chain+`; don't remove the override.
- **Pin labels are platform-specific:** ESP8266 accepts/returns `D0`–`D8`; ESP32 uses `GPIO<n>` or bare numbers. `parsePin` strips an optional `GPIO` prefix; the D-label map is ESP8266-only. `BOARD_MAX_GPIO` caps accepted numbers at 16 (ESP8266), 23 (C6), or 46 (other ESP32); C6 has no GPIO above 23 on the headers.
- **S2 Mini hardware and upload:** I2C defaults are GPIO33/35, DHT default GPIO14, 4 MB flash, 2 MB PSRAM, native USB (`/dev/ttyACM*`). The first upload may need hold **BOOT**, tap **RST**, release **BOOT**; `flash.sh` re-detects a re-enumerated port. GPIOs are 3.3 V only.
- **ESP32-C6 hardware and upload:** 16 MB flash, 160 MHz RISC-V, native USB (`/dev/ttyACM*`), I2C defaults GPIO23/22, DHT default GPIO14. The Arduino variant defines `SDA=23`/`SCL=22`. GPIO12/13 are USB Serial/JTAG, GPIO16/17 UART0, GPIO24-30 the in-package flash bus, and GPIO8/9/15 are strapping pins; `PROBE_PINS` excludes the first three groups. Hold **BOOT** (GPIO9), tap **RST**, release for the first upload. Requires PlatformIO Core >= 6.2 and the pioarduino platform; the official platform cannot build Arduino for C6.
- **DHT22/AM2302 is single-wire, not I2C:** its data pin is `Config::dht_pin` (default GPIO14), configured in Hardware. Use the separate `POST /api/probe/dht` / **Probe DHT** action; the I2C probe does not find it. The driver is allocated on pin change, reads at most every 2.5 s, and caches the last sample; a bare AM2302 needs a 10 kΩ pull-up to 3.3 V. `begin()` gives no presence ack, so a missing sensor shows “Not available” rather than an init error.
- **No sensor is enabled by default:** `applyDefaults` sets every `per[].enabled` false. A v1 config migration still enables the migrated sensor; otherwise a fresh device publishes nothing until the user selects one.
- **mDNS needs `MDNS.update()` in `loop()` on ESP8266.** Without it `MDNS.begin()` still returns true and the boot log prints the URL, but the responder never answers queries and `<name>.local` silently fails to resolve.
- **Blocking I/O stalls the page.** `HTTPClient` calls use a 10 s timeout in `loop()`; while a dead sink is being contacted the web server pauses for up to 10 s per request. Keep timeouts short rather than making calls from a second task.
- **No WiFi means AP fallback, not a brick.** A 30 s join failure (boot or later) switches to the `Sensor-XXXX` AP mode with captive DNS. The suffix is the last two MAC bytes, built once in `buildApSsid()`; it is static across boots/flashes and exposed as `ap_name` in `/api/status`. Reconfiguring WiFi from the AP page needs a reboot, which is expected. **The setup AP is not a resting place:** if no station is associated for 5 minutes (`AP_IDLE_REBOOT_MS`), `maintainAccessPoint()` reboots the device so it retries the configured network; a connected client resets that timer, and a disconnect starts a fresh 5-minute window.
- **Sensor retry is throttled to 30 s** (`STATUS_RECHECK_MS`) for I2C sensors, so a wrong type/pin selection can be fixed from the page without flashing. The DHT22 has no init ack and is not retried this way.
- **Diagnose a silent sensor with `aht.getStatus()`**: bit `AHTX0_STATUS_CALIBRATED` (`0x08`) must be set; a real AHT10 reads `0x18` idle.
- **BMP180 uses the Adafruit BMP085 driver** (same chip family); BMP280 has its own Adafruit BMP280 driver — the BME280 driver rejects BMP280's chip ID `0x58`. BH1750 uses `claws/BH1750` and returns `-1` on a failed read. Humidity: AHT10/BME280/ENS160+AHT21/DHT22; pressure: BMP180/BMP280/BME280; eCO2/TVOC/AQI: ENS160 only; lux: BH1750 only.
- **OpenSenseMap succeeds only on HTTP 201**; the auth header is sent verbatim as `Authorization: <value>` and only when non-empty.
- **Changing a per-sensor HA name** changes that sensor's entity IDs; old HA entities linger unless deleted. The device name (`sensor_name`, mDNS hostname) is edited in the Wi-Fi card and saved with **Save and restart**; `sanitizeHostname` folds it to `[a-z0-9-]`. Renaming the device does not rename existing sensors' stored `ha_name`, so their HA entity IDs stay put; only sensors enabled afterwards inherit the new default prefix.
- Runtime config is unencrypted flash; assume anyone with the device or the page can read the WiFi credentials.
- **Chota override traps:** `.col-12` is defined after `.col-6` and wins when both are present (use plain `.col` or `-md`/`-lg` variants); `.nav .brand` and `[type=text]:focus` outrank `.brand` / `input:focus`, and the `max-width:480px` block flips `.nav` to column — page CSS must out-specify all three.
- **Page theme** defaults to dark, persists in `localStorage('theme')`; the head init script must stay before the stylesheet link or the first paint flashes the wrong theme.
- **Setup AP locks integrations:** the page disables the `#ha-lock` / `#osem-lock` fieldsets whenever `/api/status` reports `wifi:false` and shows `#net-lock-note`; keep every HA/OSeM control inside those fieldsets so it inherits the lock.
- **Address-conflict groups:** `{aht10, ens160}` (AHT part at 0x38) and `{bmp180, bmp280, bme280}` (0x76/0x77). BH1750 (0x23/0x5C) and the DHT22 are independent and may coexist. The page unchecks group-mates; hand-edited config can still enable both, and both drivers then fight over one address.
- **Probe behavior:** it tries the currently configured I2C pins first, then scans board-specific pairs. ESP8266 excludes GPIO 6-11 (flash) and 1/3 (serial); S2 Mini starts with GPIO33/35 and scans its 27 exposed GPIOs (not 19/20 USB, 26-32 flash/PSRAM, 0/43/44 boot/UART0); ESP32-C6 starts with GPIO23/22 and scans GPIO 0-11, 14/15, and 18-23 (not 12/13 USB, 16/17 UART0, 24-30 flash). A full scan can block `loop()` for many seconds; the configured-pin fast path is typically ~1 s. BH1750 is identified by an ACK at 0x23 or 0x5C (no ID register). The DHT22 uses the separate `POST /api/probe/dht` action.
- **ENS160 quirks:** the Adafruit fork's getter is `geteCO2()` (lowercase e); eCO2/TVOC read 0 and AQI 0 during warm-up (`quantityUsable` hides them); feed `set_envdata(t, h)` from the combo's AHT21 for compensation.
- **Config v1 migration:** a `config.json` with top-level `sensor_type` is folded into `per[<type>]` on first boot and rewritten immediately; MQTT keys are dropped.
