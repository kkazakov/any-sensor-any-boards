#include <Arduino.h>
#if defined(ESP8266)
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include <ESP8266HTTPClient.h>
using WebServerType = ESP8266WebServer;
#elif defined(ESP32)
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
using WebServerType = WebServer;
#else
#error "This firmware supports ESP8266 and ESP32 only"
#endif
#include <DNSServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <Adafruit_AHTX0.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <Adafruit_BMP085.h>
#include <ScioSense_ENS160.h>
#include <DHT.h>
#include <BH1750.h>
#include "chota_css_gz.h"

// Firmware identity. Bump FIRMWARE_VERSION for every release; it is shown in
// the page footer and reported by /api/status. __DATE__/__TIME__ are the
// compile time of this translation unit, i.e. the build stamp.
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "1.0.1"
#endif
#define FIRMWARE_BUILT __DATE__ " " __TIME__

// Per-board identity, set by the PlatformIO environment (see platformio.ini).
#ifndef BOARD_NAME
#define BOARD_NAME "ESP8266"
#endif

// Per-board I2C defaults. Environments may override these.
#ifndef BOARD_DEFAULT_SDA
#if defined(ESP8266)
#define BOARD_DEFAULT_SDA D3
#define BOARD_DEFAULT_SCL D4
#else
#define BOARD_DEFAULT_SDA SDA
#define BOARD_DEFAULT_SCL SCL
#endif
#endif
#ifndef BOARD_DEFAULT_DHT_PIN
#define BOARD_DEFAULT_DHT_PIN 14
#endif

// Highest GPIO number accepted from the web form. ESP32-C6 exposes GPIO0-23.
#ifndef BOARD_MAX_GPIO
#if defined(ESP8266)
#define BOARD_MAX_GPIO 16
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
#define BOARD_MAX_GPIO 23
#else
#define BOARD_MAX_GPIO 46
#endif
#endif

// Runtime configuration, stored as JSON in LittleFS. Nothing is compiled in.
const char CONFIG_PATH[] = "/config.json";

// Supported sensor types. "ens160" is the ENS160 + AHT21 combo; "dht22" is
// the single-wire DHT22/AM2302 (not on the I2C bus and not probed).
enum { S_AHT10 = 0, S_BMP180, S_BMP280, S_BME280, S_ENS160, S_BH1750, S_DHT22, S_COUNT };
const char* const SENSOR_TYPES[S_COUNT] = {"aht10", "bmp180", "bmp280", "bme280", "ens160", "bh1750", "dht22"};
const char* const SENSOR_NAMES[S_COUNT] = {"AHT10", "BMP180", "BMP280", "BME280", "ENS160+AHT21", "BH1750", "DHT22/AM2302"};

int typeIndex(const char* t) {
    for (int i = 0; i < S_COUNT; i++) {
        if (strcmp(t, SENSOR_TYPES[i]) == 0) return i;
    }
    return -1;
}

// Per-sensor sink configuration. HA connection and OSeM server are global.
struct PerSensor {
    bool enabled;
    char ha_name[33];
    uint16_t ha_interval_s;
    bool osem_enabled;
    char box_id[33];
    char temp_id[33];
    char hum_id[33];
    char press_id[33];
    char eco2_id[33];
    char tvoc_id[33];
    char aqi_id[33];
    char lux_id[33];
    char auth[129];
    uint16_t osem_interval_s;
};

struct Config {
    char wifi_ssid[33];
    char wifi_password[65];
    char sensor_name[33];      // device identity (mDNS hostname); sink names default to it
    uint8_t sda_pin;           // GPIO numbers, e.g. D3 = 0
    uint8_t scl_pin;
    uint8_t dht_pin;           // single-wire DHT22/AM2302 data pin
    bool ha_enabled;
    char ha_url[80];           // e.g. http://192.168.88.10:8123
    char ha_token[201];        // long-lived access token, HA profile -> Security
    char osem_server[65];      // shared by every per-sensor OpenSenseMap block
    PerSensor per[S_COUNT];
};

const uint16_t DEFAULT_OSEM_INTERVAL_S = 300;  // 5 min
const uint16_t DEFAULT_HA_INTERVAL_S = 60;
const uint16_t MIN_INTERVAL_S = 5;

Config cfg;

// Quantities in a fixed order; capabilities decide which ones a type reports.
enum { Q_TEMP = 0, Q_HUM, Q_PRESS, Q_ECO2, Q_TVOC, Q_AQI, Q_LUX, Q_COUNT };
struct Quantity {
    const char* key;
    const char* unit;
    const char* device_class;
    int digits;
};
const Quantity QUANTITIES[Q_COUNT] = {
    {"temperature", "°C", "temperature", 2},
    {"humidity", "%", "humidity", 2},
    {"pressure", "hPa", "pressure", 1},
    {"eco2", "ppm", "carbon_dioxide", 0},
    {"tvoc", "ppb", "volatile_organic_compounds_parts", 0},
    {"aqi", "", "aqi", 0},
    {"lux", "lx", "illuminance", 0},
};

bool hasTemperature(int t) { return t != S_BH1750; }
bool hasHumidity(int t) { return t == S_AHT10 || t == S_BME280 || t == S_ENS160 || t == S_DHT22; }
bool hasPressure(int t) { return t == S_BMP180 || t == S_BMP280 || t == S_BME280; }
bool hasAirq(int t)     { return t == S_ENS160; }
bool hasLux(int t)      { return t == S_BH1750; }

// Applicable quantity indices for a type, in QUANTITIES order.
int quantitiesFor(int t, int out[Q_COUNT]) {
    int n = 0;
    if (hasTemperature(t)) out[n++] = Q_TEMP;
    if (hasHumidity(t)) out[n++] = Q_HUM;
    if (hasPressure(t)) out[n++] = Q_PRESS;
    if (hasAirq(t)) { out[n++] = Q_ECO2; out[n++] = Q_TVOC; out[n++] = Q_AQI; }
    if (hasLux(t)) out[n++] = Q_LUX;
    return n;
}

struct SensorReadings {
    float temperature;
    float humidity;
    float pressure;
    float eco2;
    float tvoc;
    float aqi;
    float lux;
    bool valid;
};

float readingValue(const SensorReadings& r, int q) {
    switch (q) {
        case Q_HUM:   return r.humidity;
        case Q_PRESS: return r.pressure;
        case Q_ECO2:  return r.eco2;
        case Q_TVOC:  return r.tvoc;
        case Q_AQI:   return r.aqi;
        case Q_LUX:   return r.lux;
        default:      return r.temperature;
    }
}

// Air-quality registers read 0 while the ENS160 warms up; treat that as absent.
bool quantityUsable(const SensorReadings& r, int q) {
    float v = readingValue(r, q);
    if (isnan(v)) return false;
    if (q == Q_ECO2 || q == Q_TVOC) return v > 0;
    if (q == Q_AQI) return v >= 1 && v <= 5;
    if (q == Q_LUX) return v >= 0;
    return r.valid;
}

const unsigned long READ_INTERVAL_MS = 1000;     // sample the sensors this often
const unsigned long STATUS_RECHECK_MS = 30000;   // retry failed sensor inits
const unsigned long AP_IDLE_REBOOT_MS = 300000;  // setup AP with no client: reboot and retry WiFi
const uint16_t HTTP_TIMEOUT_MS = 10000;
const uint16_t DNS_PORT = 53;
char ap_ssid[16];                       // "Sensor-XXXX" from the factory MAC

Adafruit_AHTX0 aht;
Adafruit_AHTX0 aht21;                  // temperature/humidity half of the combo board
Adafruit_BME280 bme;
Adafruit_BMP280 bmp280(&Wire);
Adafruit_BMP085 bmp180;
ScioSense_ENS160 ens160a(&Wire, ENS160_I2CADDR_0);
ScioSense_ENS160 ens160b(&Wire, ENS160_I2CADDR_1);
ScioSense_ENS160* ens = nullptr;       // whichever address answered
BH1750 lightMeter;
DHT* dht = nullptr;                    // created after the runtime pin is known
uint8_t dht_pin_active = 255;
unsigned long dht_last_read_ms = 0;
SensorReadings dht_last_readings = {NAN, NAN, NAN, NAN, NAN, NAN, NAN, false};
WebServerType server(80);
DNSServer dns;

bool ap_mode = false;
unsigned long ap_last_client_ms = 0;   // last time a station was seen on the setup AP
bool mdns_active = false;              // mDNS responder started and needs polling
bool init_ok[S_COUNT];
SensorReadings last_readings[S_COUNT];
unsigned long last_read_ms = 0;
unsigned long last_retry_ms = 0;
unsigned long osem_last_ms[S_COUNT];
unsigned long ha_last_ms[S_COUNT];
bool osem_ok[S_COUNT];                 // last OpenSenseMap upload result per sensor
unsigned long osem_last_success_ms[S_COUNT];
bool ha_push_ok[S_COUNT];              // last HA state push result per sensor
unsigned long ha_last_success_ms[S_COUNT];
bool ha_probed = false;                // a HA probe has completed since boot
bool ha_ok = false;                    // Home Assistant reachable on last probe
int ha_probe_code = 0;
unsigned long ha_last_probe_ms = 0;
const unsigned long HA_RETRY_MS = 5000;  // re-probe quickly while HA looks down

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

void copyStr(char* dst, size_t dst_size, const char* src) {
    snprintf(dst, dst_size, "%s", src ? src : "");
}

// Lower 24 bits of the factory MAC, used for the default device name.
uint32_t deviceId24() {
#if defined(ESP8266)
    return ESP.getChipId();
#else
    return (uint32_t)(ESP.getEfuseMac() & 0xFFFFFFULL);
#endif
}

// Last two MAC bytes, used for the fixed per-device setup AP name.
uint16_t deviceMac16() {
#if defined(ESP8266)
    return (uint16_t)(ESP.getChipId() & 0xFFFF);
#else
    return (uint16_t)(ESP.getEfuseMac() & 0xFFFF);
#endif
}

void applyDefaults(Config& c) {
    memset(&c, 0, sizeof(c));
    snprintf(c.sensor_name, sizeof(c.sensor_name), "sensor-%06X", (unsigned)deviceId24());
    c.sda_pin = BOARD_DEFAULT_SDA;
    c.scl_pin = BOARD_DEFAULT_SCL;
    c.dht_pin = BOARD_DEFAULT_DHT_PIN;
    c.ha_enabled = false;
    snprintf(c.osem_server, sizeof(c.osem_server), "ingress.opensensemap.org");
    for (int i = 0; i < S_COUNT; i++) {
        PerSensor& p = c.per[i];
        p.enabled = false;  // no sensor is enabled on a fresh device
        snprintf(p.ha_name, sizeof(p.ha_name), "%.25s-%s", c.sensor_name, SENSOR_TYPES[i]);
        p.ha_interval_s = DEFAULT_HA_INTERVAL_S;
        p.osem_enabled = false;
        p.osem_interval_s = DEFAULT_OSEM_INTERVAL_S;
    }
}

void loadPerSensor(PerSensor& p, JsonObjectConst o) {
    p.enabled = o["enabled"] | p.enabled;
    copyStr(p.ha_name, sizeof(p.ha_name), o["ha_name"] | p.ha_name);
    p.ha_interval_s = o["ha_interval_s"] | p.ha_interval_s;
    p.osem_enabled = o["osem_enabled"] | p.osem_enabled;
    copyStr(p.box_id, sizeof(p.box_id), o["box_id"] | "");
    copyStr(p.temp_id, sizeof(p.temp_id), o["temp_id"] | "");
    copyStr(p.hum_id, sizeof(p.hum_id), o["hum_id"] | "");
    copyStr(p.press_id, sizeof(p.press_id), o["press_id"] | "");
    copyStr(p.eco2_id, sizeof(p.eco2_id), o["eco2_id"] | "");
    copyStr(p.tvoc_id, sizeof(p.tvoc_id), o["tvoc_id"] | "");
    copyStr(p.aqi_id, sizeof(p.aqi_id), o["aqi_id"] | "");
    copyStr(p.lux_id, sizeof(p.lux_id), o["lux_id"] | "");
    copyStr(p.auth, sizeof(p.auth), o["auth"] | "");
    p.osem_interval_s = o["osem_interval_s"] | p.osem_interval_s;
}

bool saveConfig();  // loadConfig persists a v1 migration immediately

bool loadConfig() {
    applyDefaults(cfg);
    File f = LittleFS.open(CONFIG_PATH, "r");
    if (!f) {
        Serial.println("No config found, using defaults");
        return false;
    }
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        Serial.print("Config parse error: ");
        Serial.println(err.c_str());
        return false;
    }
    copyStr(cfg.wifi_ssid, sizeof(cfg.wifi_ssid), doc["wifi_ssid"] | "");
    copyStr(cfg.wifi_password, sizeof(cfg.wifi_password), doc["wifi_password"] | "");
    copyStr(cfg.sensor_name, sizeof(cfg.sensor_name), doc["sensor_name"] | "");
    cfg.sda_pin = doc["sda_pin"] | BOARD_DEFAULT_SDA;
    cfg.scl_pin = doc["scl_pin"] | BOARD_DEFAULT_SCL;
    cfg.dht_pin = doc["dht_pin"] | BOARD_DEFAULT_DHT_PIN;
    cfg.ha_enabled = doc["ha_enabled"] | false;
    copyStr(cfg.ha_url, sizeof(cfg.ha_url), doc["ha_url"] | "");
    copyStr(cfg.ha_token, sizeof(cfg.ha_token), doc["ha_token"] | "");
    copyStr(cfg.osem_server, sizeof(cfg.osem_server), doc["osem_server"] | "ingress.opensensemap.org");
    if (!cfg.osem_server[0]) snprintf(cfg.osem_server, sizeof(cfg.osem_server), "ingress.opensensemap.org");

    bool migrated = false;
    if (doc["per"].is<JsonObjectConst>()) {
        for (int i = 0; i < S_COUNT; i++) {
            JsonObjectConst o = doc["per"][SENSOR_TYPES[i]];
            if (!o.isNull()) loadPerSensor(cfg.per[i], o);
        }
    } else if (doc["sensor_type"].is<const char*>()) {
        // v1 single-sensor config: fold it into the matching per-sensor block.
        int t = typeIndex(doc["sensor_type"] | "aht10");
        if (t >= 0) {
            PerSensor& p = cfg.per[t];
            p.enabled = true;
            copyStr(p.ha_name, sizeof(p.ha_name), doc["ha_name"] | "");
            if (!p.ha_name[0]) copyStr(p.ha_name, sizeof(p.ha_name), cfg.sensor_name);
            p.ha_interval_s = doc["ha_interval_s"] | DEFAULT_HA_INTERVAL_S;
            p.osem_enabled = doc["osm_enabled"] | false;
            copyStr(p.box_id, sizeof(p.box_id), doc["sensebox_id"] | "");
            copyStr(p.temp_id, sizeof(p.temp_id), doc["temp_sensor_id"] | "");
            copyStr(p.hum_id, sizeof(p.hum_id), doc["hum_sensor_id"] | "");
            copyStr(p.press_id, sizeof(p.press_id), doc["press_sensor_id"] | "");
            copyStr(p.auth, sizeof(p.auth), doc["auth_header"] | "");
            p.osem_interval_s = doc["osem_interval_s"] | DEFAULT_OSEM_INTERVAL_S;
            migrated = true;
        }
    }
    if (migrated) {
        Serial.println("Migrated v1 config to per-sensor layout");
        saveConfig();
    }
    return true;
}

bool saveConfig() {
    JsonDocument doc;
    doc["wifi_ssid"] = cfg.wifi_ssid;
    doc["wifi_password"] = cfg.wifi_password;
    doc["sensor_name"] = cfg.sensor_name;
    doc["sda_pin"] = cfg.sda_pin;
    doc["scl_pin"] = cfg.scl_pin;
    doc["dht_pin"] = cfg.dht_pin;
    doc["ha_enabled"] = cfg.ha_enabled;
    doc["ha_url"] = cfg.ha_url;
    doc["ha_token"] = cfg.ha_token;
    doc["osem_server"] = cfg.osem_server;
    JsonObject per = doc["per"].to<JsonObject>();
    for (int i = 0; i < S_COUNT; i++) {
        const PerSensor& p = cfg.per[i];
        JsonObject o = per[SENSOR_TYPES[i]].to<JsonObject>();
        o["enabled"] = p.enabled;
        o["ha_name"] = p.ha_name;
        o["ha_interval_s"] = p.ha_interval_s;
        o["osem_enabled"] = p.osem_enabled;
        o["box_id"] = p.box_id;
        o["temp_id"] = p.temp_id;
        o["hum_id"] = p.hum_id;
        o["press_id"] = p.press_id;
        o["eco2_id"] = p.eco2_id;
        o["tvoc_id"] = p.tvoc_id;
        o["aqi_id"] = p.aqi_id;
        o["lux_id"] = p.lux_id;
        o["auth"] = p.auth;
        o["osem_interval_s"] = p.osem_interval_s;
    }
    File f = LittleFS.open(CONFIG_PATH, "w");
    if (!f) {
        Serial.println("Failed to open config for writing");
        return false;
    }
    serializeJson(doc, f);
    f.close();
    Serial.println("Config saved");
    return true;
}

// ---------------------------------------------------------------------------
// Sensors
// ---------------------------------------------------------------------------

bool initializeSensors() {
    Wire.begin(cfg.sda_pin, cfg.scl_pin);
    Wire.setClock(100000);
    if (!cfg.per[S_DHT22].enabled && dht) {
        delete dht;
        dht = nullptr;
        dht_pin_active = 255;
    }
    bool all_ok = true;
    for (int i = 0; i < S_COUNT; i++) {
        init_ok[i] = false;
        if (!cfg.per[i].enabled) continue;
        switch (i) {
            case S_AHT10:
                init_ok[i] = aht.begin(&Wire);
                break;
            case S_BMP180:
                init_ok[i] = bmp180.begin(BMP085_ULTRAHIGHRES, &Wire);
                break;
            case S_BMP280:
                init_ok[i] = bmp280.begin(0x76) || bmp280.begin(0x77);
                if (init_ok[i]) {
                    bmp280.setSampling(Adafruit_BMP280::MODE_NORMAL,
                                       Adafruit_BMP280::SAMPLING_X2,
                                       Adafruit_BMP280::SAMPLING_X16,
                                       Adafruit_BMP280::FILTER_OFF,
                                       Adafruit_BMP280::STANDBY_MS_500);
                }
                break;
            case S_BME280:
                init_ok[i] = bme.begin(0x76) || bme.begin(0x77);
                break;
            case S_ENS160:
                ens = nullptr;
                if (aht21.begin(&Wire)) {
                    if (ens160a.begin()) ens = &ens160a;
                    else if (ens160b.begin()) ens = &ens160b;
                    if (ens) {
                        ens->setMode(ENS160_OPMODE_STD);
                        init_ok[i] = true;
                    }
                }
                break;
            case S_BH1750:
                init_ok[i] = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE, 0x23, &Wire) ||
                             lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE, 0x5C, &Wire);
                break;
            case S_DHT22:
                if (dht && dht_pin_active != cfg.dht_pin) {
                    delete dht;
                    dht = nullptr;
                }
                if (!dht) {
                    dht = new DHT(cfg.dht_pin, DHT22);
                    dht_pin_active = cfg.dht_pin;
                }
                if (dht) {
                    dht->begin();
                    dht_last_read_ms = 0;
                    dht_last_readings = {NAN, NAN, NAN, NAN, NAN, NAN, NAN, false};
                    init_ok[i] = true;
                }
                break;
        }
        if (init_ok[i] && i == S_DHT22) Serial.printf("%s initialized on GPIO%d\n", SENSOR_NAMES[i], cfg.dht_pin);
        else if (init_ok[i]) Serial.printf("%s initialized on SDA=%d SCL=%d\n", SENSOR_NAMES[i], cfg.sda_pin, cfg.scl_pin);
        else Serial.printf("Could not find %s, check wiring\n", SENSOR_NAMES[i]);
        all_ok = all_ok && init_ok[i];
    }
    return all_ok;
}

SensorReadings getSensorReadings(int t) {
    SensorReadings r = {NAN, NAN, NAN, NAN, NAN, NAN, NAN, false};
    switch (t) {
        case S_AHT10: {
            sensors_event_t hum, temp;
            if (aht.getEvent(&hum, &temp)) {
                r.temperature = temp.temperature;
                r.humidity = hum.relative_humidity;
                r.valid = !isnan(r.temperature) && !isnan(r.humidity);
            }
            break;
        }
        case S_BMP180:
            r.temperature = bmp180.readTemperature();
            r.pressure = bmp180.readPressure() / 100.0F;  // Pa -> hPa
            r.valid = !isnan(r.temperature) && !isnan(r.pressure);
            break;
        case S_BMP280:
            r.temperature = bmp280.readTemperature();
            r.pressure = bmp280.readPressure() / 100.0F;
            r.valid = !isnan(r.temperature) && !isnan(r.pressure);
            break;
        case S_BME280:
            r.temperature = bme.readTemperature();
            r.humidity = bme.readHumidity();
            r.pressure = bme.readPressure() / 100.0F;
            r.valid = !isnan(r.temperature) && !isnan(r.humidity) && !isnan(r.pressure);
            break;
        case S_ENS160: {
            sensors_event_t hum, temp;
            if (aht21.getEvent(&hum, &temp)) {
                r.temperature = temp.temperature;
                r.humidity = hum.relative_humidity;
                r.valid = !isnan(r.temperature) && !isnan(r.humidity);
            }
            if (ens) {
                if (r.valid) ens->set_envdata(r.temperature, r.humidity);  // compensate the gas readings
                ens->measure(true);
                r.eco2 = ens->geteCO2();
                r.tvoc = ens->getTVOC();
                r.aqi = ens->getAQI();
            }
            break;
        }
        case S_BH1750:
            r.lux = lightMeter.readLightLevel();
            r.valid = r.lux >= 0;
            break;
        case S_DHT22: {
            if (!dht) break;
            // DHT22 needs >= 2 s between reads; cache and reuse the last sample.
            unsigned long now = millis();
            if (dht_last_read_ms == 0 || now - dht_last_read_ms >= 2500) {
                dht_last_read_ms = now ? now : 1;
                float h = dht->readHumidity();
                float t = dht->readTemperature();
                dht_last_readings = {t, h, NAN, NAN, NAN, NAN, NAN, false};
                dht_last_readings.valid = !isnan(t) && !isnan(h);
            }
            r = dht_last_readings;
            break;
        }
    }
    return r;
}

// ---------------------------------------------------------------------------
// I2C pin probe: cycle GPIO pairs and known addresses, identify by chip ID.
// ---------------------------------------------------------------------------

#if defined(CONFIG_IDF_TARGET_ESP32C6)
// ESP32-C6: header GPIOs. 12/13 are USB Serial/JTAG, 16/17 UART0, and 24-30
// are the in-package flash bus, so none of those are probed.
const uint8_t PROBE_PINS[] = {
    BOARD_DEFAULT_SDA, BOARD_DEFAULT_SCL,
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14, 15, 18, 19, 20, 21, 22, 23
};
#elif defined(ESP32)
// S2 Mini: hardware I2C first, then every GPIO broken out on its headers.
// GPIO 0 (BOOT), 19/20 (USB), 26-32 (flash/PSRAM), 43/44 (UART0) are not usable.
const uint8_t PROBE_PINS[] = {
    BOARD_DEFAULT_SDA, BOARD_DEFAULT_SCL,
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21,
    34, 36, 37, 38, 39, 40
};
#else
const uint8_t PROBE_PINS[] = {0, 2, 4, 5, 12, 13, 14, 15, 16};  // 6-11 flash, 1/3 serial
#endif
const size_t PROBE_PIN_COUNT = sizeof(PROBE_PINS) / sizeof(PROBE_PINS[0]);

String pinLabel(uint8_t pin);  // defined with the web handlers below

bool i2cAck(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
}

uint8_t i2cReadReg(uint8_t addr, uint8_t reg) {
    Wire.beginTransmission(addr);
    Wire.write(reg);
    if (Wire.endTransmission(false) != 0) return 0;
    Wire.requestFrom((int)addr, 1);
    return Wire.available() ? Wire.read() : 0;
}

// Scans one SDA/SCL pair. Returns true when at least one known sensor answers.
bool scanBus(uint8_t sda, uint8_t scl, bool found[S_COUNT]) {
    for (int i = 0; i < S_COUNT; i++) found[i] = false;
#if defined(ESP32)
    Wire.end();
#endif
    Wire.begin(sda, scl);
    Wire.setClock(100000);

    bool any = false;
    bool gas = i2cAck(ENS160_I2CADDR_0) || i2cAck(ENS160_I2CADDR_1);
    if (i2cAck(0x38)) {
        // 0x38 is the AHT part: alone AHT10, next to an ENS160 the combo's AHT21.
        found[gas ? S_ENS160 : S_AHT10] = true;
        any = true;
    }
    if (gas) { found[S_ENS160] = true; any = true; }
    const uint8_t pressAddr[2] = {0x76, 0x77};
    for (int k = 0; k < 2; k++) {
        if (!i2cAck(pressAddr[k])) continue;
        uint8_t id = i2cReadReg(pressAddr[k], 0xD0);
        if (id == 0x55) found[S_BMP180] = true;
        else if (id == 0x58) found[S_BMP280] = true;
        else if (id == 0x60) found[S_BME280] = true;
        else continue;
        any = true;
    }
    // BH1750 has no chip-ID register; acknowledge at either address selection.
    if (i2cAck(0x23) || i2cAck(0x5C)) {
        found[S_BH1750] = true;
        any = true;
    }
    return any;
}

void sendProbeResult(uint8_t sda, uint8_t scl, const bool found[S_COUNT]) {
    Wire.begin(cfg.sda_pin, cfg.scl_pin);
    initializeSensors();
    JsonDocument doc;
    doc["ok"] = true;
    doc["sda"] = sda;
    doc["scl"] = scl;
    doc["sda_label"] = pinLabel(sda);
    doc["scl_label"] = pinLabel(scl);
    JsonArray arr = doc["found"].to<JsonArray>();
    for (int i = 0; i < S_COUNT; i++) {
        if (found[i]) arr.add(SENSOR_TYPES[i]);
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
    Serial.printf("Probe found sensors on SDA=%d SCL=%d\n", sda, scl);
}

// Try the configured pins first, then every ordered pair on the board.
void handleProbe() {
    bool found[S_COUNT];
    if (scanBus(cfg.sda_pin, cfg.scl_pin, found)) {
        sendProbeResult(cfg.sda_pin, cfg.scl_pin, found);
        return;
    }
    for (size_t a = 0; a < PROBE_PIN_COUNT; a++) {
        for (size_t b = 0; b < PROBE_PIN_COUNT; b++) {
            if (a == b) continue;
            uint8_t sda = PROBE_PINS[a], scl = PROBE_PINS[b];
            if (sda == cfg.sda_pin && scl == cfg.scl_pin) continue;  // already tried
            if (scanBus(sda, scl, found)) {
                sendProbeResult(sda, scl, found);
                return;
            }
        }
    }
    Wire.begin(cfg.sda_pin, cfg.scl_pin);
    initializeSensors();
    server.send(200, "application/json", "{\"ok\":false,\"error\":\"no I2C sensors found on any pin pair\"}");
}

// Tests one GPIO for a DHT22/AM2302 response.
bool dhtAnswersOn(uint8_t pin) {
    DHT candidate(pin, DHT22);
    candidate.begin();
    float h = candidate.readHumidity();
    float t = candidate.readTemperature();
    return !isnan(h) && !isnan(t) && h >= 0 && h <= 100 && t >= -40 && t <= 80;
}

void sendDhtProbeResult(uint8_t pin) {
    JsonDocument doc;
    doc["ok"] = true;
    doc["pin"] = pin;
    doc["pin_label"] = pinLabel(pin);
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
    Serial.printf("DHT probe found a sensor on GPIO%d\n", pin);
}

// Separate from the I2C probe: tests the configured DHT pin, then exposed GPIOs.
void handleProbeDht() {
    if (cfg.per[S_DHT22].enabled && dht_last_readings.valid && dht_pin_active == cfg.dht_pin) {
        sendDhtProbeResult(cfg.dht_pin);
        return;
    }
    if (cfg.dht_pin != cfg.sda_pin && cfg.dht_pin != cfg.scl_pin && dhtAnswersOn(cfg.dht_pin)) {
        sendDhtProbeResult(cfg.dht_pin);
        return;
    }
    for (size_t i = 0; i < PROBE_PIN_COUNT; i++) {
        uint8_t pin = PROBE_PINS[i];
        if (pin == cfg.dht_pin || pin == cfg.sda_pin || pin == cfg.scl_pin) continue;
        if (dhtAnswersOn(pin)) {
            sendDhtProbeResult(pin);
            return;
        }
    }
    server.send(200, "application/json",
                "{\"ok\":false,\"error\":\"no DHT22/AM2302 found on any exposed pin\"}");
}

// ---------------------------------------------------------------------------
// OpenSenseMap (one configuration per sensor, shared server)
// ---------------------------------------------------------------------------

bool osemConfigured(int t) {
    const PerSensor& p = cfg.per[t];
    return p.enabled && p.osem_enabled && cfg.osem_server[0] && p.box_id[0];
}

const char* osemId(const PerSensor& p, int q) {
    switch (q) {
        case Q_HUM:   return p.hum_id;
        case Q_PRESS: return p.press_id;
        case Q_ECO2:  return p.eco2_id;
        case Q_TVOC:  return p.tvoc_id;
        case Q_AQI:   return p.aqi_id;
        case Q_LUX:   return p.lux_id;
        default:      return p.temp_id;
    }
}

// ESP8266 Stream timeouts are milliseconds. ESP32 core 2.x WiFiClient takes
// seconds, but core 3.x (needed for ESP32-C6) inherits Stream's milliseconds.
void setClientTimeout(WiFiClient& client) {
#if defined(ESP32)
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    client.setTimeout(HTTP_TIMEOUT_MS);
#else
    client.setTimeout(HTTP_TIMEOUT_MS / 1000);
#endif
#else
    client.setTimeout(HTTP_TIMEOUT_MS);
#endif
}

// POSTs one measurement. Success only on HTTP 201.
bool postToOpenSenseMap(int t, float value, int digits, const char* sensorId) {
    if (!sensorId || !sensorId[0]) return true;  // not mapped, nothing to do

    char num[12];
    char payload[24];
    dtostrf(value, 1, digits, num);
    snprintf(payload, sizeof(payload), "{\"value\":%s}", num);

    WiFiClient client;
    HTTPClient http;
    char url[160];
    snprintf(url, sizeof(url), "http://%s/boxes/%s/%s", cfg.osem_server, cfg.per[t].box_id, sensorId);
    setClientTimeout(client);
    http.begin(client, url);
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.addHeader("Content-Type", "application/json");
    if (cfg.per[t].auth[0]) {
        http.addHeader("Authorization", cfg.per[t].auth);
    }
    int code = http.POST(payload);
    http.end();
    if (code != 201) {
        Serial.printf("OpenSenseMap POST %s failed: HTTP %d\n", sensorId, code);
        return false;
    }
    return true;
}

bool uploadToOpenSenseMap(int t, const SensorReadings& r) {
    int qs[Q_COUNT];
    int n = quantitiesFor(t, qs);
    bool ok = true;
    for (int k = 0; k < n; k++) {
        if (!quantityUsable(r, qs[k])) continue;
        ok = postToOpenSenseMap(t, readingValue(r, qs[k]), QUANTITIES[qs[k]].digits, osemId(cfg.per[t], qs[k])) && ok;
    }
    osem_ok[t] = ok;
    if (ok) osem_last_success_ms[t] = millis();
    return ok;
}

// ---------------------------------------------------------------------------
// Home Assistant (global connection, one name/cadence per sensor)
// ---------------------------------------------------------------------------

bool haConfigured() {
    return cfg.ha_enabled && cfg.ha_url[0] && cfg.ha_token[0];
}

// Home Assistant entity IDs allow only [a-z0-9_]; fold the sensor name to that.
void sanitizeEntityId(const char* src, char* dst, size_t dst_size) {
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < dst_size; i++) {
        char c = src[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c == '-') c = '_';  // HA rejects '-' in /api/states/ ids
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_') {
            // no leading char, no doubled separator
            if (o == 0 && !isalnum(c)) continue;
            if (!isalnum(c) && !isalnum(dst[o - 1])) continue;
            dst[o++] = c;
        }
    }
    while (o > 0 && !isalnum(dst[o - 1])) o--;  // no trailing separator
    dst[o] = '\0';
}

// mDNS hostnames allow [a-z0-9-]; fold anything else to '-' and drop doubled
// or edge separators, so "Test Sensor 1" becomes "test-sensor-1".
void sanitizeHostname(const char* src, char* dst, size_t dst_size) {
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 1 < dst_size; i++) {
        char c = src[i];
        if (c >= 'A' && c <= 'Z') c += 32;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) c = '-';
        if (c == '-' && (o == 0 || dst[o - 1] == '-')) continue;
        dst[o++] = c;
    }
    while (o > 0 && dst[o - 1] == '-') o--;
    dst[o] = '\0';
}

// POSTs one state. HA creates the entity on first sight; no YAML anywhere.
bool pushStateToHomeAssistant(int t, int q, float value) {
    const Quantity& quant = QUANTITIES[q];
    char num[12];
    char entity[56];     // "sensor." + 40 + "_" + 10
    char name[80];
    char url[160];       // ha_url (80) + "/api/states/" + entity (56)
    char payload[256];
    char safe_name[40];
    dtostrf(value, 1, quant.digits, num);
    sanitizeEntityId(cfg.per[t].ha_name, safe_name, sizeof(safe_name));
    snprintf(entity, sizeof(entity), "sensor.%s_%s", safe_name, quant.key);
    snprintf(url, sizeof(url), "%s/api/states/%s", cfg.ha_url, entity);
    snprintf(name, sizeof(name), "%s %s", cfg.per[t].ha_name, quant.key);

    JsonDocument doc;
    doc["state"] = num;
    JsonObject attrs = doc["attributes"].to<JsonObject>();
    attrs["unit_of_measurement"] = quant.unit;
    attrs["device_class"] = quant.device_class;
    attrs["friendly_name"] = name;
    serializeJson(doc, payload, sizeof(payload));

    WiFiClient client;
    HTTPClient http;
    setClientTimeout(client);
    if (!http.begin(client, url)) return false;
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", String("Bearer ") + cfg.ha_token);
    int code = http.POST((uint8_t*)payload, strlen(payload));
    http.end();
    return code == 200 || code == 201;
}

bool pushToHomeAssistant(int t, const SensorReadings& r) {
    int qs[Q_COUNT];
    int n = quantitiesFor(t, qs);
    bool ok = true;
    for (int k = 0; k < n; k++) {
        if (!quantityUsable(r, qs[k])) continue;
        ok = pushStateToHomeAssistant(t, qs[k], readingValue(r, qs[k])) && ok;
    }
    ha_push_ok[t] = ok;
    if (ok) ha_last_success_ms[t] = millis();
    return ok;
}

// GET <ha_url>/api/ with the token: 200 = URL and token both good,
// 401 = token rejected, anything else = HA not reachable there.
bool probeHomeAssistant() {
    if (!haConfigured()) return false;
    char url[96];
    snprintf(url, sizeof(url), "%s/api/", cfg.ha_url);
    WiFiClient client;
    HTTPClient http;
    setClientTimeout(client);
    int code = 0;
    if (http.begin(client, url)) {
        http.setTimeout(HTTP_TIMEOUT_MS);
        http.addHeader("Authorization", String("Bearer ") + cfg.ha_token);
        code = http.GET();
        http.end();
    }
    ha_probe_code = code;
    ha_probed = true;
    ha_ok = (code == 200);
    if (!ha_ok) Serial.printf("Home Assistant probe failed: HTTP %d\n", code);
    return ha_ok;
}

// Configuration page, styled with Chota (served gzipped from /chota.min.css).
// Loads values from /api/config, polls /api/status, saves per section.
const char INDEX_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en" data-theme="dark">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Sensor setup</title>
<script>
(function () {
  var t = 'dark';
  try { if (localStorage.getItem('theme') === 'light') t = 'light'; } catch (e) {}
  document.documentElement.setAttribute('data-theme', t);
})();
</script>
<link rel="stylesheet" href="/chota.min.css">
<style>
:root {
  --grid-maxWidth: 82rem;
  --bg: #0b0e13; --surface: #141920; --surface-2: #0f141b;
  --border: #232b36; --border-soft: #1b222c;
  --text: #e8edf2; --muted: #93a1b0;
  --accent: #2fbe7f; --accent-hi: #3ecf8e;
  --ok: #4cc38a; --bad: #ff6369; --idle: #8b98a5;
  --ok-bg: rgba(76,195,138,.12); --bad-bg: rgba(255,99,105,.12); --idle-bg: rgba(139,152,165,.12);
  --ring: rgba(47,190,127,.25); --hover: rgba(255,255,255,.05);
  --nav-bg: rgba(11,14,19,.85); --shadow: 0 1px 2px rgba(0,0,0,.4);
  color-scheme: dark;
}
:root[data-theme="light"] {
  --bg: #f4f6f8; --surface: #ffffff; --surface-2: #f7f9fa;
  --border: #dfe5ea; --border-soft: #e8edf1;
  --text: #1c2430; --muted: #5c6b7a;
  --accent: #177e52; --accent-hi: #1a9160;
  --ok: #1a7f37; --bad: #cf222e; --idle: #6e7b8a;
  --ok-bg: rgba(26,127,55,.1); --bad-bg: rgba(207,34,46,.08); --idle-bg: rgba(110,123,138,.1);
  --ring: rgba(23,126,82,.18); --hover: rgba(0,0,0,.04);
  --nav-bg: rgba(244,246,248,.85); --shadow: 0 1px 3px rgba(16,24,40,.08);
  color-scheme: light;
}
:root {
  --bg-color: var(--bg); --bg-secondary-color: var(--surface-2);
  --font-color: var(--text); --color-primary: var(--accent);
  --color-grey: var(--muted); --color-lightGrey: var(--border); --color-darkGrey: var(--muted);
  --color-error: var(--bad); --color-success: var(--ok);
}
body { background: var(--bg); color: var(--text); }
body, .card, .nav, input, .icon-btn { transition: background-color .25s ease, border-color .25s ease, color .25s ease; }
.nav { position: sticky; top: 0; z-index: 20; min-height: 56px; background: var(--nav-bg); backdrop-filter: blur(10px); -webkit-backdrop-filter: blur(10px); border-bottom: 1px solid var(--border-soft); }
.nav > .container { align-items: center; gap: 12px; }
.nav-left { align-items: center; gap: 10px; }
.logo { width: 10px; height: 10px; border-radius: 50%; background: var(--accent); box-shadow: 0 0 0 4px var(--ring); flex: none; }
.nav .brand { display: inline-flex; align-items: baseline; font-weight: 650; font-size: 15px; letter-spacing: -.01em; color: var(--text); white-space: nowrap; }
.brand-board { font-size: 11px; font-weight: 500; color: var(--muted); letter-spacing: .02em; }
.brand-board::before { content: ","; margin-right: 4px; }
.nav-right { align-items: center; gap: 12px; }
.net { font-size: 12px; color: var(--muted); font-variant-numeric: tabular-nums; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; max-width: 40vw; }
.icon-btn { display: inline-flex; align-items: center; justify-content: center; width: 34px; height: 34px; padding: 0; border-radius: 9px; border: 1px solid var(--border); background: var(--surface); color: var(--muted); cursor: pointer; flex: none; }
.icon-btn:hover { color: var(--text); border-color: var(--muted); opacity: 1; }
.icon-btn svg { width: 16px; height: 16px; }
:root[data-theme="dark"] .icon-moon { display: none; }
:root[data-theme="light"] .icon-sun { display: none; }
main.container { padding-top: 24px; padding-bottom: 48px; }
.card { background: var(--surface); border: 1px solid var(--border-soft); border-radius: 12px; box-shadow: var(--shadow); padding: 18px 22px; margin-bottom: 18px; }
.card > header { display: flex; justify-content: space-between; align-items: center; gap: 12px; flex-wrap: wrap; margin: 0 0 14px; padding-bottom: 12px; border-bottom: 1px solid var(--border-soft); }
.card > header > * { margin: 0; }
.card > header h4 { font-size: 15px; font-weight: 650; letter-spacing: -.01em; }
.card > footer { display: flex; align-items: center; gap: 12px; margin-top: 16px; }
.tag { border: 1px solid var(--border); background: var(--surface-2); color: var(--muted); border-radius: 6px; font-size: 11px; padding: 4px 8px; letter-spacing: .06em; }
fieldset { border: 0; padding: 0; margin: 0; }
fieldset[disabled] { opacity: .45; }
label { display: block; margin: 12px 0 0; font-size: 13px; font-weight: 500; color: var(--muted); }
label small { padding: 0; font-weight: 400; opacity: .8; }
input[type=text], input[type=password], input[type=number] { background: var(--surface-2); border: 1px solid var(--border); border-radius: 8px; color: var(--text); padding: 9px 12px; margin-top: 5px; font-size: 16px; width: 100%; box-sizing: border-box; transition: border-color .15s, box-shadow .15s, background-color .25s; }
input[type=text]:focus, input[type=password]:focus, input[type=number]:focus { outline: none; border-color: var(--accent); box-shadow: 0 0 0 3px var(--ring); }
input:disabled { cursor: not-allowed; }
::placeholder { color: var(--muted); opacity: .7; }
.button { border-radius: 8px; font-size: 14px; font-weight: 600; padding: 10px 18px; line-height: 1.2; }
.button.primary { background: var(--accent); color: #fff; border: 1px solid transparent; }
.button.primary:hover { background: var(--accent-hi); opacity: 1; }
.button:disabled { opacity: .5; cursor: not-allowed; }
.switch { display: inline-flex; align-items: center; gap: 8px; margin: 0; cursor: pointer; font-size: 13px; font-weight: 500; color: var(--muted); white-space: nowrap; }
.switch input { position: absolute; opacity: 0; width: 1px; height: 1px; }
.switch .track { position: relative; width: 36px; height: 20px; border-radius: 999px; background: var(--border); transition: background .2s; flex: none; }
.switch .track::after { content: ""; position: absolute; top: 2px; left: 2px; width: 16px; height: 16px; border-radius: 50%; background: var(--surface); box-shadow: 0 1px 2px rgba(0,0,0,.35); transition: transform .2s; }
.switch input:checked + .track { background: var(--accent); }
.switch input:checked + .track::after { transform: translateX(16px); }
.switch input:focus-visible + .track { box-shadow: 0 0 0 3px var(--ring); }
.switch input:checked ~ .switch-text { color: var(--text); }
.stat-row { display: flex; justify-content: space-between; align-items: baseline; gap: 12px; padding: 7px 0; font-size: 14px; }
.stat-row + .stat-row { border-top: 1px solid var(--border-soft); }
.stat-row .lbl { color: var(--muted); }
.stat-value { font-weight: 650; font-variant-numeric: tabular-nums; font-size: 15px; }
.stat-value .unit { font-weight: 400; font-size: 12px; color: var(--muted); margin-left: 3px; }
.stat-value.na b { color: var(--muted); font-weight: 400; font-size: 13px; }
.alert { background: var(--bad-bg); border: 1px solid var(--bad-bg); color: var(--bad); border-radius: 8px; padding: 8px 12px; font-size: 13px; margin: 0 0 10px; }
.badge { display: inline-flex; align-items: center; gap: 6px; font-size: 12px; font-weight: 500; border-radius: 999px; padding: 3px 10px; }
.badge::before { content: ""; width: 6px; height: 6px; border-radius: 50%; background: currentColor; }
.badge.ok { color: var(--ok); background: var(--ok-bg); }
.badge.bad { color: var(--bad); background: var(--bad-bg); }
.badge.idle { color: var(--idle); background: var(--idle-bg); }
.badge-row { display: flex; gap: 8px; flex-wrap: wrap; margin-top: 12px; }
.hw-row { display: flex; gap: 12px; align-items: flex-end; flex-wrap: wrap; }
.hw-row > div { flex: 1; min-width: 110px; }
.hw-row > .probe-wrap { flex: none; }
.sensor-row { margin: 10px 0 0; }
.sensor-row .switch-text small { margin-left: 6px; }
.hint { font-size: 12px; color: var(--muted); margin: 12px 0 0; }
.notice { background: var(--idle-bg); border: 1px solid var(--border); color: var(--text); border-radius: 8px; padding: 8px 12px; font-size: 13px; margin: 0 0 18px; }
.lock-group { border: 0; padding: 0; margin: 0; min-width: 0; }
.sub-heading { margin: 20px 0 4px; padding-top: 14px; border-top: 1px solid var(--border-soft); font-size: 11px; font-weight: 650; letter-spacing: .07em; text-transform: uppercase; color: var(--muted); }
.sub-card { background: var(--surface-2); border: 1px solid var(--border-soft); border-radius: 10px; padding: 14px 16px; margin-top: 12px; }
.sub-card > header { display: flex; justify-content: space-between; align-items: center; gap: 12px; margin: 0 0 10px; padding-bottom: 8px; border-bottom: 1px solid var(--border); }
.sub-card > header h5 { margin: 0; font-size: 13px; font-weight: 650; }
.sub-card > footer { display: flex; align-items: center; gap: 12px; margin-top: 14px; }
.save-msg { font-size: 13px; }
.site-footer { display: flex; justify-content: space-between; align-items: baseline; gap: 6px 16px; flex-wrap: wrap; margin-top: 26px; padding-top: 14px; border-top: 1px solid var(--border-soft); font-size: 12px; color: var(--muted); font-variant-numeric: tabular-nums; }
@media (max-width: 600px) {
  main.container { padding-top: 16px; }
  .card { padding: 16px; }
  .card > footer { flex-direction: column; align-items: stretch; gap: 8px; }
  .card > footer .button { width: 100%; }
  .sub-card { padding: 12px; }
  .sub-card > footer { flex-direction: column; align-items: stretch; gap: 8px; }
  .sub-card > footer .button { width: 100%; }
  .save-msg { text-align: center; min-height: 1em; }
  .hw-row > .probe-wrap { flex: 1 1 100%; }
  .probe-wrap .button { width: 100%; }
  .nav, .nav > .container { flex-direction: row; }
  .nav-left { justify-content: flex-start; flex: 1; min-width: 0; flex-wrap: nowrap; }
  .nav .brand { flex-direction: column; align-items: flex-start; gap: 0; line-height: 1.15; }
  .brand-board { font-size: 10px; }
  .brand-board::before { content: ""; }
  .nav-right { justify-content: flex-end; flex: none; gap: 8px; flex-wrap: nowrap; }
  .net { font-size: 11px; max-width: 36vw; }
}
@media (max-width: 400px) {
  .nav .brand { font-size: 14px; }
  .net { font-size: 10px; max-width: 34vw; }
}
</style>
</head>
<body>
<nav class="nav">
  <div class="container">
    <div class="nav-left"><span class="logo"></span><a class="brand" href="/"><span>Sensor setup</span><span class="brand-board" id="board-name">ESP8266</span></a></div>
    <div class="nav-right">
      <span id="net-info" class="net"></span>
      <button type="button" id="theme-toggle" class="icon-btn" aria-label="Switch color theme" title="Switch theme">
        <svg class="icon-sun" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><circle cx="12" cy="12" r="4"/><path d="M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M6.34 17.66l-1.41 1.41M19.07 4.93l-1.41 1.41"/></svg>
        <svg class="icon-moon" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 12.79A9 9 0 1 1 11.21 3 7 7 0 0 0 21 12.79z"/></svg>
      </button>
    </div>
  </div>
</nav>
<main class="container">

  <div class="card">
    <header><h4>Hardware</h4></header>
    <div class="hw-row">
      <div><label>SDA pin<input type="text" id="sda_pin" placeholder="GPIO number"></label></div>
      <div><label>SCL pin<input type="text" id="scl_pin" placeholder="GPIO number"></label></div>
      <div class="probe-wrap"><button type="button" class="button" id="probe">Probe I2C</button></div>
    </div>
    <div class="hw-row">
      <div><label>DHT data pin <small>(DHT22/AM2302)</small><input type="text" id="dht_pin" placeholder="GPIO number"></label></div>
      <div class="probe-wrap"><button type="button" class="button" id="probe-dht">Probe DHT</button></div>
    </div>
    <footer><button type="button" class="button primary" id="save-hw">Save and restart</button>
      <span class="save-msg" id="msg-hw"></span></footer>
  </div>

  <div class="card">
    <header><h4>Wi-Fi configuration</h4></header>
    <label>Network name (SSID)<input type="text" id="wifi_ssid" autocomplete="off"></label>
    <label>Password <small>(leave blank to keep current)</small>
      <input type="password" id="wifi_password" autocomplete="new-password"></label>
    <label>Device name <small>(mDNS hostname; letters, digits, dashes)</small>
      <input type="text" id="sensor_name" maxlength="32" autocomplete="off"></label>
    <p class="hint">Changes <code>&lt;name&gt;.local</code> and the default Home Assistant names of sensors added later. Names of existing sensors keep their entity IDs.</p>
    <footer><button type="button" class="button primary" id="save-wifi">Save and restart</button>
      <span class="save-msg" id="msg-wifi"></span></footer>
  </div>

  <div class="card">
    <header><h4>Sensors</h4></header>
    <label class="switch sensor-row"><input type="checkbox" id="en-aht10"><span class="track"></span><span class="switch-text">AHT10 <small>0x38</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-bmp180"><span class="track"></span><span class="switch-text">BMP180 <small>0x77</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-bmp280"><span class="track"></span><span class="switch-text">BMP280 <small>0x76 / 0x77</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-bme280"><span class="track"></span><span class="switch-text">BME280 <small>0x76 / 0x77</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-ens160"><span class="track"></span><span class="switch-text">ENS160+AHT21 <small>0x52 / 0x53 + 0x38</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-bh1750"><span class="track"></span><span class="switch-text">BH1750 <small>0x23 / 0x5C</small></span></label>
    <label class="switch sensor-row"><input type="checkbox" id="en-dht22"><span class="track"></span><span class="switch-text">DHT22/AM2302 <small>1-wire</small></span></label>
    <p class="hint">Sensors sharing an I2C address are mutually exclusive; the single-wire DHT22 can be enabled alongside one sensor from each group.</p>
    <footer><button type="button" class="button primary" id="save-sensors">Save and reload</button>
      <span class="save-msg" id="msg-sensors"></span></footer>
  </div>

  <div id="sensor-cards"></div>

  <p class="notice is-hidden" id="net-lock-note">Wi-Fi is not connected (setup AP mode). Home Assistant and OpenSenseMap are disabled until the device joins a network.</p>

  <div class="card">
    <header><h4>Home Assistant configuration</h4><span class="tag is-hidden" id="ha-lock-tag">Wi-Fi required</span></header>
    <fieldset id="ha-lock" class="lock-group">
      <label class="switch sensor-row"><input type="checkbox" id="ha_enabled"><span class="track"></span><span class="switch-text">Enabled</span></label>
      <fieldset id="fs-ha">
        <label>HASS URL<input type="text" id="ha_url" placeholder="http://192.168.88.101:8123"></label>
        <label>Access token <small>(leave blank to keep current)</small>
          <input type="password" id="ha_token" autocomplete="new-password"></label>
      </fieldset>
      <p class="save-msg" id="ha-state"></p>
      <footer><button type="button" class="button primary" id="save-ha">Save and reload</button>
        <span class="save-msg" id="msg-ha"></span></footer>
      <div class="sub-heading">Per-sensor publishing</div>
      <div id="ha-sensors"></div>
    </fieldset>
  </div>

  <div id="osem-section">
    <fieldset id="osem-lock" class="lock-group">
      <div class="card">
        <header><h4>OpenSenseMap configuration</h4><span class="tag is-hidden" id="osem-lock-tag">Wi-Fi required</span></header>
        <label>Server <small>(shared by every sensor below)</small><input type="text" id="osm_server"></label>
        <footer><button type="button" class="button primary" id="save-osem-server">Save and reload</button>
          <span class="save-msg" id="msg-osem-server"></span></footer>
      </div>
      <div id="osem-sensors"></div>
    </fieldset>
  </div>

  <footer class="site-footer">
    <span id="fw-version"></span>
    <span id="fw-built"></span>
  </footer>
</main>
<script>
(function () {
  function $(id) { return document.getElementById(id); }
  var TYPES = [
    { id: 'aht10', name: 'AHT10', addr: '0x38', t: 1, h: 1, p: 0, a: 0, l: 0 },
    { id: 'bmp180', name: 'BMP180', addr: '0x77', t: 1, h: 0, p: 1, a: 0, l: 0 },
    { id: 'bmp280', name: 'BMP280', addr: '0x76/0x77', t: 1, h: 0, p: 1, a: 0, l: 0 },
    { id: 'bme280', name: 'BME280', addr: '0x76/0x77', t: 1, h: 1, p: 1, a: 0, l: 0 },
    { id: 'ens160', name: 'ENS160+AHT21', addr: '0x52+0x38', t: 1, h: 1, p: 0, a: 1, l: 0 },
    { id: 'bh1750', name: 'BH1750', addr: '0x23/0x5C', t: 0, h: 0, p: 0, a: 0, l: 1 },
    { id: 'dht22', name: 'DHT22/AM2302', addr: '1-wire', t: 1, h: 1, p: 0, a: 0, l: 0 }
  ];
  var GROUPS = [['aht10', 'ens160'], ['bmp180', 'bmp280', 'bme280']];
  var QUANT = [
    { k: 'temperature', lbl: 'Temperature', u: '°C', d: 2 },
    { k: 'humidity', lbl: 'Humidity', u: '%', d: 2 },
    { k: 'pressure', lbl: 'Pressure', u: 'hPa', d: 1 },
    { k: 'eco2', lbl: 'eCO2', u: 'ppm', d: 0 },
    { k: 'tvoc', lbl: 'TVOC', u: 'ppb', d: 0 },
    { k: 'aqi', lbl: 'AQI', u: '', d: 0 },
    { k: 'lux', lbl: 'Illuminance', u: 'lx', d: 0 }
  ];
  var cfg = null, restarting = false, pinInfo = '';

  var root = document.documentElement;
  $('theme-toggle').addEventListener('click', function () {
    var next = root.getAttribute('data-theme') === 'dark' ? 'light' : 'dark';
    root.setAttribute('data-theme', next);
    try { localStorage.setItem('theme', next); } catch (e) {}
  });

  function typeById(id) { for (var i = 0; i < TYPES.length; i++) if (TYPES[i].id === id) return TYPES[i]; return TYPES[0]; }
  function quantList(t) {
    var out = [];
    if (t.t) out.push(0);
    if (t.h) out.push(1);
    if (t.p) out.push(2);
    if (t.a) out.push(3, 4, 5);
    if (t.l) out.push(6);
    return out;
  }
  function checkedIds() {
    var out = [];
    TYPES.forEach(function (t) { if ($('en-' + t.id).checked) out.push(t.id); });
    return out;
  }

  // Address conflicts: checking a sensor unchecks the rest of its group.
  TYPES.forEach(function (t) {
    $('en-' + t.id).addEventListener('change', function () {
      if (this.checked) {
        GROUPS.forEach(function (g) {
          if (g.indexOf(t.id) < 0) return;
          g.forEach(function (other) { if (other !== t.id) $('en-' + other).checked = false; });
        });
      }
      reconcileBlocks();
    });
  });

  function msg(id, text, cls) {
    var el = $(id);
    if (!el) return;
    el.textContent = text;
    el.className = 'save-msg' + (cls ? ' ' + cls : '');
  }

  function beginRestart(msgId) {
    restarting = true;
    Array.prototype.forEach.call(document.querySelectorAll('button'), function (b) { b.disabled = true; });
    msg(msgId, 'Saved — device restarting…', 'text-grey');
    var waited = 0;
    function poll() {
      fetch('/api/status', { cache: 'no-store' }).then(function (r) {
        if (r.ok) { location.reload(); return; }
        retry();
      }).catch(retry);
    }
    function retry() {
      waited += 1000;
      if (waited >= 90000) {
        msg(msgId, 'Device restarted. If you changed WiFi, join the new network and open the device address.', 'text-grey');
        return;
      }
      setTimeout(poll, 1000);
    }
    setTimeout(poll, 3000);  // let the device actually go down first
  }

  function postSave(url, fd, msgId, btn) {
    btn.disabled = true;
    msg(msgId, 'Saving…', 'text-grey');
    fetch(url, { method: 'POST', body: fd })
      .then(function (r) { return r.json().then(function (j) { return { ok: r.ok, j: j }; }); })
      .then(function (res) {
        if (!res.ok || !res.j.ok) throw new Error((res.j && res.j.error) || 'save failed');
        if (res.j.restart) { beginRestart(msgId); return; }
        msg(msgId, 'Saved', 'text-success');
        btn.disabled = false;
        refresh();
        setTimeout(function () { var el = $(msgId); if (el && el.textContent === 'Saved') msg(msgId, ''); }, 4000);
      })
      .catch(function (e) { msg(msgId, 'Error: ' + e.message, 'text-error'); btn.disabled = false; });
  }

  // Per-sensor HA and OSeM cards, created/removed as sensors are checked.
  function reconcileBlocks() {
    TYPES.forEach(function (t) {
      var on = $('en-' + t.id).checked;
      [['ha-sensors', 'ha-card-'], ['osem-sensors', 'osem-card-']].forEach(function (pair) {
        var host = $(pair[0]), id = pair[1] + t.id, existing = $(id);
        if (on && !existing) {
          var card = pair[0] === 'ha-sensors' ? buildHaCard(t) : buildOsemCard(t);
          var before = null;
          for (var i = TYPES.indexOf(t) + 1; i < TYPES.length; i++) {
            var later = $(pair[1] + TYPES[i].id);
            if (later && later.parentNode === host) { before = later; break; }
          }
          host.insertBefore(card, before);
        }
        if (!on && existing) existing.remove();
      });
    });
  }

  function cardShell(id, title, switchHtml) {
    var d = document.createElement('div');
    d.className = 'card';
    d.id = id;
    d.innerHTML = '<header><h4>' + title + '</h4>' + (switchHtml || '') + '</header>';
    return d;
  }
  function subShell(id, title) {
    var d = document.createElement('div');
    d.className = 'sub-card';
    d.id = id;
    d.innerHTML = '<header><h5>' + title + '</h5></header>';
    return d;
  }
  function footerWith(btnId, msgId, label) {
    var f = document.createElement('footer');
    f.innerHTML = '<button type="button" class="button primary" id="' + btnId + '">' + label + '</button><span class="save-msg" id="' + msgId + '"></span>';
    return f;
  }
  function fieldLabel(text, inputHtml) {
    var l = document.createElement('label');
    l.innerHTML = text + inputHtml;
    return l;
  }

  function buildHaCard(t) {
    var p = (cfg && cfg.per[t.id]) || {};
    var d = subShell('ha-card-' + t.id, t.name);
    function q(sel) { return d.querySelector(sel); }  // card is detached until returned
    d.appendChild(fieldLabel('Sensor name', '<input type="text" id="ha-name-' + t.id + '">'));
    d.appendChild(fieldLabel('Update every (seconds)', '<input type="number" id="ha-int-' + t.id + '" min="5" max="86400">'));
    d.appendChild(footerWith('save-ha-' + t.id, 'msg-ha-' + t.id, 'Save and reload'));
    q('#ha-name-' + t.id).value = p.ha_name || '';
    q('#ha-int-' + t.id).value = p.ha_interval_s;
    q('#save-ha-' + t.id).addEventListener('click', function () {
      var fd = new FormData();
      fd.append('type', t.id);
      fd.append('ha_name', q('#ha-name-' + t.id).value);
      fd.append('ha_interval', q('#ha-int-' + t.id).value);
      postSave('/api/save/ha_sensor', fd, 'msg-ha-' + t.id, this);
    });
    return d;
  }

  function buildOsemCard(t) {
    var p = (cfg && cfg.per[t.id]) || {};
    var sw = '<label class="switch"><input type="checkbox" id="osem-en-' + t.id + '"><span class="track"></span><span class="switch-text">Enabled</span></label>';
    var d = cardShell('osem-card-' + t.id, 'OpenSenseMap · ' + t.name, sw);
    function q(sel) { return d.querySelector(sel); }  // card is detached until returned
    var fs = document.createElement('fieldset');
    fs.id = 'fs-osem-' + t.id;
    fs.appendChild(fieldLabel('Sensebox ID', '<input type="text" id="box-' + t.id + '">'));
    fs.appendChild(fieldLabel('Temperature sensor ID', '<input type="text" id="temp-' + t.id + '">'));
    fs.appendChild(fieldLabel('Humidity sensor ID', '<input type="text" id="hum-' + t.id + '">'));
    fs.appendChild(fieldLabel('Pressure sensor ID', '<input type="text" id="press-' + t.id + '">'));
    fs.appendChild(fieldLabel('eCO2 sensor ID', '<input type="text" id="eco2-' + t.id + '">'));
    fs.appendChild(fieldLabel('TVOC sensor ID', '<input type="text" id="tvoc-' + t.id + '">'));
    fs.appendChild(fieldLabel('AQI sensor ID', '<input type="text" id="aqi-' + t.id + '">'));
    fs.appendChild(fieldLabel('Illuminance sensor ID', '<input type="text" id="lux-' + t.id + '">'));
    fs.appendChild(fieldLabel('Authentication header <small>(optional)</small>', '<input type="text" id="auth-' + t.id + '">'));
    fs.appendChild(fieldLabel('Publish every (seconds)', '<input type="number" id="osem-int-' + t.id + '" min="5" max="86400">'));
    d.appendChild(fs);
    d.appendChild(footerWith('save-osem-' + t.id, 'msg-osem-' + t.id, 'Save and reload'));
    q('#box-' + t.id).value = p.box_id || '';
    q('#temp-' + t.id).value = p.temp_id || '';
    q('#hum-' + t.id).value = p.hum_id || '';
    q('#press-' + t.id).value = p.press_id || '';
    q('#eco2-' + t.id).value = p.eco2_id || '';
    q('#tvoc-' + t.id).value = p.tvoc_id || '';
    q('#aqi-' + t.id).value = p.aqi_id || '';
    q('#lux-' + t.id).value = p.lux_id || '';
    q('#auth-' + t.id).value = p.auth || '';
    q('#osem-int-' + t.id).value = p.osem_interval_s;
    // Quantities this sensor cannot report stay disabled.
    q('#temp-' + t.id).disabled = !t.t;
    q('#hum-' + t.id).disabled = !t.h;
    q('#press-' + t.id).disabled = !t.p;
    q('#eco2-' + t.id).disabled = !t.a;
    q('#tvoc-' + t.id).disabled = !t.a;
    q('#aqi-' + t.id).disabled = !t.a;
    q('#lux-' + t.id).disabled = !t.l;
    var cb = q('#osem-en-' + t.id);
    cb.checked = !!p.osem_enabled;
    function sync() { fs.disabled = !cb.checked; }
    cb.addEventListener('change', sync);
    sync();
    q('#save-osem-' + t.id).addEventListener('click', function () {
      var fd = new FormData();
      fd.append('type', t.id);
      if (cb.checked) fd.append('osem_enabled', '1');
      fd.append('box_id', q('#box-' + t.id).value);
      fd.append('temp_id', q('#temp-' + t.id).value);
      fd.append('hum_id', q('#hum-' + t.id).value);
      fd.append('press_id', q('#press-' + t.id).value);
      fd.append('eco2_id', q('#eco2-' + t.id).value);
      fd.append('tvoc_id', q('#tvoc-' + t.id).value);
      fd.append('aqi_id', q('#aqi-' + t.id).value);
      fd.append('lux_id', q('#lux-' + t.id).value);
      fd.append('auth', q('#auth-' + t.id).value);
      fd.append('osem_interval', q('#osem-int-' + t.id).value);
      postSave('/api/save/osem', fd, 'msg-osem-' + t.id, this);
    });
    return d;
  }

  function secretPlaceholder(el, isSet) {
    if (isSet) el.placeholder = '(saved — leave blank to keep)';
  }

  fetch('/api/config').then(function (r) { return r.json(); }).then(function (c) {
    cfg = c;
    $('wifi_ssid').value = c.wifi_ssid || '';
    $('sensor_name').value = c.sensor_name || '';
    secretPlaceholder($('wifi_password'), c.wifi_password_set);
    $('sda_pin').value = c.sda_label;
    $('scl_pin').value = c.scl_label;
    $('dht_pin').value = c.dht_label;
    pinInfo = 'SDA ' + c.sda_label + ', SCL ' + c.scl_label;
    $('ha_enabled').checked = !!c.ha_enabled;
    $('ha_url').value = c.ha_url || '';
    secretPlaceholder($('ha_token'), c.ha_token_set);
    $('osm_server').value = c.osem_server || '';
    TYPES.forEach(function (t) { $('en-' + t.id).checked = !!(c.per[t.id] && c.per[t.id].enabled); });
    function syncHa() { $('fs-ha').disabled = !$('ha_enabled').checked; }
    $('ha_enabled').addEventListener('change', syncHa);
    syncHa();
    reconcileBlocks();
    refresh();  // render sensor cards now, not after the next 5 s poll
  });

  $('probe').addEventListener('click', function () {
    var btn = this;
    btn.disabled = true;
    btn.textContent = 'Probing…';
    msg('msg-hw', 'Scanning pin pairs…', 'text-grey');
    fetch('/api/probe', { method: 'POST' })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        if (j.ok) {
          $('sda_pin').value = j.sda_label || String(j.sda);
          $('scl_pin').value = j.scl_label || String(j.scl);
          pinInfo = 'SDA ' + $('sda_pin').value + ', SCL ' + $('scl_pin').value;
          msg('msg-hw', 'Pins detected, please save', 'text-success');
        } else {
          msg('msg-hw', j.error || 'probe failed', 'text-error');
        }
      })
      .catch(function (e) { msg('msg-hw', 'Error: ' + e.message, 'text-error'); })
      .then(function () { btn.disabled = false; btn.textContent = 'Probe I2C'; });
  });

  $('probe-dht').addEventListener('click', function () {
    var btn = this;
    btn.disabled = true;
    btn.textContent = 'Probing…';
    msg('msg-hw', 'Scanning DHT pins…', 'text-grey');
    fetch('/api/probe/dht', { method: 'POST' })
      .then(function (r) { return r.json(); })
      .then(function (j) {
        if (j.ok) {
          $('dht_pin').value = j.pin_label || String(j.pin);
          msg('msg-hw', 'Data pin detected, please save', 'text-success');
        } else {
          msg('msg-hw', j.error || 'probe failed', 'text-error');
        }
      })
      .catch(function (e) { msg('msg-hw', 'Error: ' + e.message, 'text-error'); })
      .then(function () { btn.disabled = false; btn.textContent = 'Probe DHT'; });
  });

  $('save-hw').addEventListener('click', function () {
    var fd = new FormData();
    fd.append('sda_pin', $('sda_pin').value);
    fd.append('scl_pin', $('scl_pin').value);
    fd.append('dht_pin', $('dht_pin').value);
    postSave('/api/save/hardware', fd, 'msg-hw', this);
  });
  $('save-sensors').addEventListener('click', function () {
    var fd = new FormData();
    fd.append('sensors', checkedIds().join(','));
    postSave('/api/save/sensors', fd, 'msg-sensors', this);
  });
  $('save-wifi').addEventListener('click', function () {
    var fd = new FormData();
    fd.append('wifi_ssid', $('wifi_ssid').value);
    fd.append('sensor_name', $('sensor_name').value);
    if ($('wifi_password').value) fd.append('wifi_password', $('wifi_password').value);
    postSave('/api/save/wifi', fd, 'msg-wifi', this);
  });
  $('save-ha').addEventListener('click', function () {
    var fd = new FormData();
    if ($('ha_enabled').checked) fd.append('ha_enabled', '1');
    fd.append('ha_url', $('ha_url').value);
    if ($('ha_token').value) fd.append('ha_token', $('ha_token').value);
    postSave('/api/save/ha', fd, 'msg-ha', this);
  });
  $('save-osem-server').addEventListener('click', function () {
    var fd = new FormData();
    fd.append('osm_server', $('osm_server').value);
    postSave('/api/save/osem_server', fd, 'msg-osem-server', this);
  });

  function badge(text, cls) { return '<span class="badge ' + cls + '">' + text + '</span>'; }
  function sinkBadge(state, okText, badText, waitText) {
    if (state.connected) return badge(okText, 'ok');
    if (state.last_success_s < 0) return badge(waitText, 'idle');
    return badge(badText, 'bad');
  }
  function statRow(q, v) {
    var val = (typeof v === 'number' && isFinite(v))
      ? '<span class="stat-value"><b>' + v.toFixed(q.d) + '</b>' + (q.u ? '<span class="unit">' + q.u + '</span>' : '') + '</span>'
      : '<span class="stat-value na"><b>Not available</b></span>';
    return '<div class="stat-row"><span class="lbl">' + q.lbl + '</span>' + val + '</div>';
  }
  function refresh() {
    if (restarting) return;
    fetch('/api/status', { cache: 'no-store' }).then(function (r) { return r.json(); }).then(function (s) {
      if (s.board) $('board-name').textContent = s.board;
      if (s.version) $('fw-version').textContent = 'Firmware v' + s.version;
      if (s.build_date) $('fw-built').textContent = 'Built ' + s.build_date;
      $('net-info').textContent = (s.mode === 'ap' ? 'Setup AP' : 'WiFi') + ' · ' + s.ip;
      // Integrations need a network; the setup AP cannot reach HA or OSeM.
      var online = !!s.wifi;
      $('net-lock-note').classList.toggle('is-hidden', online);
      $('ha-lock-tag').classList.toggle('is-hidden', online);
      $('osem-lock-tag').classList.toggle('is-hidden', online);
      $('ha-lock').disabled = !online;
      $('osem-lock').disabled = !online;
      var haState = $('ha-state');
      if (!s.ha.enabled) haState.textContent = '';
      else if (s.ha.needs_token) haState.textContent = 'No access token stored.';
      else if (!s.ha.checked) haState.textContent = 'Checking Home Assistant…';
      else if (s.ha.connected) haState.textContent = 'Home Assistant reachable.';
      else if (s.ha.code === 401) haState.textContent = 'Home Assistant rejected the token.';
      else haState.textContent = 'Home Assistant unreachable (HTTP ' + s.ha.code + ').';
      if (!online) haState.textContent = '';  // locked; the note explains why
      haState.className = 'save-msg ' + (s.ha.enabled && s.ha.checked && !s.ha.connected ? 'text-error' : 'text-grey');
      var host = $('sensor-cards');
      host.innerHTML = '';
      var ids = checkedIds();
      if (!ids.length) {
        host.innerHTML = '<div class="card"><header><h4>Sensors</h4></header><p class="hint">No sensors enabled — pick them in the Sensors section below.</p></div>';
        return;
      }
      ids.forEach(function (id) {
        var t = typeById(id), b = s.sensors[id];
        if (!b) return;
        var h = '<div class="card"><header><h4>' + t.name + '</h4><span class="tag">' + t.addr + '</span></header>';
        if (!b.ok) h += '<p class="alert">' + t.name + ' not detected — check wiring (' + pinInfo + ') and the selection.</p>';
        quantList(t).forEach(function (qi) { h += statRow(QUANT[qi], b[QUANT[qi].k]); });
        var badges = '';
        if (s.ha.enabled) badges += '<span class="badge ' + (b.ha.connected ? 'ok' : (b.ha.last_success_s < 0 ? 'idle' : 'bad')) + '">HA ' + (b.ha.connected ? 'pushed' : (b.ha.last_success_s < 0 ? 'waiting…' : 'push failed')) + '</span>';
        if (b.osem.enabled) badges += sinkBadge(b.osem, 'OSeM upload ok', 'OSeM upload failed', 'OSeM waiting…');
        if (badges) h += '<div class="badge-row">' + badges + '</div>';
        h += '</div>';
        host.innerHTML += h;
      });
    }).catch(function () {});
  }
  refresh();
  setInterval(refresh, 5000);
})();
</script>
</body>
</html>
)HTML";

// ---------------------------------------------------------------------------
// Web server
// ---------------------------------------------------------------------------

// Accepts GPIO numbers, an optional "GPIO" prefix, and "D3"-style labels on ESP8266.
int parsePin(const String& v) {
    String s = v;
    s.trim();
    if (s.startsWith("GPIO") || s.startsWith("gpio")) s = s.substring(4);
#if defined(ESP8266)
    if (s.length() >= 2 && (s[0] == 'D' || s[0] == 'd')) {
        int n = s.substring(1).toInt();
        const int dPins[9] = {D0, D1, D2, D3, D4, D5, D6, D7, D8};
        if (n >= 0 && n <= 8 && String(n) == s.substring(1)) return dPins[n];
        return -1;
    }
#endif
    const int maxPin = BOARD_MAX_GPIO;
    int n = s.toInt();
    if (n < 0 || n > maxPin || String(n) != s) return -1;
    return n;
}

String pinLabel(uint8_t pin) {
#if defined(ESP8266)
    const int dPins[9] = {D0, D1, D2, D3, D4, D5, D6, D7, D8};
    const char* dNames[9] = {"D0", "D1", "D2", "D3", "D4", "D5", "D6", "D7", "D8"};
    for (int i = 0; i < 9; i++) {
        if (pin == dPins[i]) return String(dNames[i]);
    }
#endif
    return String("GPIO") + String(pin);
}

// Interval field in seconds; falls back to the current value if invalid.
uint16_t parseInterval(const String& v, uint16_t fallback) {
    int n = v.toInt();
    return (n >= MIN_INTERVAL_S && n <= 86400) ? (uint16_t)n : fallback;
}

void sendSaveOk(bool restart) {
    server.send(200, "application/json",
                restart ? "{\"ok\":true,\"restart\":true}" : "{\"ok\":true,\"restart\":false}");
}

void sendSaveError() {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"failed to write config\"}");
}

void sendTypeError() {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"unknown sensor type\"}");
}

// A cleared sink name falls back to the device-name-plus-type default.
void sinkNameOrDefault(PerSensor& p, int t, const String& arg) {
    copyStr(p.ha_name, sizeof(p.ha_name), arg.c_str());
    if (!p.ha_name[0]) snprintf(p.ha_name, sizeof(p.ha_name), "%.25s-%s", cfg.sensor_name, SENSOR_TYPES[t]);
}

void handleSaveWifi() {
    copyStr(cfg.wifi_ssid, sizeof(cfg.wifi_ssid), server.arg("wifi_ssid").c_str());
    if (server.arg("wifi_password").length()) {
        copyStr(cfg.wifi_password, sizeof(cfg.wifi_password), server.arg("wifi_password").c_str());
    }
    if (server.hasArg("sensor_name")) {
        char name[sizeof(cfg.sensor_name)];
        sanitizeHostname(server.arg("sensor_name").c_str(), name, sizeof(name));
        if (!name[0]) {
            server.send(400, "application/json", "{\"ok\":false,\"error\":\"device name needs at least one letter or digit\"}");
            return;
        }
        copyStr(cfg.sensor_name, sizeof(cfg.sensor_name), name);
    }
    if (!saveConfig()) { sendSaveError(); return; }
    sendSaveOk(true);
    delay(500);
    ESP.restart();
}

void handleSaveHardware() {
    int sda = parsePin(server.arg("sda_pin"));
    int scl = parsePin(server.arg("scl_pin"));
    int dhtPin = parsePin(server.arg("dht_pin"));
    if (sda >= 0) cfg.sda_pin = (uint8_t)sda;
    if (scl >= 0) cfg.scl_pin = (uint8_t)scl;
    if (dhtPin >= 0) cfg.dht_pin = (uint8_t)dhtPin;
    if (!saveConfig()) { sendSaveError(); return; }
    sendSaveOk(true);
    delay(500);
    ESP.restart();
}

void handleSaveSensors() {
    bool set[S_COUNT] = {false};
    String list = server.arg("sensors");
    int start = 0;
    while (start <= (int)list.length()) {
        int comma = list.indexOf(',', start);
        String tok = comma < 0 ? list.substring(start) : list.substring(start, comma);
        tok.trim();
        int t = typeIndex(tok.c_str());
        if (t >= 0) set[t] = true;
        if (comma < 0) break;
        start = comma + 1;
    }
    for (int i = 0; i < S_COUNT; i++) cfg.per[i].enabled = set[i];
    if (!saveConfig()) { sendSaveError(); return; }
    initializeSensors();
    for (int i = 0; i < S_COUNT; i++) { osem_last_ms[i] = 0; ha_last_ms[i] = 0; }
    sendSaveOk(false);
}

void handleSaveHa() {
    cfg.ha_enabled = server.hasArg("ha_enabled");
    String ha_url = server.arg("ha_url");
    ha_url.trim();
    while (ha_url.length() && ha_url.endsWith("/")) ha_url.remove(ha_url.length() - 1);
    copyStr(cfg.ha_url, sizeof(cfg.ha_url), ha_url.c_str());
    if (server.arg("ha_token").length()) {
        copyStr(cfg.ha_token, sizeof(cfg.ha_token), server.arg("ha_token").c_str());
    }
    if (!saveConfig()) { sendSaveError(); return; }
    ha_probed = false;
    ha_ok = false;
    ha_probe_code = 0;
    ha_last_probe_ms = 0;
    for (int i = 0; i < S_COUNT; i++) { ha_last_ms[i] = 0; ha_push_ok[i] = false; }
    sendSaveOk(false);
}

void handleSaveHaSensor() {
    int t = typeIndex(server.arg("type").c_str());
    if (t < 0) { sendTypeError(); return; }
    sinkNameOrDefault(cfg.per[t], t, server.arg("ha_name"));
    cfg.per[t].ha_interval_s = parseInterval(server.arg("ha_interval"), cfg.per[t].ha_interval_s);
    if (!saveConfig()) { sendSaveError(); return; }
    ha_last_ms[t] = 0;
    ha_push_ok[t] = false;
    sendSaveOk(false);
}

void handleSaveOsemServer() {
    String osm_server = server.arg("osm_server");
    osm_server.trim();
    copyStr(cfg.osem_server, sizeof(cfg.osem_server), osm_server.c_str());
    if (!cfg.osem_server[0]) snprintf(cfg.osem_server, sizeof(cfg.osem_server), "ingress.opensensemap.org");
    if (!saveConfig()) { sendSaveError(); return; }
    for (int i = 0; i < S_COUNT; i++) { osem_last_ms[i] = 0; osem_ok[i] = false; }
    sendSaveOk(false);
}

void handleSaveOsem() {
    int t = typeIndex(server.arg("type").c_str());
    if (t < 0) { sendTypeError(); return; }
    PerSensor& p = cfg.per[t];
    p.osem_enabled = server.hasArg("osem_enabled");
    copyStr(p.box_id, sizeof(p.box_id), server.arg("box_id").c_str());
    copyStr(p.temp_id, sizeof(p.temp_id), server.arg("temp_id").c_str());
    copyStr(p.hum_id, sizeof(p.hum_id), server.arg("hum_id").c_str());
    copyStr(p.press_id, sizeof(p.press_id), server.arg("press_id").c_str());
    copyStr(p.eco2_id, sizeof(p.eco2_id), server.arg("eco2_id").c_str());
    copyStr(p.tvoc_id, sizeof(p.tvoc_id), server.arg("tvoc_id").c_str());
    copyStr(p.aqi_id, sizeof(p.aqi_id), server.arg("aqi_id").c_str());
    copyStr(p.lux_id, sizeof(p.lux_id), server.arg("lux_id").c_str());
    copyStr(p.auth, sizeof(p.auth), server.arg("auth").c_str());
    p.osem_interval_s = parseInterval(server.arg("osem_interval"), p.osem_interval_s);
    if (!saveConfig()) { sendSaveError(); return; }
    osem_ok[t] = false;
    osem_last_ms[t] = 0;
    sendSaveOk(false);
}

// Seconds since a millis() stamp; -1 (as a signed value) when never set.
long secondsSince(unsigned long stamp_ms) {
    return stamp_ms ? (long)((millis() - stamp_ms) / 1000) : -1L;
}

void handleStatus() {
    JsonDocument doc;
    doc["wifi"] = WiFi.status() == WL_CONNECTED;
    doc["mode"] = ap_mode ? "ap" : "sta";
    doc["ip"] = ap_mode ? WiFi.softAPIP().toString() : WiFi.localIP().toString();
    doc["board"] = BOARD_NAME;
    doc["version"] = FIRMWARE_VERSION;
    doc["build_date"] = FIRMWARE_BUILT;
    doc["ap_name"] = ap_ssid;
    doc["rssi"] = WiFi.RSSI();
    doc["uptime_s"] = millis() / 1000;

    JsonObject ha = doc["ha"].to<JsonObject>();
    ha["enabled"] = haConfigured();
    ha["checked"] = ha_probed;
    ha["connected"] = ha_ok;
    ha["code"] = ha_probe_code;
    ha["needs_token"] = cfg.ha_enabled && !cfg.ha_token[0];

    JsonObject sensors = doc["sensors"].to<JsonObject>();
    for (int i = 0; i < S_COUNT; i++) {
        if (!cfg.per[i].enabled) continue;
        JsonObject b = sensors[SENSOR_TYPES[i]].to<JsonObject>();
        b["ok"] = init_ok[i];
        const SensorReadings& r = last_readings[i];
        int qs[Q_COUNT];
        int n = quantitiesFor(i, qs);
        for (int k = 0; k < n; k++) {
            if (quantityUsable(r, qs[k])) b[QUANTITIES[qs[k]].key] = readingValue(r, qs[k]);
        }
        JsonObject bh = b["ha"].to<JsonObject>();
        bh["connected"] = ha_push_ok[i];
        bh["last_success_s"] = secondsSince(ha_last_success_ms[i]);
        JsonObject bo = b["osem"].to<JsonObject>();
        bo["enabled"] = osemConfigured(i);
        bo["connected"] = osem_ok[i];
        bo["last_success_s"] = secondsSince(osem_last_success_ms[i]);
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
}

// Flat readings per enabled sensor for Home Assistant's REST integration.
// Only quantities the sensor provides are present, so a BMP280 never exposes humidity.
void handleReading() {
    JsonDocument doc;
    bool any = false;
    for (int i = 0; i < S_COUNT; i++) {
        if (!cfg.per[i].enabled || !last_readings[i].valid) continue;
        JsonObject b = doc[SENSOR_TYPES[i]].to<JsonObject>();
        int qs[Q_COUNT];
        int n = quantitiesFor(i, qs);
        for (int k = 0; k < n; k++) {
            if (quantityUsable(last_readings[i], qs[k])) b[QUANTITIES[qs[k]].key] = readingValue(last_readings[i], qs[k]);
        }
        any = true;
    }
    if (!any) {
        server.send(503, "application/json", "{\"error\":\"sensor reading failed\"}");
        return;
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
}

void handleChotaCss() {
    server.sendHeader("Content-Encoding", "gzip");
    server.sendHeader("Cache-Control", "public, max-age=86400");
    server.send_P(200, "text/css", (const char*)CHOTA_CSS_GZ, CHOTA_CSS_GZ_LEN);
}

void handleRoot() {
    server.send_P(200, "text/html", INDEX_HTML);
}

void handleNotFound() {
    // Captive portal: in AP mode answer any host with the config page.
    if (ap_mode) {
        server.sendHeader("Location", "http://" + WiFi.softAPIP().toString(), true);
        server.send(302, "text/plain", "");
        return;
    }
    server.send(404, "text/plain", "Not found");
}

// Current configuration for the form. Passwords are never sent to the browser;
// the form keeps whatever is stored when those fields are left blank.
void handleApiConfig() {
    JsonDocument doc;
    doc["wifi_ssid"] = cfg.wifi_ssid;
    doc["wifi_password_set"] = cfg.wifi_password[0] != '\0';
    doc["sensor_name"] = cfg.sensor_name;
    doc["sda_pin"] = cfg.sda_pin;
    doc["scl_pin"] = cfg.scl_pin;
    doc["dht_pin"] = cfg.dht_pin;
    doc["sda_label"] = pinLabel(cfg.sda_pin);
    doc["scl_label"] = pinLabel(cfg.scl_pin);
    doc["dht_label"] = pinLabel(cfg.dht_pin);
    doc["ha_enabled"] = cfg.ha_enabled;
    doc["ha_url"] = cfg.ha_url;
    doc["ha_token_set"] = cfg.ha_token[0] != '\0';
    doc["osem_server"] = cfg.osem_server;
    JsonObject per = doc["per"].to<JsonObject>();
    for (int i = 0; i < S_COUNT; i++) {
        const PerSensor& p = cfg.per[i];
        JsonObject o = per[SENSOR_TYPES[i]].to<JsonObject>();
        o["enabled"] = p.enabled;
        o["ha_name"] = p.ha_name;
        o["ha_interval_s"] = p.ha_interval_s;
        o["osem_enabled"] = p.osem_enabled;
        o["box_id"] = p.box_id;
        o["temp_id"] = p.temp_id;
        o["hum_id"] = p.hum_id;
        o["press_id"] = p.press_id;
        o["eco2_id"] = p.eco2_id;
        o["tvoc_id"] = p.tvoc_id;
        o["aqi_id"] = p.aqi_id;
        o["lux_id"] = p.lux_id;
        o["auth"] = p.auth;
        o["osem_interval_s"] = p.osem_interval_s;
    }
    String out;
    serializeJson(doc, out);
    server.send(200, "application/json", out);
}

void setupWebServer() {
    server.on("/", handleRoot);
    server.on("/chota.min.css", handleChotaCss);
    server.on("/api/probe", HTTP_POST, handleProbe);
    server.on("/api/probe/dht", HTTP_POST, handleProbeDht);
    server.on("/api/save/wifi", HTTP_POST, handleSaveWifi);
    server.on("/api/save/hardware", HTTP_POST, handleSaveHardware);
    server.on("/api/save/sensors", HTTP_POST, handleSaveSensors);
    server.on("/api/save/ha", HTTP_POST, handleSaveHa);
    server.on("/api/save/ha_sensor", HTTP_POST, handleSaveHaSensor);
    server.on("/api/save/osem_server", HTTP_POST, handleSaveOsemServer);
    server.on("/api/save/osem", HTTP_POST, handleSaveOsem);
    server.on("/api/status", handleStatus);
    server.on("/api/config", handleApiConfig);
    server.on("/api/reading", handleReading);
    server.onNotFound(handleNotFound);
    server.begin();
    Serial.println("HTTP server started");
}

// ---------------------------------------------------------------------------
// WiFi / setup / loop
// ---------------------------------------------------------------------------

void buildApSsid() {
    snprintf(ap_ssid, sizeof(ap_ssid), "Sensor-%04X", (unsigned)deviceMac16());
}

void startAccessPoint() {
    ap_mode = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP(ap_ssid);
    ap_last_client_ms = millis();
    dns.start(DNS_PORT, "*", WiFi.softAPIP());
    Serial.printf("Access point %s, IP %s\n", ap_ssid, WiFi.softAPIP().toString().c_str());
}

bool joinWiFi() {
    WiFi.mode(WIFI_STA);
    WiFi.begin(cfg.wifi_ssid, cfg.wifi_password);
    Serial.printf("Connecting to %s", cfg.wifi_ssid);
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 30000) {
        delay(500);
        Serial.print(".");
    }
    Serial.println();
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("WiFi join failed");
        return false;
    }
    Serial.printf("WiFi connected, IP %s\n", WiFi.localIP().toString().c_str());
    mdns_active = MDNS.begin(cfg.sensor_name);
    if (mdns_active) {
        Serial.printf("mDNS: http://%s.local\n", cfg.sensor_name);
    }
    return true;
}

void setup() {
    Serial.begin(9600);
    Serial.println();
    Serial.println("Starting up...");
    Serial.printf("Firmware v%s, built %s\n", FIRMWARE_VERSION, FIRMWARE_BUILT);

#if defined(ESP32)
    if (!LittleFS.begin(true)) Serial.println("LittleFS mount failed");
#else
    LittleFS.begin();
#endif
    loadConfig();
    buildApSsid();

    const bool have_wifi = cfg.wifi_ssid[0] != '\0';
    if (!have_wifi || !joinWiFi()) {
        startAccessPoint();
    }

    initializeSensors();
    setupWebServer();
    // Each sink fires on its first loop pass (last_*_ms == 0 and interval >= 1 s).
    Serial.println("Setup complete!");
}

// Keeps WiFi up in station mode. After repeated failures the device falls
// back to the setup access point so it stays reachable for reconfiguration.
void maintainWiFi() {
    if (ap_mode) return;
    if (WiFi.status() == WL_CONNECTED) return;

    Serial.println("WiFi lost, reconnecting...");
    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 30000) {
        delay(500);
        server.handleClient();
    }
    if (WiFi.status() != WL_CONNECTED) {
        Serial.println("Reconnect failed, starting setup access point");
        dns.stop();
        WiFi.disconnect();
        startAccessPoint();
        return;
    }
    Serial.printf("WiFi reconnected, IP %s\n", WiFi.localIP().toString().c_str());
}

// The setup AP is a fallback, not a destination: if nobody connects for five
// minutes, reboot so the device retries the configured network and comes back
// up in station mode (or in the setup AP if the network is still unreachable).
void maintainAccessPoint() {
    if (!ap_mode) return;

    unsigned long now = millis();
    if (WiFi.softAPgetStationNum() > 0) {
        ap_last_client_ms = now;
        return;
    }
    if (now - ap_last_client_ms < AP_IDLE_REBOOT_MS) return;

    Serial.printf("No client on %s for %lu s, rebooting\n", ap_ssid, AP_IDLE_REBOOT_MS / 1000UL);
    delay(100);  // let the log line reach the UART
    ESP.restart();
}

void loop() {
    if (ap_mode) dns.processNextRequest();
#if defined(ESP8266)
    if (mdns_active) MDNS.update();  // ESP8266 needs polling; ESP32 runs its own task
#endif
    server.handleClient();
    maintainWiFi();
    maintainAccessPoint();

    unsigned long now = millis();

    // A selected sensor may be absent or miswired; retry until it answers.
    bool any_failed = false;
    for (int i = 0; i < S_COUNT; i++) {
        if (cfg.per[i].enabled && !init_ok[i]) any_failed = true;
    }
    if (any_failed && now - last_retry_ms >= STATUS_RECHECK_MS) {
        last_retry_ms = now;
        initializeSensors();
    }

    // Probe HA right away, then every 30 s while it's up and every 5 s while
    // it looks down, so the status never lags reality by more than a few seconds.
    if (haConfigured() && now - ha_last_probe_ms >= (ha_ok ? STATUS_RECHECK_MS : HA_RETRY_MS)) {
        ha_last_probe_ms = now ? now : 1;
        probeHomeAssistant();
    }

    // Sample every enabled sensor once per second; each sink pushes per sensor.
    if (now - last_read_ms >= READ_INTERVAL_MS) {
        last_read_ms = now;
        for (int i = 0; i < S_COUNT; i++) {
            if (!cfg.per[i].enabled || !init_ok[i]) continue;
            last_readings[i] = getSensorReadings(i);
            if (!last_readings[i].valid) Serial.printf("Invalid %s reading\n", SENSOR_NAMES[i]);
        }
    }

    for (int i = 0; i < S_COUNT; i++) {
        if (!cfg.per[i].enabled) continue;
        const SensorReadings& r = last_readings[i];
        if (!r.valid) continue;
        if (osemConfigured(i) && now - osem_last_ms[i] >= (unsigned long)cfg.per[i].osem_interval_s * 1000UL) {
            osem_last_ms[i] = now;
            Serial.printf("%s T=%.2f C  H=%.2f %%  P=%.1f hPa\n", SENSOR_NAMES[i], r.temperature,
                          hasHumidity(i) ? r.humidity : 0.0, hasPressure(i) ? r.pressure : 0.0);
            uploadToOpenSenseMap(i, r);
        }
        if (haConfigured() && now - ha_last_ms[i] >= (unsigned long)cfg.per[i].ha_interval_s * 1000UL) {
            ha_last_ms[i] = now;
            pushToHomeAssistant(i, r);
        }
    }
}
