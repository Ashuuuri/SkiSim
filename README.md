# SkiSim

A balance-board ski simulator for Cornell ECE 5730. A player stands on a rocking board; an IMU under the board measures its tilt, and a Raspberry Pi Pico W uses that angle to steer a skier in a VGA ski game with real-time synthesized sound.

## Hardware

Two Raspberry Pi Pico 2 W boards (an original Pico W also works; build with
`-DPICO_BOARD=pico_w`): one under the board with an MPU6050, one driving VGA.

## WiFi setup

By default the server Pico runs its own access point (`skisim`). That link
drops often, so we recommend an external hotspot (phone or travel router):

1. Copy `board/shared/wifi_local.example.h` to `board/shared/wifi_local.h`.
2. Fill in the hotspot name, password, and two free static IPs.
3. Rebuild and flash both `server` and `board`.

`wifi_local.h` is git-ignored, so the password stays on your machine.
