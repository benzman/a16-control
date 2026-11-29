// State model of a Realiser A16 - C++ mirror of custom_components/realiser_a16/a16/state.py.
// Portable: no Arduino dependency, so it builds in the native test environment too.
#pragma once

#include <stdint.h>

#include <string>

namespace a16 {

constexpr int UNKNOWN = -32768;  // int field not reported yet
// Tri-state flags (int8_t): -1 unknown, 0 false, 1 true.

struct UserState {
    std::string name;         // AUR / BUR
    int preset = UNKNOWN;     // PA / PB
    int volume = UNKNOWN;     // VA / VB
    int triLevel = UNKNOWN;   // TRI (only with tri-level enabled)
    int8_t muted = -1;        // MUTEA / MUTEB - only known after a mute toggle
    std::string room;         // AROOM
    std::string subject;      // ANAME
    std::string layout;       // ASPKR
    std::string hpeqFile;     // AQFILE
    std::string hpeqSubject;  // AQNAME
    std::string hpeqDate;     // AQDATE
    std::string hpeqType;     // AQTYPE
    std::string headphone;    // AQMOD
    int8_t tactile = -1;      // ATACT
    std::string assignments[25];  // ACHn / BCHn, index 1..24
    int htAzimuth = UNKNOWN;      // AHTA / BHTA
    int htElevation = UNKNOWN;    // AHTE / BHTE
};

// L1..L24, then AHL AHR ATL ATR BHL BHR BTL BTR (headphone / tactile, left / right)
constexpr int LEVEL_COUNT = 32;
extern const char* const LEVEL_KEYS[LEVEL_COUNT];
int levelIndex(const std::string& key);  // -1 if not a level key

struct State {
    std::string power;     // PWR: ON / STANDBY / BOOT
    std::string source;    // IN
    std::string decoder;   // DEC ("Audio" in Centro)
    std::string format;    // LM
    std::string upmixer;   // UMIX
    std::string htMode;    // HTMODE
    std::string legacy;    // LEG
    std::string userMode;  // USER: SINGLE / DUAL
    std::string mode;      // MODE: SVS / AV / MIX
    std::string soloMode;  // ALL: SOLO / MUTE
    std::string lastKey;   // KEY=nn
    int8_t test = -1;      // TEST: LOOP / OFF
    int8_t htActive = -1;  // HT: ACTIVE / OFF - only known after the HT key
    int page = UNKNOWN;    // PAGE (menu page, 0 = home)
    UserState a, b;
    uint64_t visible = 0;  // bit n = speaker id n (1..52) shown in the current layout
    uint64_t active = 0;   // bit n = speaker id n active
    int8_t allActive = -1;
    int16_t levels[LEVEL_COUNT] = {};
    std::string fwA16, fwApm, fwHsr, fwHt, serial;  // A16FW APMFW HSRFW HTFW A16SN

    bool isOn() const { return power == "ON"; }
    bool dual() const { return userMode != "SINGLE"; }
    UserState& user(char which) { return (which == 'A' || which == 'a') ? a : b; }
    const UserState& user(char which) const { return (which == 'A' || which == 'a') ? a : b; }
};

inline bool hasSpeaker(uint64_t mask, int id) { return id > 0 && id < 64 && ((mask >> id) & 1); }

}  // namespace a16
