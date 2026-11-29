// Settings web page (and captive portal while the setup access point is up).
#pragma once

namespace web {

constexpr const char* AP_SSID = "A16-Remote-Setup";
constexpr const char* AP_PASS = "realiser16";

void begin();
void startAccessPoint();  // setup WLAN + captive DNS, can be called later as a fallback
void loop();

}  // namespace web
