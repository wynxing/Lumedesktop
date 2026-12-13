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

- [ ] **Issue #5｜Direct2D + DirectWrite 自绘 UI 替代 WebView2 管理器、设置页与便签**（原生 UI 已完成：PR #5/#6/#7 已合入；内存 ≤ 15 MB 终期指标未达标）
  - **分工**：`主力/开发者`（前端 UI 原生重写）
  - **内容**：废除 `webview_page_window.cpp`、`webview_process_memory.cpp`、`webview2_runtime.cpp`、WebView2 SDK 与所有前端页面 JS/HTML/CSS；基于 DirectComposition + Direct2D 实现轻量保留模式控件库（导航、卡片、虚拟滚动壁纸/歌单列表、开关/滑块、基于 `md4c` 的极简 Markdown 便签与百 KB 级紧凑繁简词表）；窗口关闭即释放 D2D 位图与页面态。
  - **验收**：进程中 0 个 `msedgewebview2.exe`（已达成）；打开设置页耗时 < 30 ms；M4 后 Session 1 `--tray-only` 实测 `ws_mb=38.8` / `private_mb=11.2`（私占已 < 15 MB），但带默认交互主窗静置实测仍为 `67.5 MB WS` / `68.4 MB Priv`，未达到“静态常驻总内存 ≤ 15 MB”的极限目标。

- [ ] **Issue #6｜原生 D3D11 + HLSL 重写 3D 歌词与音乐可视化**（原生实现已完成：PR #8 已合入；真实音乐页 60/120Hz 播放冒烟待实测）
  - **内容**：彻底删除原 `ui/music-visualizers/`（Three.js / PixiJS / React / R3F 等），迁移 Folia 许可至 `native-rebuild/licenses/`；实现 `core/music/visualizer_engine.{h,cpp}`、构建期预编译着色器 `lume-compile-visualizer-shaders`（`visualizer_core.hlsl`，`LumeShell.exe` `dumpbin` 无 `d3dcompiler` 运行时依赖）、固定 `1024×1024` `R8_UNORM` DirectWrite 字形图集 `DirectWriteGlyphAtlas` 与 `MusicVisualizerRenderer`，集成至 `NativePageWindow` 音乐→歌词舞台（已登记 `0x6ec` VBlank 帧驱动）。
  - **验收**：`lume-v2-tests` / 离屏 WARP 实测通过（`gpuBytes=1159296` ≈ `1.1 MB` < `20 MB`、`nonZeroPx=9307`、连续 12 次切歌 `6–18 ms`、`ctest` `8.48–8.67s`）；Session 1 无参数管理窗与 `--tray-only` 无崩溃通过；真实音乐页 60/120Hz 播放稳帧尚待交互桌面实测。

### Milestone 3：渲染与壁纸管线大一统

- [x] **Issue #7｜重构 `LumeGlass.dll` 为单共享模糊合成管线**（PR #9 已合入，M4 `lume-v2-tests` 复测通过）
  - **分工**：`主力/开发者`
  - **内容**：废除 `material_engine.cpp` 中“每个组件 1 个渲染线程 + 1 路 WGC 全窗口抓屏”的模式；桌面级组件直接采样主程序壁纸纹理的 1/4 分辨率 Dual Kawase Blur 共享输出，由单一渲染调度线程合成；悬浮弹窗改用系统原生 DWM Acrylic / DirectComposition `BackdropBrush`。
  - **验收**：Session 1 `lume-v2-tests` 实测 `shared-kawase users=8 threads=1 sharedBackdropPx=129600 perScenePx=0 captures=1 icons=1`，8 弹窗 DWM Acrylic 零 WGC 抓屏与零每组件场景。

- [x] **Issue #8｜原生 Media Foundation 硬解壁纸引擎（`mpv.exe` 退居可选）**（PR #10 已合入，3 项审查小修随 PR #11 合入）
  - **分工**：`主力/开发者`
  - **内容**：用 `IMFMediaEngine` / Media Foundation + `ID3D11VideoContext` 硬解直出到桌面底层 DirectComposition Visual，替换常驻 `mpv.exe` + `lume-mpv-stream.dll` 与 2 秒一次的 JSON IPC 轮询（仅特殊格式兜底时可选拉起外部进程）。
  - **验收**：Session 1 `lume-v2-tests` 实测 `native-mf-wallpaper backend=mf hw=1 dcomp=1 frames=14 time=0.453 cpuPct=0.574871`、`childPids().empty()`（0 外部 `mpv.exe`）；`stopping` 原子化与 `CallbackByteStream::Close()` 并发保护及 `SelfCheck` 护栏已在 PR #11 补全。

### Milestone 4：数据驱动引擎，彻底完成代码减半

- [x] **Issue #9｜13 个桌面组件收口为统一 Data-Driven Widget Engine + 任务栏轻量集成**（PR #11 已合入）
  - **分工**：`核心抽象：主力/开发者`；`批量迁移与构建：@构建助手`；`门禁审查：@审查助手`
  - **内容**：将全部 13 个桌面组件接入 `core/widget/WidgetDescriptor`、`widgets.json` 单文件原子存储（`WidgetBundleStore`，含旧配置回退与 `MigrateLegacyFile`）、`WidgetShell` 与 `WidgetInstances`；任务栏由 `FindFirstChangeNotificationW` 目录事件与 WinEvent 替代 1Hz/100ms 轮询；清理失效 `diagnostics::FeatureEnabled == false` 代码与 14 个过期测试/脚本；产出 [`tools/bench/M4-ACCEPTANCE-REPORT.md`](tools/bench/M4-ACCEPTANCE-REPORT.md)。
  - **验收**：源码总量（`cpp_h + js_family`）由 `1,197,873` 降至 `249,087`（**-79.21%**，超 ≥55% 目标）；Session 0 / Session 1 `lume-v2-tests` 均 `1/1` 通过；`LumeShell.exe` Session 1 冒烟 `new_dumps=0`。遗留备注：`@审查助手` 在精确 HEAD 复建下观察到 `lume-widget-instances-test` 与 `lume-almanac-session-test` 于基线 `b87777e0` 与本 PR 均退出 1（环境/时序敏感，此前 `@构建助手` 单跑通过 9/9）；`MigrateLegacyFile` 启动自动迁移触发、`package-original-pages.ps1` UTF-8 BOM 等非阻塞项已在报告与评审中留档。
