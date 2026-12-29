#include <Arduino.h>
#include <ESPAsyncWebServer.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "config.h"
#include "web.h"
#include "Logger.h"
#include "apiAbout.h"
#include "health.h"
#include "wifi-ota-mqtt.h"

#define MAX_SEND_BODY 499


AsyncWebServer server(80);


void setupWebServer() {

  // API: Get logs
  server.on("/api/log", HTTP_GET, [](AsyncWebServerRequest* request) {
    JsonDocument doc;
    JsonArray logArray = doc.to<JsonArray>();
    
    std::deque<LogEntry> logs = logger.getLogs();
    for (const auto& log : logs) {
        JsonObject obj = logArray.add<JsonObject>();
        obj["id"] = log.id;
        obj["timestamp"] = log.getHumanTimestamp();
        obj["isoTimestamp"] = log.getIsoTimestamp();
        obj["message"] = log.message;
        obj["job"] = log.job;
        obj["isNtp"] = log.systemTimeAvailable;
    }
    
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // API: Get device info
  server.on("/api/info", HTTP_GET, [](AsyncWebServerRequest* request) {
    JsonDocument doc;
    doc["name"] = WHO_AM_I;
    doc["version"] = SW_VERSION;
    doc["ip"] = WiFi.localIP().toString();
    doc["uptime"] = millis() / 1000;
    
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // API: Transmitter status (heartbeat age)
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* request) {
    JsonDocument doc;
    long age = getSecondsSinceLastHeartbeat();
    doc["transmitter_heartbeat_age_s"] = age; // -1 means never received
    
    // Also expose the absolute time of the last heartbeat
    const time_t now = time(nullptr);
    if (age >= 0 && isClockValid(now)) {
      const time_t hbTime = now - (time_t)age;
      struct tm hbTm;
      gmtime_r(&hbTime, &hbTm);
      char hbIso[25];
      strftime(hbIso, sizeof(hbIso), "%Y-%m-%dT%H:%M:%SZ", &hbTm);
      doc["transmitter_last_heartbeat_iso"] = hbIso;
    }

    doc["reset_reason"] = healthResetReason();
    doc["mqtt_connected"] = isMqttConnected();
    doc["wifi_rssi"] = WiFi.RSSI();
    doc["wifi_drops"] = wifiDropCount();
    doc["mqtt_drops"] = mqttDropCount();
    doc["free_heap"] = ESP.getFreeHeap();
    doc["min_free_heap"] = ESP.getMinFreeHeap();
    doc["dropped_logs"] = logger.droppedCount();
    
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // API: Send message to the transmitter
  server.on("/api/send", HTTP_POST, [](AsyncWebServerRequest * request) {
      // Runs after the whole body has arrived
      const char* message = (const char*)request->_tempObject;
      if (message == nullptr) {
          request->send(400, "application/json", "{\"error\":\"Missing or too long message\"}");
      } else if (!queueWebMessage(message)) {
          request->send(503, "application/json", "{\"error\":\"Busy, try again\"}");
      } else {
          request->send(200, "application/json", "{\"status\":\"ok\"}");
      }
  }, NULL, [](AsyncWebServerRequest * request, uint8_t * data, size_t len, size_t index, size_t total) {
      // The body can arrive in several pieces. The request frees _tempObject itself.
      if (index == 0 && total <= MAX_SEND_BODY && request->_tempObject == nullptr) {
          request->_tempObject = calloc(total + 1, 1);
      }
      if (request->_tempObject != nullptr && index + len <= total) {
          memcpy((char*)request->_tempObject + index, data, len);
      }
  });

  // API: About (placeholder)
  server.on("/api/about", HTTP_GET, [](AsyncWebServerRequest* request) {
    JsonDocument doc;
    JsonArray aboutArray = doc.to<JsonArray>();
    getAboutData(aboutArray);
    
    String response;
    serializeJson(doc, response);
    request->send(200, "application/json", response);
  });

  // Serve static files from LittleFS
  server.serveStatic("/", LittleFS, "/").setDefaultFile("index.html");

  // Fallback for 404
  server.onNotFound([](AsyncWebServerRequest *request) {
    if (request->method() == HTTP_OPTIONS) {
      request->send(200);
    } else {
      request->send(404, "text/plain", "Not found");
    }
  });

  server.begin();
}