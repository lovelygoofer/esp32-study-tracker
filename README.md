# ESP32 RFID Desk Study Tracker

Tap an RFID tag to clock in or out of a study session, and press a button to take a break. The OLED shows a live timer and today's total. Each session is sent over Wi-Fi to a small Python receiver on your computer, which logs it to CSV. If Wi-Fi or your computer is unavailable, events wait in the ESP32's flash and are sent once the computer is reachable again.

```
firmware/   PlatformIO project (ESP32 DevKit, Arduino framework)
server/     study_server.py: receiver, CSV logger and dashboard (Python 3.9+, no installs)
```

## Parts

| Part | Notes |
|---|---|
| ESP32 DevKit (WROOM-32, 30 or 38 pin) | |
| RC522 RFID module + card + key fob | **3.3 V only.** Powering it from 5 V can kill it. |
| DS3231 RTC module + CR2032 | Use a DS3231 rather than a DS1307, which needs 5 V and drifts minutes per week. See the battery note below. |
| 0.96" SSD1306 I2C OLED (128×64, address 0x3C) | |
| Momentary push button | For break mode |
| Active buzzer (optional) | 3.3 V type. A 5 V active buzzer is quieter but usually still works. |

## Wiring

| From | ESP32 pin | Why this pin |
|---|---|---|
| RC522 SDA (SS) | GPIO 5 | Default VSPI chip-select |
| RC522 SCK | GPIO 18 | VSPI clock |
| RC522 MOSI | GPIO 23 | VSPI |
| RC522 MISO | GPIO 19 | VSPI |
| RC522 RST | GPIO 27 | Ordinary GPIO |
| RC522 IRQ | not connected | The firmware polls instead |
| RC522 3.3V / GND | 3V3 / GND | |
| OLED SDA + DS3231 SDA | GPIO 21 | Shared I2C bus (0x3C and 0x68 don't clash) |
| OLED SCL + DS3231 SCL | GPIO 22 | Shared I2C bus |
| OLED VCC + DS3231 VCC | 3V3 | Both boards already have I2C pull-ups |
| Button | GPIO 32 → button → GND | Uses the internal pull-up, so no resistor needed |
| Buzzer + | GPIO 25 (set `PIN_BUZZER -1` if unused) | |

```
            ┌──────────── ESP32 ────────────┐
 RC522 ─SPI─┤ 5 SS  18 SCK  23 MOSI  19 MISO│
       RST ─┤ 27                            │
            │                     21 SDA ───┼─┬─ OLED SDA
            │                     22 SCL ───┼─┼┬ OLED SCL
            │                               │ └┼─ DS3231 SDA
  button ───┤ 32 (to GND)                   │  └─ DS3231 SCL
  buzzer ───┤ 25                       3V3 ─┼── all VCC (RC522 too!)
            └───────────────────────────────┘
```

**Pins to keep free:**
- GPIO 6–11 are wired to the onboard flash. Never use them.
- GPIO 0, 2, 12 and 15 are boot strapping pins. GPIO 12 is the worst: if it's HIGH at boot, the flash voltage is set wrong and the board won't start.
- GPIO 34–39 can only be inputs and have no internal pull-ups. They're fine for analog sensors but awkward for buttons or keypads.
- ADC2 pins (0, 2, 4, 12–15, 25–27) can't do analog reads while Wi-Fi is on. Put analog sensors on ADC1 (GPIO 32–39).

**Pins for your future sensors:**
- **DHT22:** GPIO 33
- **Sound sensor (analog):** GPIO 34 or 35
- **4×4 keypad:** needs 8 pins, for example rows 13, 14, 16, 17 and columns 26, 4, 33, 15. Using 15 here is OK because the keypad doesn't pull it LOW at boot.

**DS3231 battery warning:** the common "ZS-042" DS3231 board tries to charge its coin cell. A normal CR2032 isn't rechargeable, so either use an LIR2032 or remove the charging resistor near the SCL pin (often marked 201).

## Firmware setup

1. Install VS Code and the PlatformIO extension, then open the `firmware/` folder.
2. Copy `src/config.example.h` to `src/config.h` and fill in your Wi-Fi details, your computer's IP and a token. Use 2.4 GHz Wi-Fi, because the ESP32 can't see 5 GHz networks.
3. Upload the firmware and open the Serial Monitor at 115200 baud.
4. Tap each tag. The OLED shows **Unknown tag** with its UID. Copy the UIDs into `KNOWN_TAGS`, give each one a name (it becomes the subject label), and upload again.

**How it behaves**

| Action | Result |
|---|---|
| Tap a tag while idle | Starts a session (shows **Clocked In**) |
| Tap the same tag again | Ends and saves the session (**Saved!** or **Offline - Queued**) |
| Tap a different known tag | Ends the current session and starts a new one under that tag's name |
| Press the button | Toggles between studying and break. Break time isn't counted as study time. |

**Safeguards**
- A session stops automatically after 4 h of study, or after a break longer than 45 min. Both limits can be changed in `config.h`.
- The session state is saved to flash, so after a power cut the session carries on (shows **Resumed**).

**Display**
- In idle mode the screen turns off after 60 s. While a session is running it dims instead.
- Every minute the whole layout shifts by one pixel to spread OLED wear.

**Time**
- The RTC stores UTC and is synced from NTP whenever Wi-Fi is up.
- The on-screen clock uses `TZ_OFFSET_SECONDS`, which is set to UTC+7 by default.

## Computer receiver

```bash
cd server
python study_server.py serve --token change-me-to-something-random
# dashboard:  http://localhost:5005/
python study_server.py summary --days 7
```

**Output files** (in `server/data/`)
- `sessions.csv`: one row per session, ready for Excel or Sheets
- `events.jsonl`: the raw event log

**Setup tips**
- **Fixed IP:** reserve your computer's IP in the router (DHCP reservation) so `SERVER_URL` keeps working.
- **Firewall:** allow inbound TCP 5005 on private networks. On Windows, accept the prompt that appears the first time you run the receiver.

**Running it in the background**
- **Windows:** in Task Scheduler, create a task that runs at log on: `pythonw.exe C:\path\study_server.py serve --token ...`
- **macOS:** use a LaunchAgent, or simply `nohup python3 study_server.py serve --token ... &`
- **Linux:** use a `systemd --user` service.

**Test without the hardware**

```bash
curl -X POST localhost:5005/events -H "X-Auth-Token: change-me-to-something-random" \
  -d '{"event_id":"test1","event_type":"session_end","session_id":"s","tag_name":"fob","timestamp":1764670000,"duration_seconds":1500,"break_seconds":0}'
```

### Event format (ESP32 → computer)

The ESP32 sends a JSON array of these to `POST /events`, with an `X-Auth-Token` header:

```json
{"event_id":"9f3c…","device_id":"desk-01","event_type":"session_end",
 "session_id":"a71b…","tag_uid":"A1B2C3D4","tag_name":"fob",
 "timestamp":1764675000,"time_valid":true,
 "duration_seconds":4800,"break_seconds":600}
```

**Field notes**
- `event_type` is one of `session_start`, `break_start`, `break_end` or `session_end`.
- `timestamp` is Unix time in UTC.
- `duration_seconds` is study time only, with breaks left out.
- `auto_stopped` is set when a safeguard ended the session.

**Retries:** the receiver de-duplicates on `event_id`, so resending a batch is always safe.

**Why HTTP and not MQTT:** HTTP doesn't need a broker. If you later want Home Assistant or several devices, switch `syncOnce()` to PubSubClient and run Mosquitto.
