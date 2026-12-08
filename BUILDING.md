# 构建说明

只支持在 Windows x64 上构建，产物是 x64 程序。以下版本是官方构建实际使用的版本；更新的版本通常也可以，
但不保证与官方安装包逐字节一致。

## 1. 环境

| 工具 | 官方构建版本 | 说明 |
|---|---|---|
| Windows | 10 / 11 x64 | |
| Visual Studio 2022 Build Tools | MSVC 14.44（cl 19.44.35227） | 安装“使用 C++ 的桌面开发”工作负载，包括 MSVC x64/x86 生成工具、Windows SDK、C++ CMake 工具 |
| Windows SDK | 10.0.26100.0 | 需包含 C++/WinRT 头文件（`cppwinrt/winrt/Windows.Graphics.Capture.h`），材质模块要用 |
| CMake | 3.25 或更高（官方用 4.3.2） | |
| Ninja | 1.13.2 | 或使用 Build Tools 自带的 Ninja |
| PowerShell | Windows PowerShell 5.1 或 PowerShell 7 | 构建材质 DLL、打包脚本 |
| Inno Setup | 6.x | 只用于生成安装程序（可选） |
| innounp | 任意版本 | 打包脚本用它解开安装包做校验（可选） |

构建纯本地执行，不下载 WebView2 SDK 或 Node.js 运行时；所有设置页、音乐库、壁纸页与 Markdown 便签界面均由原生 DirectComposition / Direct2D / DirectWrite 渲染。

## 2. 编译

在 “x64 Native Tools Command Prompt for VS 2022”（或先运行 `vcvars64.bat`）里，进入本仓库根目录：

```bat
chcp 65001
cd native-rebuild
cmake --preset windows-release
cmake --build --preset windows-release
```

`chcp 65001` 让 Ninja 正确识别中文系统下编译器的依赖输出，建议保留。

产物在 `build-artifacts/native-rebuild/release/`（与 `native-rebuild/` 同级）。主要文件：

- `LumeShell.exe`：主程序；`LumeLauncher.exe`：启动器
- `LumeMinimizeHost*.exe`：辅助进程。音乐播放与图标提取在 `LumeShell.exe` 内，不再另建 `LumeMusicHost.exe`、`LumeIconHost.exe`
- `LumeGlass.dll`：材质；`lume-mpv-stream.dll`：mpv 插件
- `ui/assets/` 与 `ui/music-visualizers/`：原生小组件字体/图标/提示音及 3D 歌词资源；`taskbar-runtime/`：任务栏核心

直接运行 `LumeShell.exe` 即可启动。壁纸播放还需要 mpv：把 `mpv.exe`（及其 `d3dcompiler_43.dll`）
放到 `build-artifacts/native-rebuild/wallpaper-runtime/`，或从已安装的 Lume 目录的 `wallpaper-runtime/` 复制。

## 3. 测试

```bat
ctest --preset windows-release
```

`ctest --preset windows-release` 默认只运行精简核心回归 `lume-v2-tests`。需要完整旧版验收探针时，在 configure 阶段加上 `-DLUME_BUILD_LEGACY_TESTS=ON`：

```bat
cmake --preset windows-release -DLUME_BUILD_LEGACY_TESTS=ON
cmake --build --preset windows-release
ctest --preset windows-release
```

部分测试依赖真实桌面会话与显卡硬件（DirectComposition / LumeGlass），在无桌面会话中会回落或跳过。

## 4. 生成安装程序（可选）

在线音乐协议由 `native-rebuild/platform/windows/music_providers/` 中的原生代码提供，安装包不再携带 Node.js 运行库。

需要 Inno Setup 6 和 innounp。默认在 `%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe` 和 WinGet 的 innounp 位置查找，
也可以用环境变量 `LUME_ISCC`、`LUME_INNOUNP` 指定。还需要上一节提到的 `wallpaper-runtime/mpv.exe`。

打包脚本要求源码在一个干净的 git 工作区里（它记录源码提交号）。在仓库根目录先 `git init` 并提交一次，然后：

```bat
cd native-rebuild
powershell -NoProfile -ExecutionPolicy Bypass -File .\tests\scripts\package-original-pages.ps1 ^
  -IncludeWallpaperValidationRuntime -WallpaperValidationOnly -VerificationMode Quick -OutputDirectory <输出目录>
```

## 5. 目录结构

| 目录 | 内容 |
|---|---|
| `native-rebuild/apps/` | 各程序入口：shell（主程序）、launcher 等 |
| `native-rebuild/core/` | 与平台无关的模型与逻辑（含 `md4c` Markdown 解析与紧凑繁简转换） |
| `native-rebuild/platform/windows/` | Windows 实现：原生 Direct2D 窗口、壁纸、任务栏、组件、材质、音乐协议 |
| `native-rebuild/ui/assets/` | 原生组件使用的字体、图标与提示音资源（其余 `ui/music-visualizers/` 待 Issue #6 原生替换） |
| `native-rebuild/vendor/` | 随附的第三方代码与运行时 |
| `native-rebuild/tests/` | `v2` 核心单测、传统单元测试与打包脚本 |
| `native-rebuild/packaging/` | Inno Setup 安装脚本 |
| `native-rebuild/cmake/` | CMake 模块 |
