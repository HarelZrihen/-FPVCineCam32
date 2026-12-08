# FPVCineCam32 v0.13.0

FPVCineCam32 is an ESP32-C3 / ESP32-S3 camera-control interface for FPV systems. It connects supported cameras over Bluetooth and integrates with Betaflight MSP for RC REC/STOP control and DJI/Betaflight OSD status.

**Requires Betaflight 2025.12 or later.**

## Tested cameras

- Blackmagic Pocket Cinema Camera 4K
- GoPro HERO12
- GoPro HERO13
- DJI Osmo Action 5 Pro

Other recent GoPro models using the same Open GoPro BLE protocol should be compatible but are not yet physically tested. Other Blackmagic cameras using the same Blackmagic Camera Control BLE protocol may also work but are currently unverified.

## Main functions

- REC/STOP from a Betaflight RC channel
- Camera status in DJI/Betaflight OSD
- ESP-hosted Web UI for camera setup and pairing
- Persistent camera pairing/reconnect
- Multiple saved GoPros with one active connection at a time
- Betaflight app over Wi-Fi through the FC's MSP UART

## Wiring

| Flight controller | ESP32-C3 SuperMini |
| --- | --- |
| FC TX | GPIO6 / ESP RX |
| FC RX | GPIO7 / ESP TX |
| GND | GND |

MSP baud: `115200`

### ESP32-S3

ESP32-S3 boards (DevKitC-1, S3 SuperMini/Zero and similar) are supported with the same wiring: GPIO6 is ESP RX and GPIO7 is ESP TX. Build and flash the `esp32s3` PlatformIO environment over the board's native USB port:

```
pio run -e esp32s3 -t upload
```

The browser installer currently ships the ESP32-C3 build only.

## Firmware installer

https://nicstz.github.io/-FPVCineCam32/

For normal firmware updates, flash without erasing unless a release note specifically says otherwise. This preserves saved settings and camera pairings.

The browser installer uses Web Serial. Chrome or Edge on Mac/PC is recommended. iPhone/iPad Safari cannot be used for Web Serial flashing. The ESP-hosted Web UI itself can be used from a phone after the firmware is installed.

## Betaflight

Enable MSP on the UART connected to the ESP32-C3, then configure the REC/STOP RC channel in the FPVCineCam32 Web UI.

GPIO6 RX and GPIO7 TX are fixed for the current ESP32-C3 SuperMini hardware profile.

## OSD

Enable Betaflight **Custom Message 1** and **Custom Message 2** in the OSD layout.

### GoPro

Custom Message 1 shows camera state:

- `CAM OFF`
- `CAM CONNECT`
- `CAM READY`
- `CAM REC`
- `CAM ERROR`

Custom Message 2 shows battery and remaining video time, for example:

`BAT 36% SD 2H:28`

Enable **Custom Message 3** to see the video mode read from the camera: resolution, frame rate and lens, for example `4K 60 LINEAR`. It refreshes every 5 seconds while the camera is not recording. If you typed a name for the active preset in the settings page, that name is shown instead.

### Blackmagic

Custom Message 1 shows camera state:

- `STBY`
- `REC`

Custom Message 2 shows remaining recording time for the active media, for example:

`MEDIA 1:23:45`

### DJI

Custom Message 1 shows camera state:

- `CAM OFF`
- `CAM CONNECT`
- `CAM READY`
- `CAM REC`

Custom Message 2 shows battery and remaining recording time, for example:

`BAT 36% SD 2H:28`

Custom Message 3 shows the video mode reported by the camera, for example `4K 60 RS+` (resolution, frame rate, stabilization), `4K SLOMO 4X`, `TIMELAPSE` or `PHOTO`. Action 4/5 Pro/6/360 report it in their status, and Osmo 360-only modes show the mode name the camera sends; the Osmo Nano reports resolution and frame rate. On the Action 2 this is experimental and may stay blank.

## GoPro notes

- Put the GoPro into pairing mode for first pairing.
- Multiple GoPros can be saved; one is connected at a time.
- The last active GoPro becomes the next reconnect target.
- Forget removes only that GoPro and its Bluetooth bond.
- If a GoPro has fully powered down and is no longer advertising over BLE, power it on normally before use. FPVCineCam32 will reconnect when the camera becomes available.
- Remote GoPro wake/power-on is not currently implemented.

## Blackmagic notes

- First pairing uses the 6-digit PIN shown by the camera.
- REC/STBY is based on camera feedback rather than only on the outgoing command.
- If no usable media is present, the OSD will not falsely show REC.
- Remaining record time follows the active media.

## DJI notes

- Wireless connection must be enabled on the camera.
- Approve the verification code on the camera.
- FPVCineCam32 will reconnect automatically after pairing. If it does not, restart FPVCineCam32.
- REC/STOP is controlled from the configured Betaflight RC channel.
- Battery level and remaining recording time are shown in the OSD where available.
- Forget camera removes only the saved DJI camera connection.

## DJI custom mode switch (Action 4 / 5 Pro / 6 / Osmo 360)

Switch between resolution/FPS setups from a radio switch, like the GoPro presets:

1. On the camera, save each setup as a Custom mode (C1–C5) and add those modes to the camera's quick-switch (QS) list.
2. In the Web UI **Preset switch** card, add a row per setup: type the custom mode number (1–5 for C1–C5, 0 for the General mode), pick the channel with AUTO and drag the range.

DJI has no command to load a custom mode directly, so FPVCineCam32 presses the camera's QS button over Bluetooth until the camera reports the chosen mode. Each step takes about 2.5 seconds. It only switches while not recording, REC cancels a switch in progress, and it stops after one loop if the mode is not in the QS list. A name typed for the row is shown on Custom Message 3. Experimental: not yet tested on DJI hardware.

## DJI Osmo Nano notes

- Select **DJI Osmo Nano** as the camera system. The Nano uses the same DUML protocol as the Action 2, not the DJI R SDK.
- REC/STOP, record state, battery and remaining SD time are read from the camera.
- Custom Message 3 shows the active video mode (resolution and frame rate), for example `4K 60`.
- The Nano records a corrupted low-FPS clip if recording starts while it is asleep. FPVCineCam32 holds REC until the camera is awake in photo or video mode; the OSD shows `CAM SLEEP` meanwhile.
- Not yet tested on Nano hardware with FPVCineCam32.

## Setup Wi-Fi

Setup Wi-Fi is temporary. If no client connects during the setup window, Wi-Fi shuts down while BLE camera control, MSP and OSD continue running. Wi-Fi returns after reboot.

Connect to the SoftAP named `FPVCineCam32-XXXX` (XXXX is unique per device) with password `fpvcinecam32`, then browse to `http://192.168.4.1`.

## Betaflight app over Wi-Fi

While setup Wi-Fi is on, the ESP32 bridges the FC's MSP UART to TCP port `5761`, so the Betaflight app can configure the FC without a USB cable.

1. Power up and join `FPVCineCam32-XXXX` within the setup window.
2. Connect the Betaflight app:
   - Desktop or Android app: Options → enable expert mode and "Enable manual connection mode", choose Manual Selection, enter `tcp://192.168.4.1:5761`.
   - iPhone/iPad app: choose Network, address `192.168.4.1`, port `5761`. Allow Local Network access when iOS asks. The iOS app needs Betaflight 2026.12 or newer.
   - The browser app at app.betaflight.com cannot connect: browsers cannot open raw TCP.

Notes:

- One client at a time. A new connection replaces the current one.
- While the app is connected, FPVCineCam32 pauses its own MSP traffic: RC switches, REC/STOP and OSD text stop updating until the app disconnects. Turning the REC switch off while connected does not stop recording.
- Configurator tabs and the CLI work. Firmware flashing does not (it needs USB).
- If you close the app while in the CLI without `exit`, the FC stays in CLI mode. Power-cycle the FC.

## Flash Betaflight from the phone (ESP32-S3 only)

The S3 build can flash Betaflight onto the FC over the FC's USB port, from a `.hex` picked on a phone. The C3 cannot: it has no USB host.

Wiring, in addition to the MSP UART:

| Flight controller USB | ESP32-S3 |
| --- | --- |
| D- | GPIO19 |
| D+ | GPIO20 |
| VBUS (5 V) | 5 V |
| GND | GND |

The S3 must supply 5 V on the FC's USB VBUS: most FCs only switch their USB on when they see it.

1. Download the Betaflight `.hex` for your board on the phone (Intel HEX only).
2. Join the setup Wi-Fi, open `http://192.168.4.1/fc` (or the "Flash FC firmware" link).
3. Pick the file and press Flash. Keep "Back up settings" ticked.

What happens: the ESP saves `diff all` from the FC CLI, sends `bl` to reboot it into the STM32 DFU bootloader, erases and writes only the sectors the hex uses, reads every block back to verify, restarts the FC and pastes the backup back with `save`. The backup can be downloaded from the same page.

Notes:

- Props off, and don't power off during flashing. If it fails, the FC stays in DFU mode: flash again from the page or from a PC.
- The first flash switches the S3's USB port from the serial console to USB host mode until the ESP reboots, so the serial log stops.
- Settings that the new firmware doesn't accept are listed in the result. Check them before flying.
- Written for STM32 ROM DFU bootloaders and not yet tested on hardware. Read-protected flash cannot be flashed.

## Current scope

FPVCineCam32 currently exposes the camera information most useful during FPV operation:

- Recording state
- Battery level where available
- Remaining recording time

Resolution, FPS, FOV, ISO, white balance and similar camera settings are not currently part of FPVCineCam32.
