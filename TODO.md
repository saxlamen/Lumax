# Lumax 維護清單

2026-12-11 從 session 的 todo 清單匯出。每一項都註明來源稽核，我自己獨立驗證過的會標 **「已驗證」**。

## 已完成

- `3ccc8f1a0` — 限制三個 server 實例緩衝的請求內文上限
- `b0cb95a17` — 沒有要處理的事時不顯示 tray 選單項目
- `da7866150` — 移除沒有任何建置會產生其圖檔的 web route
- `133272f8c` — 移除 app icon 的白邊
- `e5923eb3c` — Sparkle 自動更新、tray 更新項目、有上限的 shutdown

## 最該先做

### 在 `release.yml` 守衛：tag 必須等於 `LUMAX_VERSION`

- 版本經**兩條獨立路徑**流向三個地方
  - `release.yml` 把 tag 當作 BUILD_VERSION，經 `cmake/prep/build_version.cmake:68` 寫進 `CMAKE_PROJECT_VERSION`（即 Info.plist 版本）
  - `lumax_version.h`（同檔 214-216 行）讀的是 `LUMAX_VERSION` **檔案**
- 若打了 `v1.0.6` 卻忘了改 `LUMAX_VERSION`
  - DMG 是 1.0.6
  - 但 tray tooltip 與 `/api`（`src/confighttp.cpp:1586`）仍說 1.0.5
- CHANGELOG 標題不一致會被 `test -s release-notes.md` 擋下；**版本檔不一致則完全無聲**
- 一行就能補：`test "$(cat LUMAX_VERSION)" = "${TAG#v}"`

### 收斂兩套並行的權限清單（**已驗證**）

- `permissions.mm:101` 的 `required_permissions()`
  - **2 項**：`screen_capture`、`accessibility`
  - 消費者只有 `permissions.mm` 內部
- `misc.mm` 的 `get_permission_statuses()`
  - 項目較多
  - 消費者是 `confighttp.cpp`（Web UI）與 `main.cpp`
- `permissions.mm:85-90` 的註解宣稱「permissions 指令、tray 選單、Web UI banner 讀同一份清單」
  - **Web UI 實際讀的是另一份**，所以註解今天就是錯的
- 同一個權限還有**兩套請求實作**
- 每次權限變更都得同時改兩份清單
  - AGENTS.md 記載的 2026-12-08 guide bug 正是這種雙軌造成的失誤形態

## 有余力再做

### 讓 `verify-installed.sh` 印出並斷言 Sparkle 兩鍵

- 該腳本已印簽章、entitlements、版本，**唯獨不印 `SUFeedURL` 與 `SUPublicEDKey`**
- 正是 AGENTS.md 記載的那類錯誤：裝好的 1.0.5 曾指向 `127.0.0.1:8731`
- 加兩行 `plutil`，並斷言 feed 是 GitHub 位址而非測試 feed
- 附帶風險：`SPARKLE_FEED_URL` 與 `SPARKLE_PUBLIC_KEY` 都是 CMake **CACHE** 變數（`sparkle.cmake:30,34`）
  - 舊 cache 會**無聲蓋掉**原始碼預設值

### 在 `release.yml` 斷言 enclosure URL 是 tag path

- 現有 python 斷言已檢查：簽名存在、兩項、arm64 在前
- **唯獨沒檢查 URL**
- AGENTS.md 明寫必須是 `releases/download/vX.Y.Z/...`
  - 用 `latest/download/...` 會隨新版移動
  - 舊版 client 會下载到**從未簽過的位元組**
- 加一條斷言讓這個 trap 變響亮

### 收緊 log 與憑證檔的權限（**已驗證**）

- `lumax.log` 以 ofstream 建立 → **0644**，目錄 0755（`logging.cpp:196`、`config.cpp:892`）
- 內容含：完整 app/prep 指令線、request path 與 headers、client 名稱、IP
- `lumax_state.json` 的憑證雜湊也是 0644
  - 只有**單輪** SHA-256(password+salt)（`crypto.cpp:341`），離線爆破快
- pkey 已是 0600、cert 0644，這兩個沒問題

### 用 CPM HASH 釘住 Sparkle 下載

- `sparkle.cmake:11-14` 只有 URL，**沒有 HASH**
- 下載被替換或改動時會被**無聲接受**

### 在讀取前拒絕過大的 clipboard body

- `/clipboard/blob` POST **先讀完整 body 才驗 size**（`nvhttp.cpp:1799-1804`）
- `/actions/clipboard` POST **完全無上限**（`nvhttp.cpp:1943`）
- 兩者都只有已配對 client 可達（TLS 憑證 gate），所以屬中等
- 應在讀取前就拒絕，而非讀完才拒

### 修 cover upload 的 integer 溢位

- `confighttp.cpp:1793` 的 `static_cast<int>(data.size())` 在超過 2 GiB 時溢位
- **無 SSRF**：host 由 curl_url 釘死 images.igdb.com，且不跟隨 redirect
- 附帶：`uploadCover` 是唯一缺 `validate_csrf_token` 的 state-change route
  - 但要求 `Content-Type: application/json`，跨 origin fetch 會觸發 preflight 而 Simple-Web-Server 無 OPTIONS handler
  - 所以**不可 exploit**，只是不一致

### Tray icon fallback 時記一次 WARN

- `tray_macos.mm:103` 的 `load_tray_image` 在載入失败時**靜默**改用 app icon，不記 log
- 這份靜默正是 `images/lumax-tray.svg` 長期缺失卻不被發現的原因
- 加一次警告，讓下一次「build 產路過期」會自己出聲

### 補 shutdown path 的測試覆蓋

- `tests/CMakeLists.txt:172` 把 `main.cpp` 自測試目標移除
- 所以**三秒上限**與 signal handler 內的 `virtual_display_destroy()` **完全無覆蓋**
- quit path 不以 unwinding 結束 —— 這正是 teardown 被移進 signal handler 的原因
- 所以只測「乾淨路徑」的測試會**漏掉這個回歸**

## 清理

### 移除 dead NVENC 樹、`nvfbc` 與 `linux_build.sh`（**已驗證**）

- **`src/nvenc/`**：27 檔，僅 `.cpp` 即 1,519 行
  - 實作檔只在 `compile_definitions/common.cmake:88` 的 `if(WIN32)` 內編譯
  - `nvenc_dynamic_factory.cpp` **整檔**被 `#ifdef _WIN32` 包住，macOS 编出空 TU
  - `nvenc_dynamic_factory::get()` 在 `src/` **零呼叫點**（只有測試）
  - macOS 编碼走 `vt_encoder`
  - **保留** `nvenc_encoder.h` 與 `nvenc_config.h`（`video.cpp:35`、`config.h:17` 仍 include）
- **`third-party/nvfbc/`**：`src/`、`tests/`、`cmake/` 零引用
- **`scripts/linux_build.sh`**：1,072 行，`.github/`、`scripts/`、`cmake/`、`CMakeLists.txt` 皆無引用；Linux 平台已不存在

### 移除 dead CMake modules 與 no-op blocks

- **零 `find_package` 呼叫**：`FindLIBCAP`、`FindLIBDRM`、`FindSystemd`、`FindWayland`
- **只被 `UNIX AND NOT APPLE` 內的 guard 使用**：`FindLibva`（`ffmpeg.cmake:205`）、`FindUdev`（`tests/CMakeLists.txt:93`）
- **無人 include**：`dependencies/glad.cmake`、`libevdev_Sunshine.cmake`
- **APPLE 下所有分支都被跳過，是 no-op**：`dependencies/nv_codec_headers.cmake`（`common.cmake:128` 無條件 include）
- **整檔內容都在 `if(WIN32)` 內**：`prep/static_qt.cmake`（`CMakeLists.txt:86` 無條件 include）
- **include 不存在的檔**：`macros/common.cmake:6,13` 的 `macros/windows.cmake`、`macros/linux.cmake`
- **零讀取**：`options.cmake:31` 的 `CUDA_FAIL_ON_MISSING`
- **no-op**：`targets/common.cmake:120-131` 的 ViGEmClient 區塊，因 `vigemclient_SOURCE_DIR` 从未被 `CPMGetPackage` 設定
- 每項移除都要用 configure 跑一次驗證

### 精簡 stale platform docs、歸檔重複的 latency audit

- **`docs/building.md`**
  - Linux（83-121）、Windows（175-238）、FreeBSD（40-82）描述此 fork **做不到的建置**
  - `packaging/` 目錄已刪（`git ls-files packaging` 回 0）
  - `special_package_configuration.cmake` 的 configure_file 目標全部不存在
  - **只有 macOS 段（122-174）還有效**
- **`docs/macos_latency_audit{,_review,_thread}.md`**
  - 共約 285 KB，記錄**同一份**舊 audit
  - 基準是 `ae2cd04b`，行號已過期
  - 建議保留主 audit、歸檔其餘兩份

## 不用動

- **appcast 無簽名的偵測已經響了** —— `release.yml` 的 python 斷言逐項檢查 `sparkle:edSignature`
- **merge-appcast 的 arm64 優先序** —— 已收斂
- **圖示重产** —— 已收斂
- **三秒 shutdown 上限** —— 已收斂
- **`git describe` 的 exclude 模式本身** —— 實測 `v1.0.5`、`v2.0.0` 與 upstream 四位数年份 tag 都正確区分

## 過度投入

- **CI 的 tray 截圖 artifact**
  - `ci-macos.yml` 每次都上傳 `build/tests/screenshots`
  - 但視觉測試是 opt-in，註解自己寫「空目錄是正常結果」
  - 等於**常年在上傳空資料夹**
- **coverage artifact**
  - gcovr 產出後只上傳，**無阈值也無消費者**
  - `coverage/lcov.info` 對所有 Vue 檔都是 0%
- **五個 cmake-build 目錄約 5.3 GB**
  - 含 `-rebase-check`、`-vtpoc`、`-werror`
  - 清 disk 不影響程式品質，**不要当任務排**