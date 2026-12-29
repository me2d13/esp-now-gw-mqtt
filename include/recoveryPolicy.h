#pragma once

// Decides what to do when Wi-Fi or MQTT is down. Pure logic without Arduino dependencies.
//
// Wi-Fi down: retry at once, then every 20 s; every 4th try resets the Wi-Fi radio;
//             after 5 minutes reboot.
// MQTT down:  retry every 10 s; after 5 minutes reset Wi-Fi once; after 15 minutes reboot.
//
// Both reboot limits double after each recovery reboot (up to 8x), so a router or broker that is
// down for hours does not make the gateway reboot all the time.

#include <stdint.h>

class RecoveryPolicy {
public:
    enum class Action { None, WifiRetry, WifiReset, MqttConnect, RebootWifi, RebootMqtt };

    static const uint32_t WIFI_RETRY_MS = 20UL * 1000;
    static const uint32_t WIFI_REBOOT_MS = 5UL * 60 * 1000;
    static const uint32_t MQTT_RETRY_MS = 10UL * 1000;
    static const uint32_t MQTT_WIFI_RESET_MS = 5UL * 60 * 1000;
    static const uint32_t MQTT_REBOOT_MS = 15UL * 60 * 1000;
    static const uint32_t STABLE_MS = 10UL * 60 * 1000;

    // Call right after the first WiFi.begin()
    void start(uint32_t now, uint32_t previousRecoveryReboots) {
        m_shift = previousRecoveryReboots > 3 ? 3 : previousRecoveryReboots;
        m_wifiWasUp = false;
        m_wifiDownSince = m_lastWifiAttempt = m_mqttDownSince = m_mqttUpSince = now;
        m_wifiAttempts = 1;
        m_mqttTried = m_mqttWasUp = m_wifiResetForMqtt = false;
    }

    Action step(uint32_t now, bool wifiUp, bool mqttUp) {
        if (!wifiUp) {
            m_mqttWasUp = false;
            if (m_wifiWasUp) {
                m_wifiWasUp = false;
                m_wifiDownSince = m_lastWifiAttempt = now;
                m_wifiAttempts = 1;
                return Action::WifiRetry;
            }
            if (now - m_wifiDownSince >= (WIFI_REBOOT_MS << m_shift)) return Action::RebootWifi;
            if (now - m_lastWifiAttempt < WIFI_RETRY_MS) return Action::None;
            m_lastWifiAttempt = now;
            return (++m_wifiAttempts % 4 == 0) ? Action::WifiReset : Action::WifiRetry;
        }

        if (!m_wifiWasUp) {
            m_wifiWasUp = true;
            m_mqttTried = false;
            // Keep the MQTT timer running if we dropped Wi-Fi ourselves to repair MQTT
            if (!m_wifiResetForMqtt) m_mqttDownSince = now;
        }

        if (mqttUp) {
            if (!m_mqttWasUp) m_mqttUpSince = now;
            m_mqttWasUp = true;
            m_mqttTried = m_wifiResetForMqtt = false;
            m_mqttDownSince = now;
            return Action::None;
        }

        m_mqttWasUp = false;
        const uint32_t down = now - m_mqttDownSince;
        if (down >= (MQTT_REBOOT_MS << m_shift)) return Action::RebootMqtt;
        if (down >= MQTT_WIFI_RESET_MS && !m_wifiResetForMqtt) {
            m_wifiResetForMqtt = true;
            // The caller restarts the connection, so the next attempt is due one interval from now
            m_wifiWasUp = false;
            m_wifiDownSince = m_lastWifiAttempt = now;
            m_wifiAttempts = 1;
            return Action::WifiReset;
        }
        if (m_mqttTried && now - m_lastMqttAttempt < MQTT_RETRY_MS) return Action::None;
        m_mqttTried = true;
        m_lastMqttAttempt = now;
        return Action::MqttConnect;
    }

    // Connected long enough to forget earlier recovery reboots
    bool isStable(uint32_t now) const { return m_mqttWasUp && now - m_mqttUpSince >= STABLE_MS; }

private:
    uint32_t m_shift = 0;
    uint32_t m_wifiDownSince = 0, m_lastWifiAttempt = 0, m_wifiAttempts = 0;
    uint32_t m_mqttDownSince = 0, m_lastMqttAttempt = 0, m_mqttUpSince = 0;
    bool m_wifiWasUp = false, m_mqttWasUp = false, m_mqttTried = false, m_wifiResetForMqtt = false;
};
