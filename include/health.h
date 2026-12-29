#pragma once

#include <stdint.h>

// Restart diagnostics and the hardware watchdog

// Why the firmware restarted itself. Survives a restart, but not a power cut.
enum class RebootReason : uint32_t { None = 0, WifiLost = 1, MqttLost = 2 };

// Log why the chip restarted and any saved crash. Call once, early in setup().
void healthBegin();

// Restart the chip if loop() stops running for WATCHDOG_TIMEOUT_S. Call at the end of setup().
void healthStartWatchdog();

// Call during long operations that block loop() on purpose, such as a firmware update
void healthFeedWatchdog();

// Remember the reason and restart
void healthReboot(RebootReason reason);

// Recovery reboots since the last time the connection was stable
uint32_t healthRecoveryReboots();
void healthClearRecoveryReboots();

const char *healthResetReason();

// Accept a freshly uploaded firmware. Without this call the next restart brings the old one back.
void healthConfirmFirmware();
