// Realiser A16 remote for the ESP32 Cheap Yellow Display.
//
// Two ways to reach the A16:
//   HA      - through the realiser_a16 Home Assistant integration (websocket API);
//             HA keeps the one TCP connection the A16 allows, CYD and HA work side by side
//   DIRECT  - straight to the A16's IP command server, no Home Assistant needed
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <ESPmDNS.h>
#include <WiFi.h>

#include "board.h"
#include "net.h"
#include "settings.h"
#include "ui.h"
#include "web.h"

namespace {

board::Display lcd;
constexpr uint32_t WIFI_FALLBACK_MS = 45000;  // no WLAN for this long -> also open the setup AP
uint32_t bootAt = 0;
bool everConnected = false;

bool holdForSetup() {
    const char* lines[] = {"Bildschirm 3 s halten", "fuer die Einrichtung"};
    ui::message("Realiser A16", lines, 2);
    uint32_t start = millis();
    while (millis() - start < 1200) {
        if (ui::touched()) {
            uint32_t held = millis();
            while (ui::touched()) {
                if (millis() - held > 3000) return true;
                delay(20);
            }
        }
        delay(20);
    }
    return false;
}

void showSetup() {
    char wifi[64], pass[48];
    snprintf(wifi, sizeof(wifi), "WLAN: %s", web::AP_SSID);
    snprintf(pass, sizeof(pass), "Passwort: %s", web::AP_PASS);
    const char* lines[] = {wifi, pass, "dann im Browser:", "http://192.168.4.1"};
    ui::message("Einrichtung", lines, 4);
}

// Serial provisioning: "set <key> <value>", "show", "save" (saves and restarts), "reset"
void serialConsole() {
    static String line;
    while (Serial.available()) {
        char c = static_cast<char>(Serial.read());
        if (c != '\n' && c != '\r') {
            if (line.length() < 300) line += c;
            continue;
        }
        line.trim();
        if (!line.length()) continue;
        Settings& s = settings;
        if (line.startsWith("set ")) {
            String rest = line.substring(4);
            int sp = rest.indexOf(' ');
            String key = sp < 0 ? rest : rest.substring(0, sp);
            String value = sp < 0 ? "" : rest.substring(sp + 1);
            bool ok = true;
            if (key == "ssid") s.ssid = value;
            else if (key == "pass") s.pass = value;
            else if (key == "hostname") s.hostname = value;
            else if (key == "mode") s.mode = value == "direct" ? Mode::DIRECT : Mode::HA;
            else if (key == "ha_host") s.haHost = value;
            else if (key == "ha_port") s.haPort = value.toInt();
            else if (key == "ha_ssl") s.haSsl = value == "1";
            else if (key == "ha_token") s.haToken = value;
            else if (key == "entry_id") s.entryId = value;
            else if (key == "a16_host") s.a16Host = value;
            else if (key == "a16_port") s.a16Port = value.toInt();
            else if (key == "sleep") s.sleepSec = value.toInt();
            else if (key == "bright") s.brightness = constrain(value.toInt(), 10, 255);
            else if (key == "ota_pass") s.otaPass = value;
            else ok = false;
            Serial.printf("%s %s\n", ok ? "ok" : "unknown key", key.c_str());
        } else if (line == "show") {
            Serial.printf("ssid=%s pass=%s hostname=%s mode=%s\n", s.ssid.c_str(), s.pass.length() ? "***" : "",
                          s.hostname.c_str(), s.mode == Mode::HA ? "ha" : "direct");
            Serial.printf("ha=%s:%u ssl=%d token=%s entry_id=%s a16=%s:%u sleep=%u bright=%u ota=%s\n",
                          s.haHost.c_str(), s.haPort, s.haSsl, s.haToken.length() ? "***" : "", s.entryId.c_str(),
                          s.a16Host.c_str(), s.a16Port, s.sleepSec, s.brightness, s.otaPass.length() ? "***" : "");
            Serial.printf("wifi=%d ip=%s\n", WiFi.status(), WiFi.localIP().toString().c_str());
        } else if (line == "save") {
            s.save();
            Serial.println("saved, restarting");
            delay(200);
            ESP.restart();
        } else if (line == "reset") {
            Settings::clear();
            Serial.println("cleared, restarting");
            delay(200);
            ESP.restart();
        } else {
            Serial.println("commands: set <key> <value> | show | save | reset");
        }
        line = "";
    }
}

void startOta() {
    if (!settings.otaPass.length()) return;
    ArduinoOTA.setHostname(settings.hostname.c_str());
    ArduinoOTA.setPassword(settings.otaPass.c_str());
    ArduinoOTA.onStart([]() {
        const char* lines[] = {"bitte warten"};
        ui::message("Update ...", lines, 1);
    });
    ArduinoOTA.begin();
}

}  // namespace

void setup() {
    Serial.begin(115200);
    bootAt = millis();
    settings.load();

    lcd.init();
    lcd.setRotation(0);
    lcd.setBrightness(settings.brightness);
    ui::begin(lcd);

    bool setupMode = holdForSetup() || !settings.wifiConfigured();
    WiFi.persistent(false);
    WiFi.setHostname(settings.hostname.c_str());
    if (setupMode) {
        web::startAccessPoint();
        web::begin();  // needs the network stack, so only after WiFi.mode()
        showSetup();
        return;
    }

    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.setSleep(false);  // modem sleep adds 100+ ms latency to every key press
    WiFi.begin(settings.ssid.c_str(), settings.pass.c_str());
    web::begin();
    net::begin();
}

void loop() {
    serialConsole();
    web::loop();
    static bool setupOnly = !settings.wifiConfigured() || WiFi.getMode() == WIFI_AP;
    if (setupOnly) {
        delay(5);
        return;
    }

    if (WiFi.status() == WL_CONNECTED && !everConnected) {
        everConnected = true;
        log_i("WLAN %s, IP %s", settings.ssid.c_str(), WiFi.localIP().toString().c_str());
        MDNS.begin(settings.hostname.c_str());
        MDNS.addService("http", "tcp", 80);
        startOta();
    }
    if (!everConnected && millis() - bootAt > WIFI_FALLBACK_MS) web::startAccessPoint();
    if (everConnected) ArduinoOTA.handle();

    ui::loop();
    delay(2);
}
