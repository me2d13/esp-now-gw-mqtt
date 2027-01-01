#pragma once

// Rules for commands sent by CML keypads over ESP-NOW. No Arduino dependencies, so they can be unit tested.
// The same file is in esp-now-cml-keypad and esp-now-gw-mqtt. Keep both copies identical.
//
// Keypad to gateway:  {"cml":"90","from":"CML-KEYPAD","counter":12,"mv":3950,"sig":"<16 hex>"}
// Gateway to keypad:  {"cmlAck":12,"status":"ok","last":12,"sig":"<16 hex>"}
//
// The counter grows with every command and a repeated transmission keeps its counter, so the gateway
// runs each command at most once. That matters: a second gate command would reverse the gate.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace cml {

constexpr size_t MAX_COMMAND_LENGTH = 8;
constexpr size_t MAX_NAME_LENGTH = 15;   // also the longest key name in the ESP32 flash storage
constexpr size_t SIGNATURE_LENGTH = 16;  // hex characters
constexpr size_t SIGNED_TEXT_SIZE = 80;

// Instead of a number: checks the whole way to the MQTT broker, but runs nothing
constexpr const char *TEST_COMMAND = "test";

constexpr const char *STATUS_OK = "ok";           // passed to the MQTT broker
constexpr const char *STATUS_OFFLINE = "offline"; // not run, the gateway has no MQTT connection
constexpr const char *STATUS_STALE = "stale";     // not run, counter too low. "last" tells the right one
constexpr const char *STATUS_UNSURE = "unsure";   // the gateway restarted meanwhile and does not know

inline bool isNumber(const char *text) {
    if (text == nullptr) return false;
    const size_t length = strlen(text);
    if (length == 0 || length > MAX_COMMAND_LENGTH) return false;
    for (size_t i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9') return false;
    }
    return true;
}

inline bool isTest(const char *text) { return text != nullptr && strcmp(text, TEST_COMMAND) == 0; }

// The name is used in an MQTT topic and in the signed text, so only safe characters are allowed
inline bool isValidName(const char *name) {
    if (name == nullptr) return false;
    const size_t length = strlen(name);
    if (length == 0 || length > MAX_NAME_LENGTH) return false;
    for (size_t i = 0; i < length; i++) {
        const char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return false;
    }
    return true;
}

// Texts to sign. Every field that matters is included.
inline void requestText(char (&out)[SIGNED_TEXT_SIZE], const char *from, const char *command, uint32_t counter,
                        uint32_t batteryMv) {
    snprintf(out, sizeof(out), "cml|%s|%s|%lu|%lu", from, command, (unsigned long) counter, (unsigned long) batteryMv);
}

inline void replyText(char (&out)[SIGNED_TEXT_SIZE], const char *from, uint32_t counter, const char *status,
                      uint32_t last) {
    snprintf(out, sizeof(out), "ack|%s|%lu|%s|%lu", from, (unsigned long) counter, status, (unsigned long) last);
}

inline bool isSameSignature(const char *a, const char *b) {
    if (a == nullptr || b == nullptr || strlen(a) != SIGNATURE_LENGTH || strlen(b) != SIGNATURE_LENGTH) return false;
    unsigned char difference = 0; // no early exit, the time must not tell how much was right
    for (size_t i = 0; i < SIGNATURE_LENGTH; i++) difference |= (unsigned char) (a[i] ^ b[i]);
    return difference == 0;
}

enum class Verdict {
    Execute,   // new command
    Duplicate, // repeated transmission of the last command: repeat the answer only
    Unsure,    // same counter, but the gateway no longer knows the answer
    Stale      // old counter: recorded message, or the keypad lost its memory
};

// lastCounter is 0 if nothing was received yet. isLastMessage: same signature as the last handled one.
inline Verdict judge(uint32_t lastCounter, uint32_t counter, bool isLastMessage) {
    if (counter > lastCounter) return Verdict::Execute;
    if (counter < lastCounter) return Verdict::Stale;
    return isLastMessage ? Verdict::Duplicate : Verdict::Unsure;
}

} // namespace cml
