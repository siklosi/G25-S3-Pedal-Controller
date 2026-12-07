#include "Pedal.h"
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <Joystick_ESP32S2.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <Update.h>
#include <USB.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <WiFiManager.h>
#include <esp_timer.h>

// --- DEFINITIONS ---
#define PIN_GAS 4
#define PIN_BRAKE 5
#define PIN_CLUTCH 6

// --- GLOBALS ---
// 3 Axes (X, Y, Z), 0 buttons, 0 hats
Joystick_ Joystick(JOYSTICK_DEFAULT_REPORT_ID, JOYSTICK_TYPE_JOYSTICK, 0, 0,
                   true, true, true,     // X, Y, Z
                   false, false, false,  // Rx, Ry, Rz
                   false, false,         // Rudder, Throttle
                   false, false, false); // Accelerator, Brake, Steering

// Fixed-size log ring. A growing String here reallocated ~2 KB on every
// message and fragmented the heap on a device that runs for weeks.
char sysLogBuf[2048];
size_t sysLogLen = 0;

void logMsg(const String &s) {
  char line[160];
  int n = snprintf(line, sizeof(line), "%lu: %s\n", (unsigned long)millis(),
                   s.c_str());
  if (n <= 0)
    return;
  size_t len = (size_t)n;
  if (len >= sizeof(line))
    len = sizeof(line) - 1;

  if (sysLogLen + len > sizeof(sysLogBuf) - 1) {
    size_t drop = (sysLogLen + len) - (sizeof(sysLogBuf) - 1);
    if (drop > sysLogLen)
      drop = sysLogLen;
    memmove(sysLogBuf, sysLogBuf + drop, sysLogLen - drop);
    sysLogLen -= drop;
  }
  memcpy(sysLogBuf + sysLogLen, line, len);
  sysLogLen += len;
  sysLogBuf[sysLogLen] = '\0';

  Serial0.print(line);
}

WebServer server(80);
WebSocketsServer webSocket = WebSocketsServer(81);
WiFiManager wm;

// Pedals
Pedal pedalGas(PIN_GAS, 0);
Pedal pedalBrake(PIN_BRAKE, 1);
Pedal pedalClutch(PIN_CLUTCH, 2);

// Threading
TaskHandle_t TaskSensorHandle;
QueueHandle_t qPedalData;
SemaphoreHandle_t configMutex = NULL;

// Output to HID: Verified in TaskSensor
int customCurves[4][11] = {{0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100},
                           {0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100},
                           {0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100},
                           {0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100}};

struct PedalData {
  int gasRaw, brakeRaw, clutchRaw;
  int gasOut, brakeOut, clutchOut;
};

// --- AUTO CALIBRATION ---
// While calActive is set the sensor task tracks the extremes every pedal
// reaches, so the user can just press all three pedals a few times.
volatile bool calActive = false;
int calRest[3] = {0, 0, 0};                        // reading when Start was hit
int calSeenMin[3] = {4095, 4095, 4095};
int calSeenMax[3] = {0, 0, 0};
// Resting noise band, sampled in the first moments after arming (feet off).
// Without it "min" ends up on the lowest noise spike and the pedal never
// actually reads 0 at rest.
unsigned long calStartMs = 0;
int calRestLo[3] = {0, 0, 0};
int calRestHi[3] = {0, 0, 0};
// A real pedal sweep covers thousands of counts. Anything smaller is noise
// (an unplugged sensor floats and can wander ~150 counts), so it is refused
// instead of being written in as "full travel".
const int CAL_MIN_SPAN = 1200;

// --- WEB OTA CREDENTIALS ---
// Change these before publishing your own build; they only guard the upload
// endpoint (the rest of the UI stays open on the local network).
const char *OTA_USER = "admin";
const char *OTA_PASS = "g25ota";

// Served when LittleFS has no index.html (erased or freshly formatted
// partition). Without it the Web UI is simply gone and the only way back is a
// USB cable, even though /update could still fix it over Wi-Fi.
static const char FALLBACK_HTML[] PROGMEM = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>G25 S3 Pedals</title>
<style>body{font-family:system-ui,sans-serif;background:#111;color:#eee;max-width:36rem;margin:3rem auto;padding:0 1rem;line-height:1.5}
code{background:#222;padding:.1rem .3rem;border-radius:3px}input{margin-top:1rem}
button{background:#4da3ff;color:#111;border:0;padding:.6rem 1.2rem;border-radius:6px;font-weight:600;cursor:pointer;margin-top:1rem}
</style></head><body>
<h1>Web interface missing</h1>
<p>The controller is running, but <code>index.html</code> is not on flash.
Upload a fresh <code>littlefs.bin</code> to restore it.</p>
<form method="POST" action="/update" enctype="multipart/form-data">
<input type="file" name="update" accept=".bin" required><br>
<button type="submit">Upload &amp; Flash</button></form>
<p>Calibration and profiles are stored separately and are not affected.</p>
<p>Sign in as <code>admin</code> with the password set in the firmware.</p>
</body></html>)HTML";

// Anything that writes flash or changes the pedals for good asks for it.
// Live tuning (persistent=false) stays open so the sliders work immediately.
bool requireAuth() {
  if (server.authenticate(OTA_USER, OTA_PASS))
    return true;
  server.requestAuthentication();
  logMsg("Request rejected: bad or missing password");
  return false;
}

// WiFi Config
// Managed by WiFiManager

// --- CONFIGURATION ---
const char *configPath = "/config.json";
const char *NVS_NS_CFG = "g25_cfg";
const char *NVS_KEY_ACTIVE = "active";
const char *NVS_NS_PROF = "g25_prof";
const char *NVS_KEY_INDEX = "manifest";
const int MAX_PROFILES = 16;
bool fsMounted = false;

// Forward declarations of helper functions
void applyConfigDoc(const JsonDocument &doc);
void serializeConfigDoc(JsonDocument &doc);
bool saveConfig();

void loadConfig() {
  Preferences prefs;
  prefs.begin(NVS_NS_CFG, true);
  String activeJson = prefs.getString(NVS_KEY_ACTIVE, "");
  prefs.end();

  if (activeJson.length() > 0) {
    DynamicJsonDocument doc(4096);
    DeserializationError err = deserializeJson(doc, activeJson);
    if (!err) {
      applyConfigDoc(doc);
      logMsg("Config loaded from NVS");
      return;
    }
    logMsg("NVS JSON Deserialize error: " + String(err.c_str()));
  }

  // One-time migration from LittleFS /config.json if present
  if (!fsMounted || !LittleFS.exists(configPath)) {
    logMsg("No config in NVS or LittleFS, using defaults");
    return;
  }

  File f = LittleFS.open(configPath, "r");
  if (!f) {
    logMsg("Failed to open LittleFS config for migration");
    return;
  }

  DynamicJsonDocument doc(4096);
  DeserializationError err = deserializeJson(doc, f);
  f.close();

  if (err) {
    logMsg("LittleFS JSON Deserialize error: " + String(err.c_str()));
    return;
  }

  applyConfigDoc(doc);
  if (saveConfig()) {
    logMsg("Migrated /config.json from LittleFS to NVS");
  }
}

bool saveConfig() {
  DynamicJsonDocument doc(4096);
  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);
  serializeConfigDoc(doc);
  if (configMutex != NULL)
    xSemaphoreGive(configMutex);

  String out;
  if (serializeJson(doc, out) == 0) {
    logMsg("FAILED to serialize config JSON");
    return false;
  }

  Preferences prefs;
  if (!prefs.begin(NVS_NS_CFG, false)) {
    logMsg("FAILED to open NVS namespace for writing");
    return false;
  }
  size_t written = prefs.putString(NVS_KEY_ACTIVE, out);
  prefs.end();

  if (written == 0) {
    logMsg("FAILED to write config to NVS");
    return false;
  }

  logMsg("Config saved to NVS.");
  return true;
}

// Helper to apply JSON to Pedals and custom curves
void applyConfigDoc(const JsonDocument &doc) {
  JsonArrayConst customs = doc["customs"];
  if (!customs.isNull() && customs.size() == 4) {
    for (int i = 0; i < 4; i++) {
      JsonArrayConst pts = customs[i];
      if (!pts.isNull() && pts.size() == 11) {
        for (int j = 0; j < 11; j++)
          customCurves[i][j] = pts[j];
      }
    }
  }

  auto loadOne = [](Pedal &p, JsonVariantConst obj) {
    PedalConfig c = p.getConfig();
    if (obj.containsKey("min"))
      c.min = obj["min"];
    if (obj.containsKey("max"))
      c.max = obj["max"];
    if (obj.containsKey("dzStart"))
      c.deadzoneStart = obj["dzStart"];
    if (obj.containsKey("dzEnd"))
      c.deadzoneEnd = obj["dzEnd"];
    if (obj.containsKey("inverted"))
      c.inverted = obj["inverted"];
    if (obj.containsKey("smooth"))
      c.smoothing = obj["smooth"];
    if (obj.containsKey("ceil"))
      c.outputCeiling = obj["ceil"];
    if (obj.containsKey("autoZero"))
      c.autoZero = obj["autoZero"];
    JsonArrayConst curve = obj["curve"];
    if (!curve.isNull() && curve.size() == 11) {
      for (int i = 0; i < 11; i++)
        c.curvePoints[i] = curve[i];
    }
    p.setConfig(c);
  };
  if (doc.containsKey("gas"))
    loadOne(pedalGas, doc["gas"]);
  if (doc.containsKey("brake"))
    loadOne(pedalBrake, doc["brake"]);
  if (doc.containsKey("clutch"))
    loadOne(pedalClutch, doc["clutch"]);
}

// Helper to serialize Pedals to JSON
void serializeConfigDoc(JsonDocument &doc) {
  auto saveOne = [](Pedal &p, JsonObject obj) {
    PedalConfig c = p.getConfig();
    obj["min"] = c.min;
    obj["max"] = c.max;
    obj["dzStart"] = c.deadzoneStart;
    obj["dzEnd"] = c.deadzoneEnd;
    obj["inverted"] = c.inverted;
    obj["smooth"] = c.smoothing;
    obj["ceil"] = c.outputCeiling;
    obj["autoZero"] = c.autoZero;
    JsonArray curve = obj.createNestedArray("curve");
    for (int i = 0; i < 11; i++)
      curve.add(c.curvePoints[i]);
  };
  saveOne(pedalGas, doc.createNestedObject("gas"));
  saveOne(pedalBrake, doc.createNestedObject("brake"));
  saveOne(pedalClutch, doc.createNestedObject("clutch"));

  JsonArray customs = doc.createNestedArray("customs");
  for (int i = 0; i < 4; i++) {
    JsonArray row = customs.createNestedArray();
    for (int j = 0; j < 11; j++)
      row.add(customCurves[i][j]);
  }
}

// --- TASKS ---
void TaskSensor(void *pvParameters) {
  (void)pvParameters;

  pedalGas.begin();
  pedalBrake.begin();
  pedalClutch.begin();

  for (;;) {
    if (configMutex == NULL ||
        xSemaphoreTake(configMutex, (TickType_t)2) == pdTRUE) {
      pedalGas.update();
      pedalBrake.update();
      pedalClutch.update();
      if (configMutex != NULL) {
        xSemaphoreGive(configMutex);
      }
    }

    Joystick.setXAxis(pedalGas.getOutput());
    Joystick.setYAxis(pedalBrake.getOutput());
    Joystick.setZAxis(pedalClutch.getOutput());
    Joystick.sendState(); // Single atomic USB HID report per cycle

    // Auto-calibration: track how far each pedal travels while armed
    if (calActive && (millis() - calStartMs) > 120000UL) {
      // Page closed without pressing Stop: go back to normal instead of
      // tracking whatever happens for the next hours.
      calActive = false;
      logMsg("Auto-calibration expired after 2 minutes");
    }
    if (calActive) {
      int raws[3] = {pedalGas.getRaw(), pedalBrake.getRaw(),
                     pedalClutch.getRaw()};
      // first 1000 ms are assumed to be the pedal at rest
      bool warmup = (millis() - calStartMs) < 1000;
      for (int i = 0; i < 3; i++) {
        if (warmup) {
          if (raws[i] < calRestLo[i])
            calRestLo[i] = raws[i];
          if (raws[i] > calRestHi[i])
            calRestHi[i] = raws[i];
        }
        if (raws[i] < calSeenMin[i])
          calSeenMin[i] = raws[i];
        if (raws[i] > calSeenMax[i])
          calSeenMax[i] = raws[i];
      }
    }

    static unsigned long lastUI = 0;
    if (millis() - lastUI > 30) {
      lastUI = millis();
      PedalData d;
      d.gasRaw = pedalGas.getRaw();
      d.brakeRaw = pedalBrake.getRaw();
      d.clutchRaw = pedalClutch.getRaw();
      d.gasOut = pedalGas.getOutput();
      d.brakeOut = pedalBrake.getOutput();
      d.clutchOut = pedalClutch.getOutput();
      xQueueOverwrite(qPedalData, &d);
    }
    vTaskDelay(1);
  }
}

// --- AUTO CALIBRATION HANDLERS ---
// POST /api/calibrate/start  -> arm the tracker
void handleCalibrateStart() {
  if (!requireAuth())
    return;
  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);
  calRest[0] = pedalGas.getRaw();
  calRest[1] = pedalBrake.getRaw();
  calRest[2] = pedalClutch.getRaw();
  for (int i = 0; i < 3; i++) {
    calSeenMin[i] = 4095;
    calSeenMax[i] = 0;
    calRestLo[i] = calRest[i];
    calRestHi[i] = calRest[i];
  }
  calStartMs = millis();
  calActive = true;
  if (configMutex != NULL)
    xSemaphoreGive(configMutex);

  logMsg("Auto-calibration armed: press all pedals through full travel");
  server.send(200, "application/json", "{\"status\":\"started\"}");
}

// POST /api/calibrate/stop -> write what was seen into min/max and persist
void handleCalibrateStop() {
  if (!requireAuth())
    return;
  calActive = false;

  Pedal *pedals[3] = {&pedalGas, &pedalBrake, &pedalClutch};
  const char *names[3] = {"gas", "brake", "clutch"};

  DynamicJsonDocument doc(768);
  doc["status"] = "stopped";
  JsonObject seen = doc.createNestedObject("pedals");

  int applied = 0;
  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);

  for (int i = 0; i < 3; i++) {
    int mn = calSeenMin[i];
    int mx = calSeenMax[i];
    int span = mx - mn;

    JsonObject p = seen.createNestedObject(names[i]);
    p["seenMin"] = mn;
    p["seenMax"] = mx;
    p["span"] = span;
    p["restLo"] = calRestLo[i];
    p["restHi"] = calRestHi[i];

    if (span < CAL_MIN_SPAN) {
      // Pedal barely moved (or was never touched): keep what it had.
      p["applied"] = false;
      continue;
    }

    // Whichever extreme the pedal sat at when Start was pressed is the rest
    // position. That also gets reversed wiring right without asking the user.
    bool restIsMin = abs(mn - calRest[i]) <= abs(mx - calRest[i]);

    PedalConfig c = pedals[i]->getConfig();

    // The travel minimum is the lowest noise spike, the travel maximum is the
    // highest one - but a pedal actually rests a little above the former and
    // stops a little below the latter. Taking the spikes as-is is why a
    // freshly calibrated pedal reads 0.5% at rest and only 99.8% at the stop.
    // So pull both ends in: 0% goes on the TOP of the resting band and 100%
    // on the BOTTOM of the pressed one, each by the measured noise width.
    const int REST_BAND_MAX = 400; // wider than this = pedal was held, not resting
    int spread = calRestHi[i] - calRestLo[i];
    if (spread < 4)
      spread = 4;
    if (spread > 40)
      spread = 40;
    // The pressed end gets a slightly wider floor: a missed count there costs
    // the whole 100%, which is what the throttle and clutch actually need.
    int topMargin = spread < 8 ? 8 : spread;

    if (restIsMin) {
      int rest = calRestHi[i] + spread;
      if (rest - mn <= REST_BAND_MAX && rest < mx)
        c.min = rest;
      else
        c.min = mn;

      int full = mx - topMargin;
      // keep at least a usable span if the pedal barely travelled
      c.max = (full > c.min + 100) ? full : mx;
    } else {
      int rest = calRestLo[i] - spread;
      if (mx - rest <= REST_BAND_MAX && rest > mn)
        c.max = rest;
      else
        c.max = mx;

      int full = mn + topMargin;
      c.min = (full < c.max - 100) ? full : mn;
    }

    pedals[i]->setConfig(c);

    p["min"] = c.min;
    p["max"] = c.max;
    p["dzStart"] = c.deadzoneStart;
    p["dzEnd"] = c.deadzoneEnd;
    p["applied"] = true;
    applied++;
  }

  if (configMutex != NULL)
    xSemaphoreGive(configMutex);

  bool saved = (applied > 0) ? saveConfig() : false;
  doc["applied"] = applied;
  doc["saved"] = saved;

  String resp;
  serializeJson(doc, resp);
  logMsg("Auto-calibration done: " + String(applied) + "/3 pedals updated");
  server.send(200, "application/json", resp);
}

// --- WEB HANDLERS ---
void handleSocket(uint8_t num, WStype_t type, uint8_t *payload, size_t length) {
}

void handleConfigPost() {
  if (!server.hasArg("plain")) {
    server.send(400, "text/plain", "No Body");
    return;
  }

  bool persistent = true;
  if (server.hasArg("persistent") && server.arg("persistent") == "false") {
    persistent = false;
  }

  // Only a change that is meant to survive a reboot needs the password.
  if (persistent && !requireAuth())
    return;

  DynamicJsonDocument doc(4096);
  DeserializationError err = deserializeJson(doc, server.arg("plain"));
  if (err) {
    logMsg("POST JSON Error: " + String(err.c_str()));
    return server.send(400, "text/plain", "JSON Deserialization Failed");
  }

  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);
  applyConfigDoc(doc);
  if (configMutex != NULL)
    xSemaphoreGive(configMutex);

  bool saved = persistent ? saveConfig() : true;

  String resp = "{\"status\":\"";
  resp += (saved ? "ok" : "save_failed");
  resp += "\"}";

  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(saved ? 200 : 500, "application/json", resp);
}

void handleConfigGet() {
  DynamicJsonDocument doc(4096);
  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);
  serializeConfigDoc(doc);
  if (configMutex != NULL)
    xSemaphoreGive(configMutex);
  // Add current IP for UI display
  doc["ip"] = WiFi.localIP().toString();
  // 64-bit microseconds, so this does not wrap after 49 days like millis()
  doc["uptime"] = (uint64_t)(esp_timer_get_time() / 1000);

  if (fsMounted) {
    doc["fs_total"] = LittleFS.totalBytes();
    doc["fs_used"] = LittleFS.usedBytes();
    doc["fs_mounted"] = true;
  } else {
    doc["fs_mounted"] = false;
  }

  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(200, "application/json", out);
}

void handleDebug() {
  DynamicJsonDocument doc(4096);
  doc["log"] = sysLogBuf;

  Preferences prefs;
  if (prefs.begin(NVS_NS_CFG, true)) {
    doc["nvs_config_bytes"] = prefs.getString(NVS_KEY_ACTIVE, "").length();
    prefs.end();
  }
  if (prefs.begin(NVS_NS_PROF, true)) {
    doc["nvs_manifest"] = prefs.getString(NVS_KEY_INDEX, "[]");
    prefs.end();
  }

  JsonArray files = doc.createNestedArray("files");
  File root = LittleFS.open("/");
  if (root && root.isDirectory()) {
    File f = root.openNextFile();
    while (f) {
      JsonObject fObj = files.createNestedObject();
      fObj["name"] = String(f.name());
      fObj["size"] = f.size();
      fObj["dir"] = f.isDirectory();
      f = root.openNextFile();
    }
  }

  // check profiles subdir
  File pRoot = LittleFS.open("/profiles");
  if (pRoot && pRoot.isDirectory()) {
    File f = pRoot.openNextFile();
    while (f) {
      JsonObject fObj = files.createNestedObject();
      fObj["name"] = "/profiles/" + String(f.name());
      fObj["size"] = f.size();
      f = pRoot.openNextFile();
    }
  }

  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// Helper to sanitize profile names
String sanitizeProfileName(String name) {
  int lastSlash = name.lastIndexOf('/');
  if (lastSlash >= 0)
    name = name.substring(lastSlash + 1);
  name.replace("\\", "");
  name.replace("..", "");
  name.trim();
  // The manifest is a JSON array in a fixed buffer; an unbounded name is what
  // makes it overflow and silently drop the other profiles.
  const int MAX_NAME = 32;
  if (name.length() > MAX_NAME)
    name = name.substring(0, MAX_NAME);
  name.trim();
  if (name.length() == 0)
    name = "Profile";
  if (!name.endsWith(".json"))
    name += ".json";
  return name;
}

void loadProfileManifest(JsonDocument &doc) {
  Preferences prefs;
  String raw = "[]";
  if (prefs.begin(NVS_NS_PROF, true)) {
    raw = prefs.getString(NVS_KEY_INDEX, "[]");
    prefs.end();
  }
  DeserializationError err = deserializeJson(doc, raw);
  if (err || !doc.is<JsonArray>()) {
    doc.to<JsonArray>();
  }
}

bool saveProfileManifest(const JsonDocument &doc) {
  String out;
  if (serializeJson(doc, out) == 0)
    return false;
  Preferences prefs;
  if (!prefs.begin(NVS_NS_PROF, false))
    return false;
  size_t written = prefs.putString(NVS_KEY_INDEX, out);
  prefs.end();
  return written > 0;
}

String findProfileKey(const JsonArrayConst &arr, const String &name) {
  for (JsonObjectConst obj : arr) {
    if (obj["n"].as<String>() == name)
      return obj["k"].as<String>();
  }
  return "";
}

void migrateProfilesFromLittleFS() {
  Preferences prefs;
  bool hasManifest = false;
  if (prefs.begin(NVS_NS_PROF, true)) {
    hasManifest = prefs.isKey(NVS_KEY_INDEX);
    prefs.end();
  }
  if (hasManifest)
    return;

  DynamicJsonDocument manifestDoc(4096);
  JsonArray arr = manifestDoc.to<JsonArray>();

  if (fsMounted && LittleFS.exists("/profiles")) {
    File root = LittleFS.open("/profiles");
    if (root && root.isDirectory()) {
      int slotIdx = 0;
      File file = root.openNextFile();
      while (file && slotIdx < MAX_PROFILES) {
        String name = file.name();
        int lastSlash = name.lastIndexOf('/');
        if (lastSlash >= 0)
          name = name.substring(lastSlash + 1);
        if (name.endsWith(".json")) {
          String content = file.readString();
          DynamicJsonDocument testDoc(4096);
          if (!deserializeJson(testDoc, content)) {
            String key = "p" + String(slotIdx++);
            if (prefs.begin(NVS_NS_PROF, false)) {
              if (prefs.putString(key.c_str(), content) > 0) {
                JsonObject entry = arr.createNestedObject();
                entry["k"] = key;
                entry["n"] = name;
              }
              prefs.end();
            }
          }
        }
        file = root.openNextFile();
      }
    }
  }

  saveProfileManifest(manifestDoc);
  if (arr.size() > 0) {
    logMsg("Migrated " + String(arr.size()) + " profile(s) from LittleFS to NVS");
  }
}

// --- PROFILES API (NVS-backed) ---
// GET /api/profiles/list
void handleProfilesList() {
  DynamicJsonDocument manifestDoc(4096);
  loadProfileManifest(manifestDoc);
  JsonArrayConst manifest = manifestDoc.as<JsonArrayConst>();

  DynamicJsonDocument doc(1024);
  JsonArray arr = doc.to<JsonArray>();
  for (JsonObjectConst obj : manifest) {
    arr.add(obj["n"].as<String>());
  }

  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// POST /api/profiles/save?name=F1
void handleProfileSave() {
  if (!requireAuth())
    return;
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));

  DynamicJsonDocument doc(4096);
  if (configMutex != NULL)
    xSemaphoreTake(configMutex, portMAX_DELAY);
  serializeConfigDoc(doc);
  if (configMutex != NULL)
    xSemaphoreGive(configMutex);

  String payload;
  if (serializeJson(doc, payload) == 0) {
    server.send(500, "application/json", "{\"status\":\"error\"}");
    return;
  }

  DynamicJsonDocument manifestDoc(4096);
  loadProfileManifest(manifestDoc);
  JsonArray manifest = manifestDoc.as<JsonArray>();

  String key = findProfileKey(manifest, name);
  bool isNew = (key.length() == 0);
  if (isNew) {
    if ((int)manifest.size() >= MAX_PROFILES) {
      server.send(507, "application/json", "{\"status\":\"full\"}");
      return;
    }
    for (int i = 0; i < MAX_PROFILES; i++) {
      String candidate = "p" + String(i);
      bool used = false;
      for (JsonObjectConst obj : manifest) {
        if (obj["k"].as<String>() == candidate) {
          used = true;
          break;
        }
      }
      if (!used) {
        key = candidate;
        break;
      }
    }
  }

  Preferences prefs;
  if (!prefs.begin(NVS_NS_PROF, false)) {
    server.send(500, "application/json", "{\"status\":\"error\"}");
    return;
  }
  size_t written = prefs.putString(key.c_str(), payload);
  prefs.end();

  if (written == 0) {
    server.send(500, "application/json", "{\"status\":\"error\"}");
    return;
  }

  if (isNew) {
    JsonObject entry = manifest.createNestedObject();
    if (entry.isNull()) {
      // The manifest buffer is full: the data would be written but never
      // listed, so drop the key again instead of leaving an orphan behind.
      Preferences p;
      if (p.begin(NVS_NS_PROF, false)) {
        p.remove(key.c_str());
        p.end();
      }
      logMsg("Profile save refused: manifest full");
      server.send(507, "application/json", "{\"status\":\"manifest_full\"}");
      return;
    }
    entry["k"] = key;
    entry["n"] = name;
    if (!saveProfileManifest(manifestDoc)) {
      logMsg("Profile manifest write FAILED");
      server.send(500, "application/json", "{\"status\":\"error\"}");
      return;
    }
  }

  server.send(200, "application/json", "{\"status\":\"saved\"}");
}

// POST /api/profiles/load?name=F1.json
void handleProfileLoad() {
  if (!requireAuth())
    return;
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));

  DynamicJsonDocument manifestDoc(4096);
  loadProfileManifest(manifestDoc);
  String key = findProfileKey(manifestDoc.as<JsonArrayConst>(), name);
  if (key.length() == 0)
    return server.send(404);

  Preferences prefs;
  if (!prefs.begin(NVS_NS_PROF, true))
    return server.send(500);
  String payload = prefs.getString(key.c_str(), "");
  prefs.end();

  if (payload.length() == 0)
    return server.send(404);

  DynamicJsonDocument doc(4096);
  DeserializationError err = deserializeJson(doc, payload);
  if (!err) {
    if (configMutex != NULL)
      xSemaphoreTake(configMutex, portMAX_DELAY);
    applyConfigDoc(doc);
    if (configMutex != NULL)
      xSemaphoreGive(configMutex);
    // Do not claim success unless the profile really became the active config.
    if (!saveConfig()) {
      logMsg("Profile loaded but NVS write FAILED");
      server.send(500, "application/json", "{\"status\":\"save_failed\"}");
      return;
    }
    server.send(200, "application/json", "{\"status\":\"loaded\"}");
    return;
  }
  server.send(500);
}

// POST /api/profiles/delete?name=F1.json
void handleProfileDelete() {
  if (!requireAuth())
    return;
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));

  DynamicJsonDocument manifestDoc(4096);
  loadProfileManifest(manifestDoc);
  JsonArray manifest = manifestDoc.as<JsonArray>();

  int removeIdx = -1;
  String key;
  for (int i = 0; i < (int)manifest.size(); i++) {
    if (manifest[i]["n"].as<String>() == name) {
      removeIdx = i;
      key = manifest[i]["k"].as<String>();
      break;
    }
  }
  if (removeIdx < 0)
    return server.send(404);

  Preferences prefs;
  if (prefs.begin(NVS_NS_PROF, false)) {
    prefs.remove(key.c_str());
    prefs.end();
  }
  manifest.remove(removeIdx);
  if (!saveProfileManifest(manifestDoc)) {
    logMsg("Profile deleted but manifest write FAILED");
    return server.send(500, "application/json", "{\"status\":\"error\"}");
  }
  server.send(200);
}

void setup() {
  // Init IO
  Serial0.begin(115200);
  delay(1000); // Give serial time to wake up
  Serial0.println("\n\n=== FIRMWARE BOOT START ===");

  configMutex = xSemaphoreCreateMutex();

  // Init USB immediately so it enumerates before WiFi blocks
  logMsg("Initializing USB...");
  USB.begin();
  Joystick.setXAxisRange(0, 4095);
  Joystick.setYAxisRange(0, 4095);
  Joystick.setZAxisRange(0, 4095);
  Joystick.begin(false); // Disable auto-send for single atomic USB report per cycle
  logMsg("USB Initialized.");

  if (LittleFS.begin(true)) {
    fsMounted = true;
    logMsg("LittleFS Mount Success");
    logMsg("Total Bytes: " + String(LittleFS.totalBytes()));
    logMsg("Used Bytes: " + String(LittleFS.usedBytes()));
  } else {
    fsMounted = false;
    logMsg("LittleFS Mount FAILED");
  }

  loadConfig();
  migrateProfilesFromLittleFS();

  qPedalData = xQueueCreate(1, sizeof(PedalData));

  // Pin TaskSensor to Core 0 with high priority (5) for jitter-free 1000Hz polling
  xTaskCreatePinnedToCore(TaskSensor, "SensorTask", 4096, NULL, 5,
                          &TaskSensorHandle, 0);

  // WiFi Setup (WiFiManager)
  WiFi.setHostname("g25-s3-pedals");
  wm.setConfigPortalTimeout(60); // 60s portal timeout so pedals boot offline immediately
  wm.setConnectTimeout(15);      // 15s connection timeout

  wm.setAPCallback([](WiFiManager *myWiFiManager) {
    Serial0.println("Entered config mode");
    Serial0.println(WiFi.softAPIP());
    Serial0.println(myWiFiManager->getConfigPortalSSID());
  });

  bool res = wm.autoConnect("G25_S3_Pedals");

  if (!res) {
    Serial0.println("Failed to connect");
    // ESP.restart();
  } else {
    Serial0.println("WiFi Connected!");
    Serial0.print("IP: ");
    Serial0.println(WiFi.localIP());
  }

  // Explicitly handle root to ensure index.html is served
  server.on("/", HTTP_GET, []() {
    File file = LittleFS.open("/index.html", "r");
    if (!file) {
      server.send_P(200, "text/html", FALLBACK_HTML);
      return;
    }
    server.streamFile(file, "text/html");
    file.close();
  });

  server.on("/api/config", HTTP_POST, handleConfigPost);
  server.on("/api/config", HTTP_GET, handleConfigGet);
  // Profiles
  server.on("/api/profiles/list", HTTP_GET, handleProfilesList);
  server.on("/api/profiles/save", HTTP_POST, handleProfileSave);
  server.on("/api/profiles/load", HTTP_POST, handleProfileLoad);
  server.on("/api/profiles/delete", HTTP_POST, handleProfileDelete);
  server.on("/api/debug", HTTP_GET, handleDebug);
  // Auto calibration
  server.on("/api/calibrate/start", HTTP_POST, handleCalibrateStart);
  server.on("/api/calibrate/stop", HTTP_POST, handleCalibrateStop);

  // Web OTA Update handler (Firmware & LittleFS)
  server.on(
      "/update", HTTP_POST,
      []() {
        if (!server.authenticate(OTA_USER, OTA_PASS)) {
          server.requestAuthentication();
          return;
        }
        server.sendHeader("Connection", "close");
        bool ok = !Update.hasError();
        server.send(ok ? 200 : 500, "text/plain", ok ? "OK" : "FAIL");
        if (ok) {
          delay(500);
          ESP.restart();
        }
      },
      []() {
        HTTPUpload &upload = server.upload();
        if (upload.status == UPLOAD_FILE_START) {
          if (!server.authenticate(OTA_USER, OTA_PASS)) {
            logMsg("OTA Web Update rejected: bad credentials");
            return;
          }
          logMsg("OTA Web Update Start: " + upload.filename);
          vTaskSuspend(TaskSensorHandle);
          int cmd = (upload.filename.indexOf("littlefs") >= 0 ||
                     upload.filename.indexOf("spiffs") >= 0)
                        ? U_SPIFFS
                        : U_FLASH;
          if (!Update.begin(UPDATE_SIZE_UNKNOWN, cmd)) {
            logMsg("Update.begin failed");
          }
        } else if (upload.status == UPLOAD_FILE_WRITE) {
          if (Update.write(upload.buf, upload.currentSize) !=
              upload.currentSize) {
            logMsg("Update.write failed");
          }
        } else if (upload.status == UPLOAD_FILE_END) {
          if (Update.end(true)) {
            logMsg("OTA Update Success: " + String(upload.totalSize) +
                   " bytes");
          } else {
            logMsg("OTA Update End failed");
          }
          vTaskResume(TaskSensorHandle);
        } else if (upload.status == UPLOAD_FILE_ABORTED) {
          // Browser closed, cancel or Wi-Fi dropped mid-upload. Without this
          // the sensor task would stay suspended and the pedals dead until a
          // reboot.
          Update.abort();
          vTaskResume(TaskSensorHandle);
          logMsg("OTA Web Update aborted: sensor task resumed");
        }
      });

  // Serve static files last
  server.serveStatic("/", LittleFS, "/");

  server.begin();
  webSocket.begin();
  webSocket.onEvent(handleSocket);

  // Initialize mDNS (http://g25-s3-pedals.local) and ArduinoOTA
  if (MDNS.begin("g25-s3-pedals")) {
    MDNS.addService("http", "tcp", 80);
    MDNS.addService("ws", "tcp", 81);
    logMsg("mDNS started: http://g25-s3-pedals.local");
  }

  ArduinoOTA.setHostname("g25-s3-pedals");
  ArduinoOTA.onStart([]() {
    vTaskSuspend(TaskSensorHandle);
    String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
    logMsg("ArduinoOTA Start: " + type);
  });
  ArduinoOTA.onEnd([]() {
    logMsg("ArduinoOTA End");
    vTaskResume(TaskSensorHandle);
  });
  ArduinoOTA.onError([](ota_error_t error) {
    vTaskResume(TaskSensorHandle);
    logMsg("ArduinoOTA Error: " + String(error));
  });
  ArduinoOTA.begin();
}

void loop() {
  ArduinoOTA.handle();
  server.handleClient();
  webSocket.loop();

  static unsigned long lastBroadcast = 0;
  if (millis() - lastBroadcast > 50) {
    lastBroadcast = millis();
    PedalData d;
    if (xQueuePeek(qPedalData, &d, 0)) {
      char jsonBuf[160];
      snprintf(jsonBuf, sizeof(jsonBuf),
               "{\"gas\":{\"r\":%d,\"o\":%d},\"brake\":{\"r\":%d,\"o\":%d},"
               "\"clutch\":{\"r\":%d,\"o\":%d}}",
               d.gasRaw, d.gasOut, d.brakeRaw, d.brakeOut, d.clutchRaw,
               d.clutchOut);
      webSocket.broadcastTXT(jsonBuf);
    }
  }
}
