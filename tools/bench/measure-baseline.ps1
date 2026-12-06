# Measures the original Lume Desktop main-branch baseline on this machine.
# PowerShell 5.1. Does not stop processes it did not start.
param(
    [switch]$InteractiveChild
)

$ErrorActionPreference = "Continue"
$Repo = "E:\devs\Lumedesktop"
$Release = Join-Path $Repo "build-artifacts\native-rebuild\release"
$ShellExe = Join-Path $Release "LumeShell.exe"
$BenchDir = Join-Path $Repo "tools\bench"
$OutJson = Join-Path $BenchDir "bench-baseline.json"
$LogPath = "E:\devs\lume-bench-run.log"
$BuildLog = "E:\devs\lume-build.log"
$TaskName = "LumeBaselineMeasure"

function Log([string]$Message) {
    $line = (Get-Date -Format "yyyy-MM-dd HH:mm:ss") + " " + $Message
    Add-Content -LiteralPath $LogPath -Value $line -Encoding UTF8
}

function Session-Info {
    $self = [System.Diagnostics.Process]::GetCurrentProcess().SessionId
    $explorer = Get-Process explorer -ErrorAction SilentlyContinue | Select-Object -First 1
    $explorerSession = $null
    $explorerPid = $null
    if ($explorer) {
        $explorerSession = $explorer.SessionId
        $explorerPid = $explorer.Id
    }
    return @{
        self_session = $self
        explorer_session = $explorerSession
        explorer_pid = $explorerPid
        interactive = (($null -ne $explorerSession) -and ($self -eq $explorerSession))
    }
}

if (-not $InteractiveChild) {
    New-Item -ItemType Directory -Force -Path $BenchDir | Out-Null
    $session = Session-Info
    Log ("parent session=" + $session.self_session + " explorer=" + $session.explorer_session)
    if (-not $session.interactive) {
        $loggedOn = (Get-CimInstance Win32_ComputerSystem).UserName
        if (-not $loggedOn) { $loggedOn = $env:USERDOMAIN + "\" + $env:USERNAME }
        $psExe = "C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArg = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -InteractiveChild"
        try {
            $action = New-ScheduledTaskAction -Execute $psExe -Argument $psArg
            $principal = New-ScheduledTaskPrincipal -UserId $loggedOn -LogonType Interactive -RunLevel Limited
            $trigger = New-ScheduledTaskTrigger -Once -At (Get-Date).Date.AddYears(1)
            Register-ScheduledTask -TaskName $TaskName -Action $action -Principal $principal -Trigger $trigger -Force | Out-Null
            Log ("task registered for " + $loggedOn)
            if (Test-Path -LiteralPath $OutJson) { Remove-Item -LiteralPath $OutJson -Force }
            Start-ScheduledTask -TaskName $TaskName
            $deadline = (Get-Date).AddMinutes(20)
            while ((Get-Date) -lt $deadline) {
                if (Test-Path -LiteralPath $OutJson) {
                    Start-Sleep -Seconds 2
                    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
                    Log "interactive child wrote json"
                    exit 0
                }
                Start-Sleep -Seconds 2
            }
            Log "interactive child did not finish; measuring in this session"
            Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
        } catch {
            Log ("scheduled task was not created: " + $_.Exception.Message)
        }
    }
}

New-Item -ItemType Directory -Force -Path $BenchDir | Out-Null
if (-not (Test-Path -LiteralPath $LogPath)) { New-Item -ItemType File -Path $LogPath | Out-Null }
Log "measure begin"
foreach ($existingRoot in @(Get-OurRoots)) { $script:PreexistingRoots[[int]$existingRoot] = $true }
Log ("preexisting release LumeShell count=" + $script:PreexistingRoots.Count)

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class LumeBenchWin {
    [return: MarshalAs(UnmanagedType.Bool)]
    public delegate bool EnumProc(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hWnd, StringBuilder sb, int n);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hWnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
    public delegate int EnumInt(IntPtr hWnd, IntPtr lParam);
    [DllImport("user32.dll", EntryPoint = "EnumWindows")] public static extern bool EnumWindowsInt(EnumInt cb, IntPtr lParam);
    static EnumInt keepAlive;
    public static int CountWindows() {
        int n = 0;
        keepAlive = (h, l) => { n++; return 1; };
        EnumWindowsInt(keepAlive, IntPtr.Zero);
        return n;
    }
    public static uint PidOfClass(string cls) {
        IntPtr hwnd = FindWindowW(cls, null);
        if (hwnd == IntPtr.Zero) return 0;
        uint pid;
        GetWindowThreadProcessId(hwnd, out pid);
        return pid;
    }
    public static string[] ClassesForPids(string pidList) {
        var set = new HashSet<uint>();
        if (!string.IsNullOrEmpty(pidList)) {
            foreach (var part in pidList.Split(',')) {
                uint value;
                if (uint.TryParse(part, out value)) set.Add(value);
            }
        }
        var found = new List<string>();
        keepAlive = (h, l) => {
            uint pid;
            GetWindowThreadProcessId(h, out pid);
            if (!set.Contains(pid)) return 1;
            var sb = new StringBuilder(256);
            GetClassName(h, sb, sb.Capacity);
            var name = sb.ToString();
            if (name.Length == 0) return 1;
            var vis = IsWindowVisible(h) ? "visible" : "hidden";
            found.Add(name + "|" + vis + "|" + pid.ToString());
            return 1;
        };
        EnumWindowsInt(keepAlive, IntPtr.Zero);
        return found.ToArray();
    }
}
"@

try { Log ("desktop windows visible to this session=" + [LumeBenchWin]::CountWindows()) } catch { Log ("window enum failed: " + $_.Exception.Message) }

function Get-OurRoots {
    $roots = @()
    Get-CimInstance Win32_Process -Filter "Name = 'LumeShell.exe'" | ForEach-Object {
        if ($_.ExecutablePath -and $_.ExecutablePath.StartsWith($Release, [StringComparison]::OrdinalIgnoreCase)) {
            $roots += [int]$_.ProcessId
        }
    }
    return $roots
}

$script:PreexistingRoots = @{}
$script:OwnedExtra = @{}

function Stop-OurShells {
    $roots = @(Get-OurRoots | Where-Object { -not $script:PreexistingRoots.ContainsKey([int]$_) })
    foreach ($pidValue in $roots) {
        & taskkill.exe /PID $pidValue /T /F 2>&1 | Out-Null
    }
    foreach ($extraPid in @($script:OwnedExtra.Keys)) {
        $still = Get-Process -Id $extraPid -ErrorAction SilentlyContinue
        if ($still) { Stop-Process -Id $extraPid -Force -ErrorAction SilentlyContinue }
    }
    Start-Sleep -Seconds 2
    $left = @(Get-OurRoots | Where-Object { -not $script:PreexistingRoots.ContainsKey([int]$_) })
    foreach ($pidValue in $left) {
        Stop-Process -Id $pidValue -Force -ErrorAction SilentlyContinue
    }
    Start-Sleep -Seconds 1
}

function Get-TreePids([int]$RootPid) {
    $all = Get-CimInstance Win32_Process | Select-Object ProcessId, ParentProcessId, Name, ExecutablePath
    $byParent = @{}
    foreach ($row in $all) {
        $parent = [int]$row.ParentProcessId
        if (-not $byParent.ContainsKey($parent)) { $byParent[$parent] = @() }
        $byParent[$parent] += [int]$row.ProcessId
    }
    $seen = @{}
    $stack = New-Object System.Collections.Generic.Stack[int]
    $stack.Push($RootPid)
    while ($stack.Count -gt 0) {
        $current = $stack.Pop()
        if ($seen.ContainsKey($current)) { continue }
        $seen[$current] = $true
        if ($byParent.ContainsKey($current)) {
            foreach ($child in $byParent[$current]) { $stack.Push([int]$child) }
        }
    }
    return @($seen.Keys)
}

function Add-RelatedProcesses([int[]]$Pids, [datetime]$Since) {
    $have = @{}
    foreach ($procId in $Pids) { $have[[int]$procId] = $true }
    $extra = @()
    $rows = Get-CimInstance Win32_Process -Filter "Name = 'msedgewebview2.exe' OR Name = 'LumeMusicHost.exe' OR Name = 'LumeIconHost.exe'"
    foreach ($row in @($rows)) {
        $procId = [int]$row.ProcessId
        if ($have.ContainsKey($procId)) { continue }
        $created = $null
        if ($row.CreationDate -is [datetime]) {
            $created = [datetime]$row.CreationDate
        } elseif ($row.CreationDate) {
            try { $created = [System.Management.ManagementDateTimeConverter]::ToDateTime([string]$row.CreationDate) } catch { $created = $null }
        }
        if (-not $created -or $created -lt $Since.AddSeconds(-3)) { continue }
        $cmd = [string]$row.CommandLine
        $path = [string]$row.ExecutablePath
        $ours = $false
        if ($path -and $path.StartsWith($Release, [StringComparison]::OrdinalIgnoreCase)) { $ours = $true }
        if ($cmd -and ($cmd -like "*\Lume\WebView2*" -or $cmd -like "*Lumedesktop\build-artifacts*")) { $ours = $true }
        if (-not $ours) { continue }
        $extra += $procId
        $script:OwnedExtra[$procId] = $true
        $have[$procId] = $true
    }
    return @($Pids + $extra)
}

function Sample-Pids([int[]]$Pids) {
    $groups = @{}
    $rows = @()
    $totalWs = [int64]0
    $totalPrivate = [int64]0
    foreach ($procId in $Pids) {
        $proc = Get-Process -Id $procId -ErrorAction SilentlyContinue
        if (-not $proc) { continue }
        $name = $proc.ProcessName
        $ws = [int64]$proc.WorkingSet64
        $priv = [int64]$proc.PrivateMemorySize64
        $totalWs += $ws
        $totalPrivate += $priv
        if (-not $groups.ContainsKey($name)) {
            $groups[$name] = @{ count = 0; working_set_bytes = [int64]0; private_bytes = [int64]0 }
        }
        $groups[$name].count++
        $groups[$name].working_set_bytes += $ws
        $groups[$name].private_bytes += $priv
        $rows += @{
            name = $name
            pid = $procId
            working_set_bytes = $ws
            private_bytes = $priv
        }
    }
    $byName = @()
    foreach ($key in ($groups.Keys | Sort-Object)) {
        $item = $groups[$key]
        $byName += @{
            name = $key
            count = $item.count
            working_set_bytes = $item.working_set_bytes
            private_bytes = $item.private_bytes
        }
    }
    return @{
        process_count = @($rows).Count
        working_set_bytes = $totalWs
        private_bytes = $totalPrivate
        by_name = @($byName)
        processes = @($rows)
    }
}

function Wait-Class([int]$RootPid, [string]$ClassName, [int]$TimeoutMs) {
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $owner = [uint32]0
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        $owner = [LumeBenchWin]::PidOfClass($ClassName)
        if ($owner -ne 0) {
            $ours = ($owner -eq [uint32]$RootPid)
            if (-not $ours) {
                $row = Get-CimInstance Win32_Process -Filter ("ProcessId = " + [int]$owner) -ErrorAction SilentlyContinue
                $path = ""
                if ($row) { $path = [string]$row.ExecutablePath }
                if ($path.StartsWith($Release, [StringComparison]::OrdinalIgnoreCase)) { $ours = $true }
            }
            if ($ours) {
                return @{ found = $true; elapsed_ms = [int]$sw.ElapsedMilliseconds; owner_pid = [int]$owner }
            }
        }
        Start-Sleep -Milliseconds 200
    }
    return @{ found = $false; elapsed_ms = [int]$sw.ElapsedMilliseconds; owner_pid = [int]$owner }
}

function Start-Shell([string[]]$ArgumentList) {
    $startParams = @{
        FilePath = $ShellExe
        WorkingDirectory = $Release
        PassThru = $true
        WindowStyle = "Normal"
    }
    if ($ArgumentList -and $ArgumentList.Count -gt 0) { $startParams.ArgumentList = $ArgumentList }
    return Start-Process @startParams
}

function Measure-Scenario([string]$Name, [string[]]$ArgumentList, [string]$ReadyClass, [int]$TimeoutMs, [int]$SettleSeconds) {
    Stop-OurShells
    $before = @(Get-Process | Select-Object -ExpandProperty Id)
    $started = Get-Date
    $proc = $null
    try {
        $proc = Start-Shell $ArgumentList
    } catch {
        return @{
            name = $Name
            measured = $false
            reason = ("start failed: " + $_.Exception.Message)
        }
    }
    $ready = Wait-Class -RootPid $proc.Id -ClassName $ReadyClass -TimeoutMs $TimeoutMs
    Start-Sleep -Seconds $SettleSeconds
    $alive = Get-Process -Id $proc.Id -ErrorAction SilentlyContinue
    if (-not $alive) {
        return @{
            name = $Name
            measured = $false
            reason = "LumeShell exited before the sample"
            ready = $ready.found
            elapsed_ms = $ready.elapsed_ms
            exit_code = $(if ($proc.HasExited) { $proc.ExitCode } else { $null })
        }
    }
    $pids = @(Add-RelatedProcesses -Pids @(Get-TreePids $proc.Id) -Since $started)
    $sample = Sample-Pids $pids
    $windows = @()
    if (@($pids).Count -gt 0) {
        $windows = @([LumeBenchWin]::ClassesForPids((@($pids) -join ",")))
    }
    $desktop = @($windows | Where-Object { $_ -like "LumeNativeDesktop*" -or $_ -like "LumeNativeWallpaper*" })
    $result = @{
        name = $Name
        measured = $true
        arguments = @($ArgumentList)
        root_pid = $proc.Id
        ready_class = $ReadyClass
        ready = $ready.found
        ready_ms = $ready.elapsed_ms
        settle_seconds = $SettleSeconds
        started_at = $started.ToString("yyyy-MM-dd HH:mm:ss")
        memory = $sample
        windows = @($windows)
        desktop_window_count = @($desktop).Count
    }
    Stop-OurShells
    $left = @(Get-OurRoots)
    $result.shells_left = @($left).Count
    return $result
}

function Measure-SettingsOpen {
    Stop-OurShells
    $started = Get-Date
    $proc = Start-Shell -ArgumentList @("--tray-only")
    $tray = Wait-Class -RootPid $proc.Id -ClassName "LumeNativeApplicationTray" -TimeoutMs 45000
    if (-not $tray.found) {
        $reason = "tray window did not appear; settings open was not timed"
        Stop-OurShells
        return @{ name = "settings_page"; measured = $false; reason = $reason; tray_ready = $false }
    }
    Start-Sleep -Seconds 2
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $second = Start-Shell -ArgumentList @()
    $page = Wait-Class -RootPid $proc.Id -ClassName "LumeOriginalPageWindow" -TimeoutMs 30000
    $elapsed = [int]$sw.ElapsedMilliseconds
    $seed = @(Get-TreePids $proc.Id)
    if ($second) { $seed += [int]$second.Id }
    $earlyPids = @(Add-RelatedProcesses -Pids $seed -Since $started)
    $early = Sample-Pids $earlyPids
    Start-Sleep -Seconds 6
    $seed = @(Get-TreePids $proc.Id)
    if ($second -and -not $second.HasExited) { $seed += [int]$second.Id }
    $pids = @(Add-RelatedProcesses -Pids $seed -Since $started)
    $sample = Sample-Pids $pids
    if ([int]$sample.process_count -eq 0 -and [int]$early.process_count -gt 0) {
        $sample = $early
        $pids = $earlyPids
    }
    $windows = @()
    if (@($pids).Count -gt 0) {
        $windows = @([LumeBenchWin]::ClassesForPids((@($pids) -join ",")))
    }
    Stop-OurShells
    if ($second -and -not $second.HasExited) {
        $secondPath = $null
        try { $secondPath = $second.Path } catch { $secondPath = $null }
        if ($secondPath -and $secondPath.StartsWith($Release, [StringComparison]::OrdinalIgnoreCase)) {
            Stop-Process -Id $second.Id -Force -ErrorAction SilentlyContinue
        }
    }
    return @{
        name = "settings_page"
        measured = $page.found
        reason = $(if ($page.found) { "second LumeShell posts TrayOpenMessage to the running tray" } else { "LumeOriginalPageWindow did not appear within 30s" })
        tray_ready_ms = $tray.elapsed_ms
        open_ms = $elapsed
        page_found = $page.found
        memory = $sample
        windows = @($windows)
    }
}

function Parse-Stamp([string]$Text) {
    if ($Text -match "(\d{4})/(\d{2})/(\d{2})\s+(\d{1,2}):(\d{2}):(\d{2})\.(\d+)") {
        $fraction = ($Matches[7] + "000").Substring(0, 3)
        return Get-Date -Year ([int]$Matches[1]) -Month ([int]$Matches[2]) -Day ([int]$Matches[3]) -Hour ([int]$Matches[4]) -Minute ([int]$Matches[5]) -Second ([int]$Matches[6]) -Millisecond ([int]$fraction)
    }
    return $null
}

function Read-BuildMeta {
    $meta = @{ log_present = (Test-Path -LiteralPath $BuildLog) }
    if (-not $meta.log_present) { return $meta }
    $lines = @(Get-Content -LiteralPath $BuildLog)
    $meta.line_count = $lines.Count
    $stamps = @{}
    foreach ($name in @("CONFIG_START", "BUILD_START", "BUILD_END", "CTEST_START", "CTEST_END")) {
        $line = $lines | Where-Object { $_ -like "$name*" } | Select-Object -Last 1
        if ($line) {
            $stamps[$name] = $line
            $parsed = Parse-Stamp $line
            if ($parsed) { $meta[$name.ToLowerInvariant()] = $parsed.ToString("yyyy-MM-dd HH:mm:ss.fff") }
        }
    }
    $pairs = @(
        @("configure_seconds", "CONFIG_START", "BUILD_START"),
        @("build_seconds", "BUILD_START", "BUILD_END"),
        @("ctest_seconds", "CTEST_START", "CTEST_END")
    )
    foreach ($pair in $pairs) {
        $a = Parse-Stamp (($lines | Where-Object { $_ -like ($pair[1] + "*") } | Select-Object -Last 1))
        $b = Parse-Stamp (($lines | Where-Object { $_ -like ($pair[2] + "*") } | Select-Object -Last 1))
        if ($a -and $b) { $meta[$pair[0]] = [math]::Round(($b - $a).TotalSeconds, 1) }
    }
    $testLines = $lines
    $ctestLog = "E:\devs\lume-ctest.log"
    if (Test-Path -LiteralPath $ctestLog) {
        $testLines = @(Get-Content -LiteralPath $ctestLog)
        $meta.ctest_log = $ctestLog
        $meta.ctest_command = "ctest --preset windows-release --timeout 20 --output-on-failure -j 2"
        $a = Parse-Stamp (($testLines | Where-Object { $_ -like "CTEST_TIMEOUT_START*" } | Select-Object -Last 1))
        $b = Parse-Stamp (($testLines | Where-Object { $_ -like "CTEST_TIMEOUT_END*" } | Select-Object -Last 1))
        if ($a) { $meta.ctest_start = $a.ToString("yyyy-MM-dd HH:mm:ss.fff") }
        if ($b) { $meta.ctest_end = $b.ToString("yyyy-MM-dd HH:mm:ss.fff") }
        if ($a -and $b) { $meta.ctest_seconds = [math]::Round(($b - $a).TotalSeconds, 1) }
        $end = $testLines | Where-Object { $_ -like "CTEST_TIMEOUT_END*" } | Select-Object -Last 1
        if ($end -match "EXIT\s+(-?\d+)") { $meta.ctest_exit = [int]$Matches[1] }
        $meta.untimed_ctest_note = "An earlier ctest without --timeout hung on lume-mpv-process-controller-test and was stopped. The counts below are from the --timeout 20 run."
    } else {
        $end = $lines | Where-Object { $_ -like "CTEST_END*" } | Select-Object -Last 1
        if ($end -match "EXIT\s+(-?\d+)") { $meta.ctest_exit = [int]$Matches[1] }
    }
    $linePassed = 0; $lineFailed = 0; $lineTimeout = 0; $lineSkipped = 0
    foreach ($line in $testLines) {
        if ($line -notmatch "Test\s+#\d+:") { continue }
        if ($line -match "\bTimeout\b" -and $line -notmatch "\bPassed\b") { $lineTimeout++ }
        elseif ($line -match "\bPassed\b") { $linePassed++ }
        elseif ($line -match "\bSkipped\b" -or $line -match "Not Run") { $lineSkipped++ }
        elseif ($line -match "\bFailed\b" -or $line -match "Exception" -or $line -match "SEGFAULT" -or $line -match "SegFault") { $lineFailed++ }
    }
    $summary = $testLines | Where-Object { $_ -match "tests passed" } | Select-Object -Last 1
    $total = 0
    $failed = $lineFailed + $lineTimeout
    $passed = $linePassed
    if ($summary -match "(\d+) tests failed out of (\d+)") {
        $failed = [int]$Matches[1]
        $total = [int]$Matches[2]
        $passed = $total - $failed - $lineSkipped
    }
    $meta.tests_passed = $passed
    $meta.tests_failed = $failed
    $meta.tests_timeout = $lineTimeout
    $meta.tests_skipped = $lineSkipped
    $meta.tests_total = $(if ($total -gt 0) { $total } else { $linePassed + $lineFailed + $lineTimeout + $lineSkipped })
    $meta.summary = [string]$summary
    $meta.tests_failed_includes = "timeouts, segfaults, and nonzero exception exits"
    $meta.line_status_counts = @{
        passed = $linePassed
        failed = $lineFailed
        timeout = $lineTimeout
        skipped = $lineSkipped
    }
    $failNames = @()
    $timeoutNames = @()
    $grab = $false
    foreach ($line in $testLines) {
        if ($line -match "The following tests FAILED") { $grab = $true; continue }
        if ($grab) {
            if ($line -match "^\s*\d+\s+-\s+(\S+) \(Timeout\)") { $timeoutNames += $Matches[1] }
            elseif ($line -match "^\s*\d+\s+-\s+(\S+)") { $failNames += $Matches[1] }
            elseif ($line.Trim().Length -eq 0) { $grab = $false }
        }
    }
    $meta.failed_tests = @($failNames)
    $meta.timeout_tests = @($timeoutNames)
    if (Test-Path -LiteralPath $Release) {
        $bytes = (Get-ChildItem -LiteralPath $Release -Recurse -File -ErrorAction SilentlyContinue | Measure-Object -Property Length -Sum).Sum
        $meta.artifact_dir = $Release
        $meta.artifact_bytes = [int64]$bytes
        $names = @(
            "LumeShell.exe", "LumeGlass.dll", "LumeMusicHost.exe",
            "LumeMinimizeHook64.dll", "LumeMinimizeHook32.dll", "LumeSetupShutdown.exe",
            "WebView2Loader.dll", "LumeIconHost.exe", "LumeMinimizeHost64.exe",
            "lume-mpv-stream.dll", "LumeLauncher.exe", "LumeMinimizeHost32.exe"
        )
        $bins = @()
        foreach ($name in $names) {
            $path = Join-Path $Release $name
            if (Test-Path -LiteralPath $path) {
                $bins += @{ name = $name; bytes = [int64](Get-Item -LiteralPath $path).Length }
            }
        }
        $meta.product_binaries = @($bins)
    }
    $head = (& git -C $Repo rev-parse HEAD 2>$null)
    $branch = (& git -C $Repo rev-parse --abbrev-ref HEAD 2>$null)
    $meta.git_head = "$head".Trim()
    $meta.git_branch = "$branch".Trim()
    return $meta
}

function Count-Sloc {
    $files = @(& git -C $Repo ls-files)
    $cppExt = @(".cpp", ".h", ".hpp", ".cc", ".cxx", ".hh")
    $jsExt = @(".js", ".ts", ".tsx", ".cjs", ".mjs")
    $cppFiles = 0; $cppLines = [int64]0; $cppNonEmpty = [int64]0
    $jsFiles = 0; $jsLines = [int64]0; $jsNonEmpty = [int64]0
    foreach ($rel in $files) {
        $ext = [IO.Path]::GetExtension($rel).ToLowerInvariant()
        $isCpp = $cppExt -contains $ext
        $isJs = $jsExt -contains $ext
        if (-not $isCpp -and -not $isJs) { continue }
        $path = Join-Path $Repo ($rel -replace "/", "\")
        if (-not (Test-Path -LiteralPath $path)) { continue }
        $count = 0
        $nonEmpty = 0
        $reader = $null
        try {
            $reader = New-Object IO.StreamReader($path)
            while ($null -ne ($row = $reader.ReadLine())) {
                $count++
                if ($row.Trim().Length -gt 0) { $nonEmpty++ }
            }
        } finally {
            if ($reader) { $reader.Dispose() }
        }
        if ($isCpp) { $cppFiles++; $cppLines += $count; $cppNonEmpty += $nonEmpty }
        else { $jsFiles++; $jsLines += $count; $jsNonEmpty += $nonEmpty }
    }
    return @{
        tracked_files = @($files).Count
        cpp_h = @{ extensions = @($cppExt); files = $cppFiles; lines = $cppLines; nonempty_lines = $cppNonEmpty }
        js_family = @{ extensions = @($jsExt); files = $jsFiles; lines = $jsLines; nonempty_lines = $jsNonEmpty }
        note = "Tracked files on the checked-out commit, including vendor. lines includes blank lines."
    }
}

function Find-Mpv {
    $found = New-Object System.Collections.Generic.List[string]
    $cmd = Get-Command mpv.exe -ErrorAction SilentlyContinue
    if ($cmd) { $found.Add($cmd.Source) }
    $roots = @(
        "C:\Program Files\mpv",
        "C:\Program Files\mpv.net",
        "C:\Tools",
        "E:\work",
        "C:\Users\yumiw\scoop\apps",
        "C:\Users\yumiw\AppData\Local\Microsoft\WinGet\Packages"
    )
    foreach ($root in $roots) {
        if (-not (Test-Path -LiteralPath $root)) { continue }
        Get-ChildItem -LiteralPath $root -Filter mpv.exe -Recurse -Depth 4 -ErrorAction SilentlyContinue | ForEach-Object {
            if (-not $found.Contains($_.FullName)) { $found.Add($_.FullName) }
        }
    }
    return @($found)
}

function Find-InstalledLume {
    $hits = @()
    $uninstall = @(
        "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*",
        "HKCU:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*"
    )
    foreach ($key in $uninstall) {
        Get-ItemProperty $key -ErrorAction SilentlyContinue | ForEach-Object {
            if ($_.DisplayName -and $_.DisplayName -like "Lume*") {
                $hits += @{ name = $_.DisplayName; location = $_.InstallLocation }
            }
        }
    }
    return @($hits)
}

$dataRoot = Join-Path $env:LOCALAPPDATA "Lume"
$dataExisted = Test-Path -LiteralPath $dataRoot
$session = Session-Info
$os = Get-CimInstance Win32_OperatingSystem
$mpv = @(Find-Mpv)
$installed = @(Find-InstalledLume)

$scenarios = @()
$notes = @()
if (-not (Test-Path -LiteralPath $ShellExe)) {
    $notes += "LumeShell.exe is missing; runtime scenarios were not measured"
    $scenarios += @{ name = "idle_tray"; measured = $false; reason = "LumeShell.exe missing" }
    $scenarios += @{ name = "interactive_default"; measured = $false; reason = "LumeShell.exe missing" }
    $scenarios += @{ name = "settings_page"; measured = $false; reason = "LumeShell.exe missing" }
} else {
    Log "scenario idle tray"
    $idle = Measure-Scenario -Name "idle_tray" -ArgumentList @("--tray-only") -ReadyClass "LumeNativeApplicationTray" -TimeoutMs 45000 -SettleSeconds 8
    $scenarios += $idle
    Log ("idle ready=" + $idle.ready + " ms=" + $idle.ready_ms)
    Log "scenario interactive"
    $interactive = Measure-Scenario -Name "interactive_default" -ArgumentList @() -ReadyClass "LumeNativeApplicationTray" -TimeoutMs 45000 -SettleSeconds 10
    $scenarios += $interactive
    Log ("interactive ready=" + $interactive.ready + " desktop_windows=" + $interactive.desktop_window_count)
    Log "scenario settings"
    $settings = Measure-SettingsOpen
    $scenarios += $settings
    Log ("settings measured=" + $settings.measured + " open_ms=" + $settings.open_ms)
}
Stop-OurShells

$videoReason = "mpv.exe was not found on this machine, and LumeShell has no command line that starts a video wallpaper or a music track. Dynamic wallpaper and music playback were not measured."
if ($mpv.Count -gt 0) {
    $videoReason = "mpv.exe exists, but LumeShell has no command line that selects a wallpaper or a music track. Those two parts were not driven, so their memory was not measured. Settings open is the settings_page scenario."
}
$scenarios += @{
    name = "video_wallpaper_and_music"
    measured = $false
    reason = $videoReason
    mpv_paths = @($mpv)
}

if (-not $session.interactive) {
    $notes += "This sample ran outside the interactive desktop session. Window timings can be missing even when the processes start."
}
if (-not $dataExisted -and (Test-Path -LiteralPath $dataRoot)) {
    $notes += "The run created $dataRoot. It was left in place so a later look at Diagnostics is possible."
}

Log "sloc"
$sloc = Count-Sloc
Log "build meta"
$build = Read-BuildMeta
$left = @(Get-OurRoots)
$payload = @{
    schema = "lume-baseline-1"
    measured_at_local = (Get-Date).ToString("yyyy-MM-dd HH:mm:ss")
    host = @{
        computer = $env:COMPUTERNAME
        os = $os.Caption
        version = $os.Version
        free_physical_mb = [int][math]::Round($os.FreePhysicalMemory / 1024)
        total_physical_mb = [int][math]::Round($os.TotalVisibleMemorySize / 1024)
    }
    session = $session
    shell_exe = $ShellExe
    data_root = $dataRoot
    data_root_existed_before = $dataExisted
    installed_lume = @($installed)
    mpv = @($mpv)
    build = $build
    sloc = $sloc
    scenarios = @($scenarios)
    notes = @($notes)
    shells_left = @($left).Count
}
$json = $payload | ConvertTo-Json -Depth 8
[IO.File]::WriteAllText($OutJson, $json, (New-Object Text.UTF8Encoding $false))
Log ("wrote " + $OutJson + " shells_left=" + @($left).Count)
if (-not $InteractiveChild) {
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
}
exit 0
