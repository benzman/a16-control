#include "commands.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

namespace a16 {

namespace {

// strict decimal 1..max, -1 otherwise
int number(const char* text, int max) {
    if (!*text) return -1;
    for (const char* p = text; *p; p++)
        if (!isdigit(static_cast<unsigned char>(*p))) return -1;
    int n = atoi(text);
    return (n >= 1 && n <= max) ? n : -1;
}

}  // namespace

int resolveCommand(const char* raw) {
    char name[32];
    size_t len = strlen(raw);
    if (len == 0 || len >= sizeof(name)) return -1;
    for (size_t i = 0; i <= len; i++) name[i] = static_cast<char>(tolower(static_cast<unsigned char>(raw[i])));

    for (const auto& key : IR_KEYS)
        if (strcmp(name, key.name) == 0) return key.code;
    for (const auto& cmd : COMMANDS)
        if (strcmp(name, cmd.name) == 0) return cmd.code;

    if (strncmp(name, "0x", 2) == 0 && len > 2 && len <= 4) {
        char* end;
        long code = strtol(name + 2, &end, 16);
        return (*end == '\0' && code >= 0 && code <= 0xff) ? static_cast<int>(code) : -1;
    }
    if (strncmp(name, "source_", 7) == 0) {
        for (const auto& src : SOURCES)
            if (strcmp(name + 7, src.name) == 0) return src.code;
        return -1;
    }
    if (strncmp(name, "preset_a_", 9) == 0 || strncmp(name, "preset_b_", 9) == 0) {
        int n = number(name + 9, PRESET_COUNT);
        if (n < 0) return -1;
        return (name[7] == 'a' ? PRESET_A_BASE : PRESET_B_BASE) + n - 1;
    }
    if (strncmp(name, "speaker_", 8) == 0) {
        int n = number(name + 8, SPEAKER_COMMAND_MAX);
        return n < 0 ? -1 : SPEAKER_BASE + n;
    }
    return -1;
}

const Speaker* speakerById(int id) {
    for (const auto& spk : SPEAKERS)
        if (spk.id == id) return &spk;
    return nullptr;
}

const Named* sourceByLabel(const char* label) {
    for (const auto& src : SOURCES)
        if (strcmp(label, src.label) == 0) return &src;
    return nullptr;
}

}  // namespace a16
