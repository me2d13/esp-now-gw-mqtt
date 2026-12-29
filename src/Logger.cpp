#include "Logger.h"
#include <Arduino.h>
#include <time.h>
#include <stdarg.h>
#include <memory>
#include <WiFi.h>
#include "config.h"

#define LOG_FLUSH_BATCH 20                          // entries per upload, limits memory use
#define LOG_RETRY_MIN_MS (30UL * 1000)              // wait after a failed upload, doubles up to:
#define LOG_RETRY_MAX_MS (10UL * 60 * 1000)
#define LOG_CLOCK_WAIT_MS (2UL * 60 * 1000)         // hold uploads this long for NTP after boot

Logger logger;

// Constructor
Logger::Logger(size_t maxSize)
    : m_maxSize(maxSize), m_lineBuffer{0}, m_lineBufferIndex(0), m_logCounter(0), m_lastFlushedCounter(0),
      m_lastFlushTime(0) {
    // Set default appender to SimpleJsonAppender
    m_appender = std::unique_ptr<LogAppender>(new SimpleJsonAppender());
}

// Set the log appender
void Logger::setAppender(std::unique_ptr<LogAppender> appender) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_appender = std::move(appender);
}

// Add a log entry with a timestamp
LogEntry Logger::log(const std::string &message)
{
    return log(message, "");
}

// Add a log entry with a timestamp and explicit job
LogEntry Logger::log(const std::string &message, const std::string &job) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_logCounter++;

    unsigned long currentMillis = millis();

    // Clean control characters from the message
    std::string cleanedMessage;
    cleanedMessage.reserve(message.size());
    for (char c : message) {
        if ((unsigned char)c >= 32 && c != 127) {
            cleanedMessage += c;
        } else if (c == '\t') {
            cleanedMessage += "    "; // Replace tab with spaces
        }
    }

    const time_t now = time(nullptr);
    LogEntry entry = isClockValid(now)
                         ? LogEntry(m_logCounter, currentMillis, now, cleanedMessage, job) // NTP time available
                         : LogEntry(m_logCounter, currentMillis, cleanedMessage, job); // No NTP time

    m_logs.push_back(entry);
#ifdef LOG_TO_SERIAL
    if (job.empty()) {
        Serial.println((entry.getHumanTimestamp() + " - " + entry.message).c_str());
    } else {
        Serial.println((entry.getHumanTimestamp() + " - [" + job + "] " + entry.message).c_str());
    }
#endif
    if (m_logs.size() > m_maxSize) {
        m_logs.pop_front();
    }
    return entry;
}

void Logger::logf(const char *format, ...) {
    char buffer[256];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    log(std::string(buffer));
}

// Retrieve all log entries
std::deque<LogEntry> Logger::getLogs() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_logs;
}

// Clear all log entries
void Logger::clearLogs()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_logs.clear();
}

// Retrieve the size of the log
size_t Logger::size() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_logs.size();
}

void Logger::print(const std::string &message)
{
    // Add message to buffer with bounds check
    for (char c : message)
    {
        if (m_lineBufferIndex < (int)sizeof(m_lineBuffer) - 1) {
            m_lineBuffer[m_lineBufferIndex++] = c;
        }
    }
}

void Logger::println()
{
    // Log buffer (without raw \n)
    if (m_lineBufferIndex > 0) {
        log(std::string(m_lineBuffer, m_lineBufferIndex));
    } else {
        log("");
    }
    // Clear buffer
    m_lineBufferIndex = 0;
}

void Logger::println(const std::string &message)
{
    print(message);
    println();
}

void Logger::print(const char *message)
{
    print(std::string(message));
}

void Logger::print(const char message)
{
    print(std::string(1, message));
}

void Logger::startFlushTask() {
    // Core 0, lowest useful priority: the main loop runs on core 1
    if (xTaskCreatePinnedToCore(flushTask, "logflush", 10240, this, 1, nullptr, 0) != pdPASS) {
        log("ERROR: log upload task could not be started");
    }
}

void Logger::flushTask(void *self) {
    Logger *logger = static_cast<Logger *>(self);
    unsigned long retryDelay = 0;
    unsigned long lastFailure = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (WiFi.status() != WL_CONNECTED) continue;
        if (!isClockValid(time(nullptr)) && millis() < LOG_CLOCK_WAIT_MS) continue;
        if (retryDelay > 0 && millis() - lastFailure < retryDelay) continue;
        if (!logger->isFlushDue()) continue;

        FlushResult result;
        try {
            result = logger->flushLogs();
        } catch (const std::bad_alloc &) {
            Serial.println("Log upload skipped: out of memory");
            result = FlushResult::Retry;
        }

        if (result == FlushResult::Retry) {
            lastFailure = millis();
            retryDelay = retryDelay == 0 ? LOG_RETRY_MIN_MS : std::min(retryDelay * 2, LOG_RETRY_MAX_MS);
        } else {
            retryDelay = 0;
        }
    }
}

bool Logger::isFlushDue() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const uint32_t unsent = m_logCounter - m_lastFlushedCounter;
    return unsent >= LOG_FLUSH_COUNT_LIMIT ||
           (unsent > 0 && millis() - m_lastFlushTime >= LOG_FLUSH_TIMEOUT_S * 1000UL);
}

FlushResult Logger::flushLogs() {
    std::deque<LogEntry> batch;
    uint32_t alreadyFlushed;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        alreadyFlushed = m_lastFlushedCounter;
        for (const auto &entry: m_logs) {
            if (entry.id <= m_lastFlushedCounter) continue;
            batch.push_back(entry);
            if (batch.size() >= LOG_FLUSH_BATCH) break;
        }
        if (batch.empty()) {
            m_lastFlushedCounter = m_logCounter; // unsent entries were cleared
            return FlushResult::Ok;
        }
    }

    const unsigned long nowMillis = millis();
    const time_t nowTime = time(nullptr);
    for (auto &entry: batch) {
        entry.resolveSystemTime(nowMillis, nowTime);
    }

    // The network part runs without holding the lock
    const FlushResult result = m_appender->flushLogsToEndpoint(m_appender->serializeLogs(batch, 0));
    if (result == FlushResult::Retry) return result;

    // Entries that fell out of the full buffer before they could be sent
    m_droppedCount += batch.front().id - alreadyFlushed - 1;
    if (result == FlushResult::Rejected) m_droppedCount += batch.size();

    std::lock_guard<std::mutex> lock(m_mutex);
    m_lastFlushedCounter = batch.back().id;
    m_lastFlushTime = millis();
    return result;
}

// Convenience functions to switch appenders
void Logger::useJsonAppender() {
    auto jsonAppender = std::unique_ptr<LogAppender>(new SimpleJsonAppender());
    setAppender(std::move(jsonAppender));
}

void Logger::useOpenTelemetryAppender(const std::string &serviceName, const std::string &serviceVersion,
                                      const std::string &otlpEndpoint) {
    auto otlpAppender = std::unique_ptr<LogAppender>(
        new OpenTelemetryAppender(serviceName, serviceVersion, otlpEndpoint));
    setAppender(std::move(otlpAppender));
}
