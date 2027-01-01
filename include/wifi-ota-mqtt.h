#pragma once

#include <stdint.h>

typedef void (*mqttHandlerType)(char *topic, uint8_t *payload, unsigned int length);

// Start connecting. Returns immediately, the rest happens in manageConnections().
void setupNetwork(mqttHandlerType handler);

// Keep Wi-Fi, MQTT and OTA running. Call from every loop().
void manageConnections();

bool isMqttConnected();

// Publish a message received from the radio. Returns false if it could not be sent.
bool mqttSend(const char *message);

// Publish to any topic. Returns false if it could not be sent.
bool mqttPublish(const char *topic, const char *message, bool retained);

// How often each connection was lost since boot
uint32_t wifiDropCount();
uint32_t mqttDropCount();
