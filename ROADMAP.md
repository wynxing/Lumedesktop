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

### Milestone 0：基线采集与极简工程骨架

- [x] **Issue #1｜在 `yumiw` 采集原版性能与内存基线（Benchmark Harness）**（PR #1 已合入）
  - 已产出 `tools/bench/measure-baseline.ps1` 与 `tools/bench/bench-baseline.json`。

- [ ] **Issue #2｜清理仓库冗余体量与重构构建工程**
  - **分工**：`适合 @构建助手`
  - **内容**：在 `rewrite/native-v2` 清理非运行时历史源码快照与演示大文件（`showcase/`、`ui/tests/`、`ui/music-visualizers/*/source|src` 等，不删当前运行时依赖的页面与第三方许可证）；增加 `LUME_BUILD_LEGACY_TESTS` 选项（默认 `OFF`）跳过近 300 个重型 Legacy 独立 EXE，新增轻量单入口 `lume-v2-tests` 作为默认 `ctest` 核心回归。
  - **验收**：`cmake --preset windows-release` 干净编译通过，`ctest --preset windows-release` 100% 通过；记录相比基线（`743.2s` / `1.64 GB`）的编译耗时与产物大小缩减数据。

### Milestone 1：彻底消灭外部重型运行时（Node.js 与辅助宿主）

- [ ] **Issue #3｜下线 Node.js 24 `music-runtime`，统一收口音乐协议到原生层**
  - **分工**：`主力/开发者`（涉及在线协议签名与加密适配）
  - **内容**：移除 `native-rebuild/music-runtime/`、`folia_music_runtime.cpp` 与 `folia_runtime_download.cpp`；保留并精简 `platform/windows/music_online_provider.cpp` 与 `music_providers/`（`WinHTTP` + Windows CNG `bcrypt`），补齐汽水音乐适配（如需热更算法层，仅可嵌入 < 600 KB QuickJS 跑纯计算，禁止 `jsdom` 与本地 HTTP server）。
  - **验收**：运行期进程树中 `node.exe` 数为 0；登录、搜索、歌单、歌词、播放 URL 解析全部可用。

- [ ] **Issue #4｜合并 `LumeMusicHost.exe`、`LumeIconHost.exe` 与全曲二次解码**
  - **分工**：`适合 @构建助手`（明确模块边界后迁入）
  - **内容**：删除 `apps/music-host/`、`platform/windows/organizer/organizer_icon_host.cpp` 与 `platform/windows/music_score_source.cpp`；将 WASAPI/Media Foundation 音频播放迁入主进程高优先级音频线程，音符律动直接复用解码 PCM 环形缓冲做 FFT；图标提取迁入主进程 IO 线程池 + 本地磁盘/内存 LRU 缓存。
  - **验收**：音乐播放与桌面收纳正常运行；不再生成或拉起 `LumeMusicHost.exe` 与 `LumeIconHost.exe`。

### Milestone 2：核心瘦身——彻底移除 WebView2，全原生自绘 UI

- [ ] **Issue #5｜Direct2D + DirectWrite 自绘 UI 替代 WebView2 管理器、设置页与便签**
  - **分工**：`主力/开发者`（前端 UI 原生重写）
  - **内容**：废除 `webview_page_window.cpp`、`webview_process_memory.cpp`（移除 `EmptyWorkingSet`）与 `native-rebuild/ui/`；基于 DirectComposition + Direct2D 实现轻量保留模式控件库（导航、卡片、虚拟滚动壁纸/歌单列表、开关/滑块、基于 `md4c` 的极简 Markdown 便签与百 KB 级紧凑繁简词表）；窗口关闭即释放 D2D 位图与页面态。
  - **验收**：进程中 0 个 `msedgewebview2.exe`；打开设置页耗时 < 30 ms；静态壁纸+常规组件后台常驻总内存 ≤ 15 MB。

- [ ] **Issue #6｜原生 D3D11 + HLSL 重写 3D 歌词与音乐可视化**
  - **分工**：`主力/开发者`
  - **内容**：替换 `ui/music-visualizers/`（Three.js / PixiJS / React / R3F），以原生 D3D11 管线 + 预编译 HLSL 着色器 + DirectWrite 字形图集实现 3D 歌词曲线与星河粒子效果。
  - **验收**：60/120Hz 下稳帧渲染，GPU 专用显存增量 < 20 MB，切歌无卡顿。

### Milestone 3：渲染与壁纸管线大一统

- [ ] **Issue #7｜重构 `LumeGlass.dll` 为单共享模糊合成管线**
  - **分工**：`主力/开发者`
  - **内容**：废除 `material_engine.cpp` 中“每个组件 1 个渲染线程 + 1 路 WGC 全窗口抓屏”的模式；桌面级组件直接采样主程序壁纸纹理的 1/4 分辨率 Dual Kawase Blur 共享输出，由单一渲染调度线程合成；悬浮弹窗改用系统原生 DWM Acrylic / DirectComposition `BackdropBrush`。
  - **验收**：同时开启 ≥ 8 个玻璃材质组件时，渲染线程数保持为 1，显存占用相比基线下降 ≥ 70%。

- [ ] **Issue #8｜原生 Media Foundation 硬解壁纸引擎（`mpv.exe` 退居可选）**
  - **分工**：`主力/开发者`
  - **内容**：用 `IMFMediaEngine` / Media Foundation + `ID3D11VideoContext` 硬解直出到桌面底层 DirectComposition Visual，替换常驻 `mpv.exe` + `lume-mpv-stream.dll` 与 2 秒一次的 JSON IPC 轮询（仅特殊格式兜底时可选拉起外部进程）。
  - **验收**：常规 MP4/HEVC 动态壁纸不拉起 `mpv.exe`，动态壁纸运行期总内存 ~40–70 MB、CPU < 2%。

### Milestone 4：数据驱动引擎，彻底完成代码减半

- [ ] **Issue #9｜13 个桌面组件收口为统一 Data-Driven Widget Engine + 任务栏轻量集成**
  - **分工**：`核心抽象：主力/开发者`；`批量迁移各组件：适合 @构建助手`
  - **内容**：把时钟、日历、待办、性能、频谱、番茄钟、倒数日、纪念日、天气、黄历、桌面收纳、音乐挂件、便签统一为同一套 `WidgetDescriptor + 单文件紧凑存储 + 统一 D2D 窗口宿主`；任务栏去除临时文件轮询改为事件同步；清理冗余诊断与过期测试代码；对比 Issue #1 `bench-baseline.json` 出具最终验收报告。
  - **验收**：自研源码总量较 `main` 减少 **≥ 55%**；全部验收测试通过并产出前后对比报告。
