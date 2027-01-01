#pragma once

#include <ArduinoJson.h>

// Commands from CML keypads, see cmlProtocol.h. Needs CML_SIGN_KEY in config.h, otherwise they are refused.

// Sends one line to the transmitter
typedef void (*SerialSender)(const char *line);

// Check a keypad message, publish its command as /cml/<number> and answer the keypad.
// mac is the sender's address, 12 hex characters. Call from loop() only.
void handleCmlMessage(JsonVariantConst message, const char *mac, SerialSender send);
