#pragma once

void setupWebServer();

// Defined in main.cpp — hand a message to the main loop, which passes it to the transmitter.
// Returns false if it is too long or too many messages are waiting.
bool queueWebMessage(const char* message);

// Defined in main.cpp — seconds since last transmitter heartbeat, -1 if never received
long getSecondsSinceLastHeartbeat();
