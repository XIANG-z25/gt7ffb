# gt7ffb

[English](README.md) | **简体中文**

让 GT7 在基于 RyGT 的 PS4 模拟器（RyGT、TuberGT7）里有更好的力反馈。

在这些模拟器里，GT7 发给方向盘的力每秒只更新六十次左右，而且比方向盘的动作晚 40~90 毫秒：中心发虚，松手左右晃，一滑就狂抖。gt7ffb 接管这个力，以每秒 500 次发给方向盘：

- **平滑**：没有台阶感。
- **延迟补偿**：学出力慢了多少，把缺的那部分补上。中心扎实，松手不晃。
- **撞击限速**：撞车是短促的一下，不砸手。
- **打滑抑制**：大幅打滑时去掉乱抖，保留往哪边拉的感觉。
- **路感**：路肩、草地、沙石、颠簸、抱死和空转，来自 GT7 自带的遥测。

不改游戏和模拟器的任何文件。在 gt7ffb 窗口按 **B** 可以切回原版对比。

> 非官方工具，与索尼、Polyphony Digital、RyGT、TuberGT7 以及任何方向盘厂商无关，使用风险自负。

## 原理

```mermaid
flowchart TB
    GAME["模拟器里的 GT7"] -->|"力：60Hz，晚 40-90ms"| FFB["gt7ffb"]
    FFB -->|"力：500Hz"| WHEEL["方向盘"]
    WHEEL -.->|"方向盘角度"| FFB
    GAME -.->|"遥测"| FFB
```

`gt7ffb.exe` 把 `gt7ffb.dll` 加载进运行中的游戏。DLL 在模拟器的手柄模块（`libScePad.prx`）里找到 SDL 的函数表，挂上力反馈调用，不依赖固定偏移。找不到就什么都不做。

## 需要

- Windows 10 / 11 64 位。
- **TuberGT7 1.2.3**：作者日常使用（GT7 1.71，Simucube 3）。**RyGT `rygt-2026-12-03`**：离线检查通过，还没实际开过。其他版本见[编译](#编译)。
- 方向盘在模拟器里本来就有力反馈，并且模拟器通过 SDL 输出力（默认就是）。TuberGT7 的 `RYGT_FFB_DINPUT=1` 不行。

## 安装

1. 从 [Releases](https://github.com/XIANG-z25/gt7ffb/releases/latest) 下载压缩包，解压到任意位置。
2. 在启动器的方向盘设置里：力反馈 200%，阻尼 0，细节 0，转向角度和方向盘驱动里一样。要在启动器里改，因为它会覆盖 `ryty-wheel.ini`。
3. 关掉其他读 GT7 遥测的软件（SimHub 的 GT7 插件、仪表盘）。
4. 先打开 `gt7ffb.exe`，再开游戏。
5. 只有第一次：开两三分钟，转几个弯，直到状态栏显示 `补偿:开`。学到的值会保存。

窗口按键：**B** 原版/重构，**L** 延迟补偿开关，**Q** 关闭窗口。

设置在 [`gt7ffb.ini`](package/gt7ffb.ini) 里，每一项都有注释，保存就生效。压缩包里还有完整说明（`使用说明.txt`、`Manual.txt`）。

卸载：删掉文件夹。

## 方向盘驱动

驱动这边尽量少加工：

- **整体轻重**：调驱动里的最大扭矩，`gain` 保持 1.0。
- **阻尼、惯性**：中等。松手不晃靠它们。
- **摩擦**：低。
- **关掉**：平滑或插值滤波（比如 Fanatec 的 INT）、路面纹理增强、回中弹簧、遥测效果。

作者的 Simucube 3：12.8Nm，720°，细节 51，阻尼 15.3，惯性 4.7，摩擦 5.6，路面纹理 10，遥测效果关闭。

## 调手感

| 感觉 | 改 `gt7ffb.ini` |
| --- | --- |
| 中心发虚、左右摆 | `latcomp` 2.0~2.2 |
| 中心发闷、发黏 | `latcomp` 1.6~1.7 |
| 中心太硬 | `latcomp` 1.2~1.5（0 = 关） |
| 松手高频颤 | `latcomp_hz` 12，驱动里惯性加一点 |
| 打滑时狂抖 | `chatter_cap` 0.08 |
| 打滑时太死 | `chatter_cap` 0.25 |
| 撞车太硬 | `impact_slew` 10 |
| 有台阶感 | `smooth_hz` 45 |
| 发钝、路面细节少 | `smooth_hz` 0 |
| 路感太强或太弱 | `road`、`kerb`、`slip`（0 = 关） |

换了方向盘就删掉 `logs\latcomp_state.txt`。

## 常见问题

- **不开 gt7ffb 也完全没有力**：模拟器不认识你的方向盘。在模拟器目录的 `CUSA24769.RyGT.ini` 末尾加一行，VID/PID 换成你的（设备管理器里查）：
  `env=1|SDL_JOYSTICK_WHEEL_DEVICES=0x16d0/0x0d66`
- **状态栏 `输入 0Hz`**：模拟器没通过 SDL 输出力，去掉 `RYGT_FFB_DINPUT=1`。
- **提示“libScePad.prx 里没找到 SDL 力反馈函数”**：不支持这个模拟器版本，什么都没挂。请提 issue，附上 `testhost.exe --scan` 的输出。
- **注入失败，错误 5**：以管理员身份运行 `gt7ffb.exe`。
- **杀毒软件报毒**：因为要把 DLL 加载进游戏。不放心可以用源码自己编译。
- **反馈问题**：设 `record = 1`，开一圈，附上 `logs\gt7ffb.log` 和 `logs\rec-*.csv`。发之前看一眼里面有没有个人路径。

## 编译

需要 Visual Studio 2022（或 Build Tools），装上 C++ x64 工具。

```bat
build.bat [输出文件夹]
```

测试工具生成在 `build\`：

- `selftest.exe`：单元测试。
- `testhost.exe`：不开游戏的端到端测试。游戏运行时不要跑。
- `testhost.exe --scan <libScePad.prx>`：检查某个模拟器版本支不支持，不运行文件里的代码。
- `replay.exe <rec.csv>`：重放录下的驾驶数据。

`tools\make-release.ps1 -Version X` 打包发行压缩包。

## 许可证

[GPL-2.0-only](LICENSE)，和 RyGT 相同。感谢 RyGT 团队、TuberGT7，以及整理出 GT7 遥测格式的人。
