#include "SimpleJsonAppender.h"
#include <Arduino.h>
#include <HTTPClient.h>
#include <sstream>
#include "config.h"
#include "logText.h"

// SimpleJsonAppender::serializeEntry implementation (moved from LogEntry::toJson)
std::string SimpleJsonAppender::serializeEntry(const LogEntry &entry) const {
    std::string cleanedMessage = jsonEscape(entry.message);

    // Use explicit job if provided, otherwise default to WHO_AM_I
    std::string jobField = entry.job.empty() ? WHO_AM_I : jsonEscape(entry.job);

    // Use the human-readable timestamp from LogEntry
    std::string timestamp = entry.getHumanTimestamp();

    std::stringstream json;
    json << "{\"id\":" << entry.id << ",\"timestamp\":\"" << timestamp << "\",\"message\":\"" << cleanedMessage <<
            "\",\"job\":\"" << jobField << "\"}";
    return json.str();
}

// SimpleJsonAppender::serializeLogs implementation (moved from Logger::logsToJson)
std::string SimpleJsonAppender::serializeLogs(const std::deque<LogEntry> &logs, uint32_t fromId) const {
    std::stringstream ss;
    ss << "[";
    bool first = true;
    for (const auto &entry: logs) {
        if (entry.id > fromId) {
            if (!first) ss << ",";
            ss << serializeEntry(entry);
            first = false;
        }
    }
    ss << "]";
    return ss.str();
}

FlushResult SimpleJsonAppender::flushLogsToEndpoint(const std::string &serializedLogs) {
    HTTPClient http;
    http.setReuse(false);
    http.setConnectTimeout(LOG_HTTP_TIMEOUT_MS);
    http.setTimeout(LOG_HTTP_TIMEOUT_MS);
    if (!http.begin(LOG_ENDPOINT_URL)) {
        return FlushResult::Retry;
    }
    http.addHeader("Content-Type", "application/json");
    http.setAuthorization(LOG_ENDPOINT_USERNAME, LOG_ENDPOINT_PASSWORD);
    int httpCode = http.POST((uint8_t *) serializedLogs.data(), serializedLogs.size());
    http.end();

    if (httpCode >= 200 && httpCode < 300) {
        return FlushResult::Ok;
    }
    Serial.printf("Log export failed with HTTP code: %d\n", httpCode);
    return isPermanentHttpError(httpCode) ? FlushResult::Rejected : FlushResult::Retry;
}
