# gt7ffb

**English** | [简体中文](README.zh-CN.md)

Better force feedback for Gran Turismo 7 on RyGT-based PS4 emulators (RyGT, TuberGT7).

In these emulators GT7 updates the wheel force only about 60 times a second, and the force arrives 40–90 ms after the wheel moves. The centre feels vague, a released wheel sways, and slides make it shake. gt7ffb takes over that force and sends it to the wheel 500 times a second:

- **Smooth:** the steps are gone.
- **Latency compensation:** learns how late the force is and adds the missing part. Firm centre, no sway.
- **Crash limiter:** a crash is a short knock, not a hit.
- **Slide calming:** removes the shaking in big slides, keeps the pull.
- **Road feel:** kerbs, grass, gravel, bumps, lock-ups and wheelspin, from GT7's telemetry.

No game or emulator file is changed. Press **B** in the gt7ffb window to switch to the original force feedback and compare.

> Unofficial. Not affiliated with Sony, Polyphony Digital, RyGT, TuberGT7 or any wheel maker. Use at your own risk.

## How it works

```mermaid
flowchart TB
    GAME["GT7 in the emulator"] -->|"force: 60 Hz, 40-90 ms late"| FFB["gt7ffb"]
    FFB -->|"force: 500 Hz"| WHEEL["Wheel"]
    WHEEL -.->|"wheel angle"| FFB
    GAME -.->|"telemetry"| FFB
```

`gt7ffb.exe` loads `gt7ffb.dll` into the running game. The DLL finds SDL's function table in the emulator's pad module (`libScePad.prx`) and hooks its force-feedback calls, with no fixed offsets. If it can't find them, it does nothing.

## Requirements

- Windows 10 or 11, 64-bit.
- **TuberGT7 1.2.3:** used daily (GT7 1.71, Simucube 3). **RyGT `rygt-2026-12-03`:** checked offline, not driven yet. For other builds, see [Building](#building).
- A wheel that already has force feedback in the emulator, sent through SDL. SDL is the default; TuberGT7's `RYGT_FFB_DINPUT=1` does not work.

## Install

1. Download the zip from [Releases](https://github.com/XIANG-z25/gt7ffb/releases/latest) and unpack it anywhere.
2. In the launcher's wheel settings, set force feedback 200 %, damping 0 and detail 0. Set rotation to the same angle as your wheel driver. Change them in the launcher, because it overwrites `ryty-wheel.ini`.
3. Close other programs that read GT7 telemetry (SimHub's GT7 plugin, dashboards).
4. Run `gt7ffb.exe`, then start the game.
5. First time only: drive 2–3 minutes and take a few corners, until the status shows `comp: on`. The result is saved.

Keys in the window: **B** original / rebuilt, **L** latency compensation on/off, **Q** close the window.

Settings are in [`gt7ffb.ini`](package/gt7ffb.ini). Every line has a comment, and saving the file applies the change. The zip also has a full manual (`Manual.txt`, `使用说明.txt`).

To uninstall, delete the folder.

## Wheel driver

Let the driver do as little as possible:

- **Overall weight:** max torque in the driver. Keep `gain = 1.0`.
- **Damping, inertia:** medium. They keep a released wheel calm.
- **Friction:** low.
- **Off:** smoothing or interpolation filters (such as Fanatec INT), road texture boost, centre spring, telemetry effects.

The author's Simucube 3: 12.8 Nm, 720°, detail 51, damping 15.3, inertia 4.7, friction 5.6, road texture 10, telemetry effects off.

## Tuning

| Feels | In `gt7ffb.ini` |
| --- | --- |
| Centre vague, sways | `latcomp` 2.0–2.2 |
| Centre dull or sticky | `latcomp` 1.6–1.7 |
| Centre too hard | `latcomp` 1.2–1.5 (0 = off) |
| Released wheel buzzes | `latcomp_hz` 12; more inertia in the driver |
| Shakes in slides | `chatter_cap` 0.08 |
| Slides feel dead | `chatter_cap` 0.25 |
| Crashes too hard | `impact_slew` 10 |
| Steppy | `smooth_hz` 45 |
| Dull, little road detail | `smooth_hz` 0 |
| Road effects too strong or weak | `road`, `kerb`, `slip` (0 = off) |

After changing wheels, delete `logs\latcomp_state.txt`.

## Troubleshooting

- **No force at all, even without gt7ffb:** the emulator doesn't know your wheel. Add this line to `CUSA24769.RyGT.ini` in the emulator folder, with your wheel's VID/PID from Device Manager:
  `env=1|SDL_JOYSTICK_WHEEL_DEVICES=0x16d0/0x0d66`
- **Status shows `in 0Hz`:** the emulator doesn't send its force through SDL. Remove `RYGT_FFB_DINPUT=1`.
- **"SDL force-feedback functions not found":** this emulator build isn't supported, and nothing is hooked. Open an issue with the output of `testhost.exe --scan`.
- **Injection error 5:** run `gt7ffb.exe` as administrator.
- **Antivirus warning:** the warning comes from loading the DLL into the game. You can build gt7ffb from this source instead.
- **Reporting a problem:** set `record = 1`, drive a lap, and attach `logs\gt7ffb.log` and `logs\rec-*.csv`. Check them for personal paths first.

## Building

Needs Visual Studio 2022 (or Build Tools) with the C++ x64 tools.

```bat
build.bat [output folder]
```

Test tools go to `build\`:

- `selftest.exe` runs unit tests.
- `testhost.exe` runs an end-to-end test without the game. Don't run it while the game runs.
- `testhost.exe --scan <libScePad.prx>` checks whether an emulator build is supported. It runs nothing from the file.
- `replay.exe <rec.csv>` replays a recorded drive.

`tools\make-release.ps1 -Version X` builds the release zip.

## License

[GPL-2.0-only](LICENSE), the same license as RyGT. Thanks to the RyGT team, TuberGT7, and the people who documented GT7's telemetry.
