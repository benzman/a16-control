// Connection to the A16, either through Home Assistant or directly.
//
// Runs in its own FreeRTOS task. The UI only talks to it through this API:
// commands go into a queue, the state comes back as a snapshot.
#pragma once

#include <Arduino.h>

#include "a16/state.h"
#include "settings.h"

namespace net {

enum class Link : uint8_t {
    OFFLINE,     // no WiFi
    CONNECTING,  // connecting to HA / the A16
    NO_A16,      // HA is up but its integration has no connection to the A16
    UP,          // state is live
    ERROR,       // configuration problem (bad token, integration missing) - see detail
};

struct Status {
    Link link = Link::OFFLINE;
    char detail[72] = "";
    uint32_t unanswered = 0;  // direct mode: commands the A16 did not answer
};

void begin();
// Queue a command by name (IR key, "source_hdmi1", "preset_a_3", "speaker_2", ...).
// Returns false when the queue is full or there is no connection.
bool send(const char* command);
// Ask for level meters / head tracker angles (polled only while wanted).
void setFast(bool levels, bool tracker);
// The same for the web page: renewed by every poll, lapses 3 s after the last one.
void setWebFast(bool levels, bool tracker);
// Switching the mode: in HA mode the integration is disabled first (the A16 serves
// only one client); the caller saves the new mode and restarts once DONE.
enum class Switch : uint8_t { NONE, PENDING, DONE, FAILED };
void requestMode(Mode mode);
Switch switchState(char* message, size_t size);  // message: note on DONE, reason on FAILED

// Copy state and status if `version` differs from the current one; returns the current version.
uint32_t snapshot(a16::State& state, Status& status, uint32_t version);

}  // namespace net
