# Bella ESP32: VS Code and PlatformIO quick start

Use this guide with the Bella repository. The firmware is an ESP-IDF project
managed by PlatformIO; it is not an Arduino IDE sketch. Open the
`firmware/bella_esp32` folder in VS Code and install the recommended PlatformIO
IDE extension when prompted. PlatformIO will install the pinned Espressif
platform and project dependencies on the first build.

## Build without flashing

From the repository root, run PowerShell:

```powershell
Set-ExecutionPolicy -Scope Process Bypass
.\scripts\build-firmware.ps1 -Profile diagnostic
```

This compiles the diagnostic profile only. It does not upload firmware. To
include the TFT and Touch 4 push-to-talk together, first identify the exact TFT
controller and resolution, then select the matching combined profile:

| Physical panel confirmed | Profile |
| --- | --- |
| ST7789 240x240 | `st7789-240x240-touch4-ptt-momentary` |
| ILI9341 240x320 | `ili9341-240x320-touch4-ptt-momentary` |
| ST7735 128x160 | `st7735-128x160-touch4-ptt-momentary` |

Build the selected profile first by replacing `diagnostic` in the command. The
combined profile requires a **momentary** Touch 4 module; a latching/toggle
TTP223 is not supported by the press-and-release gesture. The firmware treats
a hold of about 900 ms as start-recording and release as stop-recording.

## Before any flash

Do not select a display based on appearance alone. Read the controller marking
or part number and confirm resolution, rotation, voltage, and wiring. Have the
hardware owner verify the complete occupied-GPIO list against the actual board.
Preserve the agreed assignments: Servo 1 GPIO13, Servo 2 GPIO12 (disabled and
disconnected), GPIO21 reserved, shared I2S BCLK GPIO26, and Touch 4 GPIO27 only
after physical rewiring. GPIO12 is a boot-strapping pin; verify the exact ESP32
module, flash voltage, external pulls, and reset state. Keep both servos and the
camera disconnected for the first bring-up. Stop if a board, display, pull-up,
or pin assignment remains uncertain.

Only after the owner reviews the board/pin audit and explicitly approves the
flash should the friend upload. Example for a confirmed ST7789 and COM5:

```powershell
.\scripts\flash-firmware.ps1 -Profile st7789-240x240-touch4-ptt-momentary -Port COM5 -Flash
```

The script builds first, checks that COM5 exists, and requires typing
`FLASH COM5`. This prompt does not replace the owner's approval or electrical
safety review.

## Provision and check

After an approved upload, provision Wi-Fi and the exact device WebSocket URL
over the local USB serial prompt:

```powershell
.\scripts\provision-device.ps1 -Port COM5
```

Enter credentials only in the hidden local prompts, never in source files,
chat, screenshots, or Git. The ESP connects to
`wss://pet-companion-ha0f.onrender.com/ws/device`; the browser uses a different
endpoint. The device needs no OpenRouter key.

Confirm `device_ready`, then check the display pixels and listen for speaker
output. A successful build or handshake does not prove that the microphone,
display, or speaker works. Start with one short voice turn only when the owner
authorizes the live provider test; it may consume API credits.
