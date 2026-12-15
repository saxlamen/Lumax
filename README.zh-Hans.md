<div align="center">
  <img
    src="src_assets/macos/build/lumax.svg"
    alt="Lumax 图标"
    width="256"
/>
  <h1 align="center">Lumax</h1>
  <h4 align="center">自行架设的 Moonlight 游戏串流主机，专为 Mac 打造。</h4>
</div>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-Hant.md">繁體中文</a> ·
  <a href="README.zh-Hans.md">简体中文</a>
</p>

<div align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge" alt="许可：GPL-3.0-only"></a>
  <a href="https://github.com/saxlamen/Lumax/stargazers"><img src="https://img.shields.io/github/stars/saxlamen/Lumax.svg?logo=github&style=for-the-badge" alt="GitHub stars"></a>
  <a href="https://github.com/saxlamen/Lumax/releases"><img src="https://img.shields.io/badge/macOS-15.0%2B-black.svg?style=for-the-badge&logo=apple&logoColor=white" alt="需要 macOS 15.0 或更高版本"></a>
  <a href="https://ko-fi.com/saxcave"><img src="https://img.shields.io/badge/Ko--fi-Support%20Lumax-ff5e5b?style=for-the-badge&logo=ko-fi&logoColor=white" alt="在 Ko-fi 赞助 Lumax"></a>
</div>

## ℹ️ 关于

Lumax 是运行在 macOS 上、自行架设的 Moonlight 游戏串流主机。它是
[Sunshine](https://github.com/LizardByte/Sunshine) 的分支，但整个围绕 Mac 平台层重建：这个 build
不包含 Linux 与 Windows 的平台目标，剩下的部分是 VideoToolbox 编解码、ScreenCaptureKit 采集、
Core Audio taps、CGVirtualDisplay 与原生 HID 手柄路径，而且包成菜单栏常驻程序，不是后台服务。

从任何 Moonlight 客户端配对，就能串流你的桌面或游戏窗口，延迟表现与 Sunshine 一贯的水准相同。
设置与配对都在上游提供的网页界面里完成，并附上下面列出的 macOS 选项。

## 🕰️ 从 Lumen 到 Lumax

Lumax 源自 **Lumen**，一个较早的、以 macOS 为主的 Sunshine 分支。Lumen 跟踪的上游版本比这个
分支的起点新，两边整合的结果不是合并，而是重建：拿掉 Linux 与 Windows、把 macOS 的采集路径
围绕会话循环重写，然后把值得留的功能一个个搬过来。

Lumen 在 [github.com/lumaaaaaa/Lumen](https://github.com/lumaaaaaa/Lumen)，下面这个分界是从它的
tree 读出来的、不是猜的。`vd_helper`、`virtual_display`、`hid_gamepad`、`misc`、`av_audio` 与
`sc_capture` 两条线都存在。ScreenCaptureKit 的音频路径（`sc_audio`）、`nv12_zero_device` 与
`get_display_origin` 只存在于 Lumen 那侧；`smooth_scroll`、`hdr_capture`、`permissions`、
`tray_macos.mm`、`sc_capture_loop`、`vt_encoder`、`clipboard_macos` 与 `gamepad_bridge` 则只有
这边有。

有一个后果值得知道：Lumen 通过 ScreenCaptureKit 采集系统音频，那从 macOS 12.3 就能用；Lumax 改用
Core Audio taps，需要 macOS 14 或更高。因为 Lumax 本来就要求 15.0，今天这不造成任何损失，但这正是
需求条件为什么这样写的原因。

## ✨ 功能

### 从 Lumen 带过来的

| 领域 | 做什么 |
|---|---|
| 虚拟显示器 | 按客户端要求创建随需虚拟显示器，跑在独立的 `vd_helper` 进程里，所以显示器出问题不会拖垮主机。 |
| 手柄 | 呈现原生 macOS HID 手柄，并保留键盘与鼠标注入作为后备。Lumax 把这块推到比带过来时远很多。 |

### Lumax 新增的

| 领域 | 做什么 |
|---|---|
| HDR | 通过 ScreenCaptureKit 采集 HDR 并合成 HDR10 mastering 元数据，默认开启。`capture_dynamic_range_macos` 可选 `sdr`、`hdr_local` 或 `hdr_canonical`，另有四个可调参数覆盖推导出的峰值、黑位、MaxCLL 与 MaxFALL。[docs/macos_hdr.md](docs/macos_hdr.md) 记录了阈值背后的测量。 |
| 系统音频 | 通过 Core Audio taps 采集所有系统输出，并支持麦克风采集。 |
| 平滑滚动 | 带惯性的像素级平滑滚动，另有滚动诊断工具可供测量。 |
| 权限处理 | 首次运行时向导，直接打开还缺的那个 macOS 权限设置面板；开机自动启动；菜单栏里列出每一项权限的状态。 |
| 输入细节 | drop-one-oldest 音频队列策略、可应用到进行中会话的光标开关，以及该选择的持久化。 |
| 笔与触控 | 笔通过原生 Quartz 手写板送达，barrel rotation 与笔尖方位并行承载，并支持 Apple Pencil 侧键。会话级别的分类器把触控点转成点按、拖曳、双指滚动与捏合；`mac_native_touch` 也可以改为交给 macOS 一个真正的虚拟触摸屏。 |
| 触控板 | 客户端上的 Magic Keyboard 或 Magic Trackpad 会以真正触控板的身份到达主机，而不是鼠标与滚轮，所以双指滚动与捏合的表现与笔记本电脑相同。 |
| USB 串流 | 以 USB 连接的客户端通过同一条连接取得影像，而不是走那里不存在的 UDP 路径。 |
| 菜单栏程序 | 用原生 AppKit tray 取代 Qt 的那个，所以程序不必背着 Qt runtime。 |
| 采集路径 | 围绕明确的会话循环（`sc_capture_loop`）重写，并支持会话级别的 display name 覆盖，这是 HDR 与虚拟显示器行为能跨会话保持一致的原因。 |
| 编解码 | 独立的 VideoToolbox 编解码模块，含动态比特率。 |
| 剪贴板 | 主机与客户端之间的双向剪贴板同步。 |
| 手柄描述符 | 可选标准 Xbox（Usage 0x05）或通用摇杆（Usage 0x04）的呈现方式。 |
| 虚拟显示器生命周期 | 显示器可跨会话重用、通过确定性序列号保持缩放设置，并支持 `Keep Always On`／`Keep as Main Display` 持久化（通过 `LaunchAgent` IPC 在重启／更新后自动恢复状态，删除 App 时自动清理）。 |
| 虚拟麦克风（`LumaxMic`） | 接收客户端麦克风 Opus 音频，通过原生 CoreAudio HAL 虚拟麦克风驱动（`LumaxMic.driver`）提供给 macOS 应用使用，可在菜单栏或 Web UI 一键管理。 |
| 电源与自动更新 | 运行期间默认通过 `IOPMAssertion` 防止主机闲置休眠（可在菜单栏切换），并集成 Sparkle 2 签名自动更新与 helper 平滑换版。 |
| Web UI 与诊断 | 按使用频率优化设置分页、在疑难解答页提供 macOS 虚拟设备实时管理，并通过 `GET /api/sessions` 上报各阶段串流管线耗时。 |
| 打包 | 附精简安装／更新向导的 DMG、支持 Developer ID 签名与公证，且为完全移除 Qt 与 ICU runtime 的纯原生 macOS 应用。 |

## 📱 客户端支持：VoidLink

Lumax 带了一组为特定客户端写的主机端扩展：
[VoidLink](https://github.com/ExecFox/VoidLink) — 一个触控导向、对手柄友好的 Moonlight 客户端，
支持 iOS 与 tvOS，基于 Limelight 构建，本身也是 GPL-3.0。

如果你要配对的是 iPad、iPhone 或 Apple TV，从这个开始。它也是 Lumax 用来测量的客户端：
[docs/macos_hdr.md](docs/macos_hdr.md) 的 section 10.9 在解析 VoidLink 怎么处理 HDR10 元数据，
而 section 12 的设备端 A/B 测量是在跑它的 iPad Pro M4 上取的。

Lumax 为它实现的东西：

| 扩展 | 让客户端能做什么 |
|---|---|
| `GET /displays` | 枚举主机上的显示器，每一台带索引、名称、device id、是否为主要显示器，以及主机能上报或设置的缩放百分比。 |
| 会话启动时的 `useVdd` | 要求这次会话用虚拟显示器，而不是物理显示器。 |
| 会话启动时的 `display_name` | 采集指定的显示器，而不是主机自己选的那一台。 |
| `change_bitrate` | 在会话进行中调高或调低比特率。 |
| 剪贴板同步 | 主机与客户端之间双向传递文字。 |

这些是扩展协议接口，不是修改它，所以不发送这些字段的客户端完全不受影响，任何 Moonlight
客户端都能照样配对与串流。

## 🖥️ 需求

- **macOS 15.0 或更高版本。** 这是 build 所声明的部署目标。附带的第三方库可能垫高实际
  下限：在较新的 macOS 上 build 出来的 DMG 会带着那台机器的依赖，所以要在 CI 上 build，或在你能
  支持的最旧系统上 build。[CMakeLists.txt](CMakeLists.txt) 说明那个界限是从哪来的。
- **Apple Silicon 或 Intel。** HDR 采集的 dynamic range 需要 Apple Silicon 与 macOS 15 或更高。
- **一个 Moonlight 客户端**，装在你想要玩的那台设备上。[VoidLink](https://github.com/ExecFox/VoidLink) 是 Lumax 用来测量的那一个；见上面的客户端章节。
- **屏幕录制与辅助功能**权限。Lumax 会在首次运行时要求它需要的权限，并在菜单栏里列出每一项的状态；
  系统音频与麦克风采集各自声明自己的用途说明，以同样方式授权。

## 📦 安装

从 [Releases](https://github.com/saxlamen/Lumax/releases) 下载 DMG，打开它，运行安装向导，或把
`Lumax.app` 拖进「应用程序」。磁盘映像里也直接放了程序本体，在安装向导旁边一个隐藏的 `.Lumax`
文件夹。

没有用 Developer ID 签名并公证的 build，首次启动时会被 Gatekeeper 拦下：对程序点右键、选「打开」，
然后确认。

## 🔨 从源码 build

需要 Xcode 命令行工具与 CMake 3.24 或更高版本。

```bash
./tools/macos-dmg/lumax-dmg.command --full
```

这会 configure、build、打包，然后验证 DMG，成品放在桌面上，名为
`Lumax-<version>-<arch>.dmg`。好用的参数：

| 参数 | 效果 |
|---|---|
| `--full` | 重跑 CMake、build 与打包。改过代码之后用这个。 |
| *（不带参数）* | 用现有的 build tree 重新打包，只有在签名身份变了才重 build。 |
| `--unsigned` | 跳过签名与公证，用来检查流程本身能不能跑。 |
| `--release` | 用 Developer ID 描述文件签名并公证。 |
| `--dev` | 用 Apple Development 描述文件签名，本机测试 Virtual HID 时用。 |
| `--profile=X` | 用名称、文件名或路径指定描述文件。 |

要在桌面会话里跑，不要通过 SSH。打包最后一步会通过 AppleScript 驱动 Finder 排 DMG 窗口，
而后台 session 里没有可交互的 Finder 可回应，所以它会一直等到天荒地老。

`scripts/macos_build.sh` 是下面那层，也可以直接驱动。

## ⚙️ 设置

跑起来之后，开 <https://localhost:47990> 就能配对客户端与改设置。macOS 的选项 — HDR、虚拟显示器、
光标、平滑滚动、手柄描述符模式、剪贴板同步 — 跟其他选项在同一个标签页里。每个选项都在
[docs/configuration.md](docs/configuration.md) 有文档。

## 📚 文档

| 文档 | 内容 |
|---|---|
| [docs/configuration.md](docs/configuration.md) | 每一个设置选项，含默认值与可选值。 |
| [docs/macos_hdr.md](docs/macos_hdr.md) | HDR 采集的测量、由它们推导出的阈值，以及一个 HDR 会话还待回答的问题。 |
| [docs/macos_migration.md](docs/macos_migration.md) | 在 build 之间移动，以及之后要检查什么。 |
| [docs/macos_latency_audit.md](docs/macos_latency_audit.md) | 采集、编解码、音频与输入的延迟审计，含它的 review 与收敛两者的 thread。 |
| [docs/troubleshooting.md](docs/troubleshooting.md) | 常见失败，与怎么读日志。 |
| [docs/usb-stream-tunnel.md](docs/usb-stream-tunnel.md) | 串流到以 USB 连接的客户端：通道、它提供的服务，与直连影像通道。 |
| [docs/voidlink_alignment.md](docs/voidlink_alignment.md) | macOS 主机与 VoidLink 的对齐程度：哪些已落地、还剩什么，以及每一项主张的依据。 |
| [docs/api.md](docs/api.md) | 上游提供的 REST API。 |

有些继承自上游的文档还在讲 Linux、Windows 或 FreeBSD 的 build；那些还没有适配这个分支。

## 🙏 Attribution

Lumax 是 [Sunshine](https://github.com/LizardByte/Sunshine) 的分支，版权归 Sunshine 贡献者与
LizardByte，许可为 **GPL-3.0-only**。上游的许可全文保留在 [LICENSE](LICENSE)，第三方声明在
[NOTICE](NOTICE)。

Lumax 本身源自 Lumen，同样是 Sunshine 的分支，从它带过来的功能列在上面。这个分支为 macOS 修改了
Sunshine：拿掉 Linux 与 Windows 后端、把 macOS 的采集与编解码路径围绕 VideoToolbox 与
ScreenCaptureKit 重写，并新增 HDR、虚拟显示器、原生 HID 手柄、剪贴板与平滑滚动支持。这些修改
在 history 里逐笔记录，macOS 特有的测量与决策则写在 `docs/` 下。

## ❓ 支持

开一个 [issue](https://github.com/saxlamen/Lumax/issues)，附上 `~/.config/lumax/lumax.log`
的内容，以及你本来期待发生什么事。