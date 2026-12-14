# Bella text-to-speaker + TFT test (classic ESP32)

This isolated Arduino sketch keeps Bella's face and four touch expressions local,
checks Render `/health`, and accepts a typed prompt in Serial Monitor. It sends
the text to one Render endpoint backed by the configured OpenRouter GPT Audio
Mini model. That single model request streams reply text and 24 kHz mono PCM16;
the ESP32 draws the reply and writes the PCM to the MAX98357A speaker.

There is **no microphone capture or RX path**, no speech-to-text, no separate
chat-then-TTS request, and no servo, motor, distance-sensor, or camera code in
this sketch. Touch inputs only change the local face expression. Do not use an
Arduino Uno; this sketch targets the classic ESP32 Dev Module.

## Existing pins

The pin map is taken from the supplied friend sketch and the current connection
notes. No pins are reassigned here.

| Component | ESP32 GPIO / connection |
|---|---:|
| TFT CS / DC / RESET | 5 / 2 / 4 |
| TFT MOSI / SCK / MISO | 23 / 18 / 19 |
| Touch head / left / right / chest | 14 / 33 / 32 / 27 |
| MAX98357A BCLK / WS(LRCLK) / DIN | 26 / 25 / 22 |

The speaker uses I2S **transmit only** at 24 kHz, mono, signed 16-bit PCM. The
shared clocks are configured for the speaker output; the microphone data pin
GPIO34 is not initialized or read. Keep the amplifier's existing power and
ground wiring; do not connect a speaker directly to an ESP32 GPIO. GPIO27 must
only be used for Touch 4 after the already-documented physical rewiring. Servos
on GPIO13 and GPIO12 are never initialized by this sketch.

The screen controller is assumed to be ILI9341 from the supplied sketch; it has
not been confirmed from the physical panel marking. Touch inputs are configured
for active-high TTP223 outputs. Confirm these assumptions before upload.

## Render and OpenRouter setup

The API key stays on Render. The ESP32 never receives it. The sketch sends
`POST /api/device/{device_id}/text-audio` and the server streams newline-delimited
JSON events (`ready`, `text_delta`, base64 `audio`, then `complete`). Audio is
decoded and written to I2S as it arrives; it is not buffered as a whole file.

This uses the same per-device access policy as `/ws/device`:

- With Render `BELLA_DEVICE_AUTH_REQUIRED=true`, set `BELLA_DEVICE_ID` to an
  exact key in `BELLA_DEVICE_TOKENS` and put that device's token in local
  `secrets.h` only. Never commit or share that file.
- For a presentation-only tokenless device, Render may have
  `BELLA_DEVICE_AUTH_REQUIRED=false`. This makes the billable text-audio route
  publicly callable; no `BELLA_DEVICE_TOKENS` entry is needed. The device ID is
  only a public label. Requests are rate-limited per client IP, so all ESPs
  behind one Wi-Fi/NAT share the demo quota. Use this only for the presentation
  and restore authentication afterward.

The server still rate-limits requests and limits concurrent voice turns. Each
prompt entered in Serial Monitor makes **one potentially paid OpenRouter GPT
Audio Mini request**. The startup health check does not make a model request.
The sketch does not retry a model request. Fix configuration or connectivity
before entering another prompt if a turn fails.

## Build and run

Use Arduino IDE with the Espressif ESP32 core 3.3.13 (or the matching `arduino-cli`
core), Adafruit ILI9341, Adafruit GFX, and ArduinoJson. The I2S and base64
headers come with the ESP32 core. Copy `secrets.h.example` to `secrets.h`, then
fill in Wi-Fi and, only if authentication is enabled, the device token.

For Arduino CLI from this checkout (whose path contains spaces):

```powershell
subst Y: "D:\final year project\backend"
Set-Location Y:\firmware\arduino_display_test\BellaCloudDisplayTest
arduino-cli lib install "Adafruit ILI9341" "Adafruit GFX Library" ArduinoJson
Copy-Item .\secrets.h.example .\secrets.h  # only if secrets.h does not already exist
arduino-cli compile --fqbn esp32:esp32:esp32 .
```

In Arduino IDE, open `BellaCloudDisplayTest.ino` from this folder, select
**ESP32 Dev Module**, and compile. Do not use the older `BellaDisplayTest` folder.
Upload only after the controller, GPIO occupancy, and prior flash-ID issue have
been checked; this code change does not prove that flashing or physical playback
works.

Open Serial Monitor at **115200 baud** with **Newline** enabled. Wait for the
`Render /health` result, then enter a short phrase and press Enter. Bella should
show a thinking/speaking state, display the returned text, and play the streamed
reply through the MAX98357A. Touch pads continue to change the face locally.
Detailed network, HTTP, stream, and I2S errors are printed in Serial Monitor.

## What this verifies—and what it does not

Offline backend tests and a firmware compile can verify event formatting,
authentication policy, PCM chunk handling, and that the sketch builds. They do
not prove the physical display, actual speaker wiring, audible quality, or
end-to-end Render playback. No paid model request or hardware upload is part of
the offline code validation.
