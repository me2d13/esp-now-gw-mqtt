#include <Arduino.h>
#include "wifi-ota-mqtt.h"
#include <TickTwo.h>
#include <WiFi.h>
#include "health.h"
#include "lineReader.h"
#include "Logger.h"
#include "web.h"
#include "config.h"
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "cmlKeypad.h"

/*
 * OpenTelemetry Logging Example:
 * 
 * To switch to OpenTelemetry format logging, uncomment and modify the following lines in setup():
 * 
 * // Switch to OpenTelemetry logging
 * logger.useOpenTelemetryAppender(
 *     "esp32-gateway",                                    // Service name
 *     "1.0.0",                                           // Service version
 *     "http://your-otel-collector:4318/v1/logs"          // OTLP endpoint
 * );
 * 
 * Or for more advanced setups:
 * auto otlpAppender = std::make_unique<OpenTelemetryAppender>(
 *     WHO_AM_I,                                          // Use device name as service
 *     SW_VERSION,                                        // Use software version
 *     "http://jaeger:14268/api/traces"                   // Jaeger endpoint
 * );
 * logger.setAppender(std::move(otlpAppender));
 * 
 * To switch back to JSON format:
 * logger.useJsonAppender();
 */

#define __LED_BUILTIN 2

#define PIN_ESPNOW_SERIAL_RX 14
#define PIN_ESPNOW_SERIAL_TX 27

#define SERIAL_BUFFER_SIZE 500
#define SERIAL_RX_BUFFER_SIZE 2048      // hardware queue, bridges seconds when loop() is busy
#define SERIAL_MAX_BYTES_PER_LOOP 1024
#define WEB_QUEUE_LENGTH 4
#define TRANSMITTER_SILENT_S (10 * 60)  // the transmitter sends a heartbeat every minute
#define SERIAL_BAUDRATE 115200

void blinkOnHandler();
void blinkOffHandler();
void heartbeatHandler();

TickTwo timerBlinkOn(blinkOnHandler, 2000);
TickTwo timerBlinkOff(blinkOffHandler, 100);
TickTwo timerHeartbeat(heartbeatHandler, HEART_BEAT_S * 1000);

HardwareSerial espNowSerial(1);
static LineReader<SERIAL_BUFFER_SIZE> serialLine;

// Messages from the web page. The web server runs in its own task, but only loop() may
// write to the transmitter, otherwise two messages could get mixed up.
static QueueHandle_t webQueue = nullptr;

// Timestamp of the last heartbeat received from the transmitter
static volatile unsigned long lastTransmitterHeartbeatMs = 0;
static volatile bool transmitterHeartbeatSeen = false;
static bool transmitterSilent = false;
// JsonDocument allocated in setup() after heap is ready.
// Root cause of earlier crash: default 1.25 MB app partition was too small;
// fixed by switching to min_spiffs.csv (1.875 MB app). 
static JsonDocument* espNowDoc = nullptr;


void onMqttMessage(char* topic, byte* payload, unsigned int length);
void setupSerialEspNow();
void handleSerialEspNow();
void handleWebMessages();
void checkTransmitter();

void setup() {
  pinMode(LED_BUILTIN, OUTPUT);
  digitalWrite(LED_BUILTIN, true);
  Serial.begin(115200);
  if(!LittleFS.begin(true)){
    Serial.println("LittleFS Mount Failed");
  }
  logger.logf("Booting, version %s", SW_VERSION);
  healthBegin();

#ifdef USE_OPENTELEMETRY_LOGGING
  logger.useOpenTelemetryAppender(OTLP_SERVICE_NAME, OTLP_SERVICE_VERSION, OTLP_ENDPOINT);
#endif

  espNowDoc = new JsonDocument();
  webQueue = xQueueCreate(WEB_QUEUE_LENGTH, SERIAL_BUFFER_SIZE);
  setupSerialEspNow();
  setupNetwork(onMqttMessage);
  logger.startFlushTask();
  timerBlinkOn.start();
  timerHeartbeat.start();
  healthStartWatchdog();
}

void loop() {
  manageConnections();
  handleSerialEspNow();
  handleWebMessages();
  checkTransmitter();
  timerBlinkOn.update();
  timerBlinkOff.update();
  timerHeartbeat.update();
}

void blinkOnHandler() {
  digitalWrite(LED_BUILTIN, true);
  timerBlinkOff.start();
}

void blinkOffHandler() {
  digitalWrite(LED_BUILTIN, false);
}

void heartbeatHandler() {
  logger.logf("Heartbeat from %s, uptime %lu s, free heap %u (lowest %u), signal %d dBm, drops: Wi-Fi %u, MQTT %u, logs %u",
              WHO_AM_I, millis() / 1000, (unsigned) ESP.getFreeHeap(), (unsigned) ESP.getMinFreeHeap(),
              (int) WiFi.RSSI(), (unsigned) wifiDropCount(), (unsigned) mqttDropCount(),
              (unsigned) logger.droppedCount());
}

// Pass a JSON message to the transmitter. Main loop task only.
static void sendMessageToSerial(const char* message, const char* source) {
  // Strip newlines for serial transmission to avoid splitting the message
  String cleanMsg = String(message);
  cleanMsg.replace("\n", "");
  cleanMsg.replace("\r", "");

  if (cleanMsg.length() >= SERIAL_BUFFER_SIZE) {
    logger.logf("Message via %s rejected, too long (%u bytes)", source, (unsigned) cleanMsg.length());
    return;
  }

  logger.log((String("Message arrived via ") + source + ": '" + cleanMsg + "'. Passing to serial to TRANS").c_str());
  espNowSerial.println(cleanMsg);
}

bool queueWebMessage(const char* message) {
  if (webQueue == nullptr || strlen(message) >= SERIAL_BUFFER_SIZE) return false;
  char item[SERIAL_BUFFER_SIZE] = {0};
  strcpy(item, message);
  return xQueueSend(webQueue, item, 0) == pdTRUE;
}

void handleWebMessages() {
  char item[SERIAL_BUFFER_SIZE];
  if (webQueue != nullptr && xQueueReceive(webQueue, item, 0) == pdTRUE) {
    sendMessageToSerial(item, "Web API");
  }
}

void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  String message;
  message.concat((const char*) payload, length);
  String source = "MQTT [" + String(topic) + "]";
  sendMessageToSerial(message.c_str(), source.c_str());
}

void setupSerialEspNow() {
  espNowSerial.setRxBufferSize(SERIAL_RX_BUFFER_SIZE); // must come before begin()
  espNowSerial.begin(SERIAL_BAUDRATE, SERIAL_8N1, PIN_ESPNOW_SERIAL_RX, PIN_ESPNOW_SERIAL_TX);
  // While the pins start up the transmitter may receive a stray byte. End that line, otherwise
  // the first real message would be joined to it and lost.
  delay(10);
  espNowSerial.println();
  logger.print("Serial1 started, pins RX: ");
  logger.print(PIN_ESPNOW_SERIAL_RX);
  logger.print(", TX: ");
  logger.println(PIN_ESPNOW_SERIAL_TX);
}


// Returns the number of seconds since the last transmitter heartbeat was received.
// Returns -1 if no heartbeat has been received yet.
long getSecondsSinceLastHeartbeat() {
  if (!transmitterHeartbeatSeen) return -1;
  return (long)((millis() - lastTransmitterHeartbeatMs) / 1000);
}

// Report once when the transmitter goes silent and once when it is back
void checkTransmitter() {
  const unsigned long silentFor = (millis() - lastTransmitterHeartbeatMs) / 1000; // since boot if never seen
  const bool silent = silentFor >= TRANSMITTER_SILENT_S;
  if (silent == transmitterSilent) return;
  transmitterSilent = silent;
  if (silent) {
    logger.logf("WARNING: no heartbeat from the transmitter for %lu s", silentFor);
  } else {
    logger.log("Transmitter heartbeat is back");
  }
}

// Answers to keypads. Only loop() may write here, see webQueue.
static void sendLineToTransmitter(const char* line) { espNowSerial.println(line); }

static void handleTransmitterMessage(const char* line) {
  espNowDoc->clear();
  DeserializationError err = deserializeJson(*espNowDoc, line);
  if (err) {
    logger.logf("TRANS serial parse error: %s", err.c_str());
    logger.log(line);
    return;
  }

  const char* type = (*espNowDoc)["type"] | "";

  if (strcmp(type, "data") == 0 && !(*espNowDoc)["message"]["cml"].isNull()) {
    handleCmlMessage((*espNowDoc)["message"], (*espNowDoc)["mac"] | "", sendLineToTransmitter);

  } else if (strcmp(type, "data") == 0) {
    // Forward only the inner message payload to MQTT
    String payload;
    serializeJson((*espNowDoc)["message"], payload);
    const bool sent = mqttSend(payload.c_str());
    const char* mac = (*espNowDoc)["mac"] | "?";
    logger.log((String("TRANS data from ") + mac + (sent ? " passed to MQTT: " : " NOT passed to MQTT, not connected: ") +
                payload).c_str());

  } else if (strcmp(type, "log") == 0) {
    const char* from    = (*espNowDoc)["from"]    | "ESP32-ESPNOW-GW-TRANS";
    const char* message = (*espNowDoc)["message"] | "";
    // Skip heartbeat debug logs from the transmitter — the structured
    // {"type":"heartbeat"} packet already updates lastTransmitterHeartbeatMs.
    // Forwarding these log lines would just flood the in-memory log store
    // and the OTEL collector with periodic noise.
    if (strncmp(message, "Heartbeat from", 14) != 0) {
      logger.log(message, from);
    }

  } else if (strcmp(type, "heartbeat") == 0) {
    lastTransmitterHeartbeatMs = millis();
    transmitterHeartbeatSeen = true;

  } else if (strcmp(type, "response") == 0) {
    const char* command = (*espNowDoc)["command"] | "?";
    const char* status  = (*espNowDoc)["status"]  | "?";
    const char* message = (*espNowDoc)["message"] | "";
    char buf[120];
    snprintf(buf, sizeof(buf), "TRANS response: cmd=%s status=%s %s", command, status, message);
    logger.log(buf, "ESP32-ESPNOW-GW-TRANS");

  } else {
    logger.logf("TRANS unknown type: %s", type);
  }
}

void handleSerialEspNow() {
  // Read everything that is waiting, but let the rest of loop() run now and then
  for (int i = 0; i < SERIAL_MAX_BYTES_PER_LOOP && espNowSerial.available(); i++) {
    switch (serialLine.feed((char) espNowSerial.read())) {
      case LineReader<SERIAL_BUFFER_SIZE>::Result::Line:
        if (serialLine.text()[0] != '\0') handleTransmitterMessage(serialLine.text());
        break;
      case LineReader<SERIAL_BUFFER_SIZE>::Result::TooLong:
        logger.log("TRANS serial message too long, skipped");
        break;
      case LineReader<SERIAL_BUFFER_SIZE>::Result::Pending:
        break;
    }
  }
}
