#pragma once

// Text helpers shared by the log appenders. No Arduino dependencies, so they can be unit tested.

#include <cstdio>
#include <string>

// Upload timeout. Uploads run in their own task, so this never delays gate commands.
#define LOG_HTTP_TIMEOUT_MS 3000

// Escape text for use inside a JSON string. Bytes outside ASCII become '?': a badly decrypted
// radio message is not valid UTF-8 and would make the endpoint refuse the whole upload.
inline std::string jsonEscape(const std::string &text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char) c;
        } else if (c == '\n' || c == '\r') {
            continue;
        } else if (c < 32) {
            out += ' ';
        } else if (c >= 127) {
            out += '?';
        } else {
            out += (char) c;
        }
    }
    return out;
}

// 4xx means the request itself is wrong. 408 and 429 are the exceptions: they ask for a retry.
inline bool isPermanentHttpError(int code) {
    return code >= 400 && code < 500 && code != 408 && code != 429;
}
