# GrihaSetu ESP32-S3 Voice Remote

Offline wake-word and fixed-command remote for GrihaSetu v2. Audio never leaves
the ESP32. The device has no relay channels and controls only devices in its
authenticated home.

Firmware architecture is ported from `esp32_master_aws`: a C-style module
layout (config / comms / provisioning / audio / intent / logic / led) driven by
the same state machine, with the master's proven bring-up semantics —
provision-state tracking, five-slot Wi-Fi sweep, NTP-before-TLS with a
fallback epoch, validateHome credential issuance, and a latching MQTT client.

## Hardware

| Signal | Pin |
| --- | --- |
| INMP441 WS | GPIO4 |
| INMP441 SCK | GPIO5 |
| INMP441 SD | GPIO6 |
| INMP441 L/R | GND for left channel |
| Touch OUT | GPIO1, active high |
| Factory reset | GPIO0, low for 5 seconds |
| Optional WS2812 data | GPIO48 |

Target: ESP32-S3 N4R8, 4 MB flash, 8 MB octal PSRAM.

## Source layout

| Path | Role |
| --- | --- |
| `src/config/` | `device_config.h` (pins, `voice_config_t`), NVS-backed `nvs_config` |
| `src/logic/state_machine.cpp` | BOOT → READ_CONFIG → PROVISION_AP → WIFI_CONNECTING → NTP_SYNC → VALIDATE → MQTT_CONNECTING → NORMAL_OPERATION / OFFLINE |
| `src/comms/validate_home.cpp` | validateHome client (v2 contract: `mqtt_password` + `mqtt_broker_host`, pinned GTS root) |
| `src/comms/mqtt_comm.cpp` | esp-mqtt AWS IoT client (custom authorizer, ALPN `mqtt`, port 443, retained LWT status) |
| `src/provisioning/provision_server.cpp` | captive-portal AP (`/status`, `/scan`, `/provision`, `/factory-reset`) |
| `src/audio/` | I2S mic task, WakeNet wrapper, esp-sr model registry |
| `src/intent/` | channel-level device registry (PSRAM) and command parser (MultiNet phrase generation + expansion) |
| `src/led/led_status.cpp` | WS2812 status patterns |

## Speech models and flash

- WakeNet `wn9_hilili_tts` (`Hi, Lily`): about 291 KB.
- English quantized MultiNet `mn5q8_en`: about 2.18 MB.
- Combined model files: about 2.47 MB.
- Factory-only layout: 1.5 MB app and 2.4375 MB `model` partition.
- OTA is unavailable on this 4 MB layout.
- MultiNet allows 400 phrases; firmware reserves ten entries and registers at
  most 390 generated phrases.

ESP-SR packages models into the `model` partition. Do not commit `.pio`,
`managed_components`, model binaries, or compiled firmware.

## Provisioning

The unprovisioned remote starts `GrihaSetu-Voice-XXXX` at `192.168.4.1` and
supports the existing NervOS endpoints: `GET /status`, `GET /scan`,
`POST /provision`, and `POST /factory-reset`.

`/status` returns `device_type=voice_remote`,
`hw_family=esp32s3_voice_remote`, voice capabilities, and `channels: []`.
Provisioning accepts `wifi_ssid` plus `wifi_ssid_2` through `wifi_ssid_5` and
their password fields. The state machine then connects, syncs time, and calls
validateHome, which registers the remote (zero channels) and issues the MQTT
credentials that the AWS IoT custom authorizer checks.

## Runtime

1. Connect to a saved Wi-Fi slot and synchronize time (fallback epoch if SNTP
   never answers — TLS chain validation needs a wall clock).
2. Connect to AWS IoT Core on TLS 443 with ALPN `mqtt`, the custom-authorizer
   username, and the provisioned MQTT password; publish retained `online`
   status with an LWT.
3. Request `registry.sync`; the gateway replies in 12-entry chunks which are
   accumulated into a PSRAM table, then compiled into exact MultiNet phrases.
4. WakeNet `Hi, Lily` or active-high GPIO1 enters the same four-second capture.
5. A recognized phrase becomes explicit `ON`/`OFF` batch sets (max 32).
6. The Voice Gateway validates the remote, home, devices, and channels before
   publishing relay commands.
7. Typed commands on the serial console run through the same parser and MQTT
   path (`sync` re-requests the registry).

Supported intents include individual channels, stable aliases such as
`turn on light zero zero one`, room-wide and type-wide commands, and
`turn off everything`. Generated phrases that collide with a different intent
are dropped so MultiNet never hears an ambiguous alias.

## MQTT contracts

```text
grihasetu/v1/{remoteId}/self/voice/request    (publish)
grihasetu/v1/{remoteId}/self/voice/response   (subscribe, QoS 1)
grihasetu/v1/{remoteId}/self/status           (publish, retained + LWT)
```

```json
{"v":1,"request_id":"rs00001234","ts":1234567890,"op":"registry.sync"}
```

```json
{"v":1,"request_id":"ci00005678","ts":1234567890,"op":"command.batch","commands":[{"device_id":"e001","channel":"ch0","state":"ON"}]}
```

The gateway emits canonical non-retained QoS 1 commands:

```json
{"v":1,"id":"uuid","ts":1234567890,"set":{"ch0":"ON"}}
```

`registry.sync` responses carry one entry per controllable channel
(`device_id`, `channel`, `name`, `label`, `room`, `floor`, `type`), chunked so
each message stays under the firmware receive buffer.

## Build and hardware test

```powershell
cd C:\Projects\GrihaSetu-v2\Voice-Integration
C:\Users\mohit\.platformio\penv\Scripts\pio.exe run
```

The build requires access to PlatformIO and Espressif registries. Check the app
and model image sizes against the partition table. Upload firmware and the
generated model image, verify `/status`, provision through NervOS, confirm the
voice registry row and DynamoDB role, then test GPIO1 and `Hi, Lily` with exact
phrases. Hold GPIO0 for five seconds to verify factory reset.

The build is an arduino+espidf hybrid: `FS`, `LittleFS`, and `WiFiClientSecure`
are force-built by `fix_arduino_components.py` and therefore ignored by the LDF
(`lib_ignore` in `platformio.ini`) so they do not link twice. `sdkconfig.defaults`
enables MBEDTLS PSK ciphersuites — without it `ssl_client.cpp` compiles to an
empty object and WiFiClientSecure fails to link.
