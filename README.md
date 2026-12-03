# ESP32 RFID Desk Study Tracker

## Overview

The ESP32 RFID Desk Study Tracker is a desk-mounted device for recording study sessions. The user begins and ends a session by presenting an RFID tag to the reader, and a push button switches between study and break periods. An OLED display presents the elapsed session time and the cumulative study time for the current day.

Each completed session is transmitted over Wi-Fi to a lightweight Python receiver on the user's computer, which records it in a CSV file. If the network or the computer is unavailable, events are stored in the ESP32's flash memory and transmitted once the connection is restored.

### Repository structure

```
firmware/   PlatformIO project (ESP32 DevKit, Arduino framework)
server/     study_server.py: receiver, CSV logger and dashboard (Python 3.9 or later; no external dependencies)
```

## Bill of materials

| Component | Notes |
|---|---|
| ESP32 DevKit (WROOM-32, 30- or 38-pin) | — |
| RC522 RFID module, with one card and one key fob | Operates at **3.3 V only**. Supplying 5 V may permanently damage the module. |
| DS3231 real-time clock module, with CR2032 cell | The DS3231 is recommended over the DS1307, which requires 5 V and is subject to drift of several minutes per week. See the battery note below. |
| 0.96-inch SSD1306 I2C OLED display (128 × 64, address 0x3C) | — |
| Momentary push button | Used to toggle break mode. |
| Active buzzer (optional) | A 3.3 V model is recommended. A 5 V active buzzer will generally operate, at reduced volume. |

## Wiring

### Pin assignments

| Component connection | ESP32 pin | Rationale |
|---|---|---|
| RC522 SDA (SS) | GPIO 5 | Default VSPI chip-select |
| RC522 SCK | GPIO 18 | VSPI clock |
| RC522 MOSI | GPIO 23 | VSPI data out |
| RC522 MISO | GPIO 19 | VSPI data in |
| RC522 RST | GPIO 27 | General-purpose I/O |
| RC522 IRQ | Not connected | The firmware polls the reader instead |
| RC522 3.3V / GND | 3V3 / GND | — |
| OLED SDA and DS3231 SDA | GPIO 21 | Shared I2C bus; addresses 0x3C and 0x68 do not conflict |
| OLED SCL and DS3231 SCL | GPIO 22 | Shared I2C bus |
| OLED VCC and DS3231 VCC | 3V3 | Both modules include on-board I2C pull-up resistors |
| Push button | GPIO 32 → button → GND | The internal pull-up is used; no external resistor is required |
| Buzzer (+) | GPIO 25 | Set `PIN_BUZZER` to `-1` if no buzzer is fitted |

### Connection diagram

```
            ┌──────────── ESP32 ────────────┐
 RC522 ─SPI─┤ 5 SS  18 SCK  23 MOSI  19 MISO│
       RST ─┤ 27                            │
            │                     21 SDA ───┼─┬─ OLED SDA
            │                     22 SCL ───┼─┼┬ OLED SCL
            │                               │ └┼─ DS3231 SDA
  button ───┤ 32 (to GND)                   │  └─ DS3231 SCL
  buzzer ───┤ 25                       3V3 ─┼── all VCC (including RC522)
            └───────────────────────────────┘
```

### Pins to avoid

- **GPIO 6–11** are connected to the on-board flash memory and must not be used.
- **GPIO 0, 2, 12 and 15** are boot strapping pins. GPIO 12 is the most critical: if it is held HIGH at boot, the flash voltage is configured incorrectly and the board will fail to start.
- **GPIO 34–39** are input-only and have no internal pull-up resistors. They are suitable for analog sensors but not well suited to buttons or keypads.
- **ADC2 pins** (0, 2, 4, 12–15 and 25–27) cannot perform analog readings while Wi-Fi is active. Analog sensors should be connected to ADC1 (GPIO 32–39).

### Reserved pins for future sensors

- **DHT22 temperature and humidity sensor:** GPIO 33
- **Analog sound sensor:** GPIO 34 or GPIO 35
- **4 × 4 matrix keypad:** requires eight pins; for example, rows on GPIO 13, 14, 16 and 17, and columns on GPIO 26, 4, 33 and 15. GPIO 15 is acceptable in this role because the keypad does not pull it LOW at boot.

### DS3231 battery note

The widely available "ZS-042" DS3231 module includes a circuit that attempts to charge the backup cell. A standard CR2032 cell is not rechargeable. Either fit a rechargeable LIR2032 cell, or remove the charging resistor located near the SCL pin (commonly marked "201").

## Firmware setup

1. Install Visual Studio Code and the PlatformIO extension, then open the `firmware/` directory.
2. Copy `src/config.example.h` to `src/config.h` and enter the Wi-Fi credentials, the computer's IP address and an authentication token. A 2.4 GHz network is required, as the ESP32 does not support 5 GHz Wi-Fi.
3. Upload the firmware and open the Serial Monitor at 115200 baud.
4. Present each tag to the reader. The display will show **Unknown tag** together with the tag's UID. Enter each UID in the `KNOWN_TAGS` table in `config.h`, assign it a name (which is recorded as the session's subject label), and upload the firmware again.

> **Security note:** `config.h` contains the Wi-Fi password and is excluded from version control by `.gitignore`. It should not be uploaded to a public repository.

### Operation

| Action | Result |
|---|---|
| Present a tag while idle | A new session begins; the display shows **Clocked In**. |
| Present the same tag again | The session ends and is saved; the display shows **Saved!** or **Offline - Queued**. |
| Present a different registered tag | The current session ends and a new session begins under the new tag's name. |
| Press the button | Toggles between study and break. Break time is excluded from study time. |

### Safeguards

- A session is stopped automatically after four hours of study time, or after a break exceeding 45 minutes. Both limits are configurable in `config.h`.
- Session state is saved to flash memory on every change. If power is interrupted, the session resumes on restart and the display shows **Resumed**.

### Display behaviour

- When idle, the display switches off after 60 seconds of inactivity. During a session, it is dimmed instead.
- The display layout shifts by one pixel each minute to distribute OLED wear and reduce burn-in.

### Timekeeping

- The real-time clock stores time in UTC and is synchronised via NTP whenever a Wi-Fi connection is available.
- The on-screen clock applies the offset defined in `TZ_OFFSET_SECONDS`, which defaults to UTC+7.

## Computer receiver

### Usage

```bash
cd server
python study_server.py serve --token change-me-to-something-random
# Dashboard: http://localhost:5005/
python study_server.py summary --days 7
```

### Output files

The following files are written to `server/data/`:

- `sessions.csv`: one row per completed session, suitable for Excel or Google Sheets.
- `events.jsonl`: the complete raw event log.

### Network configuration

- **Fixed IP address:** reserve the computer's IP address in the router (DHCP reservation) so that `SERVER_URL` remains valid.
- **Firewall:** permit inbound TCP connections on port 5005 for private networks. On Windows, accept the firewall prompt displayed when the receiver is first run.

### Running as a background service

- **Windows:** create a Task Scheduler task that runs at log-on: `pythonw.exe C:\path\study_server.py serve --token ...`
- **macOS:** use a LaunchAgent, or run `nohup python3 study_server.py serve --token ... &`
- **Linux:** use a `systemd --user` service.

### Testing without hardware

The receiver can be tested by sending a sample event manually:

```bash
curl -X POST localhost:5005/events -H "X-Auth-Token: change-me-to-something-random" \
  -d '{"event_id":"test1","event_type":"session_end","session_id":"s","tag_name":"fob","timestamp":1764670000,"duration_seconds":1500,"break_seconds":0}'
```

## Event format

The ESP32 transmits a JSON array of events to `POST /events`, with the authentication token in the `X-Auth-Token` header. An example event:

```json
{"event_id":"9f3c…","device_id":"desk-01","event_type":"session_end",
 "session_id":"a71b…","tag_uid":"A1B2C3D4","tag_name":"fob",
 "timestamp":1764675000,"time_valid":true,
 "duration_seconds":4800,"break_seconds":600}
```

### Field definitions

| Field | Description |
|---|---|
| `event_type` | One of `session_start`, `break_start`, `break_end` or `session_end`. |
| `timestamp` | Unix time, in UTC. |
| `duration_seconds` | Study time only; break time is excluded. |
| `break_seconds` | Total break time within the session. |
| `time_valid` | Indicates whether the device clock was set when the event was recorded. |
| `auto_stopped` | Present and `true` when a safeguard ended the session. |

### Delivery guarantees

The receiver de-duplicates events by `event_id`. Retransmitting a batch is therefore always safe and does not create duplicate records.

### Choice of protocol

HTTP was selected over MQTT because it does not require a separate message broker. For integration with Home Assistant or support for multiple devices, `syncOnce()` may be adapted to use the PubSubClient library together with a Mosquitto broker.
