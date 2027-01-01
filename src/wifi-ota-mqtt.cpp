#include <Arduino.h>
#include <ArduinoOTA.h>
#include <LittleFS.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <time.h>
#include "config.h"
#include "health.h"
#include "Logger.h"
#include "recoveryPolicy.h"
#include "web.h"
#include "wifi-ota-mqtt.h"

// Retained "online"/"offline". The broker publishes "offline" itself if the gateway disappears.
#ifndef MQTT_STATUS_TOPIC
#define MQTT_STATUS_TOPIC "/esp-now/gw/status"
#endif

#define NTP_SERVER "pool.ntp.org"
#define MQTT_BUFFER_SIZE 1024      // the library default of 256 silently drops longer messages
#define MQTT_SOCKET_TIMEOUT_S 5    // longest wait for a broker that accepts but does not answer

static WiFiClient espClient;
static PubSubClient mqttClient(espClient);
static RecoveryPolicy recovery;

static bool wifiUp = false;
static bool mqttUp = false;
static bool servicesStarted = false;
static uint32_t wifiDrops = 0;
static uint32_t mqttDrops = 0;
static volatile uint8_t lastDisconnectReason = 0;

static void setupOTA() {
    ArduinoOTA.setHostname("ESP32-ESPNOW-GW-OTA");
    ArduinoOTA.onStart([]() {
        const bool filesystem = ArduinoOTA.getCommand() != U_FLASH;
        if (filesystem) LittleFS.end();
        logger.logf("OTA update started: %s", filesystem ? "filesystem" : "firmware");
    });
    ArduinoOTA.onEnd([]() { logger.log("OTA update finished, restarting"); });
    ArduinoOTA.onProgress([](unsigned int, unsigned int) {
        // The whole update runs inside one loop() pass
        healthFeedWatchdog();
    });
    ArduinoOTA.onError([](ota_error_t error) { logger.logf("OTA update failed, error %u", (unsigned) error); });
}

static void beginWifi() { WiFi.begin(WIFI_SSID, WIFI_PASSWORD); }

static void retryWifi() {
    logger.logf("Wi-Fi not connected (status %d, last disconnect reason %u), retrying",
                (int) WiFi.status(), (unsigned) lastDisconnectReason);
    WiFi.disconnect();
    beginWifi();
}

// Is our network visible at all, and how strong? Takes a few seconds, but we are offline anyway.
static void logNetworkVisibility() {
    const int count = WiFi.scanNetworks();
    int best = 0;
    for (int i = 0; i < count; i++) {
        if (WiFi.SSID(i) == WIFI_SSID && (best == 0 || WiFi.RSSI(i) > best)) best = WiFi.RSSI(i);
    }
    if (count < 0) {
        logger.logf("Wi-Fi scan failed (%d)", count);
    } else if (best == 0) {
        logger.logf("Wi-Fi scan: %d networks, but not %s", count, WIFI_SSID);
    } else {
        logger.logf("Wi-Fi scan: %s visible at %d dBm", WIFI_SSID, best);
    }
    WiFi.scanDelete();
}

static void resetWifi() {
    logger.log("Resetting the Wi-Fi radio");
    espClient.stop();
    WiFi.disconnect();
    logNetworkVisibility();
    WiFi.mode(WIFI_OFF);
    delay(200);
    WiFi.mode(WIFI_STA);
    beginWifi();
}

static void onWifiUp() {
    logger.logf("Wi-Fi connected, IP %s, signal %d dBm", WiFi.localIP().toString().c_str(), (int) WiFi.RSSI());
    if (!servicesStarted) {
        servicesStarted = true;
        configTime(0, 0, NTP_SERVER); // UTC, keeps itself synchronized
        setupOTA();
        setupWebServer();
    } else {
        ArduinoOTA.end(); // the listener may not survive a radio reset
    }
    ArduinoOTA.begin();
}

static void connectMqtt() {
    if (!mqttClient.connect(WHO_AM_I, MQTT_STATUS_TOPIC, 0, true, "offline")) {
        logger.logf("MQTT connection failed with state %d", mqttClient.state());
        return;
    }
    if (!mqttClient.subscribe(MQTT_SUB_TOPIC)) {
        logger.log("MQTT subscribe failed, reconnecting");
        mqttClient.disconnect();
        return;
    }
    mqttClient.publish(MQTT_STATUS_TOPIC, "online", true);

    char message[100];
    const String ip = WiFi.localIP().toString();
    snprintf(message, sizeof(message), "%s connected on IP: %s", WHO_AM_I, ip.c_str());
    mqttClient.publish(MQTT_LOG_TOPIC, message);
    snprintf(message, sizeof(message), "ESP-NOW mqtt gateway IP: %s", ip.c_str());
    mqttClient.publish(MQTT_GLOBAL_LOG_TOPIC, message);
    logger.log("MQTT ready");
    healthConfirmFirmware();
}

void setupNetwork(mqttHandlerType handler) {
    mqttClient.setServer(MQTT_SERVER, 1883);
    mqttClient.setCallback(handler);
    mqttClient.setSocketTimeout(MQTT_SOCKET_TIMEOUT_S);
    if (!mqttClient.setBufferSize(MQTT_BUFFER_SIZE)) {
        logger.log("ERROR: no memory for the MQTT buffer");
    }

    WiFi.persistent(false);
    WiFi.setAutoReconnect(false); // recoveryPolicy decides; two reconnect loops disturb each other
    WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
        lastDisconnectReason = info.wifi_sta_disconnected.reason;
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.mode(WIFI_STA);
    logger.logf("Connecting to Wi-Fi %s", WIFI_SSID);
    beginWifi();
    recovery.start(millis(), healthRecoveryReboots());
}

void manageConnections() {
    const bool wifiNow = WiFi.status() == WL_CONNECTED;
    if (wifiNow != wifiUp) {
        wifiUp = wifiNow;
        if (wifiUp) {
            onWifiUp();
        } else {
            wifiDrops++;
            logger.logf("Wi-Fi lost, reason %u", (unsigned) lastDisconnectReason);
        }
    }

    // loop() also answers keep-alives and notices a dead connection
    const bool mqttNow = wifiUp && mqttClient.loop();
    if (mqttUp && !mqttNow) {
        mqttDrops++;
        logger.logf("MQTT lost, state %d", mqttClient.state());
    }
    mqttUp = mqttNow;

    const uint32_t now = millis();
    switch (recovery.step(now, wifiUp, mqttUp)) {
        case RecoveryPolicy::Action::WifiRetry:
            retryWifi();
            break;
        case RecoveryPolicy::Action::WifiReset:
            resetWifi();
            break;
        case RecoveryPolicy::Action::MqttConnect:
            connectMqtt();
            break;
        case RecoveryPolicy::Action::RebootWifi:
            healthReboot(RebootReason::WifiLost);
            break;
        case RecoveryPolicy::Action::RebootMqtt:
            healthReboot(RebootReason::MqttLost);
            break;
        case RecoveryPolicy::Action::None:
            break;
    }
    if (healthRecoveryReboots() > 0 && recovery.isStable(now)) {
        healthClearRecoveryReboots();
    }

    if (wifiUp) ArduinoOTA.handle();
}

bool isMqttConnected() { return mqttUp; }

bool mqttSend(const char *message) { return mqttClient.publish(MQTT_PUB_TOPIC, message); }

bool mqttPublish(const char *topic, const char *message, bool retained) {
    return mqttClient.publish(topic, message, retained);
}

uint32_t wifiDropCount() { return wifiDrops; }

uint32_t mqttDropCount() { return mqttDrops; }
