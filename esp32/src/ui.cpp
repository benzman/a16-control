#include "ui.h"

#include <SPI.h>
#include <WiFi.h>
#include <XPT2046_Touchscreen.h>

#include <string>
#include <vector>

#include "a16/commands.h"
#include "net.h"
#include "settings.h"

namespace ui {

namespace {

// ---------------------------------------------------------------------------
// Look
// ---------------------------------------------------------------------------

constexpr uint32_t C_BG = 0x000000, C_PANEL = 0x1a1d24, C_BTN = 0x2c313c, C_BTN_HI = 0x4a5263;
constexpr uint32_t C_TEXT = 0xffffff, C_DIM = 0x8c8c94, C_ACCENT = 0x3c9cff, C_ON = 0x2a7de1;
constexpr uint32_t C_GREEN = 0x30c060, C_ORANGE = 0xff9c20, C_RED = 0xf04438;
constexpr uint32_t C_USER_A = 0x3c9cff, C_USER_B = 0xff9c20;

const lgfx::IFont* F_SMALL = &fonts::DejaVu9;
const lgfx::IFont* F_TEXT = &fonts::DejaVu12;
const lgfx::IFont* F_MID = &fonts::DejaVu18;
const lgfx::IFont* F_BIG = &fonts::DejaVu40;

constexpr int W = board::WIDTH, H = board::HEIGHT;
constexpr int STATUS_H = 22, TAB_H = 36, TAB_Y = H - TAB_H;
constexpr int TOP = STATUS_H + 2, BOTTOM = TAB_Y - 2;

enum Tab { T_START, T_SOURCE, T_PRESET, T_SPEAKER, T_KEYS, T_INFO, TAB_COUNT };
const char* const TAB_LABELS[TAB_COUNT] = {"Start", "Quelle", "Preset", "Lsp.", "Tasten", "Info"};

// ---------------------------------------------------------------------------
// Hit areas
// ---------------------------------------------------------------------------

enum Action : uint8_t { A_CMD, A_TAB, A_KEYS_PAGE, A_INFO_PAGE, A_PRESET_USER, A_REBOOT, A_SET_MODE };
enum Flags : uint8_t { REPEAT = 1, HOLD = 2 };  // repeat while held / fire only after a long press

struct Hit {
    int16_t x, y, w, h;
    Action action;
    int16_t arg;
    uint8_t flags;
    char cmd[20];
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

board::Display* lcd = nullptr;
LGFX_Sprite sprite;
lgfx::LovyanGFX* g = nullptr;  // sprite if it could be allocated, else the display itself
SPIClass touchSpi(VSPI);
XPT2046_Touchscreen ts(board::TOUCH_CS, board::TOUCH_IRQ);

std::vector<Hit> hits;
a16::State st;
net::Status ns;
uint32_t version = 0;
bool dirty = true;

Tab tab = T_START;
int keysPage = 0, infoPage = 0;
char presetUser = 'A';

// touch
bool down = false, asleep = false, swallow = false;
int pressed = -1;  // index into hits
Hit pressedHit{};
uint32_t pressStart = 0, nextRepeat = 0, lastTouch = 0, lastSeen = 0, lastRender = 0;
bool holdFired = false;

char toast[48] = "";
bool switching = false;
Mode switchTarget = Mode::HA;
uint32_t switchStart = 0;
uint32_t toastUntil = 0;

void showToast(const char* text) {
    strlcpy(toast, text, sizeof(toast));
    toastUntil = millis() + 1800;
    dirty = true;
}

// ---------------------------------------------------------------------------
// Drawing helpers
// ---------------------------------------------------------------------------

std::string fit(const std::string& text, int maxWidth) {
    if (g->textWidth(text.c_str()) <= maxWidth) return text;
    std::string out = text;
    while (!out.empty() && g->textWidth((out + "..").c_str()) > maxWidth) out.pop_back();
    return out + "..";
}

void textAt(int x, int y, const std::string& text, uint32_t color, const lgfx::IFont* font,
            textdatum_t datum = textdatum_t::top_left, int maxWidth = 0) {
    g->setFont(font);
    g->setTextColor(color);
    g->setTextDatum(datum);
    g->drawString(maxWidth ? fit(text, maxWidth).c_str() : text.c_str(), x, y);
}

void addHit(int x, int y, int w, int h, Action action, int arg = 0, const char* cmd = "", uint8_t flags = 0) {
    Hit hit{static_cast<int16_t>(x), static_cast<int16_t>(y), static_cast<int16_t>(w), static_cast<int16_t>(h),
            action, static_cast<int16_t>(arg), flags, {}};
    strlcpy(hit.cmd, cmd, sizeof(hit.cmd));
    hits.push_back(hit);
}

bool isPressed(int x, int y, int w, int h) {
    return pressed >= 0 && pressedHit.x == x && pressedHit.y == y && pressedHit.w == w && pressedHit.h == h;
}

void arrow(int cx, int cy, char dir, uint32_t color) {
    const int s = 8;
    switch (dir) {
        case 'U': g->fillTriangle(cx - s, cy + s / 2, cx + s, cy + s / 2, cx, cy - s / 2 - 2, color); break;
        case 'D': g->fillTriangle(cx - s, cy - s / 2, cx + s, cy - s / 2, cx, cy + s / 2 + 2, color); break;
        case 'L': g->fillTriangle(cx + s / 2, cy - s, cx + s / 2, cy + s, cx - s / 2 - 2, cy, color); break;
        case 'R': g->fillTriangle(cx - s / 2, cy - s, cx - s / 2, cy + s, cx + s / 2 + 2, cy, color); break;
    }
}

// label "@U" / "@D" / "@L" / "@R" draws an arrow
void button(int x, int y, int w, int h, const char* label, uint32_t bg, uint32_t fg = C_TEXT,
            const lgfx::IFont* font = nullptr) {
    if (isPressed(x, y, w, h)) bg = C_BTN_HI;
    g->fillRoundRect(x, y, w, h, 5, bg);
    if (label[0] == '@') {
        arrow(x + w / 2, y + h / 2, label[1], fg);
        return;
    }
    if (!font) font = (h >= 34 && g->textWidth(label) < w - 6) ? F_TEXT : F_SMALL;
    g->setFont(font);
    if (g->textWidth(label) > w - 4) font = F_SMALL;
    textAt(x + w / 2, y + h / 2 + 1, label, fg, font, textdatum_t::middle_center, w - 4);
}

void cmdButton(int x, int y, int w, int h, const char* label, const char* cmd, uint32_t bg = C_BTN,
               uint32_t fg = C_TEXT, uint8_t flags = 0, const lgfx::IFont* font = nullptr) {
    addHit(x, y, w, h, A_CMD, 0, cmd, flags);
    button(x, y, w, h, label, bg, fg, font);
}

void wrapText(int x, int y, int maxWidth, const std::string& text, uint32_t color, const lgfx::IFont* font,
              int lineHeight) {
    g->setFont(font);
    std::string line, word;
    auto flush = [&]() {
        textAt(x, y, line, color, font);
        y += lineHeight;
        line.clear();
    };
    for (size_t i = 0; i <= text.size(); i++) {
        char c = i < text.size() ? text[i] : ' ';
        if (c != ' ') {
            word += c;
            continue;
        }
        if (word.empty()) continue;
        std::string candidate = line.empty() ? word : line + " " + word;
        if (g->textWidth(candidate.c_str()) > maxWidth && !line.empty()) {
            flush();
            line = word;
        } else {
            line = candidate;
        }
        word.clear();
    }
    if (!line.empty()) flush();
}

std::string num(int value, const char* fmt = "%d") {
    if (value == a16::UNKNOWN) return "--";
    char buf[16];
    snprintf(buf, sizeof(buf), fmt, value);
    return buf;
}

std::string orDash(const std::string& s) { return s.empty() ? "-" : s; }

// ---------------------------------------------------------------------------
// Frame parts
// ---------------------------------------------------------------------------

void drawStatusBar() {
    g->fillRect(0, 0, W, STATUS_H, C_PANEL);
    uint32_t dot = ns.link == net::Link::UP ? C_GREEN
                   : (ns.link == net::Link::CONNECTING || ns.link == net::Link::NO_A16) ? C_ORANGE
                                                                                        : C_RED;
    g->fillCircle(10, STATUS_H / 2, 5, dot);
    textAt(20, STATUS_H / 2 + 1, settings.mode == Mode::HA ? "HA" : "Direkt", C_DIM, F_SMALL,
           textdatum_t::middle_left);
    if (ns.link == net::Link::UP) {
        textAt(W / 2, STATUS_H / 2 + 1, orDash(st.source), C_TEXT, F_TEXT, textdatum_t::middle_center, 110);
        const char* power = st.power == "ON" ? "An" : st.power == "STANDBY" ? "Standby" : st.power.c_str();
        textAt(W - 6, STATUS_H / 2 + 1, power, st.isOn() ? C_GREEN : C_ORANGE, F_SMALL, textdatum_t::middle_right);
    }
}

void drawTabs() {
    g->fillRect(0, TAB_Y, W, TAB_H, C_PANEL);
    int w = W / TAB_COUNT;
    for (int i = 0; i < TAB_COUNT; i++) {
        int x = i * w;
        bool active = i == tab;
        if (active) g->fillRect(x + 4, TAB_Y, w - 8, 3, C_ACCENT);
        textAt(x + w / 2, TAB_Y + TAB_H / 2 + 1, TAB_LABELS[i], active ? C_TEXT : C_DIM, F_SMALL,
               textdatum_t::middle_center);
        addHit(x, TAB_Y, w, TAB_H, A_TAB, i);
    }
}

void drawToast() {
    if (!toast[0] || static_cast<int32_t>(millis() - toastUntil) > 0) {
        toast[0] = 0;
        return;
    }
    g->setFont(F_TEXT);
    int w = g->textWidth(toast) + 20;
    int x = (W - w) / 2, y = TAB_Y - 36;
    g->fillRoundRect(x, y, w, 28, 8, 0x404040);
    textAt(W / 2, y + 15, toast, C_TEXT, F_TEXT, textdatum_t::middle_center);
}

void subTabs(const char* const* labels, int count, int active, Action action) {
    int w = (W - 8) / count;
    for (int i = 0; i < count; i++) {
        int x = 4 + i * w;
        addHit(x, TOP, w - 2, 26, action, i);
        button(x, TOP, w - 2, 26, labels[i], i == active ? C_ON : C_BTN, C_TEXT, F_SMALL);
    }
}

void drawNotConnected() {
    const char* title = "Verbinde ...";
    switch (ns.link) {
        case net::Link::OFFLINE: title = "Kein WLAN"; break;
        case net::Link::NO_A16: title = "A16 nicht verbunden"; break;
        case net::Link::ERROR: title = "Einrichtung pruefen"; break;
        default: break;
    }
    textAt(W / 2, TOP + 30, title, C_TEXT, F_MID, textdatum_t::middle_center);
    wrapText(12, TOP + 60, W - 24, ns.detail, C_DIM, F_TEXT, 17);
    int y = TOP + 130;
    if (settings.mode == Mode::DIRECT) {
        wrapText(12, y, W - 24, "Der A16 bedient nur einen Client - HA-Integration und Centro muessen getrennt sein.",
                 C_DIM, F_SMALL, 13);
        y += 56;
    }
    textAt(W / 2, y, "Modus wechseln: Info > System", C_DIM, F_SMALL, textdatum_t::top_center);
    y += 22;
    if (WiFi.status() == WL_CONNECTED) {
        textAt(W / 2, y, "Einstellungen:", C_DIM, F_SMALL, textdatum_t::top_center);
        textAt(W / 2, y + 14, std::string("http://") + WiFi.localIP().toString().c_str(), C_ACCENT, F_TEXT,
               textdatum_t::top_center);
    } else if (WiFi.getMode() & WIFI_AP) {
        textAt(W / 2, y, "Setup-WLAN: A16-Remote-Setup", C_DIM, F_SMALL, textdatum_t::top_center);
        textAt(W / 2, y + 14, "http://192.168.4.1", C_ACCENT, F_TEXT, textdatum_t::top_center);
    }
}

void drawStandby() {
    bool boot = st.power == "BOOT";
    textAt(W / 2, TOP + 50, boot ? "A16 startet ..." : "A16 im Standby", C_TEXT, F_MID, textdatum_t::middle_center);
    if (!boot) cmdButton(40, TOP + 90, W - 80, 60, "Einschalten", "power_on", C_GREEN, C_TEXT, 0, F_MID);
    textAt(W / 2, TOP + 170, orDash(st.a.name) + "  P" + num(st.a.preset, "%02d"), C_DIM, F_TEXT,
           textdatum_t::middle_center);
}

// ---------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------

void volumeRow(char u, int x, int y, int h, bool big) {
    const a16::UserState& user = st.user(u);
    char minus[16], plus[16], mute[16];
    snprintf(minus, sizeof(minus), "vol_%c_down", u == 'A' ? 'a' : 'b');
    snprintf(plus, sizeof(plus), "vol_%c_up", u == 'A' ? 'a' : 'b');
    snprintf(mute, sizeof(mute), "mute_%c", u == 'A' ? 'a' : 'b');
    cmdButton(x, y, 52, h, "-", minus, C_BTN, C_TEXT, REPEAT, F_MID);
    cmdButton(x + 128, y, 52, h, "+", plus, C_BTN, C_TEXT, REPEAT, F_MID);
    textAt(x + 90, y + h / 2 + 2, num(user.volume), user.muted == 1 ? C_DIM : C_TEXT, big ? F_BIG : F_MID,
           textdatum_t::middle_center);
    if (user.triLevel != a16::UNKNOWN && big)
        textAt(x + 90, y + h - 2, "TRI " + num(user.triLevel), C_DIM, F_SMALL, textdatum_t::bottom_center);
    uint32_t bg = user.muted == 1 ? C_RED : C_BTN;
    cmdButton(x + 184, y, W - 4 - (x + 184), h, user.muted == -1 ? "M?" : "M", mute, bg,
              user.muted == -1 ? C_DIM : C_TEXT);
}

void userCard(char u, int y) {
    const a16::UserState& user = st.user(u);
    const int h = 86;
    bool enabled = u == 'A' || st.dual();
    g->fillRoundRect(4, y, W - 8, h, 6, C_PANEL);
    uint32_t color = u == 'A' ? C_USER_A : C_USER_B;
    textAt(12, y + 6, u == 'A' ? "A" : "B", color, F_TEXT);
    if (!enabled) {
        textAt(28, y + 6, "Single-User-Modus", C_DIM, F_TEXT);
        return;
    }
    textAt(28, y + 6, orDash(user.name), C_TEXT, F_TEXT, textdatum_t::top_left, 100);
    textAt(W - 12, y + 6, "P" + num(user.preset, "%02d") + "  " + user.layout, C_DIM, F_TEXT,
           textdatum_t::top_right, 100);
    addHit(4, y, W - 8, 24, A_PRESET_USER, u);
    volumeRow(u, 8, y + 28, 52, true);
}

void pageStart() {
    int y = TOP + 2;
    cmdButton(4, y, 64, 36, "Power", "power_standby", C_BTN, C_GREEN, HOLD);
    addHit(72, y, W - 76, 36, A_TAB, T_SOURCE);
    button(72, y, W - 76, 36, (orDash(st.source) + "  >").c_str(), C_BTN, C_TEXT, F_MID);
    userCard('A', y + 40);
    userCard('B', y + 130);
    y += 222;
    const int bw = 56, bh = 34;
    cmdButton(4, y, bw, bh, "HT", "ht", st.htActive == 1 ? C_GREEN : C_BTN, st.htActive == -1 ? C_DIM : C_TEXT);
    cmdButton(62, y, bw, bh, "TEST", "test", st.test == 1 ? C_ORANGE : C_BTN);
    cmdButton(120, y, bw, bh, st.mode.empty() ? "Modus" : st.mode.c_str(), "speaker", C_BTN);
    cmdButton(178, y, bw, bh, "Kopfh.", "headphone", C_BTN);
}

void pageSource() {
    textAt(8, TOP + 4, "Quelle", C_DIM, F_TEXT);
    int i = 0;
    for (const auto& src : a16::SOURCES) {
        int col = i % 2, row = i / 2;
        int x = 4 + col * 118, y = TOP + 24 + row * 46;
        char cmd[20];
        snprintf(cmd, sizeof(cmd), "source_%s", src.name);
        bool active = st.source == src.label;
        cmdButton(x, y, 114, 42, src.label, cmd, active ? C_ON : C_BTN, C_TEXT, 0, F_MID);
        i++;
    }
}

void pagePreset() {
    char u = st.dual() ? presetUser : 'A';
    const a16::UserState& user = st.user(u);
    for (int i = 0; i < 2; i++) {
        char which = i == 0 ? 'A' : 'B';
        std::string label = std::string(1, which) + "  " + st.user(which).name;
        addHit(4 + i * 117, TOP, 115, 30, A_PRESET_USER, which);
        button(4 + i * 117, TOP, 115, 30, label.c_str(), which == u ? (u == 'A' ? C_ON : 0xb06810) : C_BTN,
               (which == 'B' && !st.dual()) ? C_DIM : C_TEXT);
    }
    for (int n = 1; n <= a16::PRESET_COUNT; n++) {
        int col = (n - 1) % 4, row = (n - 1) / 4;
        int x = 4 + col * 58, y = TOP + 36 + row * 48;
        char cmd[20], label[4];
        snprintf(cmd, sizeof(cmd), "preset_%c_%d", u == 'A' ? 'a' : 'b', n);
        snprintf(label, sizeof(label), "%d", n);
        cmdButton(x, y, 56, 44, label, cmd, user.preset == n ? C_ON : C_BTN, C_TEXT, 0, F_MID);
    }
    int y = TOP + 36 + 4 * 48 + 2;
    textAt(8, y, orDash(user.layout) + "   " + orDash(user.headphone), C_TEXT, F_TEXT, textdatum_t::top_left, W - 16);
    textAt(8, y + 17, orDash(user.room), C_DIM, F_SMALL, textdatum_t::top_left, W - 16);
}

void pageSpeaker() {
    const int cell = 26, x0 = (W - 9 * cell) / 2, y0 = TOP;
    bool any = false;
    for (const auto& spk : a16::SPEAKERS) {
        if (!a16::hasSpeaker(st.visible, spk.id)) continue;
        any = true;
        int x = x0 + spk.col * cell + 1, y = y0 + spk.row * cell + 1;
        bool active = a16::hasSpeaker(st.active, spk.id);
        uint32_t bg = active ? C_GREEN : C_BTN;
        if (spk.id <= a16::SPEAKER_COMMAND_MAX) {
            char cmd[20];
            snprintf(cmd, sizeof(cmd), "speaker_%d", spk.id);
            addHit(x, y, cell - 2, cell - 2, A_CMD, 0, cmd);
        }
        if (isPressed(x, y, cell - 2, cell - 2)) bg = C_BTN_HI;
        g->fillRoundRect(x, y, cell - 2, cell - 2, 4, bg);
        textAt(x + (cell - 2) / 2, y + (cell - 2) / 2 + 1, spk.name, active ? 0x000000 : C_DIM, F_SMALL,
               textdatum_t::middle_center);
    }
    if (!any) textAt(W / 2, y0 + 90, "Keine Lautsprecherdaten", C_DIM, F_TEXT, textdatum_t::middle_center);
    int y = y0 + 7 * cell + 6;
    std::string all = "ALL: " + (st.soloMode.empty() ? std::string("?") : st.soloMode);
    cmdButton(4, y, 88, 32, all.c_str(), "all", st.allActive == 1 ? C_ON : C_BTN);
    cmdButton(96, y, 68, 32, "TEST", "test", st.test == 1 ? C_ORANGE : C_BTN);
    cmdButton(168, y, 68, 32, st.mode.empty() ? "Modus" : st.mode.c_str(), "speaker");
    volumeRow('A', 4, y + 38, 36, false);
}

void pageKeys() {
    static const char* const SUB[] = {"Navigation", "Weitere"};
    subTabs(SUB, 2, keysPage, A_KEYS_PAGE);
    int y = TOP + 32;
    if (keysPage == 0) {
        cmdButton(4, y, 76, 32, "MENU", "menu");
        cmdButton(82, y, 76, 32, "BACK", "back");
        cmdButton(160, y, 76, 32, "CANCEL", "cancel");
        y += 38;
        // d-pad left, digits right
        static const char* const PAD[3][3][2] = {
            {{"ADJ-", "adj_minus"}, {"@U", "up"}, {"ADJ+", "adj_plus"}},
            {{"@L", "left"}, {"OK", "enter"}, {"@R", "right"}},
            {{"PA", "pa"}, {"@D", "down"}, {"PB", "pb"}},
        };
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                cmdButton(4 + c * 38, y + r * 44, 36, 42, PAD[r][c][0], PAD[r][c][1],
                          (r == 1 && c == 1) ? C_ON : C_BTN, C_TEXT, (PAD[r][c][0][0] == '@') ? REPEAT : 0);
        static const char* const DIGITS[4][3] = {{"1", "2", "3"}, {"4", "5", "6"}, {"7", "8", "9"}, {"*", "0", "#"}};
        static const char* const DIGIT_CMDS[4][3] = {
            {"1", "2", "3"}, {"4", "5", "6"}, {"7", "8", "9"}, {"star", "0", "hash"}};
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 3; c++)
                cmdButton(124 + c * 38, y + r * 33, 36, 31, DIGITS[r][c], DIGIT_CMDS[r][c], C_BTN, C_TEXT, 0, F_TEXT);
        y += 3 * 44 + 4;
        cmdButton(4, y, 56, 34, "CAL", "cal");
        cmdButton(62, y, 56, 34, "SPK", "spk");
        cmdButton(120, y, 56, 34, "HP", "hp");
        cmdButton(178, y, 58, 34, "POWER", "power", C_BTN, C_ORANGE, HOLD);
    } else {
        static const char* const GRID[6][4][2] = {
            {{"CAL", "cal"}, {"SPK", "spk"}, {"HP", "hp"}, {"ALL", "all"}},
            {{"L", "l"}, {"C", "c"}, {"R", "r"}, {"LFE", "lfe"}},
            {{"Lw", "lw"}, {"Rw", "rw"}, {"Ls", "ls"}, {"Rs", "rs"}},
            {{"Lb", "lb"}, {"Rb", "rb"}, {"OH", "oh"}, {"TEST", "test"}},
            {{"HT", "ht"}, {"Kopfh.", "headphone"}, {"Lsp.", "speaker"}, {"POWER", "power"}},
            {{"PA", "pa"}, {"PB", "pb"}, {"MUTE A", "mute_a"}, {"MUTE B", "mute_b"}},
        };
        for (int r = 0; r < 6; r++)
            for (int c = 0; c < 4; c++) {
                bool power = !strcmp(GRID[r][c][1], "power");
                cmdButton(4 + c * 58, y + r * 37, 56, 34, GRID[r][c][0], GRID[r][c][1], C_BTN,
                          power ? C_ORANGE : C_TEXT, power ? HOLD : 0);
            }
    }
}

void infoLine(int& y, const char* label, const std::string& value) {
    textAt(6, y, label, C_DIM, F_SMALL);
    textAt(84, y, orDash(value), C_TEXT, F_SMALL, textdatum_t::top_left, W - 90);
    y += 15;
}

void pageInfoStatus() {
    int y = TOP + 32;
    const a16::UserState& a = st.a;
    infoLine(y, "Benutzer A", a.name + "  P" + num(a.preset, "%02d"));
    infoLine(y, "Layout", a.layout);
    infoLine(y, "Raum", a.room);
    infoLine(y, "Subjekt", a.subject);
    infoLine(y, "Kopfhoerer", a.headphone);
    infoLine(y, "HPEQ", a.hpeqFile);
    infoLine(y, "HPEQ-Typ", a.hpeqType + (a.tactile == 1 ? "   Tactile" : ""));
    if (st.dual()) infoLine(y, "Benutzer B", st.b.name + "  P" + num(st.b.preset, "%02d") + "  " + st.b.layout);
    y += 4;
    infoLine(y, "Audio", st.decoder);
    infoLine(y, "Format", st.format);
    infoLine(y, "Upmixer", st.upmixer);
    infoLine(y, "HT-Modus", st.htMode);
    infoLine(y, "Legacy", st.legacy);
    infoLine(y, "Benutzer", st.userMode);
}

void bar(int x, int y, int w, int h, int value, bool vertical) {
    g->fillRect(x, y, w, h, C_PANEL);
    value = value < 0 ? 0 : value > 100 ? 100 : value;
    uint32_t color = value > 90 ? C_RED : value > 75 ? C_ORANGE : C_GREEN;
    if (vertical) {
        int fill = h * value / 100;
        g->fillRect(x, y + h - fill, w, fill, color);
    } else {
        g->fillRect(x, y, w * value / 100, h, color);
    }
}

void pageInfoLevels() {
    int y = TOP + 32;
    const int x0 = 6, step = 9, bh = 100;
    for (int i = 0; i < 24; i++) {
        bar(x0 + i * step, y, step - 2, bh, st.levels[i], true);
        if (i % 4 == 0) textAt(x0 + i * step, y + bh + 2, num(i + 1), C_DIM, F_SMALL);
    }
    y += bh + 16;
    static const char* const OUT[] = {"HP L", "HP R", "TA L", "TA R"};
    for (int u = 0; u < 2; u++) {
        int x = 4 + u * 118;
        textAt(x, y, u == 0 ? "A" : "B", u == 0 ? C_USER_A : C_USER_B, F_SMALL);
        for (int i = 0; i < 4; i++) {
            textAt(x + 12, y + 14 + i * 14, OUT[i], C_DIM, F_SMALL);
            bar(x + 44, y + 15 + i * 14, 66, 9, st.levels[24 + u * 4 + i], false);
        }
    }
    y += 74;
    std::string ta = "A Az " + num(st.a.htAzimuth) + " El " + num(st.a.htElevation);
    std::string tb = "B Az " + num(st.b.htAzimuth) + " El " + num(st.b.htElevation);
    textAt(6, y, "Tracker  " + ta, C_TEXT, F_SMALL);
    if (st.dual()) textAt(6, y + 14, "         " + tb, C_TEXT, F_SMALL);
    cmdButton(W - 64, y - 2, 60, 26, "Reset", "reset_levels");
}

void pageInfoSystem() {
    int y = TOP + 32;
    bool ha = settings.mode == Mode::HA;
    // mode switch: the inactive side needs a long press, then save + restart
    addHit(4, y, 78, 30, A_SET_MODE, static_cast<int>(Mode::HA), "", ha ? 0 : HOLD);
    button(4, y, 78, 30, "HA", ha ? C_ON : C_BTN);
    addHit(84, y, 78, 30, A_SET_MODE, static_cast<int>(Mode::DIRECT), "", ha ? HOLD : 0);
    button(84, y, 78, 30, "Direkt", ha ? C_BTN : C_ON);
    addHit(W - 72, y, 68, 30, A_REBOOT, 0, "", HOLD);
    button(W - 72, y, 68, 30, "Neustart", C_BTN, C_ORANGE);
    y += 38;
    infoLine(y, "Ziel", ha ? (settings.haHost + ":" + settings.haPort).c_str()
                           : (settings.a16Host + ":" + settings.a16Port).c_str());
    infoLine(y, "Status", ns.link == net::Link::UP ? "verbunden" : ns.detail);
    if (!ha) infoLine(y, "Ohne Antwort", num(static_cast<int>(ns.unanswered)));
    infoLine(y, "WLAN", (WiFi.SSID() + "  " + WiFi.RSSI() + " dBm").c_str());
    infoLine(y, "IP", WiFi.localIP().toString().c_str());
    infoLine(y, "Web", ("http://" + settings.hostname + ".local").c_str());
    infoLine(y, "Remote", A16_REMOTE_VERSION);
    y += 4;
    infoLine(y, "A16 FW", st.fwA16);
    infoLine(y, "APM", st.fwApm);
    infoLine(y, "HSR", st.fwHsr);
    infoLine(y, "Tracker", st.fwHt);
}

void pageInfo() {
    static const char* const SUB[] = {"Status", "Pegel", "System"};
    subTabs(SUB, 3, infoPage, A_INFO_PAGE);
    if (infoPage == 2) return pageInfoSystem();
    if (ns.link != net::Link::UP) {
        textAt(W / 2, TOP + 80, "Nicht verbunden", C_DIM, F_TEXT, textdatum_t::middle_center);
        return;
    }
    if (infoPage == 0) pageInfoStatus();
    else pageInfoLevels();
}

void render() {
    hits.clear();
    g->fillScreen(C_BG);
    drawStatusBar();
    if (tab == T_INFO) {
        pageInfo();
    } else if (ns.link != net::Link::UP) {
        drawNotConnected();
    } else if (!st.isOn()) {
        drawStandby();
    } else {
        switch (tab) {
            case T_START: pageStart(); break;
            case T_SOURCE: pageSource(); break;
            case T_PRESET: pagePreset(); break;
            case T_SPEAKER: pageSpeaker(); break;
            case T_KEYS: pageKeys(); break;
            default: break;
        }
    }
    drawTabs();
    drawToast();
    if (g == &sprite) sprite.pushSprite(lcd, 0, 0);
}

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

void fire(const Hit& hit) {
    switch (hit.action) {
        case A_CMD:
            if (!net::send(hit.cmd)) showToast(ns.link == net::Link::UP ? "Warteschlange voll" : "Nicht verbunden");
            break;
        case A_TAB: tab = static_cast<Tab>(hit.arg); break;
        case A_KEYS_PAGE: keysPage = hit.arg; break;
        case A_INFO_PAGE: infoPage = hit.arg; break;
        case A_PRESET_USER:
            presetUser = static_cast<char>(hit.arg);
            tab = T_PRESET;
            break;
        case A_REBOOT: ESP.restart(); break;
        case A_SET_MODE: {
            Mode mode = static_cast<Mode>(hit.arg);
            if (mode == settings.mode) break;
            Settings next = settings;
            next.mode = mode;
            if (!next.backendConfigured()) {
                showToast(mode == Mode::HA ? "HA erst im Web einrichten" : "A16-IP erst im Web einrichten");
                break;
            }
            if (switching) break;
            switching = true;
            switchTarget = mode;
            switchStart = millis();
            net::requestMode(mode);
            showToast(mode == Mode::DIRECT ? "Deaktiviere HA-Integration" : "Wechsle zu HA");
            break;
        }
    }
    dirty = true;
}

bool readTouch(int& x, int& y) {
    if (!ts.touched()) return false;
    TS_Point p = ts.getPoint();
    x = constrain(map(p.x, board::TOUCH_X_MIN, board::TOUCH_X_MAX, 0, W - 1), 0, W - 1);
    y = constrain(map(p.y, board::TOUCH_Y_MIN, board::TOUCH_Y_MAX, 0, H - 1), 0, H - 1);
    return true;
}

void handleTouch(uint32_t now) {
    int x, y;
    bool touching = readTouch(x, y);
    if (touching) lastSeen = now;
    // brief dropouts while the finger is down are noise
    bool isDown = touching || (down && now - lastSeen < 60);

    if (isDown && !down) {  // press
        down = true;
        lastTouch = now;
        if (asleep) {
            asleep = false;
            swallow = true;
            lcd->setBrightness(settings.brightness);
            dirty = true;
            return;
        }
        pressed = -1;
        for (size_t i = 0; i < hits.size(); i++)
            if (hits[i].contains(x, y)) {
                pressed = static_cast<int>(i);
                pressedHit = hits[i];
                break;
            }
        pressStart = now;
        nextRepeat = now + 450;
        holdFired = false;
        if (pressed >= 0) {
            if (pressedHit.flags & HOLD) showToast("Gedrueckt halten");
            else fire(pressedHit);
        }
        dirty = true;
    } else if (isDown && down) {  // held
        lastTouch = now;
        if (swallow || pressed < 0) return;
        if ((pressedHit.flags & REPEAT) && static_cast<int32_t>(now - nextRepeat) >= 0) {
            nextRepeat = now + 300;
            fire(pressedHit);
        }
        if ((pressedHit.flags & HOLD) && !holdFired && now - pressStart > 1200) {
            holdFired = true;
            toast[0] = 0;
            fire(pressedHit);
        }
    } else if (!isDown && down) {  // release
        down = false;
        swallow = false;
        pressed = -1;
        dirty = true;
    }
}

}  // namespace

void begin(board::Display& display) {
    lcd = &display;
    touchSpi.begin(board::TOUCH_CLK, board::TOUCH_MISO, board::TOUCH_MOSI, board::TOUCH_CS);
    ts.begin(touchSpi);
    ts.setRotation(0);
    sprite.setColorDepth(8);
    sprite.setPsram(false);
    g = sprite.createSprite(W, H) ? static_cast<lgfx::LovyanGFX*>(&sprite) : static_cast<lgfx::LovyanGFX*>(lcd);
    if (g == lcd) log_w("no memory for the frame buffer, drawing directly");
    hits.reserve(80);
    lastTouch = millis();
}

bool touched() { return ts.touched(); }

void message(const char* title, const char* const* lines, int count) {
    g->fillScreen(C_BG);
    textAt(W / 2, 40, title, C_TEXT, F_MID, textdatum_t::middle_center);
    int y = 80;
    for (int i = 0; i < count; i++) {
        if (lines[i][0]) wrapText(14, y, W - 28, lines[i], i % 2 ? C_ACCENT : C_DIM, F_TEXT, 18);
        y += (lines[i][0] && g->textWidth(lines[i]) > W - 28) ? 40 : 22;
    }
    if (g == &sprite) sprite.pushSprite(lcd, 0, 0);
}

void finishSwitch(uint32_t now) {
    char note[72];
    net::Switch result = net::switchState(note, sizeof(note));
    if (result == net::Switch::PENDING && now - switchStart < 12000) return;
    switching = false;
    if (result == net::Switch::FAILED || result == net::Switch::PENDING) {
        showToast(result == net::Switch::FAILED ? "Wechsel abgelehnt" : "Keine Antwort von HA");
        if (note[0]) log_w("mode switch: %s", note);
        if (note[0]) strlcpy(ns.detail, note, sizeof(ns.detail));
        return;
    }
    settings.mode = switchTarget;
    settings.save();
    bool direct = switchTarget == Mode::DIRECT;
    const char* lines[] = {direct ? "Direkt (TCP)" : "Home Assistant", "",
                           direct ? "HA-Integration deaktiviert" : "HA-Integration wird aktiviert", note};
    message("Modus gewechselt", lines, 4);
    delay(2000);
    ESP.restart();
}

void loop() {
    uint32_t now = millis();
    if (switching) finishSwitch(now);
    uint32_t v = net::snapshot(st, ns, version);
    if (v != version) {
        version = v;
        if (!asleep) dirty = true;
    }
    handleTouch(now);

    if (!asleep && settings.sleepSec && now - lastTouch > settings.sleepSec * 1000UL) {
        asleep = true;
        lcd->setBrightness(0);
    }
    bool meters = !asleep && tab == T_INFO && infoPage == 1;
    net::setFast(meters, meters);

    if (toast[0] && static_cast<int32_t>(now - toastUntil) > 0) dirty = true;
    if (dirty && !asleep && now - lastRender >= 50) {
        dirty = false;
        lastRender = now;
        render();
    }
}

}  // namespace ui
