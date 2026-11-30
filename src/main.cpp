#include "Pedal.h"
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <Joystick_ESP32S2.h>
#include <LittleFS.h>
#include <Update.h>
#include <USB.h>
#include <WebServer.h>
#include <WebSocketsServer.h>
#include <WiFiManager.h>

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

String sysLog = "";
void logMsg(String s) {
  sysLog += String(millis()) + ": " + s + "\n";
  // Keep log size reasonable
  if (sysLog.length() > 2048)
    sysLog = sysLog.substring(sysLog.length() - 2048);
  Serial0.println(s);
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

// WiFi Config
// Managed by WiFiManager

// --- CONFIGURATION ---
// --- CONFIGURATION ---
const char *configPath = "/config.json";
bool fsMounted = false;

// Forward declarations of helper functions
void applyConfigDoc(const StaticJsonDocument<2048> &doc);
void serializeConfigDoc(StaticJsonDocument<2048> &doc);

void loadConfig() {
  if (!fsMounted) {
    logMsg("FS not mounted, skipping loadConfig");
    return;
  }
  if (!LittleFS.exists(configPath)) {
    logMsg("Config file not found: " + String(configPath));
    return;
  }
  File f = LittleFS.open(configPath, "r");
  if (!f) {
    logMsg("Failed to open config file for reading");
    return;
  }

  StaticJsonDocument<2048> doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();

  if (err) {
    logMsg("JSON Deserialize error: " + String(err.c_str()));
    return;
  }
  logMsg("Config loaded successfully");

  // Load Custom Curves
  JsonArray customs = doc["customs"];
  if (!customs.isNull() && customs.size() == 4) {
    for (int i = 0; i < 4; i++) {
      JsonArray pts = customs[i];
      if (!pts.isNull() && pts.size() == 11) {
        for (int j = 0; j < 11; j++)
          customCurves[i][j] = pts[j];
      }
    }
  }

  // Load Config

  applyConfigDoc(doc);
}

bool saveConfig() {
  if (!fsMounted)
    return false;
  StaticJsonDocument<2048> doc;
  serializeConfigDoc(doc);

  // Verify file open
  File f = LittleFS.open(configPath, "w");
  if (!f) {
    logMsg("FAILED to open config file for writing");
    return false;
  }

  if (serializeJson(doc, f) == 0) {
    logMsg("FAILED to write JSON content");
    f.close();
    return false;
  }

  f.close();
  wm.process(); // Keep WiFi alive

  logMsg("Config saved successfully.");
  return true;
}

// Helper to apply JSON to Pedals
void applyConfigDoc(const StaticJsonDocument<2048> &doc) {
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
void serializeConfigDoc(StaticJsonDocument<2048> &doc) {
  auto saveOne = [](Pedal &p, JsonObject obj) {
    PedalConfig c = p.getConfig();
    obj["min"] = c.min;
    obj["max"] = c.max;
    obj["dzStart"] = c.deadzoneStart;
    obj["dzEnd"] = c.deadzoneEnd;
    obj["inverted"] = c.inverted;
    obj["smooth"] = c.smoothing;
    obj["ceil"] = c.outputCeiling;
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

// --- WEB HANDLERS ---
void handleSocket(uint8_t num, WStype_t type, uint8_t *payload, size_t length) {
}

void handleConfigPost() {
  if (server.hasArg("plain")) {
    StaticJsonDocument<2048> doc;
    DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) {
      logMsg("POST JSON Error: " + String(err.c_str()));
      return server.send(400, "text/plain", "JSON Deserialization Failed");
    }

    // Capture debug info before applying
    int debugGasMin = -1;
    if (doc.containsKey("gas") && doc["gas"].containsKey("min")) {
      debugGasMin = doc["gas"]["min"];
    }

    if (configMutex != NULL)
      xSemaphoreTake(configMutex, portMAX_DELAY);

    // Save Custom Curves if present
    JsonArray customs = doc["customs"];
    if (!customs.isNull() && customs.size() == 4) {
      for (int i = 0; i < 4; i++) {
        JsonArray pts = customs[i];
        if (!pts.isNull() && pts.size() == 11) {
          for (int j = 0; j < 11; j++)
            customCurves[i][j] = pts[j];
        }
      }
    }

    applyConfigDoc(doc);
    if (configMutex != NULL)
      xSemaphoreGive(configMutex);

    bool persistent = true;
    if (server.hasArg("persistent") && server.arg("persistent") == "false") {
      persistent = false;
    }

    bool saved = true;
    if (persistent) {
      saved = saveConfig();
    }

    // Construct response
    String resp = "{\"status\":\"";
    resp += (saved ? "ok" : "save_failed");
    resp += "\", \"debug_gas_min\":";
    resp += String(debugGasMin);
    resp += "}";

    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    if (saved)
      server.send(200, "application/json", resp);
    else
      server.send(500, "application/json", resp);
  } else {
    server.send(400, "text/plain", "No Body");
  }
}

void handleConfigGet() {
  StaticJsonDocument<2048> doc;
  serializeConfigDoc(doc);
  // Add current IP for UI display
  doc["ip"] = WiFi.localIP().toString();
  doc["uptime"] = millis();

  // Add FS Status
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
  StaticJsonDocument<4096> doc;
  doc["log"] = sysLog;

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

// Helper to sanitize profile names and prevent path traversal
String sanitizeProfileName(String name) {
  int lastSlash = name.lastIndexOf('/');
  if (lastSlash >= 0)
    name = name.substring(lastSlash + 1);
  name.replace("\\", "");
  name.replace("..", "");
  if (!name.endsWith(".json"))
    name += ".json";
  return name;
}

// --- PROFILES API ---
// GET /api/profiles/list
void handleProfilesList() {
  if (!LittleFS.exists("/profiles"))
    LittleFS.mkdir("/profiles");
  File root = LittleFS.open("/profiles");
  if (!root || !root.isDirectory()) {
    server.send(200, "application/json", "[]");
    return;
  }
  StaticJsonDocument<1024> doc;
  JsonArray arr = doc.to<JsonArray>();

  File file = root.openNextFile();
  while (file) {
    String name = file.name();
    int lastSlash = name.lastIndexOf('/');
    if (lastSlash >= 0)
      name = name.substring(lastSlash + 1);
    if (name.endsWith(".json")) {
      arr.add(name);
    }
    file = root.openNextFile();
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// POST /api/profiles/save?name=F1
void handleProfileSave() {
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));
  String path = "/profiles/" + name;

  // Get current config
  StaticJsonDocument<2048> doc;
  serializeConfigDoc(doc);

  File f = LittleFS.open(path, "w");
  if (f) {
    serializeJson(doc, f);
    f.close();
    server.send(200, "application/json", "{\"status\":\"saved\"}");
  } else {
    server.send(500, "application/json", "{\"status\":\"error\"}");
  }
}

// POST /api/profiles/load?name=F1.json
void handleProfileLoad() {
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));
  String path = "/profiles/" + name;

  if (!LittleFS.exists(path))
    return server.send(404);

  File f = LittleFS.open(path, "r");
  if (f) {
    StaticJsonDocument<2048> doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (!err) {
      if (configMutex != NULL)
        xSemaphoreTake(configMutex, portMAX_DELAY);
      applyConfigDoc(doc);
      if (configMutex != NULL)
        xSemaphoreGive(configMutex);
      saveConfig(); // Persist as active config
      server.send(200, "application/json", "{\"status\":\"loaded\"}");
      return;
    }
  }
  server.send(500);
}

// POST /api/profiles/delete?name=F1.json
void handleProfileDelete() {
  if (!server.hasArg("name"))
    return server.send(400);
  String name = sanitizeProfileName(server.arg("name"));
  String path = "/profiles/" + name;
  if (LittleFS.remove(path))
    server.send(200);
  else
    server.send(500);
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

  if (!LittleFS.exists("/profiles")) {
    LittleFS.mkdir("/profiles");
    logMsg("Created /profiles dir");
  }

  loadConfig();

  qPedalData = xQueueCreate(1, sizeof(PedalData));

  // Pin TaskSensor to Core 0 with high priority (5) for jitter-free 1000Hz polling
  xTaskCreatePinnedToCore(TaskSensor, "SensorTask", 4096, NULL, 5,
                          &TaskSensorHandle, 0);

  // WiFi Setup (WiFiManager)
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
      server.send(404, "text/plain", "File Not Found");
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

  // Web OTA Update handler (Firmware & LittleFS)
  server.on(
      "/update", HTTP_POST,
      []() {
        server.sendHeader("Connection", "close");
        server.send(200, "text/plain", (Update.hasError()) ? "FAIL" : "OK");
        delay(500);
        ESP.restart();
      },
      []() {
        HTTPUpload &upload = server.upload();
        if (upload.status == UPLOAD_FILE_START) {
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
        }
      });

  // Serve static files last
  server.serveStatic("/", LittleFS, "/");

  server.begin();
  webSocket.begin();
  webSocket.onEvent(handleSocket);

  // Initialize ArduinoOTA for wireless PlatformIO flashing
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
