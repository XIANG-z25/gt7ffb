# gt7ffb: rebuilt force feedback for Gran Turismo 7 on RyGT

**English** | [简体中文](README.zh-CN.md)

On RyGT-based PS4 emulators, GT7 updates the wheel force only about 60 times a second, in visible steps, and the force arrives 40–90 ms after the wheel has moved. The centre feels vague, the wheel sways when you let go, and it shakes violently when the car slides.

gt7ffb loads into the running game, takes over the force that the emulator sends to the wheel, and outputs it again at 500 Hz:

1. **Reconstruction.** The game's force is interpolated and smoothed to 500 Hz, so the steps are gone.
2. **Latency compensation.** gt7ffb reads the real wheel angle and learns how late the game's force is and how stiff it is around centre. It then adds the part of the force that is still "in flight". The centre becomes firm and the wheel no longer sways when released.
3. **Impact limiter.** Crashes make the game's force jump by 50–70 % in one frame. gt7ffb turns that into a short, solid knock.
4. **Slide-chatter suppression.** When the front tyres are far past grip, GT7's force flips back and forth every frame. gt7ffb removes only that flipping. You still feel which way the car is pulling.
5. **Telemetry road feel.** From GT7's own telemetry, gt7ffb adds bump kicks (one front wheel hitting a bump), kerb and rough-surface vibration, and front lock-up or wheelspin vibration.

No game or emulator file is changed. When gt7ffb.exe is not running, you get the original force feedback. While it runs, press **B** to switch between rebuilt and original force feedback for comparison.

> Unofficial tool. It has no connection to Sony Interactive Entertainment, Polyphony Digital, the RyGT or TuberGT7 projects, or any wheel maker. Use at your own risk. The game is not included.

## Compatibility

| Emulator | libScePad.prx | Status |
| --- | --- | --- |
| [RyGT](https://github.com/RyGT-Team/RyGT) release `rygt-2026-12-03` (commit `d4f4a79`) | SDL 2.33.0, jump table found at RVA `0x197800` | Checked offline: all hook points found. Not driven in the game yet; reports are welcome. |
| TuberGT7 1.2.3 (built from RyGT commit `7dbe4e2`) | SDL 2.33.0, jump table found at RVA `0x19F8C0` | Used daily. Tested with GT7 1.71 and a Simucube 3. |

gt7ffb does not rely on fixed offsets. RyGT's pad module `libScePad.prx` links SDL2 with SDL's dynamic API: every SDL call goes through one table of function pointers, and SDL2 only ever appends to that table. So `SDL_HapticNewEffect` … `SDL_HapticDestroyEffect` are always slots 137–141, in every SDL2 build. At start-up gt7ffb finds the table in memory and checks that the pad code really calls those functions. Only then does it hook them (see [`src/padscan.h`](src/padscan.h)). If the check fails, gt7ffb shows *"libScePad.prx 里没找到 SDL 力反馈函数"* ("SDL force-feedback functions not found"). It then hooks nothing, and the game runs as usual.

To check whether another build is supported without starting it, run `testhost.exe --scan path\to\libScePad.prx` (see [Building](#building-from-source)). The file is mapped as non-executable data: nothing in it runs.

**Requirements**

- Windows 10 or 11, 64-bit.
- The wheel must already have force feedback in the emulator (direct drive, belt or gear). The emulator must send the force through SDL, which is the default. If it uses a different path, such as TuberGT7's DirectInput backend (`RYGT_FFB_DINPUT=1`), gt7ffb receives no force and changes nothing.
- For the road feel (layer 2): GT7 telemetry port 33740 must be free. Close SimHub's GT7 plugin, GT7 dashboards and similar tools.
- Tuned on a Simucube 3. Other wheels work the same way; see [Wheel driver settings](#wheel-driver-settings).
- Only Gran Turismo 7 is supported, not GT Sport.

## How it works

```mermaid
flowchart LR
    EXE["gt7ffb.exe<br/>injector and status window"]
    INI[("gt7ffb.ini")]
    WHEEL["Wheel base driver"]
    subgraph PROC["Game process (GT7.exe, RyGT-based emulator)"]
        direction LR
        GAME["GT7<br/>(emulated PS4 code)"]
        PAD["libScePad.prx<br/>emulator pad and wheel module"]
        TABLE["SDL2 dynamic-API jump table<br/>slots 137-141: Haptic New / Update / Run / Stop / Destroy"]
        SDL["SDL2 haptic<br/>(inside libScePad.prx)"]
        subgraph DLL["gt7ffb.dll (injected)"]
            direction TB
            HOOK["Hooks<br/>capture the game's constant force, about 60 Hz"]
            OUT["Output thread, 500 Hz, MMCSS priority<br/>layer 1: rebuild + latency compensation<br/>layer 2: telemetry effects"]
            TEL["Telemetry thread<br/>GT7 UDP 33739 to 33740, Salsa20"]
            JOY["Wheel angle<br/>WinMM joystick, axis found automatically"]
            WORK["Worker thread<br/>log, ini reload, recording, learned state"]
        end
    end
    GAME -->|"force"| PAD
    PAD -->|"SDL_HapticUpdateEffect"| TABLE
    TABLE -->|"swapped entries"| HOOK
    HOOK --> OUT
    TEL --> OUT
    JOY --> OUT
    OUT -->|"original SDL_HapticUpdateEffect"| SDL
    SDL -->|"USB HID"| WHEEL
    GAME -.->|"telemetry"| TEL
    OUT -.-> WORK
    INI --> WORK
    EXE -->|"CreateRemoteThread + LoadLibrary"| DLL
    EXE <-->|"shared memory: status and keys"| DLL
```

The emulator's pad code still creates and runs its constant-force effect as usual. gt7ffb's hooks note which effect it is and capture each new level the game asks for, without sending it. The output thread then sends its own level 500 times a second with the original `SDL_HapticUpdateEffect`. When you press **B**, the hooks pass the game's updates straight through again.

What happens to the force on every 2 ms tick (the names in the boxes are keys in `gt7ffb.ini`):

```mermaid
flowchart LR
    G["Game force<br/>60 Hz steps"] --> I["Interpolate<br/>interp_frames"] --> S["Low-pass<br/>smooth_hz"] --> C["Slide-chatter<br/>suppression<br/>chatter_cap"] --> K["Impact limiter<br/>impact_slew"] --> P1(("+")) --> Q["Force curve<br/>gamma, min_force, gain"] --> P2(("+")) --> X["Soft clip<br/>softclip"] --> W["To the wheel<br/>500 Hz"]
    A["Wheel angle"] --> L["Latency compensation<br/>latcomp x learned stiffness<br/>x learned lag x wheel speed"] --> P1
    T["GT7 telemetry"] --> R["Bumps, kerbs,<br/>lock-up and wheelspin<br/>road, kerb, slip"] --> P2
```

## Install and use

1. Download the zip from [Releases](https://github.com/XIANG-z25/gt7ffb/releases/latest) and unpack it anywhere, for example to `<emulator>\gt7ffb\`.
2. In the launcher's **wheel settings**, set force feedback strength 200 %, damping 0, detail 0, and steering rotation equal to the angle set in your wheel driver (for example 720° in both).
   - Change these in the launcher UI. If you edit `ryty-wheel.ini` directly, the launcher overwrites it the next time the game starts.
   - Why: the emulator computes damping and detail at the game's frame rate, so they arrive late and mixed into the force. That makes the wheel feel sticky and sway. Turn them off and let the wheel driver do the damping in real time.
3. Close other programs that use GT7 telemetry (port 33740).
4. Start `gt7ffb.exe`, then start the game from the launcher. Starting gt7ffb.exe while the game is already running also works.
5. The window shows "已注入" (injected), and the status line starts updating once you are on track.
6. First run only: drive 2–3 minutes on a track with a long straight and take a few corners. Wait until the status changes from "识别方向盘中" (finding the wheel) and "学习中" (learning) to "补偿:开" (compensation on). The learned values are saved, so later sessions start compensated.

The status window and the log are in Chinese. The parts you need:

| Status text | Meaning |
| --- | --- |
| `输入 xxHz` | Rate of force updates from the game. 20–130 while driving is normal. |
| `输出 xxxHz` | Rate gt7ffb sends to the wheel, about 500. |
| `力 a→b` | Game force → output force, in % of full scale. |
| `限幅` | Share of time above full scale. If it stays above 2 %, lower the torque in the wheel driver. |
| `遥测 B 60Hz` / `无数据` | Telemetry received / none (port busy, or not on track yet). |
| `补偿:识别方向盘中` | Finding which axis is the wheel. Drive and turn a few corners. |
| `补偿:学习中` | Learning the latency. The first time takes 1–2 minutes of driving. |
| `补偿:开 延迟xxms` | Compensation active. xx is the learned latency (40–90 ms is normal). |

Keys in the gt7ffb window: **B** rebuilt/original, **L** latency compensation on/off, **R** reload `gt7ffb.ini` (saving the file also reloads it), **Q** close the window. The plugin keeps working in the game until the game exits.

To remove gt7ffb, close the game and delete the folder.

## Wheel driver settings

gt7ffb already shapes the force, so the driver should process it as little as possible and keep the real-time damping.

- **Max torque or overall strength:** set the overall weight here. Keep `gain = 1.0` in `gt7ffb.ini`.
- **Damping:** medium. Don't turn it off; it is what keeps a released wheel calm.
- **Inertia:** medium, not too low. Too low makes a released wheel buzz at 10–20 Hz.
- **Friction:** low to medium.
- **Smoothing, reconstruction or interpolation filters** (for example Fanatec INT): off or minimum. They add latency on top of gt7ffb's smoothing.
- **Detail, responsiveness or FFB aggressiveness:** medium.
- **Road texture boost, static force reduction, centre spring:** off or very low.
- **Driver telemetry effects** (RPM, gear shift, ABS and so on): off. The emulator gives the driver no data for them.

The author's Simucube 3 (Simucube Tuner): max torque 12.8 Nm, rotation 720°, detail strength 51, damping 15.3, inertia 4.7, friction 5.6, road texture boost 10, static force reduction 0, all telemetry effects off.

## Configuration

`gt7ffb.ini` sits next to `gt7ffb.dll`. To use a different file, set the environment variable `GT7FFB_CONFIG` to its full path. Saved changes take effect within a second; the telemetry ports and hosts need a game restart. The comments in the file are in Chinese. All forces are fractions of full scale, which is the max torque set in the wheel driver.

| Key | Default | What it does |
| --- | --- | --- |
| `gain` | 1.0 | Overall gain. 1.0 = same as without gt7ffb. |
| `interp_frames` | 1.0 | Interpolation delay in game frames (~16.7 ms each). Higher is smoother, lower is more direct. 0.5–1.5. |
| `smooth_hz` | 45 | Low-pass after interpolation, Hz. 0 = off. 30–60. |
| `gamma` | 0.85 | Force curve. Below 1 strengthens small forces, so the centre is clearer. 0.75–1.0. |
| `min_force` | 0 | Minimum force for gear or belt wheels (0.03–0.08). Keep 0 on direct drive. |
| `softclip` | 0.85 | Forces above this fraction are compressed smoothly instead of clipping hard. |
| `impact_slew` | 15 | Max rate of change of the game's force (full scale per second). Limits crashes only. 0 = off. |
| `chatter_cap` | 0.15 | Slide-chatter suppression. Back-and-forth jumps are reduced to about this size. 0 = off. |
| `chatter_hz` | 8 | Smoothing of the force left during suppression, Hz. 6–10. |
| `slew` | 0 | Rate limit on the total output, effects included. Normally 0; use `impact_slew` instead. |
| `out_hz` | 500 | Output rate to the wheel, Hz. |
| `latcomp` | 1.8 | Latency compensation strength. 0 = off. Centre still vague or swaying: 2.0–2.2. Centre dull or sticky: 1.6–1.7. |
| `latcomp_hz` | 15 | Smoothing of the wheel speed, Hz. Lower it (12) if a released wheel buzzes. |
| `shiver_damp` | 0 | Extra damping against a 7–9 Hz shiver. Leave at 0 unless you have one; try 0.02. |
| `latcomp_max` | 0.12 | Soft cap of the added force. Lower it (0.08–0.10) if quick corrections feel jerky. |
| `latency_ms` | 0 | 0 = measure automatically. Otherwise a fixed latency in ms. |
| `wheel_vid`, `wheel_pid` | 0 | 0 = find the wheel automatically: every axis of every joystick is compared with GT7's steering angle. Set them (hex, such as `0x16D0`) only if auto-detection never finishes. |
| `wheel_axis` | 0 | Manual mode: 0=X 1=Y 2=Z 3=R 4=U 5=V. |
| `wheel_range_deg` | 900 | Manual mode: total rotation, same as in the driver. |
| `wheel_invert` | 0 | Manual mode: 1 if compensation makes the centre worse (wrong direction). |
| `telemetry` | 1 | Layer 2 on or off. |
| `hosts` | auto | Where to send the telemetry heartbeat. `auto` = every local address, or a list such as `127.0.0.1,192.168.1.10`. |
| `listen_port`, `game_port` | 33740, 33739 | GT7 telemetry ports. |
| `heartbeat` | B | Telemetry packet type: `A`, `B` or `~`. gt7ffb tries the others if none arrive. |
| `road` | 0.12 | Bump kick size. Negative if it kicks the wrong way. |
| `kerb`, `kerb_ref` | 0.05, 0.30 | Kerb and rough-surface vibration size, and the suspension speed (m/s) that counts as full. |
| `slip`, `slip_start`, `slip_full`, `slip_hz` | 0.04, 0.08, 0.30, 30 | Lock-up and wheelspin vibration: size, start and full slip ratio, frequency. |
| `vib_min_hz`, `vib_max_hz` | 20, 50 | Road vibration frequency range, following speed. |
| `record` | 0 | 1 = write each drive to `logs\rec-*.csv` (100 rows/s, about 50 MB per hour). |

**Quick fixes**

| Symptom | Change |
| --- | --- |
| Too light or too heavy | Max torque in the wheel driver |
| Centre vague, slow left-right sway | `latcomp` 2.0–2.2 |
| Centre dull, sticky, blurry | `latcomp` 1.6–1.7; less damping, more detail in the driver |
| Centre too hard, self-centring too strong | `latcomp` 1.2–1.5, or 0 |
| Released wheel buzzes | `latcomp_hz` 12; more inertia and damping in the driver |
| Jerks on quick corrections | `latcomp_max` 0.08–0.10 |
| Wheel shakes in slides | `chatter_cap` 0.08 |
| Slides feel dead | `chatter_cap` 0.25 (0 = original) |
| Crashes hit too hard | `impact_slew` 10 (0 = original) |
| Steppy | `interp_frames` 1.5 or `smooth_hz` 30 |
| Too dull | `interp_frames` 0.5 or `smooth_hz` 60 |

Learned values are kept in `logs\latcomp_state.txt`. Delete it after changing wheels and drive 2–3 minutes to learn again.

## Troubleshooting

- **The wheel turns but has no force at all, even without gt7ffb.** The emulator enables force feedback only for wheels it recognises. With the launcher and game closed, add a line like this at the end of the game's `CUSA24769.RyGT.ini` in the emulator folder, with your wheel's VID/PID (Device Manager → device properties → Hardware Ids). The example is a Simucube 3 SC-Link Hub.

  ```ini
  env=1|SDL_JOYSTICK_WHEEL_DEVICES=0x16d0/0x0d66
  ```

- **`输入` stays at 0 Hz and the force feels original.** The emulator doesn't send its force through SDL (for example `RYGT_FFB_DINPUT=1` in TuberGT7). Remove that setting.
- **"libScePad.prx 里没找到 SDL 力反馈函数".** This emulator build's pad module is not like RyGT's. Nothing is hooked. Please open an issue with the emulator name and version, and the output of `testhost.exe --scan`.
- **"遥测端口被占用" (telemetry port busy).** Another program holds port 33740. gt7ffb retries every 10 s.
- **Injection fails with error 5.** The game runs as administrator, so run gt7ffb.exe as administrator too.
- **Antivirus warning.** gt7ffb loads its DLL into the game with a remote thread, which antivirus programs often block. Build it yourself from this source if you prefer.
- **Force direction reversed.** Switch force feedback inversion in the launcher's wheel settings (`FfbInvert` in `ryty-wheel.ini`).
- **Reporting a problem.** Set `record = 1`, drive a lap, and attach `logs\gt7ffb.log` and the `rec-*.csv` to an issue. Say which corner and what felt wrong. The log contains file paths from your PC, so check it before posting.

## Building from source

Requirements: Visual Studio 2022 (or Build Tools) with the C++ x64 tools. No other dependencies.

```bat
build.bat                 :: gt7ffb.dll and gt7ffb.exe next to build.bat, test tools in build\
build.bat D:\path\gt7ffb  :: gt7ffb.dll and gt7ffb.exe into another folder
```

Test tools, written to `build\`:

| Tool | What it does |
| --- | --- |
| `selftest.exe` | Unit tests with synthetic data: wheel auto-detection, slide-chatter filter, latency estimator. |
| `testhost.exe --scan <libScePad.prx>` | Looks for the SDL haptic functions in a pad module and prints them. Nothing in the file runs. |
| `testhost.exe [--prx <libScePad.prx>] [--seconds N]` | Offline end-to-end test without the game. It maps the real pad module and puts fake SDL functions into its jump table. Then it loads `..\gt7ffb.dll`, plays the emulator's 60 Hz force and a fake GT7 telemetry server, and checks rate, effects and timing. Don't run it while the game is running: it uses the same telemetry port. |
| `replay.exe <rec.csv>` | Replays a recorded drive through latency compensation and the impact limiter with several settings. |

`tools\make-release.ps1 -Version 1.3` builds and packs the release zip with the files from `package\`, the source and `SHA256SUMS.txt`.

## Project layout

| Path | Contents |
| --- | --- |
| [`src/gt7ffb_exe.cpp`](src/gt7ffb_exe.cpp) | `gt7ffb.exe`: waits for the game, injects the DLL, shows the status, handles keys. |
| [`src/gt7ffb_dll.cpp`](src/gt7ffb_dll.cpp) | `gt7ffb.dll`: hooks, output thread (both layers), telemetry thread, worker thread, config. |
| [`src/padscan.h`](src/padscan.h) | Finds the SDL2 dynamic-API jump table and the haptic slots in `libScePad.prx`. |
| [`src/common.h`](src/common.h) | Shared-memory status layout (exe ↔ dll) and the SDL haptic ABI. |
| [`src/dsp.h`](src/dsp.h) | Interpolating sample ring, filters, soft clip. |
| [`src/latcomp.h`](src/latcomp.h) | Latency and stiffness estimator, wheel-speed filter, game-force gate, impact limiter, slide-chatter filter. |
| [`src/wheeldetect.h`](src/wheeldetect.h) | Finds the steering axis by correlating every joystick axis with GT7's steering angle. |
| [`src/gt7tel.h`](src/gt7tel.h), [`src/salsa20.h`](src/salsa20.h) | GT7 "Simulator Interface" telemetry packet and its Salsa20 decryption. |
| [`src/selftest.cpp`](src/selftest.cpp), [`src/testhost.cpp`](src/testhost.cpp), [`src/replay.cpp`](src/replay.cpp) | Test tools (see above). |
| [`package/`](package/) | Files shipped next to the exe: default `gt7ffb.ini` and the Chinese manual `使用说明.txt`. |
| [`tools/make-release.ps1`](tools/make-release.ps1) | Builds the release zip. |

## License

[GPL-2.0-only](LICENSE), the same license as RyGT.

## Acknowledgements

- The [RyGT](https://github.com/RyGT-Team/RyGT) team and the projects it builds on, for making GT7 drivable on PC with a real wheel.
- TuberGT7, the RyGT-based package this tool was developed on.
- The sim-racing community members who documented GT7's telemetry format.
