# TopHardwareMonitor

> **AI 生成声明（AI-generated）**：本项目的 `main.cpp`、`build.bat`、资源文件和本文档均由 AI 生成。本项目已在 Windows 实机上完成编译、显示、数据源、托盘退出和读取失败回退测试；发布或转载时请保留本声明。

Windows 桌面顶部单行纯文字硬件监控。固定在主屏顶部居中，透明、无边框、无底板、不可拖动；带有托盘图标和退出菜单。所有数值均来自系统接口，读不到就显示 `N/A`，不使用随机数或占位数值。

![界面预览](preview.png)

一行显示示例：

```text
CPU 17% 28℃ 2500MHz | 内存 12.6/31.8GB 40% | GPU 7% 50℃ 显存 1.5/8.0GB 48W 1470MHz | SSD 读 0.0MB/s 写 0.0MB/s | FPS N/A
```

## 界面与行为

- 固定在主显示器顶部正中，每秒重新确认 `TOPMOST`，不响应拖动。
- 分层透明窗口 + 鼠标穿透（`WS_EX_LAYERED | WS_EX_TRANSPARENT`），没有背景、边框或底板。
- 只有一行文字；字体 21 px，窗口宽度不够时最多降到 20 px；白字 + 黑色描边。
- 鼠标移到托盘图标上显示“顶部性能监控”；左键或右键托盘图标均可打开菜单，选择“退出”结束程序。
- 每个数据项独立兜底：读取失败时只有该项显示 `N/A`，不会用假值替代。
- 单实例运行；不写注册表、不创建服务、不捆绑其他程序。

## 数据来源

| 显示项 | 单位 | 实际来源 | 说明 |
|---|---|---|---|
| CPU 占用率 | % | `GetSystemTimes` | 相邻两次采样的差值，约每秒更新一次 |
| CPU 温度 | ℃ | PDH `\Thermal Zone Information(*)\Temperature` | ACPI 热区温度（开尔文转摄氏度），取有效热区中的最高值；**不是 CPU 核心温度**，可能不可用或与真实核心温度有偏差 |
| CPU 频率 | MHz | `CallNtPowerInformation(ProcessorInformation)` | 当前逻辑 CPU 频率的平均值 |
| 内存 | GB、% | `GlobalMemoryStatusEx` | 已用 = 物理内存总量 − 可用量；1 GB 按 1024³ 字节换算，显示时保留一位小数 |
| GPU 占用、温度、显存、功耗、频率 | %、℃、GB、W、MHz | NVIDIA NVML（运行时加载 `nvml.dll`） | 第 0 块 NVIDIA GPU；显存 1 GB 按 1024³ 字节换算；功耗由毫瓦换算为瓦 |
| SSD 读/写速度 | MB/s | PDH `\PhysicalDisk(_Total)\Disk Read Bytes/sec`、`\Disk Write Bytes/sec` | 所有物理磁盘的合计吞吐，1 MB/s 按 1,000,000 字节/秒换算；不是单块 SSD 的独立计数 |
| FPS | 整数 | RTSS 共享内存 `RTSSSharedMemoryV2`（可选） | 只读取前台进程对应的 RTSS 条目；RTSS 未运行时显示 `N/A`；RTSS 在运行但没有前台应用条目时显示 `0` |

说明：

- GPU 只使用 NVML，因此 NVIDIA 显卡之外（AMD、Intel 等）的 GPU 项会显示 `N/A`。
- FPS 没有内嵌 PresentMon 或 hook；只有系统里已经在运行 RTSS 时才能读到数值。
- RTSS 的共享内存字段布局参考公开 SDK 结构定义（仅字段定义；FPS 读取与全部业务代码为自行实现）：<https://github.com/Valkirie/RTSSSharedMemoryNET/blob/master/RTSSSharedMemoryNET/RTSSSharedMemory.h>
- 代码没有引用或复制任何完整开源监控项目源码；界面、采样逻辑和构建文件均为本项目自行实现。

## 编译

要求 Windows 10/11 x64，以及以下任一种编译器：

- MinGW-w64（`g++`、`windres`），或
- Visual Studio Build Tools（在 **x64 Native Tools Command Prompt** 中运行）。

在项目目录执行：

```bat
build.bat
```

脚本会优先使用 PATH 中的 MinGW-w64，找不到时再使用 MSVC 的 `cl`。也可以在资源管理器里双击运行；脚本最后会生成或覆盖同目录下的 `TopHardwareMonitor.exe`。

- MinGW 分支使用静态运行库；生成的 exe 不依赖 MinGW DLL。
- 构建只使用 Windows 自带库：`gdiplus`、`pdh`、`powrprof`、`shell32`、`user32`、`gdi32`。
- 当前目录里的 `TopHardwareMonitor.exe` 是已编译好的 x64 版本。`TopHardwareMonitor` 的 MinGW 构建已在开发机上实测；MSVC 分支使用相同源码与等效链接参数，但未在开发机上单独验证。

## 使用

1. 双击 `TopHardwareMonitor.exe`。
2. 顶部会出现一行性能文字；托盘区出现程序图标。
3. 需要退出时，点击托盘图标，然后选择“退出”。

首次启动时，CPU 占用率在第二次采样前可能短暂显示 `N/A`，随后恢复为实际数值。

当前版本**不会**自动加入开机启动，也不会修改启动项；需要时可手动把 exe 的快捷方式放到 `shell:startup` 目录。

## 文件结构

```text
TopHardwareMonitor/
├─ main.cpp                 全部界面、采样和托盘代码
├─ resource.rc              图标与 DPI 清单资源
├─ app.manifest             Per-Monitor V2 DPI 感知清单
├─ app.ico                  程序与托盘图标
├─ build.bat                MinGW / MSVC 构建脚本
├─ preview.png              实机界面截图
├─ README.md
├─ LICENSE                  MIT License
├─ .gitignore
└─ TopHardwareMonitor.exe   已编译的 x64 可执行文件
```

## 已知限制

- Windows 没有统一公开的 CPU 核心温度接口；本项目按需求允许的方式使用 ACPI 热区，因此 CPU 温度可能偏低、偏高或显示 `N/A`，不能替代 HWiNFO 或 LibreHardwareMonitor 的传感器读数。
- 显存/内存 GB 为 1024³ 字节口径，和 Windows 任务管理器显示的“GB”口径一致。
- SSD 速度是系统全部物理磁盘的合计值，包含机械硬盘等其他物理磁盘的吞吐。
- FPS 仅在已安装并运行 RTSS 且前台程序被 RTSS 统计时有效。
- 在独占全屏游戏里，Windows 的置顶透明窗口可能被游戏画面覆盖，这是系统显示方式决定的。

## 许可

[MIT](LICENSE)
