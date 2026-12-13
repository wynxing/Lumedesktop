# Lume Desktop v2 Milestone 4 Acceptance Report (Issue #9)

- Branch baseline: `main` (`340e278772f96a6a6b502e4dd4130a6372cccb75`, `tools/bench/bench-baseline.json`, measured `2026-12-06`)
- M4 verification build: `feat/issue-9-widget-engine-taskbar` (on `rewrite/native-v2`, verified on `yumiw` `2026-12-14`)

## 1. Architecture Summary (M0 -> M4)

- **M1 (Issues #3, #4)**: Retired Node.js 24 `music-runtime` (2,940 files) and external `LumeMusicHost.exe` / `LumeIconHost.exe`; unified music auth/playback/icon extraction in-process.
- **M2 (Issues #5, #6)**: Retired WebView2 (`msedgewebview2.exe`), React/Three.js UI/visualizers, replaced with retained Direct2D + DirectComposition native UI, `md4c` notes, and precompiled D3D11 + HLSL visualizer.
- **M3 (Issues #7, #8)**: Consolidated `LumeGlass.dll` into single-thread `GlassScheduler` + 1/4-res `SharedDesktopBackdrop` + DWM popups, and added native Media Foundation `IMFMediaEngine` + DComp hardware video wallpaper (`mpv.exe` optional fallback).
- **M4 (Issue #9 + Issue #8 fixes)**:
  - Unified all 13 desktop widgets under `lume::widget::WidgetDescriptor`, single-file `widgets.json` (`WidgetBundleStore`) with transparent legacy fallback/migration, and shared `WidgetShell` + `WidgetInstances` bundle/color helpers.
  - Replaced taskbar 1Hz temp-file polling and fixed `Sleep(100)` XAML waits with `FindFirstChangeNotificationW` directory signals and WinEvent notifications.
  - Pruned disabled `diagnostics::FeatureEnabled == false` plumbing, obsolete phase/page scripts, and fixed the 3 Issue #8 review items (`stopping` atomic, `CallbackByteStream::Close` synchronization, `SelfCheck` wording/empty-dir guard).

## 2. Quantitative Comparison (`yumiw`)

| Metric | `main` Baseline (M0) | `rewrite/native-v2` (M4) | Delta |
| :--- | :--- | :--- | :--- |
| Repo SLOC (`cpp_h + js_family`, incl. vendor) | `1,197,873` lines (`4,945` files) | `249,087` lines (`1,023` files) | **-79.21%** |
| JS-family SLOC | `957,459` lines (`3,924` files) | `1,707` lines (`22` files, test/tooling only) | **-99.82%** |
| Non-test Self-authored C++/HLSL (`apps+core+platform`) | vs `240,414` C/C++ | `125,682` lines (`684` files) | **-47.7%** vs C++ |
| `msedgewebview2.exe` processes | `6` | **`0`** | **-100%** |
| Default launch Working Set (`10s` settle) | `474.5 MB` (`497,594,368` B) | **`67.5 MB`** | **-85.8%** |
| Default launch Private Bytes (`10s` settle) | `387.5 MB` (`406,286,336` B) | **`68.4 MB`** | **-82.3%** |
| `--tray-only` Working Set / Private (`8s` settle) | `34.3 MB` WS / `40.7 MB` Priv | **`38.8 MB` WS / `11.2 MB` Priv** | Priv **-72.5%** |
| Interactive child processes | `6` (`msedgewebview2`) | **`0`** | **-100%** |
| `release` artifact directory size | `1,757,966,485` B (`~1.64 GB`) | `894,684,606` B (`~853 MB`) | **-49.1%** |
| Default CTest pass rate | `192 / 294` (`65%`, `595.6s`) | `1 / 1` (`lume-v2-tests`, `8.67s`) + `9 / 9` targeted legacy | **100%** |

## 3. Probe & Test Results (`yumiw` Session 0 & Session 1)

- **MSVC `windows-release -j 4`**: Exit `0`, `0` warnings, `0` errors (`LumeShell.exe` `10,785,792` B, `LumeGlass.dll` `973,312` B, `lume-v2-tests.exe` `4,237,312` B).
- **`lume-v2-tests` (Session 0)**: `ctest` `1/1 Passed (8.48s)`, direct exit `0`: `native-startup ready elapsedMs=0`, `widget-engine descriptors=13 bundleEntries=4 singleFile=1`, `taskbar-event-sync dirSignal=1 runtimeShutdown=1`.
- **`lume-v2-tests` (Session 1)**: `ctest` `1/1 Passed (8.67s)`, direct exit `0`:
  - `shared-kawase users=8 threads=1 sharedBackdropPx=129600 perScenePx=0 captures=1 icons=1`
  - `native-mf-wallpaper backend=mf hw=1 dcomp=1 frames=14 time=0.453 cpuPct=0.574871`
  - `visualizer-renderer gpuBytes=1159296 nonZeroPx=9307 switch12Ms=6`
  - `widget-engine descriptors=13 bundleEntries=4 singleFile=1`
  - `taskbar-event-sync dirSignal=1 runtimeShutdown=1`
- **Targeted Legacy Regression (Session 1, temp `LUME_BUILD_LEGACY_TESTS=ON`)**: `9/9` passed (`EXIT 0`): `lume-widget-instances-test`, `lume-almanac-session-test`, `lume-performance-session-test`, `lume-widget-session-common-test` (`19008` cases), `lume-taskbar-controller-test`, `lume-taskbar-runtime-test`, `lume-taskbar-session-test`, `lume-diagnostic-report-test`, `lume-mpv-process-controller-test`.
- **Session 1 `LumeShell.exe` Smoke**: `new_dumps=0`; all self-checks `ok` (runtime, wallpaper, helpers, gpu-decode) except `TranslucentTB.exe` host conflict check; zero error state fields across modules.

## 4. Open Notes

- **Static idle memory vs 15 MB stretch goal**: Removing WebView2 cut default interactive Working Set by **85.8%** (`474.5 MB` -> `67.5 MB`) and reduced `--tray-only` Private Bytes to **`11.2 MB`** (`38.8 MB` WS); keeping the D2D/DComp management window open at idle occupies `~67.5 MB` WS (`68.4 MB` Private) due to D3D/D2D graphics heaps and in-process font/module mappings.
- **Static layer boundaries (`source-boundaries-test.mjs`)**: Zero new violations, zero cycles, zero unresolved includes; pre-existing M1 edge `platform/windows/music_host_client.cpp -> apps/music-host/music_host_runtime.h` remains unchanged.
