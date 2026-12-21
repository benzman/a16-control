# A16 Remote für das CYD

Firmware für das ESP32 „Cheap Yellow Display" (ESP32-2432S028, ST7789-Variante 240×320,
Touch XPT2046). Touch-Fernbedienung für den Realiser A16 mit zwei Betriebsarten:

| Modus | Weg | Wann |
|---|---|---|
| **Home Assistant** (Standard) | Websocket-API der Integration `realiser_a16` | HA läuft ohnehin. HA hält die eine TCP-Verbindung, die der A16 erlaubt; CYD, Karte und Automationen arbeiten parallel. |
| **Direkt** | TCP zum A16 (Port 4101) | ohne Home Assistant. Integration und Centro müssen dann getrennt sein – der A16 bedient nur einen Client. |

Warum kein MQTT: Der A16 lässt nur eine Verbindung zu. Mit MQTT müsste entweder das CYD
das Gateway sein (dann wäre die HA-Integration überflüssig und das CYD Single Point of
Failure) oder HA bräuchte eine zusätzliche Brücke. Die Websocket-API der Integration gibt
dem CYD dagegen genau dieselben Daten wie der Lovelace-Karte, ohne Broker.

## Bedienung

Reiter unten: **Start** (Power, Quelle, Lautstärke/Mute A und B, HT, TEST, Modus,
Kopfhörer), **Quelle**, **Preset** (A/B, 1–16), **Lsp.** (Lautsprecherkarte wie am A16:
antippen = Solo bzw. Stumm, ALL, TEST), **Tasten** (komplette IR-Fernbedienung, zwei
Seiten), **Info** (Status, Pegel + Head-Tracker, System/Firmware).

- Lautstärke- und Pfeiltasten wiederholen beim Halten.
- POWER/Standby und Neustart lösen erst nach 1,2 s Halten aus.
- Das Display geht nach der eingestellten Zeit aus; die erste Berührung weckt nur.
- Pegel und Tracker werden nur abgefragt, solange die Pegel-Seite offen ist.
- Modus umschalten: *Info → System*, „HA" oder „Direkt" 1,2 s halten; das CYD speichert und
  startet neu. Der Zielmodus muss vorher im Web eingerichtet sein (Token bzw. A16-IP).
  - **HA → Direkt**: das CYD deaktiviert vorher die Integration in Home Assistant
    (`config_entries/disable`), damit die eine A16-Verbindung frei wird. Lehnt HA das ab
    (Token ohne Admin-Rechte), bleibt der Modus unverändert. Ist HA nicht erreichbar, wird
    trotzdem gewechselt.
  - **Direkt → HA**: nach dem Neustart aktiviert das CYD die Integration wieder – aber nur,
    wenn es sie selbst deaktiviert hat, und erst 8 s nach dem Start, damit der A16 die
    Direktverbindung freigegeben hat.
  - Der Token muss dafür zu einem Administrator gehören.

## Weboberfläche

Unter `http://a16-remote.local` zeigt das CYD dieselbe Oberfläche wie die Lovelace-Karte
in Home Assistant (Steuerung, Lautsprecher, Pegel, Tracker, Fernbedienung, Info) – im
HA- wie im Direktmodus, über die Verbindung, die das CYD gerade hat. Ein Tab lässt sich
direkt öffnen, z. B. `http://a16-remote.local/#speakers`. Einstellungen: oben rechts.

- Es ist die Karte selbst (`custom_components/realiser_a16/frontend/`), unverändert;
  `web/index.html` gibt ihr statt der HA-Websocket-API `GET /api/state` und
  `POST /api/send` (`c=befehl,befehl`). Beim Build packt `scripts/web_assets.py` alles
  gzip-komprimiert nach `include/web_assets.h`.
- Pegel und Tracker werden nur abgefragt, solange der Tab offen ist (3 s nach der letzten
  Abfrage ist Schluss).
- Die Seite hat keine Anmeldung: jeder im WLAN kann den A16 darüber bedienen – wie bei den
  Einstellungen.

## Einrichtung

1. Flashen: `pio run -e cyd -t upload` (im Ordner `esp32/`).
2. Beim ersten Start (oder Bildschirm beim Einschalten 3 s halten) öffnet das CYD das WLAN
   **A16-Remote-Setup** (Passwort `realiser16`). Verbinden, `http://192.168.4.1` öffnen.
3. WLAN, Modus und Ziel eintragen. Für HA: in Home Assistant unter
   *Profil → Sicherheit → Langlebige Zugriffstoken* einen Token anlegen und einfügen.
4. Später sind die Einstellungen unter `http://a16-remote.local/settings` (bzw. der IP)
   erreichbar. Gespeicherte Passwörter und der Token werden nie zurück angezeigt.

Alternativ über USB-Seriell (115200 Baud): `set <key> <value>`, `show`, `save`, `reset`.
Keys: `ssid pass hostname mode(ha|direct) ha_host ha_port ha_ssl ha_token entry_id a16_host
a16_port sleep bright ota_pass`.

Findet das CYD 45 s nach dem Start kein WLAN, öffnet es zusätzlich das Setup-WLAN.
Lehnt HA den Token ab, versucht es keine weiteren Anmeldungen (HA würde die IP sonst
sperren) – Token korrigieren, dann startet es neu.

OTA-Updates (`pio run -e cyd -t upload --upload-port a16-remote.local`) sind nur aktiv,
wenn ein OTA-Passwort gesetzt ist; das Passwort über die Umgebung mitgeben:
`PLATFORMIO_UPLOAD_FLAGS="--auth=<passwort>" pio run -e cyd -t upload --upload-port a16-remote.local`.

## Aufbau

```
include/a16_protocol.h   generiert aus protocol/a16_protocol.json (Codes, Quellen, Lautsprecher)
src/a16/                 portabler Kern ohne Arduino: State, Parser, Befehlsnamen
                         (Port von custom_components/realiser_a16/a16/)
src/net.cpp              Netzwerk-Task (Core 0): DirectBackend (TCP, Timing wie client.py)
                         und HaBackend (Websocket: realiser_a16/subscribe + /send)
src/ui.cpp               Oberfläche, Immediate Mode in einen 8-Bit-Framebuffer
src/web.cpp              Weboberfläche + /api, Einstellungsseite, Captive Portal
web/index.html           Rahmen für die Lovelace-Karte im Browser (ohne Home Assistant)
scripts/web_assets.py    Build-Schritt: Seite + Karte -> include/web_assets.h (gzip)
src/settings.cpp         NVS
test/test_a16/           Parser-Tests mit dem echten Mitschnitt: pio test -e native
```

Das Timing im Direktmodus folgt [protocol/PROTOCOL.md](../protocol/PROTOCOL.md): ein Befehl
gleichzeitig, mindestens 0,5 s Abstand, eine Wiederholung ohne Antwort, 5 s Pause vor jedem
Neuverbinden, Backoff bis 120 s, wenn der A16 schweigt.

Pins (aus dem Gerät gemessen): Display HSPI SCLK 14, MOSI 13, MISO 12, DC 2, CS 15, BL 21;
Touch CLK 25, MOSI 32, MISO 39, CS 33, IRQ 36. Bei anderen CYD-Varianten (ILI9341)
`src/board.h` anpassen.
