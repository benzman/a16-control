#include "parser.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <utility>
#include <vector>

namespace a16 {

const char* const LEVEL_KEYS[LEVEL_COUNT] = {
    "L1",  "L2",  "L3",  "L4",  "L5",  "L6",  "L7",  "L8",  "L9",  "L10", "L11",
    "L12", "L13", "L14", "L15", "L16", "L17", "L18", "L19", "L20", "L21", "L22",
    "L23", "L24", "AHL", "AHR", "ATL", "ATR", "BHL", "BHR", "BTL", "BTR",
};

namespace {

constexpr size_t MAX_BUFFER = 8192;

std::string trim(const std::string& text) {
    size_t start = 0, end = text.size();
    while (start < end && isspace(static_cast<unsigned char>(text[start]))) start++;
    while (end > start && isspace(static_cast<unsigned char>(text[end - 1]))) end--;
    return text.substr(start, end - start);
}

bool allDigits(const std::string& text, size_t from) {
    if (from >= text.size()) return false;
    for (size_t i = from; i < text.size(); i++)
        if (!isdigit(static_cast<unsigned char>(text[i]))) return false;
    return true;
}

}  // namespace

int toInt(const std::string& text) {
    const char* p = text.c_str();
    while (*p == ' ' || *p == '\t') p++;
    const char* digits = (*p == '-') ? p + 1 : p;
    if (!isdigit(static_cast<unsigned char>(*digits))) return UNKNOWN;
    return static_cast<int>(strtol(p, nullptr, 10));
}

int levelIndex(const std::string& key) {
    if (key.size() >= 2 && key[0] == 'L' && allDigits(key, 1)) {
        int n = atoi(key.c_str() + 1);
        return (n >= 1 && n <= 24) ? n - 1 : -1;
    }
    if (key.size() == 3 && (key[0] == 'A' || key[0] == 'B') && (key[1] == 'H' || key[1] == 'T') &&
        (key[2] == 'L' || key[2] == 'R'))
        return 24 + (key[0] == 'B') * 4 + (key[1] == 'T') * 2 + (key[2] == 'R');
    return -1;
}

uint16_t Parser::feed(const uint8_t* data, size_t len) {
    touched_ = 0;
    buf_.append(reinterpret_cast<const char*>(data), len);
    size_t end;
    while ((end = buf_.find('\r')) != std::string::npos) {
        std::string msg = buf_.substr(0, end);
        buf_.erase(0, end + 1);
        message(msg);
    }
    if (buf_.size() > MAX_BUFFER) {  // no terminator in sight: don't grow forever
        std::string msg;
        msg.swap(buf_);
        message(msg);
    }
    return touched_;
}

void Parser::message(const std::string& raw) {
    std::vector<std::pair<std::string, std::string>> pairs;
    uint64_t masks[3] = {0, 0, 0};  // V, A, M
    bool seen[3] = {false, false, false};
    bool hasAur = false, hasAll = false;

    size_t start = 0;
    while (start <= raw.size()) {
        size_t end = raw.find('\0', start);
        if (end == std::string::npos) end = raw.size();
        std::string token = trim(raw.substr(start, end - start));
        start = end + 1;
        if (token.empty()) continue;
        size_t eq = token.find('=');
        if (eq != std::string::npos) {
            std::string key = trim(token.substr(0, eq));
            if (key == "AUR") hasAur = true;
            if (key == "ALL") hasAll = true;
            pairs.emplace_back(key, trim(token.substr(eq + 1)));
        } else if (token.size() == 3 && strchr("VAM", token[0]) && allDigits(token, 1)) {
            int kind = token[0] == 'V' ? 0 : token[0] == 'A' ? 1 : 2;
            int id = atoi(token.c_str() + 1);
            seen[kind] = true;
            if (id < 64) masks[kind] |= 1ULL << id;
        }
        // anything else is an unknown token - ignored here
    }

    if ((!pairs.empty() || seen[0] || seen[1] || seen[2]) && !hasAur) touched_ |= F_RESPONSE;
    for (const auto& kv : pairs) pair(kv.first, kv.second);

    // speakers - bit 0 is the "00" marker, not a speaker
    if (seen[0]) set(s_.visible, masks[0] & ~1ULL);
    if (seen[1] && (seen[0] || hasAll)) {
        // 'ae' / 'af' answer: complete list of active speakers
        set(s_.active, masks[1] & ~1ULL);
        set(s_.allActive, static_cast<int8_t>((masks[1] & 1) ? 1 : 0));
        touched_ &= ~F_NEED_SPEAKERS;
    } else if (seen[1] || seen[2]) {
        // answer to a speaker select: only a delta, ask for the full list
        set(s_.active, (s_.active | (masks[1] & ~1ULL)) & ~masks[2]);
        touched_ |= F_NEED_SPEAKERS;
    }
}

void Parser::pair(const std::string& key, const std::string& value) {
    struct Text { const char* key; std::string State::*field; };
    static const Text GLOBAL_TEXT[] = {
        {"IN", &State::source},     {"DEC", &State::decoder}, {"LM", &State::format},
        {"UMIX", &State::upmixer},  {"HTMODE", &State::htMode}, {"LEG", &State::legacy},
        {"USER", &State::userMode}, {"PWR", &State::power},   {"MODE", &State::mode},
        {"KEY", &State::lastKey},
    };
    struct UserText { const char* suffix; std::string UserState::*field; };
    static const UserText USER_TEXT[] = {
        {"UR", &UserState::name},          {"ROOM", &UserState::room},
        {"NAME", &UserState::subject},     {"SPKR", &UserState::layout},
        {"QFILE", &UserState::hpeqFile},   {"QNAME", &UserState::hpeqSubject},
        {"QDATE", &UserState::hpeqDate},   {"QTYPE", &UserState::hpeqType},
        {"QMOD", &UserState::headphone},
    };

    for (const auto& t : GLOBAL_TEXT) {
        if (key == t.key) {
            set(s_.*t.field, value);
            return;
        }
    }

    if (key == "ALL") {
        if (s_.soloMode != value) touched_ |= F_NEED_SPEAKERS;
        set(s_.soloMode, value);
    } else if (key == "TEST") {
        set(s_.test, static_cast<int8_t>(value != "OFF"));
    } else if (key == "HT") {
        set(s_.htActive, static_cast<int8_t>(value == "ACTIVE"));
    } else if (key == "PAGE") {
        set(s_.page, toInt(value));
    } else if (key == "MUTEA" || key == "MUTEB") {
        set(s_.user(key[4]).muted, static_cast<int8_t>(value == "MUTE"));
    } else if (key == "VA" || key == "VB") {
        UserState& user = s_.user(key[1]);
        set(user.volume, toInt(value));
        size_t tri = value.find("TRI=");
        if (tri != std::string::npos) set(user.triLevel, toInt(value.substr(tri + 4)));
    } else if (key == "TRI") {
        set(s_.a.triLevel, toInt(value));
    } else if (key == "PA" || key == "PB") {
        UserState& user = s_.user(key[1]);
        int preset = toInt(value);
        if (user.preset != UNKNOWN && user.preset != preset) touched_ |= F_NEED_LAYOUT;
        set(user.preset, preset);
    } else if (key == "AHTA" || key == "AHTE" || key == "BHTA" || key == "BHTE") {
        UserState& user = s_.user(key[0]);
        (key[3] == 'A' ? user.htAzimuth : user.htElevation) = toInt(value);
        touched_ |= F_TRACKER;
    } else if (int level = levelIndex(key); level >= 0) {
        int v = toInt(value);
        s_.levels[level] = static_cast<int16_t>(v == UNKNOWN ? 0 : v);
        touched_ |= F_LEVELS;
    } else if (key == "A16FW") {
        set(s_.fwA16, value);
    } else if (key == "APMFW") {
        set(s_.fwApm, value);
    } else if (key == "HSRFW") {
        set(s_.fwHsr, value);
    } else if (key == "HTFW") {
        set(s_.fwHt, value);
    } else if (key == "A16SN") {
        set(s_.serial, value);
    } else if (key.size() > 3 && (key[0] == 'A' || key[0] == 'B') && key.compare(1, 2, "CH") == 0 &&
               allDigits(key, 3)) {
        int ch = atoi(key.c_str() + 3);
        if (ch >= 1 && ch <= 24) set(s_.user(key[0]).assignments[ch], value);
    } else if (key == "ATACT" || key == "BTACT") {
        set(s_.user(key[0]).tactile, static_cast<int8_t>(value == "ON"));
    } else if (key.size() > 1 && (key[0] == 'A' || key[0] == 'B')) {
        UserState& user = s_.user(key[0]);
        for (const auto& t : USER_TEXT) {
            if (key.compare(1, std::string::npos, t.suffix) != 0) continue;
            std::string& field = user.*t.field;
            if (t.field == &UserState::layout && !field.empty() && field != value)
                touched_ |= F_NEED_LAYOUT;
            if (key == "AUR") touched_ |= F_USER_A_BLOCK;
            set(field, value);
            return;
        }
    }
    // unknown keys are ignored
}

}  // namespace a16
