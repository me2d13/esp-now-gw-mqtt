# esp-now-gw-mqtt

PlatformIO project for an ESP32 (`upesy_wroom`). It connects MQTT to the ESP-NOW transmitter,
which talks to the garden gate relay. Current version: **0.5**.

## Background

This is one part of home automation project which can control relay(s) over
* esp-now message from paired device (remote control)
* esp-now message from mqtt<->esp-now bridge

## Included components
* __esp-now-gw-mqtt__ - mqtt<->esp-now bridge - wifi and mqtt part (this repo)
* esp-now-gw-transmitter - mqtt<->esp-now bridge - esp-now part
* esp-now-relay - controls relay to open gate or do another action
* esp-now-relay-remote - battery powered ESP32-C6 device to control relay e.g. from car
* esp-now-cml-keypad - battery powered keypad that sends CML commands through this bridge

## How it works

```
MQTT broker <--Wi-Fi--> this gateway <--serial--> transmitter <--ESP-NOW--> relay
```

The gateway only passes messages on. Each command is sent once and never repeated automatically,
because a duplicate push would reverse the gate.

| Topic | Direction | Content |
|---|---|---|
| `/esp-now/gw/send` | to gateway | JSON for the transmitter, at most 499 characters |
| `/esp-now/gw/receive` | from gateway | messages received from the relay |
| `/esp-now/gw/status` | from gateway | retained `online` / `offline` |
| `/cml/<number>` | from gateway | command typed on a CML keypad, empty message |
| `/devices/<keypad name>/status` | from gateway | retained, battery voltage and last command of a keypad |
| `/esp-now/gw/log`, `log` | from gateway | IP address after each MQTT connection |

| Web address | Purpose |
|---|---|
| `/` | dashboard |
| `GET /api/info` | name, version, IP, uptime |
| `GET /api/status` | transmitter heartbeat age, reset reason, signal, connection drops, free memory |
| `GET /api/log` | last 100 log entries |
| `GET /api/about` | chip and MQTT settings |
| `POST /api/send` | same JSON as `/esp-now/gw/send`; 400 = missing or too long, 503 = busy |

For about 3 minutes after power-on the transmitter stays in Wi-Fi mode and does not send commands to the relay.

## CML keypads

Messages with a `cml` field come from esp-now-cml-keypad. The gateway does not put them on `/esp-now/gw/receive`.
It checks the signature and the counter, publishes `/cml/<number>` and sends a signed answer back.
Each counter is run at most once, also after a restart, so a repeated or recorded message does nothing.
The rules are in `include/cmlProtocol.h`, the same file as in esp-now-cml-keypad. Its tests are in that repo.

`CML_SIGN_KEY` in `config.h` must be the same as in the keypad. Without it keypad commands are refused.
In the log search for `CML:`.

## Wiring and power

| Gateway pin | Transmitter pin |
|---|---|
| 14 (RX) | 17 (TX) |
| 27 (TX) | 16 (RX) |
| GND | GND |

* Give **each board its own USB supply** and do not connect their 5 V pins. Feeding the gateway through
  the transmitter's 5 V pin was unreliable: on 2026-12-29 it did not come online that way, although the
  board itself was fine.
* The red LED only shows that some voltage is present, not that it is high enough for Wi-Fi.
* USB uses its own pins, so the wires on 14 and 27 can stay connected while flashing.

## Configuration

Copy `include/config-sample.h` to `include/config.h` (not in git) and fill in Wi-Fi, MQTT and log server.
`WIFI_RETRY_DELAY_S` and `WIFI_MAX_RETRIES` from older versions are no longer used.
The IP address comes from a DHCP reservation on the router, it is not set in the firmware.

Logs go to an OpenTelemetry collector (`USE_OPENTELEMETRY_LOGGING`) or a simple JSON endpoint. They are
uploaded by a separate task, so a slow or dead log server does not delay commands. If uploads fail,
the last 100 entries are kept and sent later.

## Reliability

* **Recovery:** the gateway retries Wi-Fi and MQTT by itself, resets the radio, and finally reboots
  (Wi-Fi down 5 minutes, MQTT down 15 minutes; the limits double after each such reboot, up to 8x).
  The rules are in `include/recoveryPolicy.h`.
* **Watchdog:** the chip restarts if the main loop stops for 60 seconds.
* **Status topic:** `/esp-now/gw/status` is a retained `online` / `offline`. The broker sets `offline`
  when the gateway disappears.
* **Diagnostics:** the reset reason and any saved crash are logged at boot. `GET /api/status` shows
  the reset reason, signal strength, connection drops and free memory.
* **OTA safety:** new firmware is accepted only after it has connected to MQTT. If it never does,
  the next restart brings back the previous version.
* **Finding a crash:** decode the logged addresses with `xtensa-esp32-elf-addr2line -pfiaC -e firmware.elf <addresses>`,
  using the `firmware.elf` of exactly that build.
* **Tests:** `test/host/test_logic.cpp` runs on a PC, the command is at the top of the file.

## Flashing / Uploading

Two environments are defined in `platformio.ini`:
* `usb` — USB serial (default, port `COM6`)
* `ota` — Over-The-Air (device IP `192.168.40.50`)

Check the port in Device Manager before a USB upload. `COM6` may belong to another board; override it with
`--upload-port COMx`. After an OTA upload, look for `New firmware confirmed` in the log.

### Firmware

```bash
# Serial
pio run -t upload -e usb

# OTA
pio run -t upload -e ota
```

### Filesystem (LittleFS — web UI files in `data/`)

Upload the filesystem separately whenever you change files in the `data/` directory.
The `upload` target only flashes the firmware and does **not** touch the filesystem partition.

```bash
# Serial
pio run -t uploadfs -e usb

# OTA
pio run -t uploadfs -e ota
```

---

## Known issues / Gotchas

### Flash partition size — silent boot loop

**Symptom:** Device resets in a loop showing only ROM bootloader output
(`rst:0x3 (SW_RESET)`, `load:0x...`, `ets Jul 29 2019 12:21:46`) with no
application output at all — not even the first `Serial.begin()` print.

**Root cause:** The firmware binary was already **~1.249 MB** with the
default partition scheme, which only gives **1.25 MB** for the app partition
(~1,312 bytes of headroom). Adding ArduinoJson template instantiations
(`deserializeJson` / `serializeJson`) to a second translation unit creates
new template specialisations that push the binary over that limit. The
firmware still uploads successfully because `esptool` does not enforce the
partition boundary, but the device then crashes silently before
`setup()` runs.

**Fix applied:** `platformio.ini` now uses `board_build.partitions = min_spiffs.csv`,
which increases the app partition to **1.875 MB** (at the cost of the LittleFS
partition shrinking from ~1.5 MB to ~192 KB — still sufficient for the web UI
files in `data/`).

> [!WARNING]
> If you ever hit a silent boot loop after adding new libraries or heavy
> template code, check the firmware size first:
> ```
> pio run -v -e usb 2>&1 | findstr /i "bytes"
> ```
> Look for the `Compressed XXXXXX bytes` line in the esptool output. If it
> approaches the app partition size, you may need to switch to a larger
> partition scheme or reduce dependencies.

> [!IMPORTANT]
> After changing `board_build.partitions`, you must reflash **both**
> firmware and filesystem so the device uses the new partition offsets:
> ```bash
> pio run -t upload -e usb
> pio run -t uploadfs -e usb
> ```

---

## Example mqtt messages

Following is shell script with typical messages used for testing these components

```bash
# relay mac address, entered without colons
GW_MAC=102030405060

# mqtt host
HOST=192.168.1.1

# pairing magic - constant secret used for relay module pairing 
PAIR_MAGIC=12345

# harmless check: the relay answers "pong" on /esp-now/gw/receive
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"ping\":1}}"

# MOVES THE GATE: send relay push (press and release for 500ms)
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"channel\":1, \"push\":500}}"

# swicth relay module to OTA mode for 30s
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"otaMs\":30000}}"

# swicth relay module to pairing on relay 1 for 30s
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"pairMs\":30000, \"channel\":1}}"

# ask relay module to send list of paired clients
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"pairMagic\":$PAIR_MAGIC, \"action\": \"list\"}}"

# delete relay module pairing at index 0
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"pairMagic\":$PAIR_MAGIC, \"action\": \"unpair\", \"index\": 0}}"

# delete all relay module pairings 
mosquitto_pub -h $HOST -t "/esp-now/gw/send" -m "{\"to\":\"${GW_MAC}\",\"message\":{\"pairMagic\":$PAIR_MAGIC, \"action\": \"unpair\"}}"
```

