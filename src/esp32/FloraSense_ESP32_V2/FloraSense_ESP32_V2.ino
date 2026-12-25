/*
 * FloraSense ESP32 final firmware, based on the Phase 3 sketch.
 *
 * Hardware wiring is retained from FloraSense_ESP32_ino2.ino.
 * Before upload, replace the Wi-Fi placeholders below locally. Never commit
 * or share a sketch containing private Wi-Fi credentials.
 *
 * Board: ESP32 Dev Module (Arduino ESP32 core 3.3.11 was found locally).
 * Libraries: BH1750 by Christopher Laws (1.3.x API), Adafruit BME280,
 * Adafruit Unified Sensor, and LiquidCrystal. The external libraries were
 * not installed in the checked Arduino library directory for this session.
 * API version 2. Settings are floating-point decimal numbers (JSON numbers
 * and URL query numbers); no integer truncation is performed.
 */

#include <WiFi.h>
#include <ESPmDNS.h>
#include <WebServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <BH1750.h>
#include <Adafruit_Sensor.h>
#include <Adafruit_BME280.h>
#include <LiquidCrystal.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stddef.h>
#include <esp_arduino_version.h>

enum class RgbState { RED, BLUE, PURPLE, WHITE, ORANGE, GREEN };
RgbState rgbStateFor(uint32_t now);
const char* rgbStateName(RgbState state);
void stopPump(const char* reason);

// Configure these only in a private local copy before uploading.
const char* ssid = "Ziv";
const char* password = "pop123456";

static constexpr uint8_t API_VERSION = 2;
static constexpr char MDNS_HOST[] = "florasense";

// Fixed, soldered hardware mapping from the reviewed sketch.
static constexpr int SOIL_PIN = 32;
static constexpr int FLOAT_PIN = 16;        // INPUT_PULLUP; LOW means water available.
static constexpr int RELAY_PIN = 23;        // Active LOW.
static constexpr int SDA_PIN = 21;
static constexpr int SCL_PIN = 22;
static constexpr int RED_PIN = 5;
static constexpr int GREEN_PIN = 2;
static constexpr int BLUE_PIN = 15;
static constexpr int SOIL_DRY_RAW = 3000;
static constexpr int SOIL_WET_RAW = 1300;

static constexpr uint32_t PUMP_MAX_MS = 3000;
static constexpr uint32_t AUTO_COOLDOWN_MS = 30000;
static constexpr uint32_t SOIL_MAX_AGE_MS = 1000;
static constexpr uint32_t LIGHT_MAX_AGE_MS = 1500;
static constexpr uint32_t BME_MAX_AGE_MS = 3000;
static constexpr uint32_t SENSOR_SAMPLE_MS = 50;
static constexpr uint32_t LCD_PAGE_MS = 5000;
static constexpr uint32_t SYNC_CONFIRM_MS = 3000;
static constexpr uint32_t LCD_NAME_STEP_MS = 500;
static constexpr uint32_t LCD_REFRESH_MS = 250;
static constexpr uint8_t LCD_CHARS_PER_STEP = 4;
static constexpr size_t MAX_PLANT_NAME_BYTES = 64;
static constexpr uint32_t SERIAL_DIAGNOSTIC_MS = 2000;

// claws/BH1750 upstream library defaults to this mode and MTreg. The new
// sketch configures both explicitly; nominal saturation is 65535 / 1.2 lux.
static constexpr uint8_t BH1750_ADDR = 0x23;
static constexpr uint8_t FLORASENSE_BH1750_MTREG = 69;
static constexpr double BH1750_MAX_LUX = 54612.5;
static constexpr char BH1750_MODE_NAME[] = "CONTINUOUS_HIGH_RES_MODE";

WebServer server(80);
Preferences preferences;
BH1750 lightMeter;
Adafruit_BME280 bme;
LiquidCrystal lcd(27, 26, 25, 14, 13, 4);

struct Thresholds {
  double soilMin;
  double soilMax;
  double lightMin;
  double lightMax;
};

struct PersistedThresholds {
  uint32_t magic;
  uint32_t generation;
  Thresholds values;
  uint32_t checksum;
};

static constexpr uint32_t SETTINGS_MAGIC = 0x46534E32;  // "FSN2"
// The final record includes the name and is written to separate slots so
// existing Phase 3 records remain readable and recoverable.
static constexpr uint32_t FINAL_SETTINGS_MAGIC = 0x46534E33;  // "FSN3"
struct PersistedPlantConfig {
  uint32_t magic;
  uint32_t generation;
  Thresholds values;
  char plantName[MAX_PLANT_NAME_BYTES + 1];
  uint32_t checksum;
};
enum class SafetyFault { NONE, WATER, SOIL };
enum class DisplayMode { PAGES, SYNC, WARNING };
Thresholds thresholds = {0.0, 0.0, 0.0, 0.0};
String configuredPlantName;
uint8_t activePlantSlot = 0xFF;
uint32_t plantConfigGeneration = 0;
bool configurationValid = false;
bool configurationStorageFault = false;
uint32_t configurationRevision = 0;
uint8_t activeConfigSlot = 0xFF;
int legacySoilMin = -1;
int legacyLightMin = -1;

bool bmeDetected = false;
bool bh1750Detected = false;
bool soilValid = false;
bool soilSampleAttempted = false;
bool lightValid = false;
bool environmentValid = false;
bool waterOK = false;
int soilRaw = 0;
int soilPercent = 0;
double temperatureC = NAN;
double humidityPercent = NAN;
double luxValue = NAN;
uint32_t soilSampleAt = 0;
uint32_t lightSampleAt = 0;
uint32_t environmentSampleAt = 0;
uint32_t lastSensorSampleAt = 0;

bool pumpRunning = false;
bool manualPumpMode = false;
uint32_t pumpStartedAt = 0;
uint32_t lastPumpStoppedAt = 0;
bool cooldownStarted = false;
const char* lastPumpReason = "startup_safe_off";

uint8_t page = 0;
uint32_t lastPageChange = 0;
uint32_t lastLcdRefresh = 0;
bool showSyncConfirmation = false;
uint32_t syncConfirmedAt = 0;
bool initializing = true;
uint32_t lastSerialDiagnostic = 0;
uint32_t lastWifiAttempt = 0;
bool mdnsStarted = false;
bool wifiAttempted = false;
bool wifiReported = false;

// ----------------------------- Utilities -----------------------------

bool elapsed(uint32_t now, uint32_t since, uint32_t duration) {
  return static_cast<uint32_t>(now - since) >= duration;
}

uint32_t crc32(const uint8_t* data, size_t length) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < length; ++i) {
    crc ^= data[i];
    for (uint8_t bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ (0xEDB88320u & (-(crc & 1u)));
    }
  }
  return ~crc;
}

bool validThresholds(const Thresholds& value) {
  return isfinite(value.soilMin) && isfinite(value.soilMax) &&
         isfinite(value.lightMin) && isfinite(value.lightMax) &&
         value.soilMin >= 0.0 && value.soilMax <= 100.0 &&
         value.soilMin < value.soilMax && value.lightMin >= 0.0 &&
         value.lightMin < value.lightMax && value.lightMax <= BH1750_MAX_LUX;
}

bool validRecord(const PersistedThresholds& record) {
  if (record.magic != SETTINGS_MAGIC || !validThresholds(record.values)) return false;
  const uint32_t expected = crc32(reinterpret_cast<const uint8_t*>(&record), offsetof(PersistedThresholds, checksum));
  return expected == record.checksum;
}

bool readSlot(uint8_t slot, PersistedThresholds& result) {
  const char* key = slot == 0 ? "cfgA" : "cfgB";
  if (preferences.getBytesLength(key) != sizeof(PersistedThresholds)) return false;
  if (preferences.getBytes(key, &result, sizeof(result)) != sizeof(result)) return false;
  return validRecord(result);
}

bool validPlantName(const String& name) {
  const size_t length = name.length();
  if (length == 0 || length > MAX_PLANT_NAME_BYTES) return false;
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(name.c_str());
  if (bytes[0] == ' ' || bytes[length - 1] == ' ') return false;
  for (size_t i = 0; i < length;) {
    const uint8_t first = bytes[i++];
    if (first < 0x80) {
      if (first < 0x20 || first == 0x7f) return false;
      continue;
    }
    const unsigned count = first >= 0xc2 && first <= 0xdf ? 1 :
                           first >= 0xe0 && first <= 0xef ? 2 :
                           first >= 0xf0 && first <= 0xf4 ? 3 : 0;
    if (!count || i + count > length) return false;
    uint32_t code = first & (0x7f >> (count + 1));
    for (unsigned j = 0; j < count; ++j) {
      if ((bytes[i] & 0xc0) != 0x80) return false;
      code = (code << 6) | (bytes[i++] & 0x3f);
    }
    if ((count == 1 && code >= 0x80 && code <= 0x9f) ||
        (count == 2 && code < 0x800) || (count == 3 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) return false;
  }
  return true;
}

bool readPlantSlot(uint8_t slot, PersistedPlantConfig& result) {
  const char* key = slot == 0 ? "plantA" : "plantB";
  if (preferences.getBytesLength(key) != sizeof(result) ||
      preferences.getBytes(key, &result, sizeof(result)) != sizeof(result)) return false;
  if (result.magic != FINAL_SETTINGS_MAGIC || !validThresholds(result.values) ||
      result.plantName[MAX_PLANT_NAME_BYTES] != '\0') return false;
  const String name(result.plantName);
  return (name.length() == 0 || validPlantName(name)) &&
         result.checksum == crc32(reinterpret_cast<const uint8_t*>(&result), offsetof(PersistedPlantConfig, checksum));
}

void loadApprovedSettings() {
  configurationRevision = preferences.getUInt("cfgEpoch", 0);
  // This durable marker takes precedence over every older settings slot.
  if (preferences.getBool("plantCleared", false)) {
    configurationValid = false;
    configuredPlantName = "";
    thresholds = {0.0, 0.0, 0.0, 0.0};
    Serial.println("Settings: plant cleared; automatic irrigation disabled");
    return;
  }
  const uint8_t selected = preferences.getUChar("plantSlot", 0xff);
  PersistedPlantConfig finalRecord{};
  uint8_t finalSlot = selected;
  bool finalLoaded = selected <= 1 && readPlantSlot(selected, finalRecord);
  if (!finalLoaded) {
    PersistedPlantConfig a{}, b{};
    const bool validA = readPlantSlot(0, a);
    const bool validB = readPlantSlot(1, b);
    if (validA || validB) {
      finalSlot = validA && validB ? (static_cast<int32_t>(b.generation - a.generation) > 0 ? 1 : 0) : (validB ? 1 : 0);
      finalRecord = finalSlot == 0 ? a : b;
      finalLoaded = true;
    }
  }
  if (finalLoaded) {
    thresholds = finalRecord.values;
    configuredPlantName = finalRecord.plantName;
    activePlantSlot = finalSlot;
    plantConfigGeneration = finalRecord.generation;
    configurationValid = configuredPlantName.length() > 0;
    configurationStorageFault = !configurationValid;
    Serial.println("Settings: final plant configuration loaded");
    return;
  }
  legacySoilMin = preferences.getInt("soilMin", -1);
  legacyLightMin = preferences.getInt("lightMin", -1);
  uint8_t preferred = preferences.getUChar("cfgSlot", 0xFF);
  PersistedThresholds record{};
  bool loaded = preferred <= 1 && readSlot(preferred, record);
  uint8_t slot = preferred;
  if (!loaded) {
    PersistedThresholds a{};
    PersistedThresholds b{};
    const bool validA = readSlot(0, a);
    const bool validB = readSlot(1, b);
    if (validA || validB) {
      slot = validA && validB ? (static_cast<int32_t>(b.generation - a.generation) > 0 ? 1 : 0) : (validB ? 1 : 0);
      record = slot == 0 ? a : b;
      loaded = true;
    }
  }
  if (loaded) {
    thresholds = record.values;
    activeConfigSlot = slot;
    // Legacy records without a plant name cannot authorize irrigation.
    configurationValid = false;
    configurationStorageFault = true;
    Serial.println("Settings: valid four-threshold record loaded");
  } else {
    configurationStorageFault = preferences.isKey("plantA") || preferences.isKey("plantB") ||
                                preferences.isKey("cfgA") || preferences.isKey("cfgB");
    thresholds = {0.0, 0.0, 0.0, 0.0};
    activeConfigSlot = 0xFF;
    configurationValid = false;
    Serial.println("Settings: no approved four-threshold configuration; automatic irrigation disabled");
    if (legacySoilMin >= 0 || legacyLightMin >= 0) {
      Serial.println("Legacy two-threshold values retained for reference only; not used for irrigation");
    }
  }
}

bool erasePlantSlots() {
  const char* keys[] = {"plantA", "plantB", "plantSlot", "cfgA", "cfgB", "cfgSlot", "soilMin", "lightMin"};
  bool cleaned = true;
  for (const char* key : keys) {
    if (preferences.isKey(key) && !preferences.remove(key)) cleaned = false;
  }
  return cleaned;
}

bool advanceConfigurationRevision() {
  if (configurationRevision == UINT32_MAX) return false;
  const uint32_t next = configurationRevision + 1;
  if (preferences.putUInt("cfgEpoch", next) != sizeof(uint32_t)) return false;
  configurationRevision = next;
  return true;
}

bool persistSettingsAtomically(const Thresholds& candidate, const String& name) {
  if (!validThresholds(candidate) || !validPlantName(name)) return false;
  if (preferences.getBool("plantCleared", false) && !erasePlantSlots()) return false;
  const uint8_t target = activePlantSlot == 0 ? 1 : 0;
  PersistedPlantConfig record{};
  record.magic = FINAL_SETTINGS_MAGIC;
  record.generation = plantConfigGeneration + 1;
  record.values = candidate;
  name.toCharArray(record.plantName, sizeof(record.plantName));
  record.checksum = crc32(reinterpret_cast<const uint8_t*>(&record), offsetof(PersistedPlantConfig, checksum));

  const char* key = target == 0 ? "plantA" : "plantB";
  if (preferences.putBytes(key, &record, sizeof(record)) != sizeof(record)) return false;
  PersistedPlantConfig verify{};
  if (!readPlantSlot(target, verify) || memcmp(&verify, &record, sizeof(record)) != 0) return false;
  if (preferences.putUChar("plantSlot", target) != sizeof(uint8_t)) return false;
  if (preferences.getBool("plantCleared", false) && preferences.putBool("plantCleared", false) != 1) return false;

  // Publish the configuration in RAM only after the verified slot and selector persist.
  thresholds = candidate;
  configuredPlantName = name;
  activePlantSlot = target;
  plantConfigGeneration = record.generation;
  configurationValid = true;
  configurationStorageFault = false;
  return true;
}

// Commit the inhibit marker first. Old slots can never re-enable irrigation
// after this commit, even if cleanup is interrupted by power loss.
bool clearPlantConfiguration() {
  if (pumpRunning) stopPump("plant_removed");
  else {
    lastPumpStoppedAt = millis();
    cooldownStarted = true;
  }
  configurationValid = false;
  configurationStorageFault = true;
  configuredPlantName = "";
  thresholds = {0.0, 0.0, 0.0, 0.0};
  showSyncConfirmation = false;
  if (!advanceConfigurationRevision()) return false;
  if (preferences.putBool("plantCleared", true) != 1) return false;
  const bool cleaned = erasePlantSlots();
  activePlantSlot = 0xff;
  activeConfigSlot = 0xff;
  plantConfigGeneration = 0;
  configurationStorageFault = !cleaned;
  return cleaned;
}

bool parseStrictNumber(const String& input, double& value) {
  if (input.length() == 0) return false;
  const char* start = input.c_str();
  char* end = nullptr;
  value = strtod(start, &end);
  if (end == start || !isfinite(value)) return false;
  while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
  return *end == '\0';
}

String jsonNumber(double value) {
  // 17 significant digits round-trip an IEEE-754 double; settings responses
  // must never silently discard user-entered fractional precision.
  char formatted[32];
  snprintf(formatted, sizeof(formatted), "%.17g", value);
  return String(formatted);
}

String escapeJson(const String& value) {
  String out;
  out.reserve(value.length() + 4);
  for (size_t i = 0; i < value.length(); ++i) {
    const char c = value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (static_cast<uint8_t>(c) >= 0x20) out += c;
  }
  return out;
}

void addCorsHeaders() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET,POST,DELETE,OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
}

void sendJson(int code, const String& body) {
  addCorsHeaders();
  server.send(code, "application/json", body);
}

String thresholdsJson() {
  if (!configurationValid) return "\"soilMin\":null,\"soilMax\":null,\"lightMin\":null,\"lightMax\":null";
  return "\"soilMin\":" + jsonNumber(thresholds.soilMin) +
         ",\"soilMax\":" + jsonNumber(thresholds.soilMax) +
         ",\"lightMin\":" + jsonNumber(thresholds.lightMin) +
         ",\"lightMax\":" + jsonNumber(thresholds.lightMax);
}

// ----------------------------- Relay and safety -----------------------------

void relayOff() { digitalWrite(RELAY_PIN, HIGH); }
void relayOn() { digitalWrite(RELAY_PIN, LOW); }

void stopPump(const char* reason) {
  if (!pumpRunning) return;
  relayOff();
  pumpRunning = false;
  manualPumpMode = false;
  lastPumpStoppedAt = millis();
  cooldownStarted = true;
  lastPumpReason = reason;
  Serial.print("Pump OFF reason=");
  Serial.println(reason);
}

bool soilFresh(uint32_t now) {
  return soilValid && !elapsed(now, soilSampleAt, SOIL_MAX_AGE_MS);
}

bool lightFresh(uint32_t now) {
  return lightValid && !elapsed(now, lightSampleAt, LIGHT_MAX_AGE_MS);
}

bool environmentFresh(uint32_t now) {
  return environmentValid && !elapsed(now, environmentSampleAt, BME_MAX_AGE_MS);
}

SafetyFault safetyFault(uint32_t now) {
  if (!waterOK) return SafetyFault::WATER;
  // Before the first sample, the controller is initializing. Once sampled,
  // missing soil data prevents safe irrigation with a valid configuration.
  if (configurationValid && soilSampleAttempted && !soilFresh(now)) return SafetyFault::SOIL;
  return SafetyFault::NONE;
}

bool waterAvailableNow() {
  waterOK = digitalRead(FLOAT_PIN) == LOW;
  return waterOK;
}

bool activatePump(bool manual, String& errorCode) {
  const uint32_t now = millis();
  waterAvailableNow();
  if (!configurationValid) { errorCode = "configuration_required"; return false; }
  if (pumpRunning) { errorCode = "already_running"; return false; }
  if (cooldownStarted && !elapsed(now, lastPumpStoppedAt, AUTO_COOLDOWN_MS)) {
    errorCode = "cooldown_active";
    return false;
  }
  if (!waterOK) { errorCode = "water_unavailable"; return false; }
  if (!soilFresh(now)) { errorCode = "soil_sensor_unavailable"; return false; }
  relayOn();
  pumpRunning = true;
  manualPumpMode = manual;
  pumpStartedAt = now;
  lastPumpReason = manual ? "manual_start" : "automatic_soil_below_minimum";
  Serial.print("Pump ON mode=");
  Serial.print(manual ? "manual" : "auto");
  Serial.println(" reason=safety_checks_passed");
  return true;
}

void servicePumpInterlocks() {
  const uint32_t now = millis();
  waterAvailableNow();
  if (pumpRunning) {
    if (!waterOK) { stopPump("water_unavailable"); return; }
    if (!soilFresh(now)) { stopPump("soil_sensor_invalid_or_stale"); return; }
    if (!manualPumpMode && soilPercent >= thresholds.soilMax) { stopPump("soil_max_reached"); return; }
    if (elapsed(now, pumpStartedAt, PUMP_MAX_MS)) { stopPump("maximum_duration_reached"); return; }
  }
}

void servicePumpSafety() {
  servicePumpInterlocks();
  const uint32_t now = millis();
  if (pumpRunning) return;
  if (!configurationValid || !waterOK || !soilFresh(now)) return;
  if (soilPercent >= thresholds.soilMin) return;
  if (cooldownStarted && !elapsed(now, lastPumpStoppedAt, AUTO_COOLDOWN_MS)) return;
  String reason;
  activatePump(false, reason);
}

void stopPumpManually() {
  if (pumpRunning) stopPump("manual_stop");
  else {
    // Keep an explicit Stop from being immediately countermanded by auto mode.
    lastPumpStoppedAt = millis();
    cooldownStarted = true;
    lastPumpReason = "manual_stop_idle";
  }
  manualPumpMode = false;
}

void handlePumpControl() {
  servicePumpSafety();
  if (!server.hasArg("action")) {
    sendJson(400, "{\"success\":false,\"error\":\"missing_action\",\"pumpRunning\":false}");
    return;
  }
  String action = server.arg("action");
  action.toLowerCase();
  if (action == "off") {
    stopPumpManually();
    sendJson(200, "{\"success\":true,\"mode\":\"auto\",\"pumpRunning\":false}");
    return;
  }
  if (action != "on") {
    sendJson(400, "{\"success\":false,\"error\":\"action_must_be_on_or_off\",\"pumpRunning\":false}");
    return;
  }
  String errorCode;
  if (!activatePump(true, errorCode)) {
    Serial.print("Pump start rejected reason=");
    Serial.println(errorCode);
    sendJson(409, "{\"success\":false,\"error\":\"" + errorCode + "\",\"mode\":\"auto\",\"durationMs\":0,\"pumpRunning\":" + String(pumpRunning ? "true" : "false") + "}");
    return;
  }
  sendJson(200, "{\"success\":true,\"mode\":\"manual\",\"durationMs\":3000,\"pumpRunning\":true}");
}

// ----------------------------- API -----------------------------

void handleStatus() {
  const String ip = WiFi.localIP().toString();
  String body = "{\"status\":\"ok\",\"ip\":\"" + escapeJson(ip) + "\"";
  body += ",\"apiVersion\":2,\"configurationValid\":";
  body += configurationValid ? "true" : "false";
  body += ",\"capabilities\":[\"fourThresholds\",\"settingsPersistence\",\"pumpWaterInterlock\",\"soilSensorValidity\",\"lightRange\",\"plantName\",\"clearPlant\",\"conditionalSettings\"]";
  body += ",\"hardwareLimits\":{\"soilMin\":0,\"soilMax\":100,\"lightMin\":0,\"lightMax\":";
  body += jsonNumber(BH1750_MAX_LUX);
  body += ",\"bh1750Mode\":\"CONTINUOUS_HIGH_RES_MODE\",\"bh1750Mtreg\":69,\"soilDryRaw\":3000,\"soilWetRaw\":1300}";
  body += ",\"soilMin\":" + (configurationValid ? jsonNumber(thresholds.soilMin) : String("0"));
  body += ",\"soilMax\":" + (configurationValid ? jsonNumber(thresholds.soilMax) : String("0"));
  body += ",\"lightMin\":" + (configurationValid ? jsonNumber(thresholds.lightMin) : String("0"));
  body += ",\"lightMax\":" + (configurationValid ? jsonNumber(thresholds.lightMax) : String("0")) + "}";
  sendJson(200, body);
}

void handleSensors() {
  const uint32_t now = millis();
  const bool soilNowValid = soilFresh(now);
  const bool lightNowValid = lightValid && !elapsed(now, lightSampleAt, LIGHT_MAX_AGE_MS);
  const bool envNowValid = environmentValid && !elapsed(now, environmentSampleAt, BME_MAX_AGE_MS);
  const bool currentWater = waterAvailableNow();
  String body = "{\"soil1\":" + String(soilNowValid ? String(soilPercent) : String("null"));
  body += ",\"temperature\":" + String(envNowValid ? jsonNumber(temperatureC) : String("null"));
  body += ",\"humidity\":" + String(envNowValid ? jsonNumber(humidityPercent) : String("null"));
  body += ",\"light\":" + String(lightNowValid ? String(static_cast<unsigned long>(lround(luxValue))) : String("null"));
  body += ",\"lightStatus\":\"";
  if (!lightNowValid) body += "SENSOR_ERROR";
  else if (configurationValid && luxValue < thresholds.lightMin) body += "LOW";
  else if (configurationValid && luxValue > thresholds.lightMax) body += "HIGH";
  else body += "OK";
  body += "\",\"waterOK\":" + String(currentWater ? "true" : "false");
  body += ",\"pumpRunning\":" + String(pumpRunning ? "true" : "false");
  body += ",\"pumpMode\":\"" + String(manualPumpMode ? "manual" : "auto") + "\"}";
  sendJson(200, body);
}

void handleGetSettings() {
  String body = "{\"configured\":" + String(configurationValid ? "true" : "false") + ",";
  body += "\"configurationState\":\"" + String(configurationValid ? "configured" : configurationStorageFault ? "invalid" : "none") + "\",";
  body += "\"configurationRevision\":" + String(configurationRevision) + ",";
  body += thresholdsJson();
  body += ",\"plantName\":" + (configuredPlantName.length() ? "\"" + escapeJson(configuredPlantName) + "\"" : String("null"));
  if (!configurationValid) {
    body += ",\"legacySoilMin\":" + String(legacySoilMin);
    body += ",\"legacyLightMin\":" + String(legacyLightMin);
  }
  body += "}";
  sendJson(200, body);
}

void handleClearSettings() {
  // Repeating an already committed clear is safe and does not advance the revision.
  if (!configurationValid && preferences.getBool("plantCleared", false)) {
    if (pumpRunning) stopPump("plant_removed");
    if (!erasePlantSlots()) {
      configurationStorageFault = true;
      sendJson(500, "{\"success\":false,\"error\":\"settings_clear_failed\"}");
      return;
    }
    configurationStorageFault = false;
    sendJson(200, "{\"success\":true,\"configurationState\":\"none\"}");
    return;
  }
  double expectedRevision = -1;
  if (!server.hasArg("expectedRevision") || !parseStrictNumber(server.arg("expectedRevision"), expectedRevision) ||
      expectedRevision != static_cast<double>(configurationRevision)) {
    sendJson(409, "{\"success\":false,\"error\":\"configuration_changed\"}");
    return;
  }
  // Compare the confirmed configuration before clearing. A second phone may
  // have changed it since the requesting phone last refreshed.
  if (configurationValid) {
    const char* names[] = {"soilMin", "soilMax", "lightMin", "lightMax"};
    double values[4]{};
    for (uint8_t i = 0; i < 4; ++i) {
      if (!server.hasArg(names[i]) || !parseStrictNumber(server.arg(names[i]), values[i])) {
        sendJson(400, "{\"success\":false,\"error\":\"invalid_expected_configuration\"}");
        return;
      }
    }
    if (!server.hasArg("plantName") || server.arg("plantName") != configuredPlantName ||
        values[0] != thresholds.soilMin || values[1] != thresholds.soilMax ||
        values[2] != thresholds.lightMin || values[3] != thresholds.lightMax) {
      sendJson(409, "{\"success\":false,\"error\":\"configuration_changed\"}");
      return;
    }
  }
  if (!clearPlantConfiguration()) {
    sendJson(500, "{\"success\":false,\"error\":\"settings_clear_failed\"}");
    return;
  }
  sendJson(200, "{\"success\":true,\"configurationState\":\"none\"}");
}

void handleUpdateSettings() {
  // Flash writes can stall execution. Defer them until the relay is off.
  servicePumpInterlocks();
  if (pumpRunning) {
    sendJson(409, "{\"success\":false,\"error\":\"pump_running\"}");
    return;
  }
  if (server.hasArg("expectedRevision")) {
    double expectedRevision = -1;
    if (!parseStrictNumber(server.arg("expectedRevision"), expectedRevision) ||
        expectedRevision != static_cast<double>(configurationRevision)) {
      sendJson(409, "{\"success\":false,\"error\":\"configuration_changed\"}");
      return;
    }
  }
  const char* names[] = {"soilMin", "soilMax", "lightMin", "lightMax"};
  double values[4]{};
  for (uint8_t i = 0; i < 4; ++i) {
    if (!server.hasArg(names[i]) || !parseStrictNumber(server.arg(names[i]), values[i])) {
      sendJson(400, "{\"success\":false,\"error\":\"invalid_or_missing_numeric_field\",\"field\":\"" + String(names[i]) + "\"}");
      return;
    }
  }
  Thresholds candidate{values[0], values[1], values[2], values[3]};
  if (!validThresholds(candidate)) {
    sendJson(400, "{\"success\":false,\"error\":\"thresholds_out_of_range_or_order\",\"soilMin\":0,\"soilMax\":100,\"lightMin\":0,\"lightMax\":" + jsonNumber(BH1750_MAX_LUX) + "}");
    return;
  }

  // An omitted name preserves the current name for the controller settings editor.
  const bool hasPlantName = server.hasArg("plantName");
  const String candidateName = hasPlantName ? server.arg("plantName") : configuredPlantName;
  if (!validPlantName(candidateName)) {
    sendJson(400, "{\"success\":false,\"error\":\"invalid_plant_name\"}");
    return;
  }
  // Validate completely before touching persistent or active settings.
  if (!advanceConfigurationRevision() || !persistSettingsAtomically(candidate, candidateName)) {
    sendJson(500, "{\"success\":false,\"error\":\"settings_persistence_failed\"}");
    Serial.println("Settings save failed; active configuration unchanged");
    return;
  }

  // Updating thresholds cannot start the pump from the request handler.
  // A cooldown prevents a just-committed low minimum from firing immediately.
  lastPumpStoppedAt = millis();
  cooldownStarted = true;
  lastPumpReason = "settings_changed_cooldown";
  String body = "{\"success\":true,\"configured\":true," + thresholdsJson() +
                ",\"plantName\":" + (configuredPlantName.length() ? "\"" + escapeJson(configuredPlantName) + "\"" : String("null")) + "}";
  // Only a successful write containing the plant name is a plant sync.
  sendJson(200, body);
  showSyncConfirmation = hasPlantName && configuredPlantName.length() > 0;
  syncConfirmedAt = millis();
  Serial.print("Settings persisted soilMin="); Serial.print(thresholds.soilMin, 3);
  Serial.print(" soilMax="); Serial.print(thresholds.soilMax, 3);
  Serial.print(" lightMin="); Serial.print(thresholds.lightMin, 3);
  Serial.print(" lightMax="); Serial.println(thresholds.lightMax, 3);
}

void handleOptions() { addCorsHeaders(); server.send(204); }

void handleNotFound() {
  sendJson(404, "{\"error\":\"not_found\"}");
}

// ----------------------------- Sensors, LCD and RGB -----------------------------

void readSensors() {
  const uint32_t now = millis();
  if (!elapsed(now, lastSensorSampleAt, SENSOR_SAMPLE_MS)) return;
  lastSensorSampleAt = now;

  soilRaw = analogRead(SOIL_PIN);
  soilSampleAttempted = true;
  // Reject ADC rails as likely open/short wiring. Plausible values outside
  // calibration endpoints remain valid and may legitimately map to 0 or 100%.
  soilValid = soilRaw > 10 && soilRaw < 4090;
  if (soilValid && SOIL_DRY_RAW != SOIL_WET_RAW) {
    long mapped = map(soilRaw, SOIL_DRY_RAW, SOIL_WET_RAW, 0, 100);
    soilPercent = static_cast<int>(constrain(mapped, 0L, 100L));
    soilSampleAt = now;
  }
  servicePumpInterlocks();

  if (bmeDetected) {
    const double newTemperature = bme.readTemperature();
    servicePumpInterlocks();
    const double newHumidity = bme.readHumidity();
    servicePumpInterlocks();
    environmentValid = isfinite(newTemperature) && newTemperature >= -40.0 && newTemperature <= 85.0 &&
                        isfinite(newHumidity) && newHumidity >= 0.0 && newHumidity <= 100.0;
    if (environmentValid) {
      temperatureC = newTemperature;
      humidityPercent = newHumidity;
      environmentSampleAt = now;
    }
  }

  if (bh1750Detected && lightMeter.measurementReady()) {
    const float reading = lightMeter.readLightLevel();
    servicePumpInterlocks();
    lightValid = isfinite(reading) && reading >= 0.0f && static_cast<double>(reading) < BH1750_MAX_LUX;
    if (lightValid) {
      luxValue = static_cast<double>(reading);
      lightSampleAt = millis();
    }
  }
}

// RGB owns LEDC channels 0, 2 and 4. No other sketch component uses LEDC.
static constexpr uint32_t RGB_PWM_HZ = 5000;
static constexpr uint8_t RGB_PWM_BITS = 8;
static constexpr uint8_t RGB_FULL_DUTY = 255;
// 20% of the 8-bit duty range. Adjust this value for physical calibration.
static constexpr uint8_t ORANGE_GREEN_DUTY = 51;
static constexpr uint8_t RGB_RED_CHANNEL = 0;
static constexpr uint8_t RGB_GREEN_CHANNEL = 2;
static constexpr uint8_t RGB_BLUE_CHANNEL = 4;
bool rgbPwmReady = false;
uint8_t commandedRedDuty = 0;
uint8_t commandedGreenDuty = 0;
uint8_t commandedBlueDuty = 0;

void initializeRgbPwm() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  const bool red = ledcAttachChannel(RED_PIN, RGB_PWM_HZ, RGB_PWM_BITS, RGB_RED_CHANNEL);
  const bool green = ledcAttachChannel(GREEN_PIN, RGB_PWM_HZ, RGB_PWM_BITS, RGB_GREEN_CHANNEL);
  const bool blue = ledcAttachChannel(BLUE_PIN, RGB_PWM_HZ, RGB_PWM_BITS, RGB_BLUE_CHANNEL);
  rgbPwmReady = red && green && blue;
  if (!rgbPwmReady) {
    if (red) ledcDetach(RED_PIN);
    if (green) ledcDetach(GREEN_PIN);
    if (blue) ledcDetach(BLUE_PIN);
  }
#else
  const double red = ledcSetup(RGB_RED_CHANNEL, RGB_PWM_HZ, RGB_PWM_BITS);
  const double green = ledcSetup(RGB_GREEN_CHANNEL, RGB_PWM_HZ, RGB_PWM_BITS);
  const double blue = ledcSetup(RGB_BLUE_CHANNEL, RGB_PWM_HZ, RGB_PWM_BITS);
  rgbPwmReady = red > 0 && green > 0 && blue > 0;
  if (rgbPwmReady) {
    ledcAttachPin(RED_PIN, RGB_RED_CHANNEL);
    ledcAttachPin(GREEN_PIN, RGB_GREEN_CHANNEL);
    ledcAttachPin(BLUE_PIN, RGB_BLUE_CHANNEL);
  }
#endif
  if (!rgbPwmReady) {
    // Preserve binary RGB output if PWM resources cannot be allocated.
    pinMode(RED_PIN, OUTPUT);
    pinMode(GREEN_PIN, OUTPUT);
    pinMode(BLUE_PIN, OUTPUT);
  }
}

void setRgbDuty(uint8_t red, uint8_t green, uint8_t blue) {
  commandedRedDuty = red;
  commandedGreenDuty = green;
  commandedBlueDuty = blue;
  if (rgbPwmReady) {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
    ledcWrite(RED_PIN, red);
    ledcWrite(GREEN_PIN, green);
    ledcWrite(BLUE_PIN, blue);
#else
    ledcWrite(RGB_RED_CHANNEL, red);
    ledcWrite(RGB_GREEN_CHANNEL, green);
    ledcWrite(RGB_BLUE_CHANNEL, blue);
#endif
  } else {
    digitalWrite(RED_PIN, red >= 128 ? HIGH : LOW);
    digitalWrite(GREEN_PIN, green >= 128 ? HIGH : LOW);
    digitalWrite(BLUE_PIN, blue >= 128 ? HIGH : LOW);
  }
}

void setColor(bool red, bool green, bool blue) {
  setRgbDuty(red ? RGB_FULL_DUTY : 0, green ? RGB_FULL_DUTY : 0, blue ? RGB_FULL_DUTY : 0);
}

bool syncConfirmationActive(uint32_t now) {
  return showSyncConfirmation && !elapsed(now, syncConfirmedAt, SYNC_CONFIRM_MS);
}

bool growthDataReady(uint32_t now) {
  return !initializing && configurationValid && configuredPlantName.length() > 0 &&
         soilFresh(now) && lightFresh(now) && environmentFresh(now);
}

bool soilOutsideGrowthTargets(uint32_t now) {
  return configurationValid && soilFresh(now) &&
         (soilPercent < thresholds.soilMin || soilPercent > thresholds.soilMax);
}

bool lightOutsideGrowthTargets(uint32_t now) {
  return configurationValid && lightFresh(now) && isfinite(luxValue) &&
         (luxValue < thresholds.lightMin || luxValue > thresholds.lightMax);
}

bool outsideGrowthTargets(uint32_t now) {
  return soilOutsideGrowthTargets(now) || lightOutsideGrowthTargets(now);
}

RgbState rgbStateFor(uint32_t now) {
  // Strict priority: red > blue > purple > white > orange > green.
  if (safetyFault(now) != SafetyFault::NONE) return RgbState::RED;
  if (pumpRunning) return RgbState::BLUE;
  if (syncConfirmationActive(now)) return RgbState::PURPLE;
  if (!growthDataReady(now)) return RgbState::WHITE;
  if (outsideGrowthTargets(now)) return RgbState::ORANGE;
  return RgbState::GREEN;
}

void updateRgb() {
  switch (rgbStateFor(millis())) {
    case RgbState::RED:    setColor(true, false, false); break;
    case RgbState::BLUE:   setColor(false, false, true); break;
    case RgbState::PURPLE: setColor(true, false, true); break;
    case RgbState::WHITE:  setColor(true, true, true); break;
    case RgbState::ORANGE: setRgbDuty(RGB_FULL_DUTY, ORANGE_GREEN_DUTY, 0); break;
    case RgbState::GREEN:  setColor(false, true, false); break;
  }
}

const char* rgbStateName(RgbState state) {
  switch (state) {
    case RgbState::RED: return "red";
    case RgbState::BLUE: return "blue";
    case RgbState::PURPLE: return "purple";
    case RgbState::WHITE: return "white";
    case RgbState::ORANGE: return "orange";
    case RgbState::GREEN: return "green";
  }
  return "unknown";
}

char desiredLcdRows[4][21] = {};
char renderedLcdRows[4][20] = {};

void writeLcdRow(uint8_t row, const String& value) {
  for (uint8_t col = 0; col < 20; ++col) {
    desiredLcdRows[row][col] = col < value.length() ? value[col] : ' ';
  }
  desiredLcdRows[row][20] = '\0';
}

// Render at most a few changed characters per pass. No LCD clear is needed
// when switching pages or displaying an override.
void flushLcdStep() {
  for (uint8_t row = 0; row < 4; ++row) {
    for (uint8_t col = 0; col < 20; ++col) {
      if (renderedLcdRows[row][col] == desiredLcdRows[row][col]) continue;
      lcd.setCursor(col, row);
      uint8_t written = 0;
      while (col < 20 && written < LCD_CHARS_PER_STEP &&
             renderedLcdRows[row][col] != desiredLcdRows[row][col]) {
        lcd.write(static_cast<uint8_t>(desiredLcdRows[row][col]));
        renderedLcdRows[row][col] = desiredLcdRows[row][col];
        ++col;
        ++written;
      }
      return;
    }
  }
}

// Standard HD44780 character ROMs do not support UTF-8. Keep the full name
// in storage/API and show one placeholder per non-ASCII code point on LCD.
String lcdPlantName(uint32_t now) {
  if (!configuredPlantName.length()) return "Plant: not set";
  String display = "Plant: ";
  for (size_t i = 0; i < configuredPlantName.length();) {
    const uint8_t c = static_cast<uint8_t>(configuredPlantName[i++]);
    if (c < 0x80) display += static_cast<char>(c);
    else {
      display += '?';
      while (i < configuredPlantName.length() &&
             (static_cast<uint8_t>(configuredPlantName[i]) & 0xc0) == 0x80) ++i;
    }
  }
  if (display.length() <= 20) return display;
  display += "   ";
  const size_t start = (now / LCD_NAME_STEP_MS) % display.length();
  String window;
  for (size_t i = 0; i < 20; ++i) window += display[(start + i) % display.length()];
  return window;
}

String lcdNumber(double value) {
  char formatted[20];
  snprintf(formatted, sizeof(formatted), "%.6g", value);
  return String(formatted);
}

DisplayMode lastDisplayMode = DisplayMode::PAGES;
SafetyFault lastDisplayFault = SafetyFault::NONE;

String growthStatus(uint32_t now) {
  if (!growthDataReady(now)) return "Data pending";
  if (soilPercent < thresholds.soilMin) return "Soil low";
  if (soilPercent > thresholds.soilMax) return "Soil high";
  // Light describes the current reading, including at night.
  if (luxValue < thresholds.lightMin) return "Lux low now";
  if (luxValue > thresholds.lightMax) return "Lux high now";
  return "Optimal";
}

String lcdSoilRange() {
  char line[32];
  // Reduce display precision only when necessary to fit the 20-column LCD.
  for (int precision = 6; precision >= 2; --precision) {
    snprintf(line, sizeof(line), "Soil: %.*g - %.*g%%",
             precision, thresholds.soilMin, precision, thresholds.soilMax);
    if (strlen(line) <= 20) return String(line);
  }
  snprintf(line, sizeof(line), "S %.2g-%.2g%%", thresholds.soilMin, thresholds.soilMax);
  return String(line);
}

void updateLcd() {
  const uint32_t now = millis();
  const SafetyFault fault = safetyFault(now);
  if (fault != SafetyFault::NONE || (showSyncConfirmation && !syncConfirmationActive(now))) {
    showSyncConfirmation = false;
  }
  const DisplayMode mode = fault != SafetyFault::NONE ? DisplayMode::WARNING :
                           syncConfirmationActive(now) ? DisplayMode::SYNC : DisplayMode::PAGES;
  const bool changed = mode != lastDisplayMode || fault != lastDisplayFault;
  if (changed && mode == DisplayMode::PAGES) lastPageChange = now;
  lastDisplayMode = mode;
  lastDisplayFault = fault;

  if (mode == DisplayMode::PAGES && elapsed(now, lastPageChange, LCD_PAGE_MS)) {
    const uint32_t steps = static_cast<uint32_t>(now - lastPageChange) / LCD_PAGE_MS;
    page = (page + steps % 5) % 5;
    lastPageChange += steps * LCD_PAGE_MS;
  }

  if (changed || elapsed(now, lastLcdRefresh, LCD_REFRESH_MS)) {
    lastLcdRefresh = now;
    if (mode == DisplayMode::WARNING) {
      writeLcdRow(0, "!!!!  WARNING  !!!!");
      writeLcdRow(1, fault == SafetyFault::WATER ? "Water Tank Empty" : "Soil Sensor Fault");
      writeLcdRow(2, "Pump Disabled");
      writeLcdRow(3, fault == SafetyFault::WATER ? "Refill Water Tank" : "Check Soil Sensor");
    } else if (mode == DisplayMode::SYNC) {
      writeLcdRow(0, "--- SYNC SUCCESS ---");
      writeLcdRow(1, lcdPlantName(now));
      writeLcdRow(2, "Settings Saved");
      writeLcdRow(3, "Controller Updated");
    } else if (page == 0) {
      writeLcdRow(0, "--- FLORASENSE ---");
      writeLcdRow(1, configurationValid ? lcdPlantName(now) : "No plant configured");
      writeLcdRow(2, "Status: " + growthStatus(now));
      writeLcdRow(3, !configurationValid ? "Config: Missing" :
                     configuredPlantName.length() ? "Config: Saved" : "Config: Name missing");
    } else if (page == 1) {
      writeLcdRow(0, "--- LIVE SENSORS ---");
      writeLcdRow(1, soilFresh(now) ? "Soil: " + String(soilPercent) + "%" : "Soil: --");
      writeLcdRow(2, lightFresh(now) ? "Light: " + String(luxValue, 0) + " lx" : "Light: --");
      if (environmentFresh(now)) {
        writeLcdRow(3, "Temp:" + String(temperatureC, 1) + "C RH:" + String(humidityPercent, 0) + "%");
      } else writeLcdRow(3, "Temp: -- RH: --");
    } else if (page == 2) {
      writeLcdRow(0, "-- GROWTH TARGETS --");
      writeLcdRow(1, configurationValid ? lcdSoilRange() : "Soil: --");
      writeLcdRow(2, configurationValid ? "Min " + lcdNumber(thresholds.lightMin) + " lx" : "Light min: --");
      writeLcdRow(3, configurationValid ? "Max " + lcdNumber(thresholds.lightMax) + " lx" : "Light max: --");
    } else if (page == 3) {
      writeLcdRow(0, "---- IRRIGATION ----");
      writeLcdRow(1, waterOK ? "Water Tank: OK" : "Water Tank: Empty");
      writeLcdRow(2, pumpRunning ? "Pump: ON" : "Pump: OFF");
      writeLcdRow(3, manualPumpMode ? "Mode: MANUAL" : "Mode: AUTO");
    } else {
      const bool connected = WiFi.status() == WL_CONNECTED;
      writeLcdRow(0, "--- CONNECTIVITY ---");
      writeLcdRow(1, connected ? "WiFi: Connected" : "WiFi: Disconnected");
      writeLcdRow(2, connected ? "IP: " + WiFi.localIP().toString() : "IP: --");
      writeLcdRow(3, !configurationValid ? "Config: Missing" :
                     configuredPlantName.length() ? "Config: Saved" : "Config: Name missing");
    }
  }
  flushLcdStep();
}

void printDiagnostics() {
  const uint32_t now = millis();
  if (!elapsed(now, lastSerialDiagnostic, SERIAL_DIAGNOSTIC_MS)) return;
  lastSerialDiagnostic = now;
  Serial.print("API="); Serial.print(API_VERSION);
  Serial.print(" configValid="); Serial.print(configurationValid ? "true" : "false");
  Serial.print(" soilValid="); Serial.print(soilFresh(now) ? "true" : "false");
  Serial.print(" soilRaw="); Serial.print(soilRaw);
  Serial.print(" soilPct="); if (soilFresh(now)) Serial.print(soilPercent); else Serial.print("unavailable");
  Serial.print(" lightValid="); Serial.print(lightValid && !elapsed(now, lightSampleAt, LIGHT_MAX_AGE_MS) ? "true" : "false");
  Serial.print(" lux="); if (lightValid) Serial.print(luxValue, 1); else Serial.print("unavailable");
  Serial.print(" bmeValid="); Serial.print(environmentValid ? "true" : "false");
  Serial.print(" rgb="); Serial.print(rgbStateName(rgbStateFor(now)));
  Serial.print(" rgbPwm="); Serial.print(rgbPwmReady ? "ready" : "binary_fallback");
  Serial.print(" rgbDuty_R="); Serial.print(commandedRedDuty);
  Serial.print(" rgbDuty_G="); Serial.print(commandedGreenDuty);
  Serial.print(" rgbDuty_B="); Serial.print(commandedBlueDuty);
  Serial.print(" soilOutside="); Serial.print(soilOutsideGrowthTargets(now) ? "true" : "false");
  Serial.print(" lightOutside="); Serial.print(lightOutsideGrowthTargets(now) ? "true" : "false");
  Serial.print(" water="); Serial.print(waterOK ? "available" : "empty");
  Serial.print(" pump="); Serial.print(pumpRunning ? (manualPumpMode ? "manual" : "auto") : "off");
  Serial.print(" pumpReason="); Serial.print(lastPumpReason);
  if (configurationValid) {
    Serial.print(" targets="); Serial.print(thresholds.soilMin, 2); Serial.print("-"); Serial.print(thresholds.soilMax, 2);
    Serial.print(" soil / "); Serial.print(thresholds.lightMin, 2); Serial.print("-"); Serial.print(thresholds.lightMax, 2); Serial.print(" lux");
  }
  Serial.println();
}

// ----------------------------- Network and setup -----------------------------

void startWifiIfConfigured() {
  if (wifiAttempted || WiFi.status() == WL_CONNECTED) return;
  if (strcmp(ssid, "YOUR_WIFI_SSID") == 0 || strlen(ssid) == 0) return;
  wifiAttempted = true;
  lastWifiAttempt = millis();
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  Serial.println("Wi-Fi connection started");
}

void setup() {
  // Set active-LOW relay's output latch OFF before enabling output mode.
  digitalWrite(RELAY_PIN, HIGH);
  pinMode(RELAY_PIN, OUTPUT);
  relayOff();
  pumpRunning = false;
  manualPumpMode = false;

  pinMode(FLOAT_PIN, INPUT_PULLUP);
  pinMode(SOIL_PIN, INPUT);
  pinMode(RED_PIN, OUTPUT); pinMode(GREEN_PIN, OUTPUT); pinMode(BLUE_PIN, OUTPUT);
  initializeRgbPwm();
  waterOK = digitalRead(FLOAT_PIN) == LOW;
  updateRgb();

  Serial.begin(115200);
  Serial.println("FloraSense firmware API v2; startup relay safe-OFF");
  preferences.begin("flora1", false);
  loadApprovedSettings();

  Wire.begin(SDA_PIN, SCL_PIN);
  lcd.begin(20, 4);

  bh1750Detected = lightMeter.begin(BH1750::CONTINUOUS_HIGH_RES_MODE, BH1750_ADDR, &Wire);
  if (bh1750Detected) bh1750Detected = lightMeter.setMTreg(FLORASENSE_BH1750_MTREG);
  Serial.print("BH1750 "); Serial.print(bh1750Detected ? "ready" : "unavailable");
  Serial.println(" mode=CONTINUOUS_HIGH_RES_MODE MTreg=69");
  bmeDetected = bme.begin(0x76, &Wire);
  Serial.println(bmeDetected ? "BME280 found at 0x76" : "BME280 unavailable at 0x76");

  waterOK = digitalRead(FLOAT_PIN) == LOW;
  startWifiIfConfigured();

  server.on("/status", HTTP_GET, handleStatus);
  server.on("/sensors", HTTP_GET, handleSensors);
  server.on("/settings", HTTP_GET, handleGetSettings);
  server.on("/settings", HTTP_POST, handleUpdateSettings);
  server.on("/settings", HTTP_DELETE, handleClearSettings);
  server.on("/pump", HTTP_POST, handlePumpControl);
  server.onNotFound(handleNotFound);
  server.on("/status", HTTP_OPTIONS, handleOptions);
  server.on("/sensors", HTTP_OPTIONS, handleOptions);
  server.on("/settings", HTTP_OPTIONS, handleOptions);
  server.on("/pump", HTTP_OPTIONS, handleOptions);
  server.begin();
  Serial.println("HTTP server started on port 80");
  lastPageChange = millis();
  initializing = false;
}

void loop() {
  // Recheck the hardware interlock around the synchronous HTTP handler and
  // sensor/display work. This is cooperative safety, not a hard-real-time ISR.
  servicePumpSafety();
  server.handleClient();
  servicePumpInterlocks();

  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiReported) {
      wifiReported = true;
      Serial.print("Wi-Fi connected; IP="); Serial.println(WiFi.localIP());
    }
    if (!mdnsStarted) {
      mdnsStarted = MDNS.begin(MDNS_HOST);
      Serial.println(mdnsStarted ? "mDNS started: florasense.local" : "mDNS start failed");
    }
  } else {
    wifiReported = false;
    mdnsStarted = false;
    if (wifiAttempted && elapsed(millis(), lastWifiAttempt, 5000)) {
      wifiAttempted = false;
      startWifiIfConfigured();
    }
  }

  waterAvailableNow();
  readSensors();
  servicePumpSafety();
  updateRgb();
  updateLcd();
  servicePumpInterlocks();
  printDiagnostics();
  servicePumpInterlocks();
  delay(1);
}
