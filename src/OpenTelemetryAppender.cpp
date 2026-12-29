#include "OpenTelemetryAppender.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <sstream>
#include "logText.h"

// OpenTelemetryAppender implementation
OpenTelemetryAppender::OpenTelemetryAppender(const std::string &serviceName, const std::string &serviceVersion,
                                             const std::string &otlpEndpoint)
    : m_serviceName(serviceName), m_serviceVersion(serviceVersion), m_otlpEndpoint(otlpEndpoint) {
}

std::string OpenTelemetryAppender::serializeEntry(const LogEntry &entry) const {
    std::stringstream otlp;

    // 0 means "unknown" in OTLP; sending millis() as a date would file the entry under 1970
    uint64_t timeNanos = entry.systemTimeAvailable ? entry.getNanosTimestamp() : 0;

    // Escape the message
    std::string escapedMessage = escapeJsonString(entry.message);

    // Use job field or service name
    std::string serviceName = entry.job.empty() ? m_serviceName : escapeJsonString(entry.job);

    // Create OTLP log record
    otlp << "{"
            << "\"timeUnixNano\":\"" << timeNanos << "\","
            << "\"severityNumber\":9," // INFO level
            << "\"severityText\":\"INFO\","
            << "\"body\":{"
            << "\"stringValue\":\"" << escapedMessage << "\""
            << "},"
            << "\"attributes\":["
            << "{"
            << "\"key\":\"service.name\","
            << "\"value\":{\"stringValue\":\"" << serviceName << "\"}"
            << "},"
            << "{"
            << "\"key\":\"service.version\","
            << "\"value\":{\"stringValue\":\"" << m_serviceVersion << "\"}"
            << "},"
            << "{"
            << "\"key\":\"log.id\","
            << "\"value\":{\"intValue\":\"" << entry.id << "\"}"
            << "},"
            << "{"
            << "\"key\":\"source.timestamp\","
            << "\"value\":{\"stringValue\":\"" << entry.getHumanTimestamp() << "\"}"
            << "},"
            << "{"
            << "\"key\":\"millis.from.start\","
            << "\"value\":{\"intValue\":\"" << entry.millisFromStart << "\"}"
            << "},"
            << "{"
            << "\"key\":\"ntp.available\","
            << "\"value\":{\"boolValue\":" << (entry.systemTimeAvailable ? "true" : "false") << "}"
            << "}"
            << "]"
            << "}";

    return otlp.str();
}

std::string OpenTelemetryAppender::serializeLogs(const std::deque<LogEntry> &logs, uint32_t fromId) const {
    std::stringstream otlp;

    // Get current IP address and MAC address (convert Arduino String to std::string)
    std::string ipAddress = WiFi.localIP().toString().c_str();
    std::string macAddress = WiFi.macAddress().c_str();

    // Create OTLP export request structure
    otlp << "{"
            << "\"resourceLogs\":["
            << "{"
            << "\"resource\":{"
            << "\"attributes\":["
            << "{"
            << "\"key\":\"service.name\","
            << "\"value\":{\"stringValue\":\"" << m_serviceName << "\"}"
            << "},"
            << "{"
            << "\"key\":\"service.version\","
            << "\"value\":{\"stringValue\":\"" << m_serviceVersion << "\"}"
            << "},"
            << "{"
            << "\"key\":\"telemetry.sdk.name\","
            << "\"value\":{\"stringValue\":\"esp32-logger\"}"
            << "},"
            << "{"
            << "\"key\":\"telemetry.sdk.version\","
            << "\"value\":{\"stringValue\":\"1.0.0\"}"
            << "},"
            << "{"
            << "\"key\":\"host.name\","
            << "\"value\":{\"stringValue\":\"" << ipAddress << "\"}"
            << "},"
            << "{"
            << "\"key\":\"host.ip\","
            << "\"value\":{\"stringValue\":\"" << ipAddress << "\"}"
            << "},"
            << "{"
            << "\"key\":\"host.mac\","
            << "\"value\":{\"stringValue\":\"" << macAddress << "\"}"
            << "},"
            << "{"
            << "\"key\":\"device.type\","
            << "\"value\":{\"stringValue\":\"esp32\"}"
            << "},"
            << "{"
            << "\"key\":\"device.model.name\","
            << "\"value\":{\"stringValue\":\"ESP32\"}"
            << "}"
            << "]"
            << "},"
            << "\"scopeLogs\":["
            << "{"
            << "\"scope\":{"
            << "\"name\":\"esp32-logger\","
            << "\"version\":\"1.0.0\""
            << "},"
            << "\"logRecords\":[";

    bool first = true;
    for (const auto &entry: logs) {
        if (entry.id > fromId) {
            if (!first) otlp << ",";
            otlp << serializeEntry(entry);
            first = false;
        }
    }

    otlp << "]"
            << "}"
            << "]"
            << "}"
            << "]"
            << "}";

    return otlp.str();
}

FlushResult OpenTelemetryAppender::flushLogsToEndpoint(const std::string &serializedLogs) {
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(LOG_HTTP_TIMEOUT_MS);
    http.setTimeout(LOG_HTTP_TIMEOUT_MS);
    if (!http.begin(m_otlpEndpoint.c_str())) {
        return FlushResult::Retry;
    }
    http.addHeader("Content-Type", "application/json");
    int httpCode = http.POST((uint8_t *) serializedLogs.data(), serializedLogs.size());
    http.end();

    if (httpCode >= 200 && httpCode < 300) {
        return FlushResult::Ok;
    }
    Serial.printf("OTLP export failed with HTTP code: %d\n", httpCode);
    return isPermanentHttpError(httpCode) ? FlushResult::Rejected : FlushResult::Retry;
}

std::string OpenTelemetryAppender::escapeJsonString(const std::string &str) const {
    return jsonEscape(str);
}
