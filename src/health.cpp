#include "health.h"
#include <Arduino.h>
#include <esp_core_dump.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include "Logger.h"

#define WATCHDOG_TIMEOUT_S 60
#define HEALTH_MAGIC 0x47415445 // tells valid data from random memory after a power cut

struct PersistentHealth {
    uint32_t magic;
    uint32_t reason;
    uint32_t recoveryReboots;
};

static RTC_NOINIT_ATTR PersistentHealth persistent;
static char resetReason[48] = "unknown";

// Overrides the Arduino default, which accepts new firmware before it has proven anything
extern "C" bool verifyRollbackLater() { return true; }

static const char *chipResetReason() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "power on or reset button";
        case ESP_RST_SW: return "software restart";
        case ESP_RST_PANIC: return "firmware crash";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "watchdog, loop was stuck";
        case ESP_RST_WDT: return "other watchdog";
        case ESP_RST_BROWNOUT: return "supply voltage too low";
        default: return "unknown";
    }
}

static void logSavedCrash() {
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH && CONFIG_ESP_COREDUMP_DATA_FORMAT_ELF
    if (esp_core_dump_image_check() != ESP_OK) return;

    // Too big for the stack. Only addresses are logged, memory contents may include passwords.
    std::unique_ptr<esp_core_dump_summary_t> summary(new esp_core_dump_summary_t());
    if (esp_core_dump_get_summary(summary.get()) == ESP_OK) {
        std::string trace;
        char address[12];
        const uint32_t depth = std::min<uint32_t>(summary->exc_bt_info.depth, 16);
        for (uint32_t i = 0; i < depth; i++) {
            snprintf(address, sizeof(address), " 0x%08x", (unsigned) summary->exc_bt_info.bt[i]);
            trace += address;
        }
        logger.logf("Saved crash: task %.16s, pc 0x%08x, firmware %.16s", summary->exc_task,
                    (unsigned) summary->exc_pc, (const char *) summary->app_elf_sha256);
        logger.log("Saved crash backtrace:" + trace);
    } else {
        logger.log("Saved crash found, but it could not be read");
    }
    esp_core_dump_image_erase(); // report each crash once
#endif
}

void healthBegin() {
    if (persistent.magic != HEALTH_MAGIC) {
        persistent = {HEALTH_MAGIC, (uint32_t) RebootReason::None, 0};
    }
    const char *detail = "";
    if (esp_reset_reason() == ESP_RST_SW) {
        if (persistent.reason == (uint32_t) RebootReason::WifiLost) detail = ", Wi-Fi lost";
        if (persistent.reason == (uint32_t) RebootReason::MqttLost) detail = ", MQTT lost";
    }
    persistent.reason = (uint32_t) RebootReason::None;
    snprintf(resetReason, sizeof(resetReason), "%s%s", chipResetReason(), detail);

    logger.logf("Reset reason: %s (recovery reboots: %u)", resetReason, (unsigned) persistent.recoveryReboots);
    logSavedCrash();
}

void healthStartWatchdog() {
    esp_task_wdt_init(WATCHDOG_TIMEOUT_S, true);
    enableLoopWDT();
}

void healthFeedWatchdog() { esp_task_wdt_reset(); }

void healthReboot(RebootReason reason) {
    persistent.reason = (uint32_t) reason;
    persistent.recoveryReboots++;
    Serial.flush();
    ESP.restart();
}

uint32_t healthRecoveryReboots() { return persistent.recoveryReboots; }

void healthClearRecoveryReboots() { persistent.recoveryReboots = 0; }

const char *healthResetReason() { return resetReason; }

void healthConfirmFirmware() {
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
        state == ESP_OTA_IMG_PENDING_VERIFY && esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
        logger.log("New firmware confirmed");
    }
}
