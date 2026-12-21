#include "web.h"

#include <ArduinoJson.h>
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>

#include "a16/state.h"
#include "net.h"
#include "settings.h"
#include "web_assets.h"

namespace web {

namespace {

WebServer server(80);
DNSServer dns;
bool apActive = false;
uint32_t restartAt = 0;
String networks;  // <option> list from the last scan

String esc(const String& in) {
    String out;
    out.reserve(in.length());
    for (char c : in) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

const char STYLE[] PROGMEM = R"(<style>
body{font-family:system-ui,sans-serif;background:#111;color:#eee;margin:0;padding:16px;max-width:520px}
h1{font-size:1.3em}fieldset{border:1px solid #333;border-radius:8px;margin:0 0 14px;padding:10px 12px}
legend{color:#8cf}label{display:block;margin:8px 0 2px;font-size:.9em;color:#bbb}
input,select{width:100%;box-sizing:border-box;padding:8px;border-radius:6px;border:1px solid #444;background:#222;color:#eee;font-size:1em}
input[type=checkbox],input[type=radio]{width:auto}.row{display:flex;gap:8px}.row>*{flex:1}
button{padding:10px 18px;border:0;border-radius:6px;background:#2a7de1;color:#fff;font-size:1em}
small{color:#999}.warn{color:#fb4}
</style>)";

String field(const char* label, const char* name, const String& value, const char* type = "text",
             const char* extra = "") {
    return String("<label>") + label + "</label><input name='" + name + "' type='" + type + "' value='" + esc(value) +
           "' " + extra + ">";
}

String secretField(const char* label, const char* name, bool isSet) {
    return String("<label>") + label + "</label><input name='" + name +
           "' type='password' autocomplete='off' placeholder='" + (isSet ? "gespeichert - leer lassen = unveraendert" : "") +
           "'>";
}

void handleSettings() {
    const Settings& s = settings;
    bool ha = s.mode == Mode::HA;
    String page;
    page.reserve(6000);
    page += F("<!doctype html><html lang=de><meta charset=utf-8><meta name=viewport content='width=device-width'>"
              "<title>A16 Remote</title>");
    page += FPSTR(STYLE);
    page += F("<h1>Realiser A16 Remote</h1>");
    if (!apActive) page += F("<p><a href='/' style='color:#8cf'>&larr; Fernbedienung</a></p>");
    page += F("<form method=post action=/save>");

    page += F("<fieldset><legend>WLAN</legend>");
    page += field("Netzwerk (SSID)", "ssid", s.ssid, "text", "list=nets required");
    page += "<datalist id=nets>" + networks + "</datalist>";
    page += secretField("Passwort", "pass", s.pass.length() > 0);
    page += field("Ger&auml;tename", "hostname", s.hostname);
    page += F("</fieldset>");

    page += F("<fieldset><legend>Verbindung zum A16</legend>");
    page += String("<label><input type=radio name=mode value=ha ") + (ha ? "checked" : "") +
            "> &uuml;ber Home Assistant (Integration realiser_a16)</label>";
    page += String("<label><input type=radio name=mode value=direct ") + (ha ? "" : "checked") +
            "> direkt per TCP (standalone)</label>";
    page += F("<p><small>Der A16 bedient nur <b>eine</b> TCP-Verbindung. Im Direktmodus muss die "
              "HA-Integration deaktiviert sein (und Centro geschlossen), sonst blockieren sie sich "
              "gegenseitig.</small></p></fieldset>");

    page += F("<fieldset><legend>Home Assistant</legend><div class=row><div>");
    page += field("Host / IP", "ha_host", s.haHost);
    page += "</div><div style='flex:.4'>" + field("Port", "ha_port", String(s.haPort), "number");
    page += String("</div></div><label><input type=checkbox name=ha_ssl value=1 ") + (s.haSsl ? "checked" : "") +
            "> HTTPS / WSS</label>";
    page += secretField("Long-Lived Access Token", "ha_token", s.haToken.length() > 0);
    page += F("<small>HA &rarr; Profil &rarr; Sicherheit &rarr; Langlebige Zugriffstoken</small>");
    page += field("Config-Entry-ID (nur bei mehreren A16)", "entry_id", s.entryId);
    page += F("</fieldset>");

    page += F("<fieldset><legend>Direkt</legend><div class=row><div>");
    page += field("A16 IP-Adresse", "a16_host", s.a16Host);
    page += "</div><div style='flex:.4'>" + field("Port", "a16_port", String(s.a16Port), "number");
    page += F("</div></div></fieldset>");

    page += F("<fieldset><legend>Ger&auml;t</legend><div class=row><div>");
    page += field("Display aus nach (s, 0 = nie)", "sleep", String(s.sleepSec), "number", "min=0 max=3600");
    page += "</div><div>" + field("Helligkeit (10-255)", "bright", String(s.brightness), "number", "min=10 max=255");
    page += "</div></div>";
    page += secretField("OTA-Passwort (leer = OTA aus)", "ota_pass", s.otaPass.length() > 0);
    page += F("<label><input type=checkbox name=ota_clear value=1> OTA-Passwort entfernen</label></fieldset>");

    page += F("<button>Speichern &amp; neu starten</button></form>");
    page += String("<p><small>Firmware ") + A16_REMOTE_VERSION + " &middot; " + WiFi.macAddress() + "</small></p>";
    server.send(200, "text/html", page);
}

uint16_t port(const String& text, uint16_t fallback) {
    long v = text.toInt();
    return (v > 0 && v < 65536) ? static_cast<uint16_t>(v) : fallback;
}

void handleSave() {
    Settings& s = settings;
    s.ssid = server.arg("ssid");
    s.ssid.trim();
    if (server.arg("pass").length()) s.pass = server.arg("pass");
    String host = server.arg("hostname");
    host.trim();
    if (host.length()) s.hostname = host;
    s.mode = server.arg("mode") == "direct" ? Mode::DIRECT : Mode::HA;
    s.haHost = server.arg("ha_host");
    s.haHost.trim();
    s.haPort = port(server.arg("ha_port"), 8123);
    s.haSsl = server.hasArg("ha_ssl");
    if (server.arg("ha_token").length()) {
        s.haToken = server.arg("ha_token");
        s.haToken.trim();
    }
    s.entryId = server.arg("entry_id");
    s.entryId.trim();
    s.a16Host = server.arg("a16_host");
    s.a16Host.trim();
    s.a16Port = port(server.arg("a16_port"), 4101);
    s.sleepSec = static_cast<uint16_t>(constrain(server.arg("sleep").toInt(), 0, 3600));
    s.brightness = static_cast<uint8_t>(constrain(server.arg("bright").toInt(), 10, 255));
    if (server.hasArg("ota_clear")) s.otaPass = "";
    else if (server.arg("ota_pass").length()) s.otaPass = server.arg("ota_pass");
    s.save();
    server.send(200, "text/html",
                F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'>"
                  "<body style='font-family:system-ui;background:#111;color:#eee;padding:16px'>"
                  "<h2>Gespeichert</h2><p>Die Fernbedienung startet neu.</p>"));
    restartAt = millis() + 1500;
}

// ---------------------------------------------------------------------------
// Web remote: the Lovelace card of the integration, fed by /api/state
// ---------------------------------------------------------------------------

bool serveAsset(const char* path) {
    for (const auto& asset : web_assets::ASSETS) {
        if (strcmp(asset.path, path) != 0) continue;
        server.sendHeader("Cache-Control", "no-cache");
        server.sendHeader("ETag", asset.etag);
        if (server.header("If-None-Match") == asset.etag) {
            server.send(304);
            return true;
        }
        server.sendHeader("Content-Encoding", "gzip");
        server.send_P(200, asset.type, reinterpret_cast<const char*>(asset.data), asset.size);
        return true;
    }
    return false;
}

void handleRoot() {
    // without a network to join, the settings are all there is to show
    if (apActive || !settings.wifiConfigured()) return handleSettings();
    serveAsset("/");
}

void handleAsset() { serveAsset(server.uri().c_str()); }

void putInt(JsonObject obj, const char* key, int value) {
    if (value == a16::UNKNOWN) obj[key] = nullptr;
    else obj[key] = value;
}

void putFlag(JsonObject obj, const char* key, int8_t value) {
    if (value < 0) obj[key] = nullptr;
    else obj[key] = value > 0;
}

void putUser(JsonObject obj, const a16::UserState& u) {
    obj["name"] = u.name;
    putInt(obj, "preset", u.preset);
    putInt(obj, "volume", u.volume);
    putInt(obj, "tri_level", u.triLevel);
    putFlag(obj, "muted", u.muted);
    obj["room"] = u.room;
    obj["subject"] = u.subject;
    obj["layout"] = u.layout;
    obj["hpeq_file"] = u.hpeqFile;
    obj["hpeq_subject"] = u.hpeqSubject;
    obj["hpeq_date"] = u.hpeqDate;
    obj["hpeq_type"] = u.hpeqType;
    obj["headphone"] = u.headphone;
    putFlag(obj, "tactile", u.tactile);
    JsonObject assignments = obj["assignments"].to<JsonObject>();
    for (int ch = 1; ch <= 24; ch++)
        if (!u.assignments[ch].empty()) assignments[String(ch)] = u.assignments[ch];
    putInt(obj, "ht_azimuth", u.htAzimuth);
    putInt(obj, "ht_elevation", u.htElevation);
}

void putSpeakers(JsonObject obj, const char* key, uint64_t mask) {
    JsonArray list = obj[key].to<JsonArray>();
    for (int id = 1; id < 64; id++)
        if (a16::hasSpeaker(mask, id)) list.add(id);
}

// GET /api/state?v=<last version>&levels=0|1&tracker=0|1
// Same state shape as the realiser_a16/subscribe events of the integration. Only
// {"v", "link", "detail"} when nothing changed since version v.
void handleState() {
    static a16::State st;
    static net::Status ns;
    static uint32_t version = 0;
    bool levels = server.arg("levels") == "1";
    net::setWebFast(levels, server.arg("tracker") == "1");
    version = net::snapshot(st, ns, version);

    JsonDocument doc;
    doc["v"] = version;
    doc["link"] = static_cast<int>(ns.link);
    doc["detail"] = ns.detail;
    if (server.arg("v") != String(version)) {
        doc["connected"] = ns.link == net::Link::UP;
        JsonObject s = doc["state"].to<JsonObject>();
        s["power"] = st.power;
        s["source"] = st.source;
        s["decoder"] = st.decoder;
        s["format"] = st.format;
        s["upmixer"] = st.upmixer;
        s["ht_mode"] = st.htMode;
        s["legacy"] = st.legacy;
        s["user_mode"] = st.userMode;
        s["mode"] = st.mode;
        s["solo_mode"] = st.soloMode;
        putFlag(s, "test", st.test);
        putFlag(s, "ht_active", st.htActive);
        putInt(s, "page", st.page);
        s["last_key"] = st.lastKey;
        putUser(s["user_a"].to<JsonObject>(), st.a);
        putUser(s["user_b"].to<JsonObject>(), st.b);
        putSpeakers(s, "visible_speakers", st.visible);
        putSpeakers(s, "active_speakers", st.active);
        putFlag(s, "all_active", st.allActive);
        JsonObject fw = s["firmware"].to<JsonObject>();
        if (!st.fwA16.empty()) fw["A16FW"] = st.fwA16;
        if (!st.fwApm.empty()) fw["APMFW"] = st.fwApm;
        if (!st.fwHsr.empty()) fw["HSRFW"] = st.fwHsr;
        if (!st.fwHt.empty()) fw["HTFW"] = st.fwHt;
        if (!st.serial.empty()) fw["A16SN"] = st.serial;
        if (levels) {
            JsonObject lv = doc["levels"].to<JsonObject>();
            for (int i = 0; i < a16::LEVEL_COUNT; i++) lv[a16::LEVEL_KEYS[i]] = st.levels[i];
        }
    }
    String body;
    serializeJson(doc, body);
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", body);
}

// POST /api/send  c=<command>[,<command>...]
void handleSend() {
    String list = server.arg("c");
    int sent = 0, start = 0;
    while (start <= static_cast<int>(list.length())) {
        int end = list.indexOf(',', start);
        if (end < 0) end = list.length();
        String command = list.substring(start, end);
        command.trim();
        start = end + 1;
        if (!command.length()) continue;
        if (!net::send(command.c_str())) {
            server.send(503, "text/plain",
                        sent ? "Nicht alle Befehle gesendet: keine Verbindung oder Warteschlange voll"
                             : "Keine Verbindung zum A16");
            return;
        }
        sent++;
    }
    server.send(sent ? 204 : 400, "text/plain", sent ? "" : "Kein Befehl");
}

void handleNotFound() {
    if (apActive) {  // captive portal: send everything to the settings page
        server.sendHeader("Location", "http://192.168.4.1/", true);
        server.send(302, "text/plain", "");
    } else {
        server.send(404, "text/plain", "not found");
    }
}

void scanNetworks() {
    int n = WiFi.scanNetworks();
    networks = "";
    for (int i = 0; i < n; i++) networks += "<option value=\"" + esc(WiFi.SSID(i)) + "\">";
    WiFi.scanDelete();
}

}  // namespace

void begin() {
    server.on("/", HTTP_GET, handleRoot);
    server.on("/settings", HTTP_GET, handleSettings);
    server.on("/save", HTTP_POST, handleSave);
    server.on("/api/state", HTTP_GET, handleState);
    server.on("/api/send", HTTP_POST, handleSend);
    for (const auto& asset : web_assets::ASSETS)
        if (strcmp(asset.path, "/") != 0) server.on(asset.path, HTTP_GET, handleAsset);
    const char* headers[] = {"If-None-Match"};
    server.collectHeaders(headers, 1);
    server.onNotFound(handleNotFound);
    server.begin();
}

void startAccessPoint() {
    if (apActive) return;
    WiFi.mode(settings.wifiConfigured() ? WIFI_AP_STA : WIFI_AP);
    scanNetworks();
    WiFi.softAP(AP_SSID, AP_PASS);
    dns.start(53, "*", WiFi.softAPIP());
    apActive = true;
    log_i("setup access point %s up", AP_SSID);
}

void loop() {
    if (apActive) dns.processNextRequest();
    server.handleClient();
    if (restartAt && static_cast<int32_t>(millis() - restartAt) >= 0) ESP.restart();
}

}  // namespace web
