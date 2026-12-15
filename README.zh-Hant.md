<div align="center">
  <img
    src="src_assets/macos/build/lumax.svg"
    alt="Lumax 圖示"
    width="256"
/>
  <h1 align="center">Lumax</h1>
  <h4 align="center">自行架設的 Moonlight 遊戲串流主機，專為 Mac 打造。</h4>
</div>

<p align="center">
  <a href="README.md">English</a> ·
  <a href="README.zh-Hant.md">繁體中文</a> ·
  <a href="README.zh-Hans.md">简体中文</a>
</p>

<div align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge" alt="授權：GPL-3.0-only"></a>
  <a href="https://github.com/saxlamen/Lumax/stargazers"><img src="https://img.shields.io/github/stars/saxlamen/Lumax.svg?logo=github&style=for-the-badge" alt="GitHub 星星數"></a>
  <a href="https://github.com/saxlamen/Lumax/releases"><img src="https://img.shields.io/badge/macOS-15.0%2B-black.svg?style=for-the-badge&logo=apple&logoColor=white" alt="需要 macOS 15.0 或更新版本"></a>
  <a href="https://ko-fi.com/saxcave"><img src="https://img.shields.io/badge/Ko--fi-Support%20Lumax-ff5e5b?style=for-the-badge&logo=ko-fi&logoColor=white" alt="在 Ko-fi 贊助 Lumax"></a>
</div>

## ℹ️ 關於

Lumax 是執行在 macOS 上、自行架設的 Moonlight 遊戲串流主機。它是
[Sunshine](https://github.com/LizardByte/Sunshine) 的分支，但整個圍繞 Mac 平台層重建：這個 build
不含 Linux 與 Windows 的平台目標，剩下的部分是 VideoToolbox 編解碼、ScreenCaptureKit 擷取、
Core Audio taps、CGVirtualDisplay 與原生 HID 遊戲手把路徑，而且包成選單列常駐程式，不是背景服務。

從任何 Moonlight 用戶端配對，就能串流你的桌面或遊戲視窗，延遲表現與 Sunshine 一貫的水準相同。
設定與配對都在上游提供的網頁介面裡完成，並附上下面列出的 macOS 選項。

## 🕰️ 從 Lumen 到 Lumax

Lumax 源自 **Lumen**，一個較早的、以 macOS 為主的 Sunshine 分支。Lumen 追蹤的上游版本比這個
分支的起點新，兩邊整併的結果不是合併，而是重建：拿掉 Linux 與 Windows、把 macOS 的擷取路徑
圍繞工作階段迴圈重寫，然後把值得留的功能一個個搬過來。

Lumen 在 [github.com/lumaaaaaa/Lumen](https://github.com/lumaaaaaa/Lumen)，下面這個分界是從它的
tree 讀出來的、不是猜的。`vd_helper`、`virtual_display`、`hid_gamepad`、`misc`、`av_audio` 與
`sc_capture` 兩條線都存在。ScreenCaptureKit 的音訊路徑（`sc_audio`）、`nv12_zero_device` 與
`get_display_origin` 只存在於 Lumen 那側；`smooth_scroll`、`hdr_capture`、`permissions`、
`tray_macos.mm`、`sc_capture_loop`、`vt_encoder`、`clipboard_macos` 與 `gamepad_bridge` 則只有
這邊有。

有一個後果值得知道：Lumen 透過 ScreenCaptureKit 擷取系統音訊，那從 macOS 12.3 就能用；Lumax 改用
Core Audio taps，需要 macOS 14 或更新。因為 Lumax 本來就要求 15.0，今天這不造成任何損失，但這正是
需求條件為什麼這樣寫的原因。

## ✨ 功能

### 從 Lumen 帶過來的

| 領域 | 做什麼 |
|---|---|
| 虛擬螢幕 | 依用戶端要求建立隨需虛擬螢幕，跑在獨立的 `vd_helper` 程序裡，所以螢幕出問題不會拖垮主機。 |
| 遊戲手把 | 呈現原生 macOS HID 遊戲手把，並保留鍵盤與滑鼠注入作為後備。Lumax 把這塊推到比帶過來時遠很多。 |

### Lumax 新增的

| 領域 | 做什麼 |
|---|---|
| HDR | 透過 ScreenCaptureKit 擷取 HDR 並合成 HDR10 mastering 中繼資料，預設開啟。`capture_dynamic_range_macos` 可選 `sdr`、`hdr_local` 或 `hdr_canonical`，另有四個可調參數覆寫推導出的峰值、黑位、MaxCLL 與 MaxFALL。[docs/macos_hdr.md](docs/macos_hdr.md) 記錄了閾值背後的量測。 |
| 系統音訊 | 透過 Core Audio taps 擷取所有系統輸出，並支援麥克風擷取。 |
| 平滑捲動 | 帶慣性的像素級平滑捲動，另有捲動診斷工具可供量測。 |
| 權限處理 | 首次執行時引導精靈，直接打開還缺的那個 macOS 權限設定面板；開機自動啟動；選單列裡列出每一項權限的狀態。 |
| 輸入細節 | drop-one-oldest 音訊佇列策略、可套用到進行中工作階段的游標開關，以及該選擇的持久化。 |
| 筆與觸控 | 筆透過原生 Quartz 手寫板送達，barrel rotation 與筆尖方位並行承載，並支援 Apple Pencil 側鍵。工作階段等級的分類器把觸控點轉成點按、拖曳、雙指捲動與捏合；`mac_native_touch` 也可以改為交給 macOS 一個真正的虛擬觸控螢幕。 |
| 觸控板 | 用戶端上的 Magic Keyboard 或 Magic Trackpad 會以真正觸控板的身分到達主機，而不是滑鼠與滾輪，所以雙指捲動與捏合與筆記型電腦相同。 |
| USB 串流 | 以 USB 連線的用戶端透過同一條連線取得影像，而不是走那裡不存在的 UDP 路徑。 |
| 選單列程式 | 用原生 AppKit tray 取代 Qt 的那個，所以程式不必背著 Qt runtime。 |
| 擷取路徑 | 圍繞明確的工作階段迴圈（`sc_capture_loop`）重寫，並支援工作階段等級的 display name 覆寫，這是 HDR 與虛擬螢幕行為能跨工作階段保持一致的原因。 |
| 編解碼 | 獨立的 VideoToolbox 編解碼模組，含動態位元速率。 |
| 剪貼簿 | 主機與用戶端之間的雙向剪貼簿同步。 |
| 手把描述符 | 可選標準 Xbox（Usage 0x05）或通用搖桿（Usage 0x04）的呈現方式。 |
| 虛擬螢幕生命週期 | 螢幕可跨工作階段重用、透過確定性序號保持縮放設定，並支援 `Keep Always On`／`Keep as Main Display` 持久化（透過 `LaunchAgent` IPC 在重啟／更新後自動恢復狀態，刪除 App 時自動清理）。 |
| 虛擬麥克風（`LumaxMic`） | 接收用戶端麥克風 Opus 音訊，透過原生 CoreAudio HAL 虛擬麥克風驅動（`LumaxMic.driver`）提供給 macOS 應用程式使用，可於選單列或 Web UI 一鍵管理。 |
| 電源與自動更新 | 執行期間預設透過 `IOPMAssertion` 防止主機閒置休眠（可於選單列切換），並整合 Sparkle 2 簽章自動更新與 helper 平滑換版。 |
| Web UI 與診斷 | 依使用頻率最佳化設定分頁、於疑難排解頁提供 macOS 虛擬裝置即時管理，並透過 `GET /api/sessions` 回報各階段串流管線耗時。 |
| 打包 | 附精簡安裝／更新精靈的 DMG、支援 Developer ID 簽名與公證，且為完全移除 Qt 與 ICU runtime 的純原生 macOS 應用程式。 |

## 📱 用戶端支援：VoidLink

Lumax 帶了一組是為特定用戶端寫的主機端擴充：
[VoidLink](https://github.com/ExecFox/VoidLink) — 一個觸控導向、對手把友善的 Moonlight 用戶端，
支援 iOS 與 tvOS，基於 Limelight 打造，本身也是 GPL-3.0。

如果你要配對的是 iPad、iPhone 或 Apple TV，從這個開始。它也是 Lumax 用來量測的用戶端：
[docs/macos_hdr.md](docs/macos_hdr.md) 的 section 10.9 在解析 VoidLink 怎麼處理 HDR10 中繼資料，
而 section 12 的裝置端 A/B 量測是在跑它的 iPad Pro M4 上取的。

Lumax 為它實作的東西：

| 擴充 | 讓用戶端能做什麼 |
|---|---|
| `GET /displays` | 列舉主機上的螢幕，每一台帶索引、名稱、device id、是否為主要螢幕，以及主機能回報或設定的縮放百分比。 |
| 工作階段啟動時的 `useVdd` | 要求這次工作階段用虛擬螢幕，而不是實體螢幕。 |
| 工作階段啟動時的 `display_name` | 擷取指定的螢幕，而不是主機自己選的那一台。 |
| `change_bitrate` | 在工作階段進行中調高或調低位元速率。 |
| 剪貼簿同步 | 主機與用戶端之間雙向傳遞文字。 |

這些是擴充通訊協定介面，不是修改它，所以不送這些欄位的用戶端完全不受影響，任何 Moonlight
用戶端都一樣能配對與串流。

## 🖥️ 需求

- **macOS 15.0 或更新版本。** 這是 build 所宣告的部署目標。附帶的第三方函式庫可能墊高實際
  下限：在較新的 macOS 上 build 出來的 DMG 會帶著那台機器的依賴，所以要在 CI 上 build，或在你能
  支援的最舊系統上 build。[CMakeLists.txt](CMakeLists.txt) 說明那個界線是從哪來的。
- **Apple Silicon 或 Intel。** HDR 擷取的 dynamic range 需要 Apple Silicon 與 macOS 15 或更新。
- **一個 Moonlight 用戶端**，裝在你想要玩的那台裝置上。[VoidLink](https://github.com/ExecFox/VoidLink) 是 Lumax 用來量測的那一個；見上面的用戶端章節。
- **螢幕錄製與輔助使用**權限。Lumax 會在首次執行時要求它需要的權限，並在選單列裡列出每一項的狀態；
  系統音訊與麥克風擷取各自宣告自己的用途說明，以同樣方式授權。

## 📦 安裝

從 [Releases](https://github.com/saxlamen/Lumax/releases) 下載 DMG，打開它，執行安裝精靈，或把
`Lumax.app` 拖進「應用程式」。映像檔裡也直接放了程式本體，在安裝精靈旁邊一個隱藏的 `.Lumax`
資料夾。

沒有用 Developer ID 簽名並公證的 build，首次啟動時會被 Gatekeeper 攔下：對程式按右鍵、選「打開」，
然後確認。

## 🔨 從原始碼 build

需要 Xcode command line tools 與 CMake 3.24 或更新版本。

```bash
./tools/macos-dmg/lumax-dmg.command --full
```

這會 configure、build、打包，然後驗證 DMG，成品放在桌面上，名稱為
`Lumax-<version>-<arch>.dmg`。好用的參數：

| 參數 | 效果 |
|---|---|
| `--full` | 重跑 CMake、build 與打包。改過程式碼之後用這個。 |
| *（不帶參數）* | 用現有的 build tree 重新打包，只有在簽名身分變了才重 build。 |
| `--unsigned` | 跳過簽名與公證，用來檢查流程本身能不能跑。 |
| `--release` | 用 Developer ID 描述檔簽名並公證。 |
| `--dev` | 用 Apple Development 描述檔簽名，本機測試 Virtual HID 時用。 |
| `--profile=X` | 用名稱、檔名或路徑指定描述檔。 |

要在桌面工作階段裡跑，不要透過 SSH。打包最後一步會透過 AppleScript 驅動 Finder 排 DMG 視窗，
而背景 session 裡沒有可互動的 Finder 可回應，所以它會一直等到天荒地老。

`scripts/macos_build.sh` 是下面那層，也可以直接驅動。

## ⚙️ 設定

跑起來之後，開 <https://localhost:47990> 就能配對用戶端與改設定。macOS 的選項 — HDR、虛擬螢幕、
游標、平滑捲動、手把描述符模式、剪貼簿同步 — 跟其他選項在同一個分頁裡。每個選項都在
[docs/configuration.md](docs/configuration.md) 有文件。

## 📚 文件

| 文件 | 內容 |
|---|---|
| [docs/configuration.md](docs/configuration.md) | 每一個設定選項，含預設值與可選值。 |
| [docs/macos_hdr.md](docs/macos_hdr.md) | HDR 擷取的量測、由它們推導出的閾值，以及一個 HDR 工作階段還待回答的問題。 |
| [docs/macos_migration.md](docs/macos_migration.md) | 在 build 之間移動，以及之後要檢查什麼。 |
| [docs/macos_latency_audit.md](docs/macos_latency_audit.md) | 擷取、編解碼、音訊與輸入的延遲稽核，含它的 review 與收斂兩者的 thread。 |
| [docs/troubleshooting.md](docs/troubleshooting.md) | 常見失敗，與怎麼讀 log。 |
| [docs/usb-stream-tunnel.md](docs/usb-stream-tunnel.md) | 串流到以 USB 連線的用戶端：通道、它提供的服務，與直連影像通道。 |
| [docs/voidlink_alignment.md](docs/voidlink_alignment.md) | macOS 主機與 VoidLink 的對齊程度：哪些已落地、還剩什麼，以及每一項主張的依據。 |
| [docs/api.md](docs/api.md) | 上游提供的 REST API。 |

有些繼承自上游的文件還在講 Linux、Windows 或 FreeBSD 的 build；那些還沒有適配這個分支。

## 🙏 Attribution

Lumax 是 [Sunshine](https://github.com/LizardByte/Sunshine) 的分支，版權歸 Sunshine 貢獻者與
LizardByte，授權為 **GPL-3.0-only**。上游的授權全文保留在 [LICENSE](LICENSE)，第三方聲明在
[NOTICE](NOTICE)。

Lumax 本身源自 Lumen，同樣是 Sunshine 的分支，從它帶過來的功能列在上面。這個分支為 macOS 修改了
Sunshine：拿掉 Linux 與 Windows 後端、把 macOS 的擷取與編解碼路徑圍繞 VideoToolbox 與
ScreenCaptureKit 重寫，並新增 HDR、虛擬螢幕、原生 HID 遊戲手把、剪貼簿與平滑捲動支援。這些修改
在 history 裡逐筆記錄，macOS 特有的量測與決策則寫在 `docs/` 下。

## ❓ 支援

開一個 [issue](https://github.com/saxlamen/Lumax/issues)，附上 `~/.config/lumax/lumax.log`
的內容，以及你本來期待發生什麼事。