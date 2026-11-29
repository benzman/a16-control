// Native tests for the portable A16 core: pio test -e native
// Mirrors tests/test_parser.py, including the replay of a real capture.
#include <unity.h>

#include <fstream>
#include <string>
#include <vector>

#include "a16/commands.h"
#include "a16/parser.h"

using namespace a16;

static std::vector<uint8_t> fixtureBytes() {
    std::ifstream in("../tests/fixtures/probe_2026-11-09.jsonl");
    std::vector<uint8_t> out;
    std::string line;
    while (std::getline(in, line)) {
        size_t pos = line.find("\"hex\"");
        if (pos == std::string::npos) continue;
        size_t start = line.find('"', line.find(':', pos)) + 1;
        size_t end = line.find('"', start);
        for (size_t i = start; i + 1 < end; i += 2)
            out.push_back(static_cast<uint8_t>(std::stoi(line.substr(i, 2), nullptr, 16)));
    }
    return out;
}

static uint16_t feed(Parser& p, const char* text, size_t len) {
    return p.feed(reinterpret_cast<const uint8_t*>(text), len);
}
#define FEED(p, literal) feed(p, literal, sizeof(literal) - 1)

static uint64_t mask(std::initializer_list<int> ids) {
    uint64_t m = 0;
    for (int id : ids) m |= 1ULL << id;
    return m;
}

void test_real_capture() {
    std::vector<uint8_t> data = fixtureBytes();
    TEST_ASSERT_TRUE_MESSAGE(data.size() > 1000, "fixture not found (run from esp32/)");
    State s;
    Parser p(s);
    p.feed(data.data(), data.size());
    TEST_ASSERT_EQUAL_STRING("ON", s.power.c_str());
    TEST_ASSERT_EQUAL_STRING("HDMI-1", s.source.c_str());
    TEST_ASSERT_EQUAL_STRING("DUAL", s.userMode.c_str());
    TEST_ASSERT_EQUAL_STRING("SVS", s.mode.c_str());
    TEST_ASSERT_EQUAL_STRING("SOLO", s.soloMode.c_str());
    TEST_ASSERT_EQUAL(0, s.test);
    TEST_ASSERT_EQUAL_STRING("Alice", s.a.name.c_str());
    TEST_ASSERT_EQUAL(1, s.a.preset);
    TEST_ASSERT_EQUAL(65, s.a.volume);
    TEST_ASSERT_EQUAL_STRING("5.1.4h", s.a.layout.c_str());
    TEST_ASSERT_EQUAL_STRING("NDH 30", s.a.headphone.c_str());
    TEST_ASSERT_EQUAL(-11, s.a.htAzimuth);
    TEST_ASSERT_EQUAL(9, s.a.htElevation);
    TEST_ASSERT_EQUAL_STRING("lm 4.0.2h", s.a.assignments[6].c_str());
    TEST_ASSERT_TRUE(mask({1, 2, 3, 4, 5, 6, 25, 26, 47, 48}) == s.visible);
    TEST_ASSERT_TRUE(s.active == s.visible);
    TEST_ASSERT_EQUAL(1, s.allActive);
    TEST_ASSERT_EQUAL_STRING("2.17 Jan 26 2024", s.fwA16.c_str());
    TEST_ASSERT_EQUAL_STRING("A160X0000#000000", s.serial.c_str());
}

void test_chunking_does_not_matter() {
    std::vector<uint8_t> data = fixtureBytes();
    State whole, chunked;
    Parser pw(whole), pc(chunked);
    pw.feed(data.data(), data.size());
    for (size_t i = 0; i < data.size(); i += 7) pc.feed(data.data() + i, std::min<size_t>(7, data.size() - i));
    TEST_ASSERT_EQUAL_STRING(whole.a.hpeqFile.c_str(), chunked.a.hpeqFile.c_str());
    TEST_ASSERT_TRUE(whole.visible == chunked.visible);
    TEST_ASSERT_EQUAL(whole.b.volume, chunked.b.volume);
}

void test_incomplete_message_waits() {
    State s;
    Parser p(s);
    TEST_ASSERT_EQUAL(0, FEED(p, "PWR=STAND"));
    TEST_ASSERT_TRUE(s.power.empty());
    TEST_ASSERT_TRUE(FEED(p, "BY\0\r") & F_STATE);
    TEST_ASSERT_EQUAL_STRING("STANDBY", s.power.c_str());
}

void test_key_responses() {
    State s;
    Parser p(s);
    FEED(p, "VA=70 TRI=2\0\rMUTEA=MUTE\0\rMUTEB=OFF\0\rHT=ACTIVE\0\rTEST=LOOP\0\r");
    FEED(p, "KEY=43\0\rPAGE=12\0\rMODE=AV\0\r");
    TEST_ASSERT_EQUAL(70, s.a.volume);
    TEST_ASSERT_EQUAL(2, s.a.triLevel);
    TEST_ASSERT_EQUAL(1, s.a.muted);
    TEST_ASSERT_EQUAL(0, s.b.muted);
    TEST_ASSERT_EQUAL(1, s.htActive);
    TEST_ASSERT_EQUAL(1, s.test);
    TEST_ASSERT_EQUAL(12, s.page);
    TEST_ASSERT_EQUAL_STRING("AV", s.mode.c_str());
}

void test_levels_and_tracker() {
    State s;
    Parser p(s);
    TEST_ASSERT_EQUAL(F_LEVELS | F_RESPONSE, FEED(p, "L1=42 \0AHL=7 \0BTR=3\0\r"));
    TEST_ASSERT_EQUAL(42, s.levels[0]);
    TEST_ASSERT_EQUAL(7, s.levels[24]);
    TEST_ASSERT_EQUAL(3, s.levels[31]);
    TEST_ASSERT_EQUAL(F_TRACKER | F_RESPONSE, FEED(p, "AHTA=-4\0AHTE=9\0\r"));
    TEST_ASSERT_EQUAL(-4, s.a.htAzimuth);
}

void test_user_a_block_is_not_a_response() {
    State s;
    Parser p(s);
    uint16_t t = FEED(p, "AUR=Alice \0PA=01\0VA=65\0\r");
    TEST_ASSERT_TRUE(t & F_USER_A_BLOCK);
    TEST_ASSERT_FALSE(t & F_RESPONSE);
    TEST_ASSERT_TRUE(FEED(p, "KEY=43\0\r") & F_RESPONSE);
}

void test_speaker_delta() {
    State s;
    Parser p(s);
    FEED(p, "V00\0V01\0V02\0V03\0A00\0A01\0A02\0A03\0ALL=MUTE\0TEST=OFF\0MODE=SVS\0\r");
    TEST_ASSERT_TRUE(mask({1, 2, 3}) == s.active);
    TEST_ASSERT_TRUE(FEED(p, "M02\0\r") & F_NEED_SPEAKERS);
    TEST_ASSERT_TRUE(mask({1, 3}) == s.active);
    TEST_ASSERT_FALSE(FEED(p, "ALL=MUTE\0TEST=OFF\0MODE=SVS\0A01\0A03\0\r") & F_NEED_SPEAKERS);
    TEST_ASSERT_EQUAL(0, s.allActive);
}

void test_preset_change_requests_layout() {
    State s;
    Parser p(s);
    TEST_ASSERT_FALSE(FEED(p, "PA=01\0\r") & F_NEED_LAYOUT);
    TEST_ASSERT_TRUE(FEED(p, "PA=02\0\r") & F_NEED_LAYOUT);
    TEST_ASSERT_FALSE(FEED(p, "PA=02\0\r") & F_NEED_LAYOUT);
}

void test_resolve_command() {
    TEST_ASSERT_EQUAL(0x43, resolveCommand("menu"));
    TEST_ASSERT_EQUAL(0x43, resolveCommand("MENU"));
    TEST_ASSERT_EQUAL(0x5d, resolveCommand("1"));
    TEST_ASSERT_EQUAL(0x43, resolveCommand("0x43"));
    TEST_ASSERT_EQUAL(0x2c, resolveCommand("power_on"));
    TEST_ASSERT_EQUAL(0x22, resolveCommand("source_hdmi2"));
    TEST_ASSERT_EQUAL(0x70, resolveCommand("preset_a_1"));
    TEST_ASSERT_EQUAL(0x9f, resolveCommand("preset_b_16"));
    TEST_ASSERT_EQUAL(0xb1, resolveCommand("speaker_1"));
    TEST_ASSERT_EQUAL(0xe2, resolveCommand("speaker_50"));
    const char* bad[] = {"nope", "preset_a_17", "speaker_51", "source_vhs", "0x1ff", "preset_a_", ""};
    for (const char* name : bad) TEST_ASSERT_EQUAL_MESSAGE(-1, resolveCommand(name), name);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_real_capture);
    RUN_TEST(test_chunking_does_not_matter);
    RUN_TEST(test_incomplete_message_waits);
    RUN_TEST(test_key_responses);
    RUN_TEST(test_levels_and_tracker);
    RUN_TEST(test_user_a_block_is_not_a_response);
    RUN_TEST(test_speaker_delta);
    RUN_TEST(test_preset_change_requests_layout);
    RUN_TEST(test_resolve_command);
    return UNITY_END();
}
