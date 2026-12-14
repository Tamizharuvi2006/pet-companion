# Bella Render demo — friend hardware handoff

This is the guide to give your hardware helper together with the repository. It
connects the ESP32 hardware to the same Bella service that hosts the browser
demo. The browser and ESP32 use separate WebSocket paths on that one service.

## Links and source

- Browser demo: <https://pet-companion-ha0f.onrender.com/>
- Service health: <https://pet-companion-ha0f.onrender.com/health>
- Hardware Doctor: <https://pet-companion-ha0f.onrender.com/doctor.html>
- Face Studio: <https://pet-companion-ha0f.onrender.com/face.html>
- Source repository: <https://github.com/Tamizharuvi2006/pet-companion>
- ESP32 device WebSocket: `wss://pet-companion-ha0f.onrender.com/ws/device`
- Browser chat WebSocket: `wss://pet-companion-ha0f.onrender.com/ws/chat`
- Arduino serial-text speaker test: `POST https://pet-companion-ha0f.onrender.com/api/device/{device_id}/text-audio`

The production ESP32 firmware uses `/ws/device`; `/ws/chat` is the browser audio
protocol and is not compatible with the firmware. The isolated Arduino IDE
display/speaker test instead posts typed Serial Monitor text to
`/api/device/{device_id}/text-audio`. It has no microphone path. The Render
service may take a while to wake before the page or device can connect.

## Endpoint map — which client uses what

The browser and ESP32 share one Render service and hostname, but they use
different protocols. **The ESP32 firmware uses `wss://pet-companion-ha0f.onrender.com/ws/device` for its whole voice/display connection.** It does not call
`/ws/chat`, `/talk`, `/stt`, or `/tts` for its microphone voice path. The
isolated Arduino test sketch uses `POST /api/device/{device_id}/text-audio` for
typed text and speaker output; it does not capture microphone audio.

| Endpoint | Caller / role | What it does / access | Needed for the ESP demo? |
| --- | --- | --- | --- |
| `GET /` and static assets | Browser | Bella chat page, JavaScript, styles, and images. The presentation UI is open in the current demo configuration. | No; optional browser client. |
| `GET /face.html` | Browser | Face Studio page; its API actions still require an allowed browser principal and a provisioned device ID. | No. |
| `GET /doctor.html` | Browser | Hardware Doctor page; it only reports token-mapped devices. | Optional; tokenless ESPs are not listed. |
| `GET /health` | Render, friend, or browser | Public basic service status (`200`/`ok`); it does not prove provider access or physical ESP audio/display. | Yes, quick backend check. |
| `GET /metrics` | Operator/browser | Prometheus-style metrics; browser principal required. | No. |
| `GET /auth/session`, `POST /auth/login`, `POST /auth/logout` | Browser | Browser session status and login/logout. This is not ESP device authentication. | No. |
| `GET /client-config` | Browser UI | Safe browser feature/configuration values. | No. |
| `POST /chat` | Browser/API client | Text request → text reply. | No; not the ESP streaming protocol. |
| `POST /stt` | Browser/API client | Uploaded audio → transcript. | No. |
| `POST /tts` | Browser/API client | Text → generated audio reference. The browser then fetches `/audio/{file}`. | No. |
| `POST /talk` | Browser/API client | Uploaded audio → transcript, reply, and generated audio reference. | No. |
| `POST /api/device/{device_id}/text-audio` | Isolated Arduino display/speaker test | Typed text → one GPT Audio Mini turn; streams text deltas and base64 PCM16 chunks as NDJSON. No mic/STT or second TTS call. Honors `BELLA_DEVICE_AUTH_REQUIRED`; a token is required unless the temporary demo setting is explicitly false. | **Yes, for Serial Monitor text-to-speaker testing only.** |
| `GET /audio/{file}` | Browser/API client | Retrieves generated audio; browser principal required. | No; ESP receives PCM frames on `/ws/device`. |
| `WS /ws/chat` | Browser UI | Browser-specific WebSocket for browser microphone and streamed reply/audio events; validates browser origin/session policy. | **No. Never configure this for the ESP.** |
| `WSS /ws/device` | Production ESP32 firmware | Device protocol v1: hello, mic PCM upload, streamed transcript/reply events, speaker PCM, heartbeats, touch/sensor reports, and display/playback acknowledgements. | **Yes for the full microphone voice firmware; the isolated Serial Monitor test does not use it.** |
| `GET /api/face/devices`, `GET /api/face/devices/doctor` | Face Studio / Doctor browser UI | Lists permitted device IDs and creates read-only diagnostics. Browser principal required; only IDs in `BELLA_DEVICE_TOKENS` are shown. | No. |
| `POST /api/face/{device_id}/expression` | Face Studio browser UI | Queues an expression command, delivered when the ESP next heartbeats. Browser principal and token-mapped device ID required. | No; normal face animation runs locally. |
| `POST /api/face/{device_id}/camera/capture` | Face Studio browser UI | Requests one JPEG from the server-configured camera. Browser principal, allowed device ID, and camera configuration required. | No; optional and not part of voice/display bring-up. |
| `GET /api/device/{device_id}/status`, `GET /api/device/{device_id}/config` | Device/operator tool | Read-only connection snapshot and protocol/audio configuration. Always requires that device's Bearer token. | No; `/ws/device` sends limits in `device_ready`. |
| `POST /api/device/{device_id}/camera/capture` | Device/operator tool | Camera snapshot proxy; always requires Bearer token and configured camera transport. | No; optional. |
| `GET /docs`, `GET /redoc`, `GET /openapi.json` | Developer/browser | FastAPI API reference/schema; not used by firmware. | No. |

Browser/API routes are separate convenience and dashboard interfaces; they are
not required for the ESP mic → Bella → speaker path. In the current
presentation setup, `BELLA_DEVICE_AUTH_REQUIRED=false` relaxes the `/ws/device`
hello token check and allows the serial text-audio test to omit its Bearer
token. No `BELLA_DEVICE_TOKENS` entries are needed for those two hardware voice
paths. The device ID is still required as a public label, not a credential; use
a distinct ID for each ESP that should be online at the same time. Device
status/config and camera-management routes still require a Bearer token, and
Face Studio/Doctor only list token-mapped IDs. So a tokenless ESP can speak and
render its local face and captions, but it will not appear in those web
dashboards. The public
tokenless WebSocket and serial text-audio endpoint can be used by any internet
client, not just an ESP; the latter can incur OpenRouter charges. Turn device
authentication back on after the presentation.

The current presentation service is in development mode, so browser features
do not require the production login. In production mode, browser-protected REST
and WebSocket features require a valid browser session; this is separate from
the ESP's device-token check. `GET /health` stays public. The device/operator
HTTP status/config and camera routes under `/api/device/` require a Bearer
device token even while tokenless `/ws/device` is temporarily enabled. The new
text-audio endpoint follows `BELLA_DEVICE_AUTH_REQUIRED`; disabling it opens a
billable model route.

## What the ESP sends and receives

```text
Production microphone firmware:
ESP microphone ──PCM frames / WSS /ws/device──> Bella backend
Bella speaker PCM <──WSS /ws/device─────────── ESP I²S amplifier

Isolated Arduino serial test:
Serial Monitor text ──HTTPS POST /api/device/{id}/text-audio──> GPT Audio Mini
Bella text + PCM16 stream <──NDJSON─────────────────────────── Render
Local face/touch ──────────────────────────────────────────── TFT and speaker
```

For the ESP WebSocket, the direction of each message is:

| Direction | Message / frame | Purpose |
| --- | --- | --- |
| ESP → server | JSON `hello` | First message; protocol version, device ID, firmware/capabilities and token (blank only while temporary open mode is active). Must arrive within 5 seconds. |
| Server → ESP | JSON `device_ready` | Accepts the connection and gives device ID plus audio format/frame limits. Do not start audio until this arrives. |
| ESP → server | JSON `ping`, `sensor_event`, `face_report`, `face_ack`, `display_settings_ack`, `playback_*` | Heartbeat/status, physical face feedback, and acknowledgements. Send periodic `ping`; do not send secrets in diagnostics. |
| ESP → server | JSON `recording_start`, ordered microphone binary frames, JSON `recording_end` | One speech turn; mono PCM16LE at 16 kHz. Reuse the same `turn_id`; frame sequence starts at zero. |
| Server → ESP | JSON `transcript`, `reply_delta`, `turn_complete`, `error`, `pong` | Recognized user speech, Bella's incremental caption text, turn/error result, and heartbeat response. `transcript` is not Bella's caption. |
| Server → ESP | JSON `display_settings` / `face_command` | Optional caption preference or a queued expression command. `face_command` is only available to authenticated/token-mapped dashboard devices. |
| Server → ESP | JSON `tts_chunk_start`, ordered speaker binary frames, JSON `tts_chunk_end` or `tts_chunk_abort` | Streamed mono PCM16LE speaker audio. Route it to I²S; discard stale-turn frames and clear the queue on cancel/disconnect. |

The complete message fields and 12-byte binary header are specified in
[`BELLA_PHASE1_PROTOCOL.md`](BELLA_PHASE1_PROTOCOL.md). For a quick sanity
check, open `/health` in a browser first. The full microphone firmware uses
`WSS /ws/device`; the isolated serial test uses only the text-audio HTTPS route
and draws its face locally.

1. The ESP opens the secure WSS URL and immediately sends a protocol-v1
   `hello` with its `device_id` and capabilities. For this temporary demo it
   sends an empty token; the server returns `device_ready` if the service is
   in open-device mode.
2. When recording is started by a supported firmware control, it sends
   `recording_start`, then ordered binary
   PCM16LE frames, then `recording_end`. Audio is mono, 16 kHz; a normal frame
   carries 1,280 payload bytes (40 ms), plus the 12-byte protocol header.
3. The backend transcribes the captured speech and sends a `transcript` event.
   That is the user's recognized words; it is not Bella's reply caption.
4. As Bella generates a reply, the server sends `reply_delta` text pieces.
   The TFT firmware appends those to the caption overlay while speech plays.
   The face is rendered locally: idle, listening, thinking, speaking, offline,
   or error states animate on the panel without downloading an image.
5. The server marks each speaker-audio section with `tts_chunk_start` and
   `tts_chunk_end` (or `tts_chunk_abort`) and sends ordered binary PCM16LE
   speaker frames. The ESP queues them to I²S and reports
   `playback_started` / `playback_drained`; `turn_complete` means server
   generation ended, while the drain report is the device's playback status.
6. The ESP sends a `ping` heartbeat about every 10 seconds with state and
   sensor diagnostics. The server replies `pong`; the connection is considered
   idle after 45 seconds without a message.

When a voice turn is received from a device advertising `caption_overlay_v1`,
an English spoken request such as “captions off,” “face only,” or “captions on”
changes the caption preference. The ESP acknowledges with
`display_settings_ack` and persists it in NVS. The local animated face
continues when captions are off. Combined TFT and Touch 4 PTT build profiles
are now available for each supported panel, subject to the physical panel and
momentary touch module being confirmed. The exact JSON events and binary-frame layout are in
[`BELLA_PHASE1_PROTOCOL.md`](BELLA_PHASE1_PROTOCOL.md).

### Firmware profile choice — read before choosing a build

The diagnostic profile leaves both TFT and PTT disabled. TFT-only and Touch
4-only profiles remain available. New combined profiles enable both features:
`st7789-240x240-touch4-ptt-momentary`,
`ili9341-240x320-touch4-ptt-momentary`, and
`st7735-128x160-touch4-ptt-momentary`. Select one only after the actual TFT
controller and resolution are confirmed. Touch 4 must be a momentary
active-level pad: hold it for about 900 ms to start recording, then release it
to end the recording. A latching/toggle TTP223 board is not compatible.

## Before the friend starts — owner setup

The presentation browser is intentionally unauthenticated. Keep this demo
private to the presentation: anyone with the public link can use the site and
may consume the owner's OpenRouter credits. The owner does not need to add
`BELLA_ACCESS_PASSWORD` or `BELLA_SESSION_SECRET` for this demo.

For this short presentation, the owner has temporarily enabled tokenless ESP
connections on the live Render service. The health endpoint reports
`environment=development`, and a tokenless protocol-v1 `hello` was accepted
with a `device_ready` response. The ESP may therefore use an empty token for
this demo; do not ask the friend to change Render settings. This leaves the
public device voice endpoint open to any internet client, not only the friend,
and callers may consume the owner's OpenRouter credits. After the presentation,
the owner should set `BELLA_DEVICE_AUTH_REQUIRED=true`, redeploy, and provision
a unique token for any device that should remain connected.

Choose a valid device ID, for example `bella-demo-01`; it does not need a
server token-map entry while demo mode is enabled. The OpenRouter credential
stays on the server; the ESP32 does not need it. Never send the Wi-Fi password
or any server/provider credentials to GPT.

## What hardware this firmware expects

The main firmware targets a **classic ESP32 Dev Module (`esp32dev`)** with a
configured 4 MB flash partition. This does not prove that the friend's board
has that module or flash. First photograph and identify the exact board/module,
flash marking/capacity, USB port and every attached breakout. If the board is
an ESP32-S2/S3/C3, has unknown flash, or does not match the project target,
stop and ask the owner before building or flashing.

The source pin map is below. These are configured assignments, not evidence
that anyone has verified the physical wires. Power off and unplug the board
before wiring. Use printed `GPIOxx` labels, not assumed `Dxx` aliases.

| Part / signal | ESP32 GPIO | Connection notes |
| --- | ---: | --- |
| INMP441 SCK/BCLK | 26 | Shared I²S bit clock with the speaker amp. |
| INMP441 WS/LRCLK | 25 | Shared I²S frame clock with the speaker amp. |
| INMP441 SD/DOUT | 34 | Mic data into ESP32; GPIO34 is input-only. |
| INMP441 L/R | GND | Firmware expects the left I²S slot; do not leave floating. |
| MAX98357A BCLK | 26 | Same shared I²S clock. |
| MAX98357A LRC/LRCLK | 25 | Same shared I²S frame clock. |
| MAX98357A DIN | 22 | Speaker data from ESP32. |
| Speaker | Amp OUT+ and OUT− | Connect across the two amp outputs; neither output is ESP32 GND. |
| TFT CS / RESET / DC | 5 / 4 / 2 | Check strap-pin pulls on GPIO5 and GPIO2; inspect reset pulls on GPIO4. |
| TFT MOSI / SCLK / MISO | 23 / 18 / 19 | TFT labels SDA/SCL may mean SPI MOSI/SCLK; verify its datasheet. |
| Touch 1 / 2 / 3 / 4 signal | 32 / 33 / 14 / 27 | Touch 4 must be physically rewired to GPIO27 first. |
| VL53L0X SDA / SCL | 16 / 17 | Optional; connect only if this exact sensor is present and verified. |
| Servo 1 signal | 13 | Preserve assignment; leave disconnected and disabled for first bring-up. |
| Servo 2 signal | 12 | Preserve assignment; leave disconnected and disabled for first bring-up. |
| Existing connection | 21 | Reserved. Do not move, reuse, or reassign it. |

Use only supplies and logic levels approved for the exact breakout boards.
INMP441 and MAX98357A breakout boards can differ; do not infer their supply
requirements from the chip name alone. Use a common ground where required.
Never power a servo from the ESP32 3V3 pin, and do not connect a speaker
directly to an ESP32 GPIO. Do not power the board simultaneously from USB and
an external source unless the exact board documentation permits it.

### GPIO12 and all pin-conflict checks are mandatory

GPIO12/MTDI is a classic ESP32 boot-strapping pin that affects flash voltage
selection at reset. A pull-up from Servo 2 or another breakout can prevent a
3.3 V-flash board from booting. Keep Servo 2's signal wire disconnected and
both servo outputs disabled. Do not enable Servo 2 until the exact board and
flash are identified, external pull-ups/pull-downs are inspected, and its
reset-time level is confirmed by the owner. GPIO2 and GPIO5 are also classic
ESP32 strapping pins; check the display breakout's reset-time pulls. GPIO21
remains reserved exactly as wired.

Before flashing, the friend must send the owner:

- clear board/module and display front/back photos with part markings visible;
- the exact TFT controller and native resolution;
- a full list of every occupied GPIO and attached device;
- confirmation that Touch 4 was rewired to GPIO27;
- any conflict with the table above, especially GPIO12, GPIO21, GPIO2 or GPIO5.

Do not solve a conflict by moving a pin or editing firmware. Stop and report it
to the owner first. The optional ESP32-CAM is a separate board and is not part
of this display-and-voice bring-up. Do not connect a camera or servos for the
first test.

## Select the display profile only after identifying the panel

The default `diagnostic` firmware disables the TFT driver. It is useful to
check Wi-Fi, device authentication and audio, but it will **not** show the
animated face on the TFT. To render the face, the physical controller and
resolution must exactly match one supported profile:

| Identified TFT | TFT-only profile | Combined TFT + momentary Touch 4 PTT profile |
| --- | --- | --- |
| ST7789, 240×240 | `st7789-240x240` | `st7789-240x240-touch4-ptt-momentary` |
| ILI9341, 240×320 | `ili9341-240x320` | `ili9341-240x320-touch4-ptt-momentary` |
| ST7735, 128×160 | `st7735-128x160` | `st7735-128x160-touch4-ptt-momentary` |

If the marking/resolution is unknown or does not match exactly, do not guess
or flash a near-match. Send the photos and part number to the owner. Backlight
control is not assigned to a GPIO in the current firmware; follow the exact
display breakout documentation for VCC, GND, BL/LED and logic levels.

## Build, review, flash, and provision

The repo contains the firmware and helper scripts; a web link alone cannot
build or provision the board. On the friend's Windows PC:

1. Clone or download the source repository. Open `firmware/bella_esp32` in VS
   Code and install the recommended PlatformIO IDE extension, or install
   PlatformIO Core (`pio`). The project is ESP-IDF managed by PlatformIO, not
   an Arduino IDE sketch. See
   [`BELLA_VSCODE_PLATFORMIO_QUICKSTART.md`](BELLA_VSCODE_PLATFORMIO_QUICKSTART.md).
2. Open PowerShell in the repository root. Build the diagnostic profile first,
   with no upload:

   ```powershell
   Set-ExecutionPolicy -Scope Process Bypass
   .\scripts\build-firmware.ps1 -Profile diagnostic
   ```

3. To test face/captions and touch-started voice together, identify the exact
   TFT and momentary Touch 4 hardware, then build its matching combined profile
   from the section above. Building does not modify the board.
4. Send the owner the complete board/flash/pin audit above. **Wait for the
   owner's approval before flashing.** Do not flash if any conflict or unknown
   board/display detail remains.
5. After approval only, identify the correct COM port in Device Manager and
   run the matching profile. Example for a confirmed ST7789 and COM5:

   ```powershell
   .\scripts\flash-firmware.ps1 -Profile st7789-240x240-touch4-ptt-momentary -Port COM5 -Flash
   ```

   The script asks for the exact confirmation `FLASH COM5`. That prompt is a
   final safeguard, not a replacement for the owner's approval and pin audit.
6. After the approved firmware is flashed, provision Wi-Fi and device identity
   over USB. This is a local command; the Wi-Fi password and device-token
   prompt are hidden:

   ```powershell
   .\scripts\provision-device.ps1 -Port COM5
   ```

   Enter the Wi-Fi credentials, the Render device URL above, and a valid device
   ID. While the owner's temporary open-device mode is active, leave the token
   prompt blank. In authenticated mode, enter the exact device token supplied
   privately by the owner. Provisioning stores credentials in device NVS; this
   firmware does not enable flash encryption, so use a trusted device and do
   not share it with credentials still stored.

The friend must not edit GPIO mappings, enable servos/camera, commit/push code,
change Render settings, or put any credential in source files.

## Verify the connection and demo

1. Open the health link and confirm `200` before the device connects. A free
   Render service may sleep; allow it time to wake.
2. Boot the ESP32 and check the serial monitor at **115200 baud**. Confirm Wi-Fi
   connected, TLS/WSS connected, and the server accepted the device hello. Do
   not copy serial output that contains credentials (the firmware should not
   print them).
3. In authenticated mode, open `/doctor.html`, select the device ID, and
   inspect read-only checks for connection, microphone/speaker readiness and
   display status. With the presentation's tokenless mode, the device is not
   listed there; use the ESP serial status plus the physical screen/speaker
   checks instead. A heartbeat/build result is not proof that the TFT pixels
   or speaker sound work; look at the panel and listen to the speaker too.
4. Confirm the eyes animate locally. Test touch pads only after their physical
   GPIOs are checked. Captions default on and can be changed by voice with
   “captions off” / “face only” or “captions on” / “show captions.” The current
   TFT font is basic Latin; do not assume other scripts render correctly.
5. A voice turn uses the server's configured OpenRouter speech recognition
   and reply audio. It can consume API credits. Ask the owner before making the
   first live voice request; start with one short phrase. No provider key is
   needed on the ESP32.
6. Return the exact board/TFT part numbers, profile built/flashed, redacted
   serial logs, doctor results, whether the face visibly rendered, whether
   speech was audible/complete, and any reset/disconnect errors. Never include
   Wi-Fi passwords, device tokens, OpenRouter keys or unredacted provisioning
   payloads in GPT, screenshots, Git or this report.

## Copy/paste prompt for your GPT

Attach this handoff and the repository (or give GPT the source-repository
link), then paste:

> Help me bring up Bella's ESP32 display-and-voice hardware using the attached
> Render handoff and source. First ask me for photos/markings of the exact
> ESP32 board, flash and TFT, plus a full list of occupied GPIOs. Do not guess
> the display profile, change any pin, or enable servos/camera. Preserve Servo 1
> GPIO13, Servo 2 GPIO12 (disconnected and disabled), reserved GPIO21, shared
> I²S BCLK GPIO26, and Touch 4 GPIO27 after physical rewiring. Check classic
> ESP32 strap-pin safety, especially GPIO12, and stop on any unknown/conflict.
> Guide me through a build first; before any flash, require that I report the
> board/pin audit to Bella's owner and obtain the owner's approval. Use the
> Render `wss://pet-companion-ha0f.onrender.com/ws/device` endpoint. Never ask
> me to paste Wi-Fi credentials, device tokens, OpenRouter keys or other
> secrets into chat; tell me to enter them only into the local hidden USB
> provisioning prompts. Do not push code or change Render settings. Clearly
> distinguish firmware build success from actual screen pixels, audible
> speaker output and successful cloud voice acceptance.

## Source documents

- [`BELLA_FRIEND_PIN_CONNECTIONS.md`](BELLA_FRIEND_PIN_CONNECTIONS.md) —
  connector-level wiring, electrical cautions and the GPIO12 strap check.
- [`BELLA_FRIEND_HARDWARE_SETUP.md`](BELLA_FRIEND_HARDWARE_SETUP.md) —
  existing handoff and evidence requirements.
- [`BELLA_FINAL_HARDWARE_PROFILE_MATRIX.md`](BELLA_FINAL_HARDWARE_PROFILE_MATRIX.md) —
  exact firmware/display profiles and board target.
- [`BELLA_PHASE1_PROTOCOL.md`](BELLA_PHASE1_PROTOCOL.md) — device WebSocket
  and audio framing details.
