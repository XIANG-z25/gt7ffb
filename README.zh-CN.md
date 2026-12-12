# gt7ffb：RyGT 上的 GT7 力反馈重构

[English](README.md) | **简体中文**

在基于 RyGT 的 PS4 模拟器里，GT7 发给方向盘的力每秒只更新六十次左右，一级一级的“台阶”，而且比方向盘实际位置晚 40~90 毫秒。结果是中心发虚、松手左右晃、车一滑方向盘就狂抖。

gt7ffb 挂进运行中的游戏，接管模拟器发给方向盘的力，以每秒 500 次重新输出：

1. **重构**：把游戏的力插值、平滑到 500Hz，去掉台阶感。
2. **延迟补偿**：直接读方向盘的实际角度，自动学出游戏的力慢了多少、中心有多“硬”，把还在路上的那部分力提前补上。中心变扎实，松手不再来回晃。
3. **撞击限速**：撞车时游戏的力会一帧跳 50~70%，这里把它变成一个短而有力的冲击，不砸手。
4. **打滑抖动抑制**：前轮远超抓地极限时，GT7 的力会每帧来回乱跳。这里只压掉来回跳，车往哪边拉照样感觉得到。
5. **遥测路感**：读 GT7 自带的遥测，补上颠簸冲击（一侧前轮压包/坑）、路肩和粗糙路面震动、前轮抱死/空转震动。

不修改游戏和模拟器的任何文件。不开 gt7ffb.exe 就是原版；开着时按 **B** 可以随时在重构和原版之间切换对比。

> 非官方工具，与索尼、Polyphony Digital、RyGT 和 TuberGT7 项目以及任何方向盘厂商都没有关系，使用风险自负。不包含游戏。

## 兼容性

| 模拟器 | libScePad.prx | 状态 |
| --- | --- | --- |
| [RyGT](https://github.com/RyGT-Team/RyGT) 发行版 `rygt-2026-12-03`（提交 `d4f4a79`） | SDL 2.33.0，跳转表在 RVA `0x197800` | 离线检查通过，所有挂钩点都能找到。还没有实际开车验证，欢迎反馈。 |
| TuberGT7 1.2.3（基于 RyGT 提交 `7dbe4e2`） | SDL 2.33.0，跳转表在 RVA `0x19F8C0` | 作者日常使用，GT7 1.71 + Simucube 3 实测。 |

gt7ffb 不依赖固定偏移。RyGT 的手柄模块 `libScePad.prx` 以 SDL 动态 API 的方式链接 SDL2：每个 SDL 调用都经过同一张函数指针表，而 SDL2 只会往这张表的末尾追加。所以 `SDL_HapticNewEffect` … `SDL_HapticDestroyEffect` 在所有 SDL2 版本里都是第 137~141 项。gt7ffb 启动时在内存里找到这张表，并确认手柄代码确实调用了这几个函数，然后才挂钩（见 [`src/padscan.h`](src/padscan.h)）。检查不通过就提示“libScePad.prx 里没找到 SDL 力反馈函数”，什么都不挂，游戏照常运行。

想知道别的版本能不能用、又不想运行它，可以执行 `testhost.exe --scan 路径\libScePad.prx`（见[从源码编译](#从源码编译)）。文件按不可执行的数据映射进来，里面的代码一行都不会运行。

**需要**

- Windows 10 / 11 64 位。
- 方向盘在模拟器里本来就有力反馈（直驱、皮带、齿轮都可以），并且模拟器是通过 SDL 输出力的（默认就是）。如果走的是别的路径，比如 TuberGT7 的 DirectInput 力反馈（`RYGT_FFB_DINPUT=1`），gt7ffb 接不到力，也不会改变任何东西。
- 遥测路感（第二层）需要 GT7 遥测端口 33740 没被占用。关掉 SimHub 的 GT7 插件、GT7 仪表盘之类的软件。
- 作者用 Simucube 3 调校。其他品牌原理一样，见[方向盘驱动设置](#方向盘驱动设置)。
- 只支持 GT7，不支持 GT Sport。

## 工作原理

```mermaid
flowchart LR
    EXE["gt7ffb.exe<br/>注入程序和状态窗口"]
    INI[("gt7ffb.ini")]
    WHEEL["方向盘基座驱动"]
    subgraph PROC["游戏进程（GT7.exe，基于 RyGT 的模拟器）"]
        direction LR
        GAME["GT7<br/>（模拟运行的 PS4 代码）"]
        PAD["libScePad.prx<br/>模拟器的手柄/方向盘模块"]
        TABLE["SDL2 动态 API 跳转表<br/>第 137-141 项：Haptic New / Update / Run / Stop / Destroy"]
        SDL["SDL2 力反馈<br/>（在 libScePad.prx 里）"]
        subgraph DLL["gt7ffb.dll（注入）"]
            direction TB
            HOOK["钩子<br/>截获游戏的恒定力，约 60Hz"]
            OUT["输出线程 500Hz，MMCSS 实时优先级<br/>第一层：重构 + 延迟补偿<br/>第二层：遥测路感"]
            TEL["遥测线程<br/>GT7 UDP 33739 → 33740，Salsa20 解密"]
            JOY["方向盘角度<br/>WinMM 摇杆接口，自动识别轴"]
            WORK["后台线程<br/>日志、重新加载 ini、驾驶记录、保存学到的值"]
        end
    end
    GAME -->|"力"| PAD
    PAD -->|"SDL_HapticUpdateEffect"| TABLE
    TABLE -->|"替换过的表项"| HOOK
    HOOK --> OUT
    TEL --> OUT
    JOY --> OUT
    OUT -->|"原来的 SDL_HapticUpdateEffect"| SDL
    SDL -->|"USB HID"| WHEEL
    GAME -.->|"遥测"| TEL
    OUT -.-> WORK
    INI --> WORK
    EXE -->|"CreateRemoteThread + LoadLibrary"| DLL
    EXE <-->|"共享内存：状态和按键"| DLL
```

模拟器的手柄代码照常创建、运行它的恒定力效果。gt7ffb 的钩子记下是哪个效果，并截获游戏每次要设的新力度，但不发出去。然后输出线程用原来的 `SDL_HapticUpdateEffect` 每秒 500 次发送自己算的力。按 **B** 切回原版时，钩子把游戏的更新原样放行。

每 2ms 一拍，力经过的处理（框里的名字是 `gt7ffb.ini` 的参数）：

```mermaid
flowchart LR
    G["游戏的力<br/>60Hz 台阶"] --> I["插值<br/>interp_frames"] --> S["低通平滑<br/>smooth_hz"] --> C["打滑抖动抑制<br/>chatter_cap"] --> K["撞击限速<br/>impact_slew"] --> P1(("+")) --> Q["力曲线<br/>gamma、min_force、gain"] --> P2(("+")) --> X["软限幅<br/>softclip"] --> W["发给方向盘<br/>500Hz"]
    A["方向盘角度"] --> L["延迟补偿<br/>latcomp × 学到的刚度<br/>× 学到的延迟 × 方向盘转速"] --> P1
    T["GT7 遥测"] --> R["颠簸、路肩、<br/>抱死和空转<br/>road、kerb、slip"] --> P2
```

## 安装和使用

1. 从 [Releases](https://github.com/XIANG-z25/gt7ffb/releases/latest) 下载压缩包，解压到任意文件夹，比如 `<模拟器目录>\gt7ffb\`。
2. 在启动器的**方向盘设置**里改成：力反馈强度 200%，阻尼 0，细节 0，转向角度 = 方向盘驱动里设的角度（例如两边都是 720°）。
   - 一定要在启动器界面里改。直接改 `ryty-wheel.ini` 的话，下次开游戏会被界面上的值覆盖。
   - 原因：模拟器的阻尼和细节按游戏帧率计算，带着延迟混进力里，方向盘会发涩、来回晃。把它们关掉，阻尼交给方向盘驱动实时去做。
3. 关掉其他占用 GT7 遥测的软件（端口 33740）。
4. 先打开 `gt7ffb.exe`，再从启动器开游戏。游戏已经开着再打开 gt7ffb.exe 也可以。
5. 窗口显示“已注入”，上赛道后状态栏开始跳数字。
6. 只有第一次需要：找一条有长直道的赛道开两三分钟，转几个弯。等状态栏从“识别方向盘中”“学习中”变成“补偿:开”。学到的值会保存，以后一开就生效。

状态栏说明：

| 状态栏 | 含义 |
| --- | --- |
| `输入 xxHz` | 游戏发来的力的刷新率，开车时 20~130 都正常。 |
| `输出 xxxHz` | 发给方向盘的刷新率，约 500。 |
| `力 原→出` | 游戏原始的力 → 处理后的力（满量程百分比）。 |
| `限幅` | 超过满量程的时间比例。长期大于 2% 说明太重，在驱动里把最大扭矩调小。 |
| `遥测 B 60Hz` / `无数据` | 收到遥测 / 没收到（端口被占用，或者还没上赛道）。 |
| `补偿:识别方向盘中` | 正在找哪个轴是方向盘，开起来转几个弯。 |
| `补偿:学习中` | 正在学延迟，第一次大约开一两分钟。 |
| `补偿:开 延迟xxms` | 已生效，xx 是学到的延迟（40~90ms 都正常）。 |

按键（在 gt7ffb 窗口里按）：**B** 重构/原版，**L** 延迟补偿开/关，**R** 重新读取 `gt7ffb.ini`（其实保存就会自动生效），**Q** 关闭窗口（插件在游戏里继续工作，直到游戏关闭）。

卸载：关掉游戏，删掉整个文件夹。

更详细的中文说明在压缩包里的 [`使用说明.txt`](package/使用说明.txt)。

## 方向盘驱动设置

力已经由 gt7ffb 处理好了，驱动这边的原则是：少加工，保留实时的阻尼。

- **最大扭矩 / 总力度**：整体轻重在这里调。`gt7ffb.ini` 的 `gain` 保持 1.0。
- **阻尼**：中等，别关。松手不乱晃主要靠它。
- **惯性**：中等，别太低。太低时松手方向盘会以每秒 10~20 下的频率高频颤。
- **摩擦**：低到中。
- **平滑 / 重构滤波 / 插值滤波**（比如 Fanatec 的 INT）：关掉或最低。gt7ffb 已经平滑过，叠加只会多延迟。
- **细节 / 响应 / 力反馈激进度**：中等。
- **路面纹理增强、静态力削减、回中弹簧**：关或很低。
- **驱动自带的遥测效果**（转速、换挡、ABS 等）：关。模拟器没法给驱动提供这些数据。

作者的 Simucube 3（Simucube Tuner）：最大扭矩 12.8Nm，转向角度 720°，细节强度 51，阻尼 15.3，惯性 4.7，摩擦 5.6，路面纹理增强 10，静态力削减 0，遥测效果全部关闭。

## 配置

`gt7ffb.ini` 放在 `gt7ffb.dll` 旁边；想用别的文件，把环境变量 `GT7FFB_CONFIG` 设成它的完整路径。保存后 1 秒内生效，只有遥测端口和地址要重开游戏。文件里每个参数都有详细的中文注释。力的大小都以满量程（驱动里设的最大扭矩）为 1.0。

| 参数 | 默认 | 作用 |
| --- | --- | --- |
| `gain` | 1.0 | 总增益，1.0 = 和不用 gt7ffb 时一样大。 |
| `interp_frames` | 1.0 | 插值延迟（游戏帧，1 帧约 16.7ms）。越大越顺，越小越跟手。0.5~1.5。 |
| `smooth_hz` | 45 | 插值后的低通平滑（Hz），0 = 不平滑。30~60。 |
| `gamma` | 0.85 | 力曲线。小于 1 放大小力，中心更清楚。0.75~1.0。 |
| `min_force` | 0 | 最小力，克服齿轮/皮带盘的机械摩擦（0.03~0.08）。直驱保持 0。 |
| `softclip` | 0.85 | 软限幅起点，超过的部分平滑压缩，不硬顶死。 |
| `impact_slew` | 15 | 游戏的力每秒最多变化多少（满量程/秒），只管撞击。0 = 不限制。 |
| `chatter_cap` | 0.15 | 打滑抖动抑制，来回乱跳压到这个幅度左右。0 = 关。 |
| `chatter_hz` | 8 | 抑制时保留下来的力的平滑程度（Hz）。6~10。 |
| `slew` | 0 | 总输出（含路感）的变化速率上限。一般保持 0，用 `impact_slew`。 |
| `out_hz` | 500 | 发给方向盘的刷新率（Hz）。 |
| `latcomp` | 1.8 | 延迟补偿强度，0 = 关。中心还虚、慢慢左右摆 → 2.0~2.2；发闷、发黏 → 1.6~1.7。 |
| `latcomp_hz` | 15 | 方向盘转速的平滑（Hz）。松手高频颤就调到 12。 |
| `shiver_damp` | 0 | 针对每秒 7~9 下慢颤的额外阻尼。没有这个问题就保持 0，有的话试 0.02。 |
| `latcomp_max` | 0.12 | 补偿力的软上限。快速修方向有抽动 → 0.08~0.10。 |
| `latency_ms` | 0 | 0 = 自动测量；填数字就是手动指定的延迟（毫秒）。 |
| `wheel_vid`、`wheel_pid` | 0 | 0 = 自动识别：把每个手柄的每个轴和 GT7 的转向角对比。自动识别一直不成功才手动填（十六进制，比如 `0x16D0`）。 |
| `wheel_axis` | 0 | 手动模式：0=X 1=Y 2=Z 3=R 4=U 5=V。 |
| `wheel_range_deg` | 900 | 手动模式：总转向角度，和驱动里一致。 |
| `wheel_invert` | 0 | 手动模式：补偿方向反了（中心更虚更晃）就改成 1。 |
| `telemetry` | 1 | 第二层遥测路感 开/关。 |
| `hosts` | auto | 遥测心跳发到哪里。`auto` = 本机所有地址，也可以写成 `127.0.0.1,192.168.1.10`。 |
| `listen_port`、`game_port` | 33740、33739 | GT7 遥测端口。 |
| `heartbeat` | B | 遥测包类型 `A` / `B` / `~`，收不到会自动轮换。 |
| `road` | 0.12 | 颠簸冲击大小，方向反了就改成负数。 |
| `kerb`、`kerb_ref` | 0.05、0.30 | 路肩/粗糙路面震动幅度，以及多大的悬挂速度（m/s）算“满”。 |
| `slip`、`slip_start`、`slip_full`、`slip_hz` | 0.04、0.08、0.30、30 | 抱死/空转震动：幅度、开始和最强的滑移率、频率。 |
| `vib_min_hz`、`vib_max_hz` | 20、50 | 路面震动频率范围，随车速变化。 |
| `record` | 0 | 1 = 把每次驾驶记到 `logs\rec-*.csv`（每秒 100 行，一小时约 50MB）。 |

**症状速查**

| 症状 | 改什么 |
| --- | --- |
| 整体太轻/太重 | 驱动里的最大扭矩 |
| 中心发虚、慢慢左右摆 | `latcomp` 2.0~2.2 |
| 中心发闷、发黏、模糊 | `latcomp` 1.6~1.7；驱动里阻尼别太高、细节别太低 |
| 中心发硬、回正太猛 | `latcomp` 1.2~1.5，或者 0 |
| 松手高频颤 | `latcomp_hz` 12；驱动里惯性、阻尼加一点 |
| 快速修方向有抽动 | `latcomp_max` 0.08~0.10 |
| 打滑时方向盘狂抖 | `chatter_cap` 0.08 |
| 打滑时太“死” | `chatter_cap` 0.25（0 = 原版） |
| 撞车冲击太硬 | `impact_slew` 10（0 = 原版） |
| 有台阶感、不够顺 | `interp_frames` 1.5 或 `smooth_hz` 30 |
| 太钝、不跟手 | `interp_frames` 0.5 或 `smooth_hz` 60 |

学到的值保存在 `logs\latcomp_state.txt`。换了方向盘就删掉它，重新开两三分钟。

## 常见问题

- **方向盘只有角度没有力（不开 gt7ffb 也没有）。** 模拟器只给它认得的方向盘开力反馈。先关掉启动器和游戏，在模拟器目录的 `CUSA24769.RyGT.ini` 末尾加一行，VID/PID 换成你的方向盘的（设备管理器 → 设备属性 → 硬件 Id）。下面的例子是 Simucube 3 的 SC-Link Hub：

  ```ini
  env=1|SDL_JOYSTICK_WHEEL_DEVICES=0x16d0/0x0d66
  ```

- **`输入` 一直是 0Hz，手感和原版一样。** 模拟器没有通过 SDL 输出力（比如 TuberGT7 设了 `RYGT_FFB_DINPUT=1`），把它去掉。
- **提示“libScePad.prx 里没找到 SDL 力反馈函数”。** 这个模拟器版本的手柄模块和 RyGT 的不一样，什么都没挂。请提 issue，写上模拟器名字和版本，附上 `testhost.exe --scan` 的输出。
- **提示“遥测端口被占用”。** 有别的软件占着 33740 端口。gt7ffb 每 10 秒自动重试。
- **注入失败，错误 5。** 游戏是以管理员身份运行的，gt7ffb.exe 也要以管理员身份运行。
- **杀毒软件报毒。** gt7ffb 用远程线程把 DLL 加载进游戏，杀毒软件经常拦这种行为。不放心可以用这里的源码自己编译。
- **力的方向反了。** 在启动器的方向盘设置里切换力反馈反向（`ryty-wheel.ini` 的 `FfbInvert`）。
- **反馈问题。** 把 `record` 改成 1，开一圈，提 issue 时附上 `logs\gt7ffb.log` 和 `rec-*.csv`，说明是哪个弯、什么情况下不对。日志里有电脑上的文件路径，发之前可以先看一眼。

## 从源码编译

需要 Visual Studio 2022（或 Build Tools），装上 C++ x64 工具。没有其他依赖。

```bat
build.bat                 :: gt7ffb.dll 和 gt7ffb.exe 生成在 build.bat 旁边，测试工具在 build\
build.bat D:\path\gt7ffb  :: gt7ffb.dll 和 gt7ffb.exe 生成到别的文件夹
```

测试工具（生成在 `build\`）：

| 工具 | 作用 |
| --- | --- |
| `selftest.exe` | 用合成数据做单元测试：方向盘自动识别、打滑抖动滤波、延迟估计。 |
| `testhost.exe --scan <libScePad.prx>` | 在手柄模块里找 SDL 力反馈函数并打印出来，文件里的代码不会运行。 |
| `testhost.exe [--prx <libScePad.prx>] [--seconds N]` | 不开游戏的端到端测试：映射真实的手柄模块，往跳转表里放假的 SDL 函数，加载 `..\gt7ffb.dll`，模拟模拟器 60Hz 的力和一个假的 GT7 遥测服务器，检查刷新率、效果和时序。游戏运行时不要跑，它会占用同一个遥测端口。 |
| `replay.exe <rec.csv>` | 把录下来的驾驶数据用几组参数离线重放，比较延迟补偿和撞击限速的效果。 |

`tools\make-release.ps1 -Version 1.3` 编译并打包发行压缩包（含 `package\` 里的文件、源码和 `SHA256SUMS.txt`）。

## 项目结构

| 路径 | 内容 |
| --- | --- |
| [`src/gt7ffb_exe.cpp`](src/gt7ffb_exe.cpp) | `gt7ffb.exe`：等待游戏、注入 DLL、显示状态、处理按键。 |
| [`src/gt7ffb_dll.cpp`](src/gt7ffb_dll.cpp) | `gt7ffb.dll`：钩子、输出线程（两层）、遥测线程、后台线程、配置。 |
| [`src/padscan.h`](src/padscan.h) | 在 `libScePad.prx` 里找 SDL2 动态 API 跳转表和力反馈函数的表项。 |
| [`src/common.h`](src/common.h) | exe 和 dll 之间的共享内存状态结构，SDL 力反馈的二进制接口。 |
| [`src/dsp.h`](src/dsp.h) | 可插值的采样环、滤波器、软限幅。 |
| [`src/latcomp.h`](src/latcomp.h) | 延迟和刚度估计、方向盘转速滤波、游戏是否给力的判断、撞击限速、打滑抖动滤波。 |
| [`src/wheeldetect.h`](src/wheeldetect.h) | 把每个摇杆轴和 GT7 的转向角做相关，找出方向盘轴。 |
| [`src/gt7tel.h`](src/gt7tel.h)、[`src/salsa20.h`](src/salsa20.h) | GT7 “Simulator Interface” 遥测包格式和 Salsa20 解密。 |
| [`src/selftest.cpp`](src/selftest.cpp)、[`src/testhost.cpp`](src/testhost.cpp)、[`src/replay.cpp`](src/replay.cpp) | 测试工具（见上）。 |
| [`package/`](package/) | 和 exe 放在一起发布的文件：默认 `gt7ffb.ini` 和中文 `使用说明.txt`。 |
| [`tools/make-release.ps1`](tools/make-release.ps1) | 打包发行压缩包。 |

## 许可证

[GPL-2.0-only](LICENSE)，和 RyGT 相同。

## 致谢

- [RyGT](https://github.com/RyGT-Team/RyGT) 团队以及它所基于的项目，让 GT7 可以在 PC 上用真方向盘开。
- TuberGT7，本工具开发时使用的基于 RyGT 的整合包。
- 整理出 GT7 遥测格式的模拟赛车社区成员。
