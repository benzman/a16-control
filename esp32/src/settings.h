// Persistent settings (NVS), edited through the web page.
#pragma once

#include <Arduino.h>

enum class Mode : uint8_t { HA, DIRECT };

struct Settings {
    String ssid, pass;
    String hostname = "a16-remote";
    Mode mode = Mode::HA;
    // Home Assistant (mode HA): talks to the realiser_a16 integration's websocket API
    String haHost;
    uint16_t haPort = 8123;
    bool haSsl = false;
    String haToken;  // long-lived access token
    String entryId;  // only needed with more than one A16 in HA
    // direct (mode DIRECT): TCP to the A16 itself - the A16 serves ONE client
    String a16Host;
    uint16_t a16Port = 4101;
    // device
    uint16_t sleepSec = 120;  // display off after this many idle seconds, 0 = never
    uint8_t brightness = 160;
    String otaPass;  // OTA updates are only enabled when set

    bool wifiConfigured() const { return ssid.length() > 0; }
    bool backendConfigured() const {
        return mode == Mode::HA ? (haHost.length() && haToken.length()) : a16Host.length() > 0;
    }
    void load();
    void save() const;
    static void clear();
    // Set when the remote disabled the HA integration to go direct; it re-enables it
    // when switching back. Kept outside save() so a UI save never overwrites it.
    static bool integrationDisabledByRemote();
    static void setIntegrationDisabledByRemote(bool value);
};

extern Settings settings;
