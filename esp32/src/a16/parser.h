// Incremental parser for the A16 response stream - port of a16/parser.py.
//
// Wire format (verified on FW 2.17): tokens terminated by NUL, messages by CR;
// tokens are KEY=VALUE or bare Vnn / Ann / Mnn speaker tokens.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include <string>

#include "state.h"

namespace a16 {

// What a message touched (bit flags returned by Parser::feed)
enum : uint16_t {
    F_STATE = 1 << 0,          // persistent state changed
    F_LEVELS = 1 << 1,         // level meters arrived
    F_TRACKER = 1 << 2,        // head tracker angles arrived
    F_USER_A_BLOCK = 1 << 3,   // periodic user A broadcast seen
    F_RESPONSE = 1 << 4,       // a message other than the user A block: answers a command
    F_NEED_SPEAKERS = 1 << 5,  // active speaker set is stale -> query 'af'
    F_NEED_LAYOUT = 1 << 6,    // preset/layout changed -> query 'ae', '37', 'a0'
};

class Parser {
public:
    explicit Parser(State& state) : s_(state) {}
    uint16_t feed(const uint8_t* data, size_t len);
    void reset() { buf_.clear(); }

private:
    void message(const std::string& raw);
    void pair(const std::string& key, const std::string& value);
    template <class T>
    void set(T& field, const T& value) {
        if (field != value) {
            field = value;
            touched_ |= F_STATE;
        }
    }

    State& s_;
    std::string buf_;
    uint16_t touched_ = 0;
};

int toInt(const std::string& text);  // leading integer, UNKNOWN if none

}  // namespace a16
