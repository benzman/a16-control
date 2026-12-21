#include "net.h"

#include <ArduinoJson.h>
#include <WebSocketsClient.h>
#include <WiFi.h>

#include <deque>

#include "a16/commands.h"
#include "a16/parser.h"
#include "settings.h"

namespace net {

namespace {

// ---------------------------------------------------------------------------
// Shared between the network task and the UI
// ---------------------------------------------------------------------------

struct CommandMsg {
    char name[24];
};

SemaphoreHandle_t mutex;
QueueHandle_t commands;
a16::State sharedState;
Status sharedStatus;
uint32_t sharedVersion = 1;
volatile bool uiLevels = false, uiTracker = false;    // the display wants them
volatile bool webLevels = false, webTracker = false;  // the web page wants them ...
volatile uint32_t webFastAt = 0;                      // ... as of this poll
constexpr uint32_t WEB_FAST_TIMEOUT = 3000;           // page closed -> stop polling

bool webFast() { return webFastAt && millis() - webFastAt < WEB_FAST_TIMEOUT; }
bool wantLevels() { return uiLevels || (webLevels && webFast()); }
bool wantTracker() { return uiTracker || (webTracker && webFast()); }
volatile bool modeRequested = false;
Mode requestedMode = Mode::HA;
volatile Switch switchResult = Switch::NONE;
char switchMessage[72] = "";

void finishSwitch(Switch result, const char* message) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    strlcpy(switchMessage, message, sizeof(switchMessage));
    switchResult = result;
    xSemaphoreGive(mutex);
}

void publish(const a16::State* state, const Status* status) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (state) sharedState = *state;
    if (status) sharedStatus = *status;
    sharedVersion++;
    xSemaphoreGive(mutex);
}

class Backend {
public:
    virtual ~Backend() = default;
    virtual void begin() = 0;
    virtual void loop() = 0;
    virtual bool canSend() const = 0;

protected:
    void setStatus(Link link, const char* detail = "") {
        if (status_.link == link && strcmp(status_.detail, detail) == 0) return;
        status_.link = link;
        strlcpy(status_.detail, detail, sizeof(status_.detail));
        log_i("link %d %s", static_cast<int>(link), detail);
        publish(nullptr, &status_);
    }
    a16::State state_;
    Status status_;
};

Backend* backend = nullptr;

// ---------------------------------------------------------------------------
// Direct: one TCP connection to the A16 - port of a16/client.py
// ---------------------------------------------------------------------------

// Timing measured on FW 2.17, see protocol/PROTOCOL.md
constexpr uint32_t SEND_GAP = 500;      // minimum time between two commands
constexpr uint32_t ACK_TIMEOUT = 2000;  // answers take 0.2-1.1 s
constexpr uint8_t SEND_ATTEMPTS = 2;
constexpr uint32_t CONNECT_TIMEOUT = 4000;
constexpr uint32_t RX_TIMEOUT = 30000;
constexpr uint32_t RECONNECT_GAP = 5000;  // the A16 needs this long to notice a closed connection
constexpr uint32_t FIRST_DATA_TIMEOUT = 8000;
constexpr uint32_t RECONNECT_MIN = 5000, RECONNECT_MAX = 120000;
constexpr uint32_t POLL_INTERVAL = 10000;  // power state and user B are not pushed
constexpr uint32_t FAST_POLL = 500;
constexpr uint32_t LAYOUT_REFRESH_DELAY = 1500;
constexpr size_t USER_QUEUE_MAX = 10;

class DirectBackend : public Backend {
public:
    void begin() override {
        setStatus(Link::OFFLINE, "WLAN");
        // HA or this remote's previous run may have just closed its connection
        nextConnect_ = millis() + RECONNECT_GAP;
    }
    bool canSend() const override { return phase_ == UP; }

    void loop() override {
        uint32_t now = millis();
        if (modeRequested) {  // closing the TCP connection on restart is all it takes
            modeRequested = false;
            finishSwitch(Switch::DONE, "");
        }
        if (WiFi.status() != WL_CONNECTED) {
            if (phase_ != WAIT) close(now);
            setStatus(Link::OFFLINE, "WLAN");
            drainCommands(false);
            return;
        }
        drainCommands(phase_ == UP);

        switch (phase_) {
            case WAIT:
                if (static_cast<int32_t>(now - nextConnect_) >= 0 &&
                    (!hadConnection_ || now - lastDisconnect_ >= RECONNECT_GAP))
                    connect(now);
                break;
            case PROBING:
                if (!probeSent_ && now - connectedAt_ >= SEND_GAP) {
                    write(a16::CMD_POWER_STATUS, now);
                    probeSent_ = true;
                }
                if (read(now)) {
                    phase_ = UP;
                    backoff_ = RECONNECT_MIN;
                    nextPoll_ = now + POLL_INTERVAL;
                    pollCycle_ = 0;
                    for (uint8_t code : {a16::CMD_USER_A_INFO, a16::CMD_USER_B_INFO, a16::CMD_SPEAKER_VISIBILITY,
                                         a16::CMD_FIRMWARE, a16::CMD_ASSIGNMENTS})
                        enqueueInternal(code);
                    setStatus(Link::UP);
                } else if (now - connectedAt_ > FIRST_DATA_TIMEOUT || !client_.connected()) {
                    close(now);
                    retryLater(now);
                    setStatus(Link::CONNECTING, "A16 antwortet nicht - anderer Client verbunden?");
                }
                break;
            case UP:
                read(now);
                if (!client_.connected() || now - lastRx_ > RX_TIMEOUT) {
                    close(now);
                    nextConnect_ = now;  // the reconnect gap still applies
                    setStatus(Link::CONNECTING, "Verbindung verloren");
                    break;
                }
                pump(now);
                schedule(now);
                break;
        }
    }

private:
    enum Phase { WAIT, PROBING, UP };

    void connect(uint32_t now) {
        char detail[48];
        snprintf(detail, sizeof(detail), "Verbinde mit %s", settings.a16Host.c_str());
        setStatus(Link::CONNECTING, detail);
        if (!client_.connect(settings.a16Host.c_str(), settings.a16Port, CONNECT_TIMEOUT)) {
            retryLater(millis());
            setStatus(Link::CONNECTING, "A16 nicht erreichbar");
            return;
        }
        client_.setNoDelay(true);
        parser_.reset();
        phase_ = PROBING;
        probeSent_ = false;
        connectedAt_ = millis();
        lastRx_ = connectedAt_;
        (void)now;
    }

    void retryLater(uint32_t now) {
        nextConnect_ = now + backoff_;
        backoff_ = min(backoff_ * 2, RECONNECT_MAX);
    }

    void close(uint32_t now) {
        client_.stop();
        hadConnection_ = true;
        lastDisconnect_ = now;
        phase_ = WAIT;
        inflight_ = false;
        userQ_.clear();
        internalQ_.clear();
    }

    void drainCommands(bool accept) {
        CommandMsg msg;
        while (xQueueReceive(commands, &msg, 0) == pdTRUE) {
            int code = a16::resolveCommand(msg.name);
            if (code < 0) {
                log_w("unknown command %s", msg.name);
                continue;
            }
            if (!accept) continue;
            // holding a volume key must not pile up seconds of steps
            size_t same = 0;
            for (uint8_t queued : userQ_) same += queued == code;
            if (same >= 2 || userQ_.size() >= USER_QUEUE_MAX) continue;
            userQ_.push_back(static_cast<uint8_t>(code));
        }
    }

    void enqueueInternal(uint8_t code) {
        for (uint8_t queued : internalQ_)
            if (queued == code) return;
        internalQ_.push_back(code);
    }

    bool write(uint8_t code, uint32_t now) {
        char buf[5];
        snprintf(buf, sizeof(buf), "%02x\r\n", code);
        lastSend_ = now;
        return client_.write(reinterpret_cast<const uint8_t*>(buf), 4) == 4;
    }

    // returns true if any data arrived
    bool read(uint32_t now) {
        uint8_t buf[512];
        bool got = false;
        uint16_t touched = 0;
        int n;
        while ((n = client_.available()) > 0) {
            int r = client_.read(buf, n < static_cast<int>(sizeof(buf)) ? n : sizeof(buf));
            if (r <= 0) break;
            touched |= parser_.feed(buf, r);
            got = true;
        }
        if (!got) return false;
        lastRx_ = now;
        if (touched & a16::F_USER_A_BLOCK) {
            lastUserABlock_ = now;
            if (ackOnUserA_) acked_ = true;
        }
        if (touched & a16::F_RESPONSE) acked_ = true;
        if (touched & a16::F_NEED_SPEAKERS) enqueueInternal(a16::CMD_SPEAKER_STATUS);
        if (touched & a16::F_NEED_LAYOUT) layoutAt_ = now + LAYOUT_REFRESH_DELAY;
        if (touched & (a16::F_STATE | a16::F_LEVELS | a16::F_TRACKER)) publish(&state_, nullptr);
        return true;
    }

    // one command in flight: wait for its answer, repeat once if none comes
    void pump(uint32_t now) {
        if (inflight_) {
            if (acked_) {
                inflight_ = false;
            } else if (now - sentAt_ > ACK_TIMEOUT) {
                status_.unanswered++;
                if (attempts_ < SEND_ATTEMPTS) {
                    log_d("no answer to %02x, repeating", inflightCode_);
                    attempts_++;
                    acked_ = false;
                    sentAt_ = now;
                    if (!write(inflightCode_, now)) close(now);
                    return;
                }
                inflight_ = false;
            }
        }
        if (inflight_ || now - lastSend_ < SEND_GAP) return;
        std::deque<uint8_t>& q = userQ_.empty() ? internalQ_ : userQ_;
        if (q.empty()) return;
        inflightCode_ = q.front();
        q.pop_front();
        inflight_ = true;
        attempts_ = 1;
        acked_ = false;
        ackOnUserA_ = inflightCode_ == a16::CMD_USER_A_INFO;  // looks exactly like the push
        sentAt_ = now;
        if (!write(inflightCode_, now)) close(now);
    }

    void schedule(uint32_t now) {
        if (static_cast<int32_t>(now - nextPoll_) >= 0) {
            nextPoll_ = now + POLL_INTERVAL;
            pollCycle_++;
            enqueueInternal(a16::CMD_POWER_STATUS);
            enqueueInternal(a16::CMD_USER_B_INFO);
            if (now - lastUserABlock_ > 5000) enqueueInternal(a16::CMD_USER_A_INFO);
            if (pollCycle_ % 6 == 0) {
                enqueueInternal(a16::CMD_SPEAKER_VISIBILITY);
                enqueueInternal(a16::CMD_ASSIGNMENTS);
            }
        }
        if (layoutAt_ && static_cast<int32_t>(now - layoutAt_) >= 0) {
            layoutAt_ = 0;
            for (uint8_t code : {a16::CMD_USER_A_INFO, a16::CMD_USER_B_INFO, a16::CMD_SPEAKER_VISIBILITY,
                                 a16::CMD_ASSIGNMENTS})
                enqueueInternal(code);
        }
        // level meters / tracker: only while wanted, and user commands go first
        if ((wantLevels() || wantTracker()) && state_.isOn() && !inflight_ && userQ_.empty() &&
            internalQ_.empty() && static_cast<int32_t>(now - nextFast_) >= 0) {
            nextFast_ = now + FAST_POLL;
            if (wantLevels()) enqueueInternal(a16::CMD_LEVELS);
            if (wantTracker()) {
                enqueueInternal(a16::CMD_USER_A_HT);
                if (state_.dual()) enqueueInternal(a16::CMD_USER_B_HT);
            }
        }
    }

    WiFiClient client_;
    a16::Parser parser_{state_};
    Phase phase_ = WAIT;
    bool hadConnection_ = false, probeSent_ = false;
    uint32_t nextConnect_ = 0, backoff_ = RECONNECT_MIN, lastDisconnect_ = 0, connectedAt_ = 0;
    uint32_t lastRx_ = 0, lastSend_ = 0, lastUserABlock_ = 0;
    uint32_t nextPoll_ = 0, pollCycle_ = 0, layoutAt_ = 0, nextFast_ = 0;
    std::deque<uint8_t> userQ_, internalQ_;
    bool inflight_ = false, acked_ = false, ackOnUserA_ = false;
    uint8_t inflightCode_ = 0, attempts_ = 0;
    uint32_t sentAt_ = 0;
};

// ---------------------------------------------------------------------------
// Home Assistant: websocket API of the realiser_a16 integration
// ---------------------------------------------------------------------------

constexpr uint8_t HA_MAX_PENDING_SENDS = 3;

class HaBackend : public Backend {
public:
    void begin() override {
        setStatus(Link::OFFLINE, "WLAN");
        ws_.onEvent([this](WStype_t type, uint8_t* payload, size_t length) { onEvent(type, payload, length); });
        ws_.setReconnectInterval(5000);
        ws_.enableHeartbeat(20000, 5000, 2);
    }

    bool canSend() const override { return phase_ == READY && a16Up_; }

    void loop() override {
        if (WiFi.status() != WL_CONNECTED) {
            if (started_) {
                ws_.disconnect();
                started_ = false;
                phase_ = CLOSED;
            }
            setStatus(Link::OFFLINE, "WLAN");
            drainCommands();
            handleModeRequest();
            return;
        }
        if (authFailed_) {  // never retry a rejected token: HA would ban this IP
            drainCommands();
            handleModeRequest();
            return;
        }
        if (!started_) {
            started_ = true;
            const char* path = "/api/websocket";
            if (settings.haSsl)
                ws_.beginSSL(settings.haHost.c_str(), settings.haPort, path);
            else
                ws_.begin(settings.haHost.c_str(), settings.haPort, path);
            char detail[48];
            snprintf(detail, sizeof(detail), "Verbinde mit HA %s", settings.haHost.c_str());
            setStatus(Link::CONNECTING, detail);
        }
        ws_.loop();
        drainCommands();
        handleModeRequest();
        if (phase_ == READY && enableAt_ && static_cast<int32_t>(millis() - enableAt_) >= 0) {
            enableAt_ = 0;
            enableId_ = setDisabled(false);
            setStatus(Link::CONNECTING, "Aktiviere Integration");
        }
        if (phase_ == READY && entryId_.length()) {
            bool levels = wantLevels(), tracker = wantTracker();
            if (subId_ < 0 && retrySubscribeAt_ && static_cast<int32_t>(millis() - retrySubscribeAt_) >= 0) {
                retrySubscribeAt_ = 0;
                subscribe(levels, tracker);
            } else if (subId_ >= 0 && (levels != subLevels_ || tracker != subTracker_)) {
                JsonDocument doc;
                doc["id"] = nextId_++;
                doc["type"] = "unsubscribe_events";
                doc["subscription"] = subId_;
                sendJson(doc);
                subscribe(levels, tracker);
            }
        }
    }

private:
    enum Phase { CLOSED, AUTH, READY };

    // config_entries/disable - needs a token of an admin user
    int setDisabled(bool disabled) {
        JsonDocument doc;
        int id = nextId_++;
        doc["id"] = id;
        doc["type"] = "config_entries/disable";
        doc["entry_id"] = entryId_;
        if (disabled) doc["disabled_by"] = "user";
        else doc["disabled_by"] = nullptr;
        sendJson(doc);
        return id;
    }

    void handleModeRequest() {
        if (!modeRequested) return;
        if (requestedMode == Mode::HA) {
            modeRequested = false;
            finishSwitch(Switch::DONE, "");
            return;
        }
        if (phase_ == READY && entryId_.length()) {
            if (disableId_ < 0) disableId_ = setDisabled(true);  // answer handled in onText
            return;
        }
        if (phase_ == READY && entriesKnown_) {  // HA up, integration not installed
            modeRequested = false;
            finishSwitch(Switch::DONE, "Integration nicht gefunden");
            return;
        }
        if (phase_ != READY) {  // HA down: its integration holds no connection either
            modeRequested = false;
            finishSwitch(Switch::DONE, "HA nicht erreichbar - Integration ggf. manuell deaktivieren");
        }
    }

    void onEntries(JsonArrayConst entries) {
        entriesKnown_ = true;
        entryId_ = "";
        const char* disabledBy = nullptr;
        for (JsonObjectConst e : entries) {
            const char* id = e["entry_id"] | "";
            if (settings.entryId.length() && settings.entryId != id) continue;
            entryId_ = id;
            disabledBy = e["disabled_by"] | static_cast<const char*>(nullptr);
            break;
        }
        if (!entryId_.length()) {
            setStatus(Link::ERROR, "Integration realiser_a16 nicht installiert");
            return;
        }
        if (disabledBy && Settings::integrationDisabledByRemote()) {
            // the remote switched it off for direct mode - switch it back on, but give the
            // A16 time to notice that our own direct connection is gone
            uint32_t earliest = 8000;
            enableAt_ = millis() < earliest ? earliest : millis();
            setStatus(Link::CONNECTING, "Aktiviere Integration");
            return;
        }
        if (disabledBy) {
            setStatus(Link::ERROR, "Integration in HA deaktiviert");
            return;
        }
        subscribe(wantLevels(), wantTracker());
    }

    void drainCommands() {
        CommandMsg msg;
        while (xQueueReceive(commands, &msg, 0) == pdTRUE) {
            if (!canSend() || pendingSends_ >= HA_MAX_PENDING_SENDS) continue;
            JsonDocument doc;
            int id = nextId_++;
            doc["id"] = id;
            doc["type"] = "realiser_a16/send";
            if (settings.entryId.length()) doc["entry_id"] = settings.entryId;
            doc["commands"].add(msg.name);
            sendJson(doc);
            pendingSends_++;
        }
    }

    void sendJson(JsonDocument& doc) {
        String out;
        serializeJson(doc, out);
        ws_.sendTXT(out);
    }

    void subscribe(bool levels, bool tracker) {
        JsonDocument doc;
        subId_ = nextId_++;
        doc["id"] = subId_;
        doc["type"] = "realiser_a16/subscribe";
        if (settings.entryId.length()) doc["entry_id"] = settings.entryId;
        doc["levels"] = levels;
        doc["tracker"] = tracker;
        subLevels_ = levels;
        subTracker_ = tracker;
        sendJson(doc);
    }

    void onEvent(WStype_t type, uint8_t* payload, size_t length) {
        switch (type) {
            case WStype_CONNECTED:
                phase_ = AUTH;
                setStatus(Link::CONNECTING, "Anmeldung bei HA");
                break;
            case WStype_DISCONNECTED:
                if (phase_ != CLOSED) log_i("HA websocket closed");
                phase_ = CLOSED;
                subId_ = disableId_ = enableId_ = -1;
                pendingSends_ = 0;
                a16Up_ = false;
                if (!authFailed_) setStatus(Link::CONNECTING, "HA nicht erreichbar");
                break;
            case WStype_TEXT:
                onText(payload, length);
                break;
            default:
                break;
        }
    }

    void onText(uint8_t* payload, size_t length) {
        JsonDocument doc;
        if (deserializeJson(doc, payload, length)) {
            log_w("bad JSON from HA (%u bytes)", static_cast<unsigned>(length));
            return;
        }
        const char* type = doc["type"] | "";
        if (!strcmp(type, "auth_required")) {
            JsonDocument auth;
            auth["type"] = "auth";
            auth["access_token"] = settings.haToken;
            sendJson(auth);
        } else if (!strcmp(type, "auth_ok")) {
            phase_ = READY;
            nextId_ = 1;
            subId_ = enableId_ = disableId_ = -1;
            entriesKnown_ = false;
            JsonDocument get;
            entriesId_ = nextId_++;
            get["id"] = entriesId_;
            get["type"] = "config_entries/get";
            get["domain"] = "realiser_a16";
            sendJson(get);
            setStatus(Link::CONNECTING, "Warte auf Integration");
        } else if (!strcmp(type, "auth_invalid")) {
            authFailed_ = true;
            ws_.disconnect();
            setStatus(Link::ERROR, "HA-Token abgelehnt - Einstellungen pruefen");
        } else if (!strcmp(type, "result")) {
            int id = doc["id"] | -1;
            bool ok = doc["success"] | false;
            const char* message = doc["error"]["message"] | "";
            if (id == entriesId_) {
                if (ok) onEntries(doc["result"].as<JsonArrayConst>());
                else setStatus(Link::ERROR, "Config-Entries nicht lesbar");
            } else if (id == enableId_) {
                enableId_ = -1;
                if (ok) {
                    Settings::setIntegrationDisabledByRemote(false);
                    retrySubscribeAt_ = millis() + 8000;  // HA needs a moment to connect to the A16
                    setStatus(Link::CONNECTING, "Integration aktiviert");
                } else {
                    char detail[72];
                    snprintf(detail, sizeof(detail), "Aktivieren fehlgeschlagen: %s", message);
                    setStatus(Link::ERROR, detail);
                }
            } else if (id == disableId_) {
                disableId_ = -1;
                modeRequested = false;
                if (ok) {
                    Settings::setIntegrationDisabledByRemote(true);
                    finishSwitch(Switch::DONE, "");
                } else {
                    char detail[72];
                    snprintf(detail, sizeof(detail), "HA: %s", message);
                    finishSwitch(Switch::FAILED, detail);
                }
            } else if (id == subId_) {
                if (!ok) {
                    subId_ = -1;
                    retrySubscribeAt_ = millis() + 30000;
                    char detail[72];
                    snprintf(detail, sizeof(detail), "Integration: %s", message);
                    setStatus(Link::ERROR, detail);
                }
            } else if (pendingSends_ > 0) {
                pendingSends_--;
                if (!ok) log_w("send failed: %s", message);
            }
        } else if (!strcmp(type, "event") && (doc["id"] | -1) == subId_) {
            onSubscriptionEvent(doc["event"]);
        }
    }

    static void text(std::string& field, JsonVariantConst v) { field = v.is<const char*>() ? v.as<const char*>() : ""; }
    static void num(int& field, JsonVariantConst v) { field = v.is<int>() ? v.as<int>() : a16::UNKNOWN; }
    static void flag(int8_t& field, JsonVariantConst v) { field = v.is<bool>() ? (v.as<bool>() ? 1 : 0) : -1; }
    static uint64_t mask(JsonArrayConst ids) {
        uint64_t m = 0;
        for (int id : ids)
            if (id > 0 && id < 64) m |= 1ULL << id;
        return m;
    }

    static void user(a16::UserState& u, JsonObjectConst j) {
        text(u.name, j["name"]);
        num(u.preset, j["preset"]);
        num(u.volume, j["volume"]);
        num(u.triLevel, j["tri_level"]);
        flag(u.muted, j["muted"]);
        text(u.room, j["room"]);
        text(u.subject, j["subject"]);
        text(u.layout, j["layout"]);
        text(u.hpeqFile, j["hpeq_file"]);
        text(u.hpeqSubject, j["hpeq_subject"]);
        text(u.hpeqDate, j["hpeq_date"]);
        text(u.hpeqType, j["hpeq_type"]);
        text(u.headphone, j["headphone"]);
        flag(u.tactile, j["tactile"]);
        for (int ch = 1; ch <= 24; ch++) u.assignments[ch].clear();
        for (JsonPairConst kv : j["assignments"].as<JsonObjectConst>()) {
            int ch = atoi(kv.key().c_str());
            if (ch >= 1 && ch <= 24) text(u.assignments[ch], kv.value());
        }
        num(u.htAzimuth, j["ht_azimuth"]);
        num(u.htElevation, j["ht_elevation"]);
    }

    void onSubscriptionEvent(JsonObjectConst ev) {
        const char* type = ev["type"] | "";
        if (!strcmp(type, "state")) {
            JsonObjectConst s = ev["state"];
            text(state_.power, s["power"]);
            text(state_.source, s["source"]);
            text(state_.decoder, s["decoder"]);
            text(state_.format, s["format"]);
            text(state_.upmixer, s["upmixer"]);
            text(state_.htMode, s["ht_mode"]);
            text(state_.legacy, s["legacy"]);
            text(state_.userMode, s["user_mode"]);
            text(state_.mode, s["mode"]);
            text(state_.soloMode, s["solo_mode"]);
            text(state_.lastKey, s["last_key"]);
            flag(state_.test, s["test"]);
            flag(state_.htActive, s["ht_active"]);
            flag(state_.allActive, s["all_active"]);
            num(state_.page, s["page"]);
            user(state_.a, s["user_a"]);
            user(state_.b, s["user_b"]);
            state_.visible = mask(s["visible_speakers"]);
            state_.active = mask(s["active_speakers"]);
            JsonObjectConst fw = s["firmware"];
            text(state_.fwA16, fw["A16FW"]);
            text(state_.fwApm, fw["APMFW"]);
            text(state_.fwHsr, fw["HSRFW"]);
            text(state_.fwHt, fw["HTFW"]);
            text(state_.serial, fw["A16SN"]);
            a16Up_ = ev["connected"] | false;
            publish(&state_, nullptr);
            if (a16Up_)
                setStatus(Link::UP);
            else
                setStatus(Link::NO_A16, "HA hat keine Verbindung zum A16");
        } else if (!strcmp(type, "levels")) {
            for (JsonPairConst kv : ev["levels"].as<JsonObjectConst>()) {
                int idx = a16::levelIndex(kv.key().c_str());
                if (idx >= 0) state_.levels[idx] = kv.value() | 0;
            }
            publish(&state_, nullptr);
        } else if (!strcmp(type, "tracker")) {
            num(state_.a.htAzimuth, ev["a"][0]);
            num(state_.a.htElevation, ev["a"][1]);
            num(state_.b.htAzimuth, ev["b"][0]);
            num(state_.b.htElevation, ev["b"][1]);
            publish(&state_, nullptr);
        }
    }

    WebSocketsClient ws_;
    Phase phase_ = CLOSED;
    bool started_ = false, authFailed_ = false, a16Up_ = false;
    int nextId_ = 1, subId_ = -1, entriesId_ = -1, enableId_ = -1, disableId_ = -1;
    String entryId_;
    bool entriesKnown_ = false;
    uint32_t enableAt_ = 0;
    bool subLevels_ = false, subTracker_ = false;
    uint8_t pendingSends_ = 0;
    uint32_t retrySubscribeAt_ = 0;
};

void task(void*) {
    if (!settings.backendConfigured()) {
        Status status;
        status.link = Link::ERROR;
        strlcpy(status.detail,
                settings.mode == Mode::HA ? "HA-Host und Token fehlen" : "IP-Adresse des A16 fehlt",
                sizeof(status.detail));
        publish(nullptr, &status);
        for (;;) {  // nothing to do but answer a mode switch
            if (modeRequested) {
                modeRequested = false;
                finishSwitch(Switch::DONE, "");
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    backend->begin();
    for (;;) {
        backend->loop();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

}  // namespace

void begin() {
    mutex = xSemaphoreCreateMutex();
    commands = xQueueCreate(16, sizeof(CommandMsg));
    if (settings.mode == Mode::DIRECT)
        backend = new DirectBackend();
    else
        backend = new HaBackend();
    xTaskCreatePinnedToCore(task, "a16net", 12288, nullptr, 2, nullptr, 0);
}

bool send(const char* command) {
    if (!backend || !backend->canSend()) return false;
    CommandMsg msg;
    strlcpy(msg.name, command, sizeof(msg.name));
    return xQueueSend(commands, &msg, 0) == pdTRUE;
}

void requestMode(Mode mode) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    switchResult = Switch::PENDING;
    switchMessage[0] = 0;
    xSemaphoreGive(mutex);
    requestedMode = mode;
    modeRequested = true;
}

Switch switchState(char* message, size_t size) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    Switch result = switchResult;
    strlcpy(message, switchMessage, size);
    xSemaphoreGive(mutex);
    return result;
}

void setFast(bool levels, bool tracker) {
    uiLevels = levels;
    uiTracker = tracker;
}

void setWebFast(bool levels, bool tracker) {
    webLevels = levels;
    webTracker = tracker;
    webFastAt = millis() | 1;  // 0 means never
}

uint32_t snapshot(a16::State& state, Status& status, uint32_t version) {
    xSemaphoreTake(mutex, portMAX_DELAY);
    uint32_t current = sharedVersion;
    if (current != version) {
        state = sharedState;
        status = sharedStatus;
    }
    xSemaphoreGive(mutex);
    return current;
}

}  // namespace net
