#include "cmlKeypad.h"
#include <Arduino.h>
#include <Preferences.h>
#include <mbedtls/md.h>
#include "cmlProtocol.h"
#include "config.h"
#include "Logger.h"
#include "wifi-ota-mqtt.h"

#ifndef CML_COMMAND_TOPIC
#define CML_COMMAND_TOPIC "/cml/"
#endif

#ifdef CML_SIGN_KEY

#define NVS_NAMESPACE "cml"

// The last handled message, to answer repeated transmissions without running the command again
static char lastSignature[cml::SIGNATURE_LENGTH + 1] = "";
static const char *lastStatus = cml::STATUS_UNSURE;

static void sign(const char *text, char (&signature)[cml::SIGNATURE_LENGTH + 1]) {
    uint8_t hash[32] = {0};
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const uint8_t *) CML_SIGN_KEY, strlen(CML_SIGN_KEY),
                    (const uint8_t *) text, strlen(text), hash);
    for (size_t i = 0; i < cml::SIGNATURE_LENGTH / 2; i++) snprintf(signature + 2 * i, 3, "%02x", hash[i]);
}

static uint32_t loadCounter(const char *name) {
    Preferences preferences;
    if (!preferences.begin(NVS_NAMESPACE, true)) return 0; // nothing saved yet
    const uint32_t counter = preferences.getUInt(name, 0);
    preferences.end();
    return counter;
}

static bool saveCounter(const char *name, uint32_t counter) {
    Preferences preferences;
    if (!preferences.begin(NVS_NAMESPACE, false)) return false;
    const bool saved = preferences.putUInt(name, counter) == sizeof(counter);
    preferences.end();
    return saved;
}

static void reply(const char *mac, const char *from, uint32_t counter, const char *status, uint32_t last,
                  SerialSender send) {
    char text[cml::SIGNED_TEXT_SIZE], signature[cml::SIGNATURE_LENGTH + 1];
    cml::replyText(text, from, counter, status, last);
    sign(text, signature);
    JsonDocument doc;
    doc["to"] = mac;
    doc["message"]["cmlAck"] = counter;
    doc["message"]["status"] = status;
    doc["message"]["last"] = last;
    doc["message"]["sig"] = signature;
    String line;
    serializeJson(doc, line);
    send(line.c_str());
}

static const char *execute(const char *from, const char *command, uint32_t batteryMv) {
    if (!isMqttConnected()) return cml::STATUS_OFFLINE;
    char topic[64], status[96];
    if (!cml::isTest(command)) {
        snprintf(topic, sizeof(topic), "%s%s", CML_COMMAND_TOPIC, command);
        if (!mqttPublish(topic, "", false)) return cml::STATUS_OFFLINE;
    }
    snprintf(topic, sizeof(topic), "/devices/%s/status", from);
    snprintf(status, sizeof(status), "{\"battery\":%.2f,\"command\":\"%s\"}", batteryMv / 1000.0, command);
    const bool published = mqttPublish(topic, status, true);
    // For a real command this is only extra information, for a test it is the test
    return published || !cml::isTest(command) ? cml::STATUS_OK : cml::STATUS_OFFLINE;
}

void handleCmlMessage(JsonVariantConst message, const char *mac, SerialSender send) {
    const char *command = message["cml"] | "";
    const char *from = message["from"] | "";
    const char *signature = message["sig"] | "";
    const uint32_t counter = message["counter"] | 0U;
    const uint32_t batteryMv = message["mv"] | 0U;

    if (!cml::isValidName(from) || !(cml::isNumber(command) || cml::isTest(command)) || counter == 0) {
        logger.logf("CML: invalid message from %s ignored", mac);
        return;
    }
    char text[cml::SIGNED_TEXT_SIZE], expected[cml::SIGNATURE_LENGTH + 1];
    cml::requestText(text, from, command, counter, batteryMv);
    sign(text, expected);
    if (!cml::isSameSignature(expected, signature)) {
        logger.logf("CML: WARNING, message from %s has a wrong signature, ignored", mac);
        return;
    }

    const uint32_t last = loadCounter(from);
    switch (cml::judge(last, counter, cml::isSameSignature(signature, lastSignature))) {
        case cml::Verdict::Execute:
            // Saved first: after a restart in between the command is lost, but never run twice
            if (!saveCounter(from, counter)) {
                logger.log("CML: ERROR, counter could not be saved, command refused");
                reply(mac, from, counter, cml::STATUS_OFFLINE, last, send);
                return;
            }
            lastStatus = execute(from, command, batteryMv);
            strlcpy(lastSignature, signature, sizeof(lastSignature));
            reply(mac, from, counter, lastStatus, counter, send);
            logger.logf("CML: command %s from %s, counter %u, battery %u mV: %s", command, from, (unsigned) counter,
                        (unsigned) batteryMv, lastStatus);
            break;
        case cml::Verdict::Duplicate:
            reply(mac, from, counter, lastStatus, last, send);
            break;
        case cml::Verdict::Unsure:
            reply(mac, from, counter, cml::STATUS_UNSURE, last, send);
            logger.logf("CML: counter %u from %s was already used, not run", (unsigned) counter, from);
            break;
        case cml::Verdict::Stale:
            reply(mac, from, counter, cml::STATUS_STALE, last, send);
            logger.logf("CML: old counter %u from %s, last was %u, not run", (unsigned) counter, from, (unsigned) last);
            break;
    }
}

#else

void handleCmlMessage(JsonVariantConst, const char *mac, SerialSender) {
    logger.logf("CML: message from %s ignored, CML_SIGN_KEY is not set in config.h", mac);
}

#endif
