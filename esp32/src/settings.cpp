#include "settings.h"

#include <Preferences.h>

Settings settings;

namespace {
constexpr const char* NS = "a16remote";
}

void Settings::load() {
    Preferences p;
    if (!p.begin(NS, true)) return;  // nothing saved yet
    ssid = p.getString("ssid", ssid);
    pass = p.getString("pass", pass);
    hostname = p.getString("host", hostname);
    mode = p.getUChar("mode", 0) == 1 ? Mode::DIRECT : Mode::HA;
    haHost = p.getString("ha_host", haHost);
    haPort = p.getUShort("ha_port", haPort);
    haSsl = p.getBool("ha_ssl", haSsl);
    haToken = p.getString("ha_token", haToken);
    entryId = p.getString("entry_id", entryId);
    a16Host = p.getString("a16_host", a16Host);
    a16Port = p.getUShort("a16_port", a16Port);
    sleepSec = p.getUShort("sleep", sleepSec);
    brightness = p.getUChar("bright", brightness);
    otaPass = p.getString("ota_pass", otaPass);
    p.end();
}

void Settings::save() const {
    Preferences p;
    p.begin(NS, false);
    p.putString("ssid", ssid);
    p.putString("pass", pass);
    p.putString("host", hostname);
    p.putUChar("mode", mode == Mode::DIRECT ? 1 : 0);
    p.putString("ha_host", haHost);
    p.putUShort("ha_port", haPort);
    p.putBool("ha_ssl", haSsl);
    p.putString("ha_token", haToken);
    p.putString("entry_id", entryId);
    p.putString("a16_host", a16Host);
    p.putUShort("a16_port", a16Port);
    p.putUShort("sleep", sleepSec);
    p.putUChar("bright", brightness);
    p.putString("ota_pass", otaPass);
    p.end();
}

bool Settings::integrationDisabledByRemote() {
    Preferences p;
    if (!p.begin(NS, true)) return false;
    bool value = p.getBool("ha_dis", false);
    p.end();
    return value;
}

void Settings::setIntegrationDisabledByRemote(bool value) {
    Preferences p;
    p.begin(NS, false);
    p.putBool("ha_dis", value);
    p.end();
}

void Settings::clear() {
    Preferences p;
    p.begin(NS, false);
    p.clear();
    p.end();
}
