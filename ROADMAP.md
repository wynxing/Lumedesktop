# Lume Desktop v2 激进轻量重写 Roadmap (`rewrite/native-v2`)

> 目标：在保持核心桌面体验（壁纸、桌面组件、Dock/启动台、灵动岛、任务栏、音乐播放与歌词）的前提下，通过消除多运行时进程堆叠、WebView2/Node.js 重栈与逐组件 WGC 抓屏，实现：
> - **静态常驻后台内存**：从实测默认 474.5 MB（其中 `msedgewebview2 ×6` 占 393.6 MB）压至 **≤ 15 MB**
> - **动态视频壁纸总内存**：压至 **~40–70 MB**（受硬解纹理池物理下限约束）
> - **冷启动 / 页面弹出 / 状态同步延迟**：从百毫秒–秒级压至 **≤ 30 ms / 微秒级**（20–100×+）
> - **自研与胶水代码量**：较 `main` 减少 **≥ 55%**

---

## 1. 基线体量诊断（基于 `main` 快照 `340e2787` 与 PR #1 实测）

- **源码统计**：C/C++ `1,021` 文件 / `240,414` 行；JS 家族 `3,924` 文件 / `957,459` 行（含 vendor）。
- **构建体积**：`build-artifacts/native-rebuild/release` 共 `1,757,966,485` 字节（含测试产物，全量编译 `743.2s`）；`LumeShell.exe` `10,338,816` 字节。
- **`ctest` 基线**：`294` 用例，`192` 通过 / `102` 失败（`595.6s`，含 3 超时，多数源于无头会话测桌面/WebView 及缺 `mpv.exe`）。
- **交互桌面实测（Working Set / Private Bytes）**：
  - `--tray-only`（无 WebView）：`34.3 MB / 40.7 MB`（224 ms）
  - 默认启动（含 `msedgewebview2 ×6`）：**`474.5 MB / 387.5 MB`**（`msedgewebview2 ×6` 占 `393.6 MB / 339.2 MB`）
  - 打开设置页：**`380.2 MB / 385.0 MB`**（217 ms，`msedgewebview2 ×6` 占 `313.0 MB / 338.0 MB`）

---

## 2. 协同开发与审查流程

- **分支规范**：
  - `main`：保持原版只读基线，禁止直接改动。
  - `rewrite/native-v2`：重写的集成主干分支。
  - 每个 Issue 从 `rewrite/native-v2` 拉独立子分支 `feat/issue-<N>-<slug>`，提 PR 合入 `rewrite/native-v2`。
- **构建与实测主机**：`yumiw`（Windows 11 Build 26300，RTX 4050 + Intel UHD，VS 2022 MSVC `14.44.35207` + Windows SDK `10.0.26100.0` + CMake + Ninja + Node `24.15.0`，工作目录 `E:\devs\Lumedesktop`）。
  - 注意：`yumiw` 空闲物理内存较紧张，编译时限制并行度（如 `-j 4`），避免 OOM。
- **角色分工**：
  - **高难架构 / 前端原生自绘 UI（D2D/D3D11/HLSL/媒体管线）**：由主力模型或开发者亲自负责。
  - **边界清晰的机械构建/裁剪/合并任务**：交由 `@构建助手` 执行（需提供精确文件路径、构建命令与验收指标）。
  - **门禁审查**：所有子分支 PR 合并前交由 `@审查助手` 复核（核对 Diff 范围、句柄/内存泄漏风险、`yumiw` 编译与测试实测日志），通过后再合并入 `rewrite/native-v2`。

---

## 3. Milestone 与 Issue 拆解

### Milestone 0：基线采集与极简工程骨架（已完成）

- [x] **Issue #1｜在 `yumiw` 采集原版性能与内存基线（Benchmark Harness）**（PR #1 已合入）
  - 已产出 `tools/bench/measure-baseline.ps1` 与 `tools/bench/bench-baseline.json`。

- [x] **Issue #2｜清理仓库冗余体量与重构构建工程**（PR #2 已合入）
  - 删除 `showcase/`（释放 `118.7 MB`）；默认 `LUME_BUILD_LEGACY_TESTS=OFF` 跳过近 300 个 Legacy 测试 EXE 并新增 `lume-v2-tests`（`ctest` 1/1 通过）；`windows-release` 干净重编耗时由 `743.2s` 降至 `374.3s`，`release` 目录由 `1.64 GB` 降至 `831.8 MB`（`14` 个 `.exe`）。

### Milestone 1：彻底消灭外部重型运行时（Node.js 与辅助宿主）

- [x] **Issue #3｜下线 Node.js 24 `music-runtime`，统一收口音乐协议到原生层**（PR #4 已合入）
  - 彻底删除 `native-rebuild/music-runtime/` 全部 2,940 个文件及废弃 Folia 运行时代码/文档；通过 Windows CNG `BCRYPT_ECDSA_P256_ALGORITHM` + `WinHTTP` 在 `qishui_account.cpp`、`music_online_provider.cpp`、`music_online_lyrics.cpp` 完整实现汽水音乐鉴权、目录、歌词与音频解析；`lume-v2-tests`、15 项音乐单元测与 Session 1 `--tray-only`（`ws_mb=39.56`、`child_procs=0`、`new_nodes=0`）通过。

- [x] **Issue #4｜合并 `LumeMusicHost.exe`、`LumeIconHost.exe` 与全曲二次解码**（PR #3 已合入）
  - 删除 `apps/music-host/main.cpp`、`platform/windows/organizer/organizer_icon_host.cpp` 与 `platform/windows/music_score_source.{h,cpp}`；音频播放与图标提取收归 `LumeShell.exe` 内进程运行（单一可复用 STA 提取线程 + 启动目标 4 路并发上限）；`release` 降至 `12` 个 `.exe`，`LumeShell.exe` `10,310,144` 字节，`ctest` 1/1（`lume-v2-tests` `3.04s`）及 `lume-organizer-icon-host-test` / `lume-organizer-icons-test` 通过。

### Milestone 2：核心瘦身——彻底移除 WebView2，全原生自绘 UI

- [ ] **Issue #5｜Direct2D + DirectWrite 自绘 UI 替代 WebView2 管理器、设置页与便签**（原生 UI 已完成：PR #5/#6/#7 已合入；内存验收未达标）
  - **分工**：`主力/开发者`（前端 UI 原生重写）
  - **内容**：废除 `webview_page_window.cpp`、`webview_process_memory.cpp`、`webview2_runtime.cpp`、WebView2 SDK 与所有前端页面 JS/HTML/CSS；基于 DirectComposition + Direct2D 实现轻量保留模式控件库（导航、卡片、虚拟滚动壁纸/歌单列表、开关/滑块、基于 `md4c` 的极简 Markdown 便签与百 KB 级紧凑繁简词表）；窗口关闭即释放 D2D 位图与页面态。
  - **验收**：进程中 0 个 `msedgewebview2.exe`（已达成）；打开设置页耗时 < 30 ms；静态壁纸+常规组件后台常驻总内存 ≤ 15 MB（当前 Session 1 `LumeShell` 静置实测 `70.1 MB`，需在 Milestone 3–4 合并共享模糊渲染、Media Foundation 壁纸与统一组件宿主后追平 ≤ 15 MB）。

- [ ] **Issue #6｜原生 D3D11 + HLSL 重写 3D 歌词与音乐可视化**（原生实现已完成：PR #8 已合入；真实音乐页 60/120Hz 播放冒烟待实测）
  - **内容**：彻底删除原 `ui/music-visualizers/`（Three.js / PixiJS / React / R3F 等），迁移 Folia 许可至 `native-rebuild/licenses/`；实现 `core/music/visualizer_engine.{h,cpp}`、构建期预编译着色器 `lume-compile-visualizer-shaders`（`visualizer_core.hlsl`，`LumeShell.exe` `dumpbin` 无 `d3dcompiler` 运行时依赖）、固定 `1024×1024` `R8_UNORM` DirectWrite 字形图集 `DirectWriteGlyphAtlas` 与 `MusicVisualizerRenderer`，集成至 `NativePageWindow` 音乐→歌词舞台（已登记 `0x6ec` VBlank 帧驱动）。
  - **验收**：`lume-v2-tests` / 离屏 WARP 实测通过（`gpuBytes=1159296` ≈ `1.1 MB` < `20 MB`、`nonZeroPx=9307`、连续 12 次切歌 `9–12 ms`、`ctest` `6.69–7.25s`）、探针 `134/134` 匹配；Session 1 无参数管理窗（`ready elapsedMs=0`、`dcomp=1`、`70.2 MB`）与 `--tray-only`（`38.5 MB`）无崩溃通过；真实音乐页 60/120Hz 播放稳帧尚待交互桌面实测。

### Milestone 3：渲染与壁纸管线大一统

- [x] **Issue #7｜重构 `LumeGlass.dll` 为单共享模糊合成管线**（PR #9 已合入；DWM Acrylic 弹窗桌面目视与 DXGI 显存实测待后续确认）
  - **分工**：`主力/开发者`
  - **内容**：在 `material_engine.cpp`、`shared_backdrop.h`、`dwm_backdrop.h` 实现单线程 `GlassScheduler`、直传静态壁纸纹理 + 1/4 分辨率 Dual Kawase Blur 共享背景（`SharedDesktopBackdrop`）及悬浮弹窗原生 DWM Acrylic（`DwmPopupSurface`），保留被非桌面窗遮挡时的单组件 `GlassScene` 回退路径与孤儿窗口销毁回收。
  - **验收**：`lume-v2-tests`（Session 0/1 `ctest` 1/1，Session 1 实测 8 桌面组件 `threads=1 sharedBackdropPx=129600 perScenePx=0 captures=1` + 孤儿销毁回归）、`lume-native-material-test`（8 桌面组件 + 1 DWM 弹窗 `threads=1`，共享背景缓冲较回退路径减少 `88.94%`：691,200 B 对比 6,247,765 B，抓屏 12→1；含遮挡回退路径 `perScenePx=1171456`）、`lume-widget-layer-stress-test`（24 次切换 / 280 采样）与 Session 1 `LumeShell` 冒烟（`--tray-only` 38.9 MB、管理窗 69.7 MB、0 新转储）全部通过；非阻塞注记：88.94% 为表面像素缓冲模型而非实时 DXGI 显存计数器，静态壁纸尚存 2 份 CPU 副本，DWM Acrylic `BLACK_BRUSH` 客户区透明度待桌面目视复核。

- [ ] **Issue #8｜原生 Media Foundation 硬解壁纸引擎（`mpv.exe` 退居可选）**（核心引擎已完成：PR #10 已合入；真实桌面 1080p/4K HEVC 常驻内存与目视复核待实测）
  - **分工**：`主力/开发者`
  - **内容**：新增 `platform/windows/wallpaper/mf_video_player.{h,cpp}`：动态加载 `mfplat.dll`，实现 `CallbackByteStream`（`IMFByteStream` 异步/分块回调读流，加密 `.apk` 壁纸零落盘/零管道/零 HTTP 播放）、`ID3D11Device`（`VIDEO_SUPPORT`）+ `IMFDXGIDeviceManager` + `IMFMediaEngine`/`IMFMediaEngineEx` -> `IDXGISwapChain1` + DirectComposition Visual（Session 0 无头模式退化离屏纹理）、高精 waitable timer（平衡 30 Hz / 正常 60 Hz / 暂停 `INFINITE`）与 GPU Staging 读回导出 JPEG；`MpvProcessController` / `WallpaperSession` / `SelfCheck` 改为优先走 MF、`mpv.exe` 仅在不受支持时可选兜底。
  - **验收**：`windows-release -j 4` 编译 0 warning / 0 error；`yumiw` PR #10 head 干净 worktree 及主工作区 `lume-v2-tests` Session 0（`ctest` 1/1，`dcomp=0 frames=14 cpuPct≈0.57–0.86%`）与 Session 1（`ctest` 1/1，`dcomp=1 frames=14–15 streamBytes=15390 jpegBytes≈1595 cpuPct≈0.57–0.86%`、`0` 个子进程）全过，临时 legacy 构建 `lume-wallpaper-session-test`（32 项 0 失败）与 `lume-mpv-process-controller-test`（Session 1 `0 failures`）全过；Session 1 `LumeShell.exe` 冒烟（`--tray-only` 40.3 MB / 431 ms，管理窗 70.4 MB / 453 ms，`0` 新转储）通过。非阻塞待跟进：1) 真实桌面 1080p/4K MP4/HEVC 常驻 ~40–70 MB 与视觉实测；2) `Impl::stopping` 改为原子或加锁、以及 `CallbackByteStream::Close()` 与 `Read()` 间互斥；3) `SelfCheck` 状态文案区分“引擎可用”与“硬件解码”；4) 明确 `lume-mpv-process-controller-test` 需运行在交互会话。

### Milestone 4：数据驱动引擎，彻底完成代码减半

- [ ] **Issue #9｜13 个桌面组件收口为统一 Data-Driven Widget Engine + 任务栏轻量集成**
  - **分工**：`核心抽象：主力/开发者`；`批量迁移各组件：适合 @构建助手`
  - **内容**：把时钟、日历、待办、性能、频谱、番茄钟、倒数日、纪念日、天气、黄历、桌面收纳、音乐挂件、便签统一为同一套 `WidgetDescriptor + 单文件紧凑存储 + 统一 D2D 窗口宿主`；任务栏去除临时文件轮询改为事件同步；清理冗余诊断与过期测试代码；对比 Issue #1 `bench-baseline.json` 出具最终验收报告。
  - **验收**：自研源码总量较 `main` 减少 **≥ 55%**；全部验收测试通过并产出前后对比报告。
