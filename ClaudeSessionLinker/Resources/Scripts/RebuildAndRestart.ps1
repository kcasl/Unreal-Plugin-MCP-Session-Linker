<#
.SYNOPSIS
  Closes the Unreal Editor, builds the project's editor target, and relaunches the editor.

.DESCRIPTION
  Meant to be run by Claude (from its background session) or launched by the plugin's
  "Rebuild & Restart Editor" command. The Claude background session is not affected by the
  editor closing; when the editor comes back, ClaudeSessionLinker re-attaches its Terminal.

  Exit codes: 0 build succeeded, 1 build failed, 2 editor did not close, 3 setup error.

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File RebuildAndRestart.ps1 -ProjectFile 'D:/Game/MyGame.uproject'
#>
param(
    [string]$ProjectFile = '',
    [string]$EngineRoot = '',
    [string]$EditorExe = '',
    [string]$Target = '',
    [string]$Configuration = '',
    [int]$WaitForPid = 0,
    [int]$CloseTimeoutSec = 600,
    [switch]$NoClose,
    [switch]$NoRelaunch,
    [switch]$Interactive
)

$ErrorActionPreference = 'Continue'
. (Join-Path $PSScriptRoot 'Common.ps1')
$script:LogPrefix = '[Rebuild]'

function Exit-Script([int]$Code) {
    if ($Interactive -and $Code -ne 0) { Read-Host 'Press Enter to close this window' | Out-Null }
    exit $Code
}

# ---- Resolve the project and the engine ---------------------------------------------------------

if (-not $ProjectFile) { $ProjectFile = Find-ProjectFile (Get-Location).Path }
if (-not $ProjectFile) { Write-Problem 'No -ProjectFile given and no .uproject in the current folder.'; Exit-Script 3 }
$ProjectFile = [System.IO.Path]::GetFullPath($ProjectFile)
if (-not (Test-Path -LiteralPath $ProjectFile)) { Write-Problem "Project file not found: $ProjectFile"; Exit-Script 3 }
$ProjectDir = Split-Path -Parent $ProjectFile
$ProjectName = [System.IO.Path]::GetFileNameWithoutExtension($ProjectFile)

$StateDir = Get-StateDir $ProjectDir
$CloseRequestFile = Join-Path $StateDir 'close_request.json'
$LogFile = Join-Path $StateDir 'LastBuild.log'
$ResultFile = Join-Path $StateDir 'last_build.json'

# editor.json is written by the plugin while the editor runs and deleted when it exits.
$editorInfo = Read-JsonFile (Join-Path $StateDir 'editor.json')
if ($editorInfo) {
    if (-not $EngineRoot) { $EngineRoot = $editorInfo.engineRoot }
    if (-not $EditorExe) { $EditorExe = $editorInfo.editorExe }
    if (-not $Target) { $Target = $editorInfo.target }
    if (-not $Configuration) { $Configuration = $editorInfo.configuration }
}

function Resolve-EngineRoot {
    $association = ''
    try { $association = (Get-Content -LiteralPath $ProjectFile -Raw | ConvertFrom-Json).EngineAssociation } catch {}
    if (-not $association) { return '' }

    # Relative or absolute path to a source engine.
    $asPath = if ([System.IO.Path]::IsPathRooted($association)) { $association } else { Join-Path $ProjectDir $association }
    if (Test-Path -LiteralPath (Join-Path $asPath 'Engine\Build\BatchFiles\Build.bat')) { return [System.IO.Path]::GetFullPath($asPath) }

    # Source build registered under a GUID.
    $builds = Get-ItemProperty 'HKCU:\SOFTWARE\Epic Games\Unreal Engine\Builds' -ErrorAction SilentlyContinue
    if ($builds -and $builds.$association) { return $builds.$association }

    # Launcher install, e.g. "5.8".
    $launcher = Read-JsonFile (Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat')
    if ($launcher) {
        $install = $launcher.InstallationList | Where-Object { $_.AppName -eq "UE_$association" } | Select-Object -First 1
        if ($install) { return $install.InstallLocation }
    }
    $registry = Get-ItemProperty "HKLM:\SOFTWARE\EpicGames\Unreal Engine\$association" -ErrorAction SilentlyContinue
    if ($registry -and $registry.InstalledDirectory) { return $registry.InstalledDirectory }
    return ''
}

function Resolve-Target {
    $targetFile = Get-ChildItem -LiteralPath (Join-Path $ProjectDir 'Source') -Filter '*Editor.Target.cs' -File -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -First 1
    if ($targetFile) { return $targetFile.Name -replace '\.Target\.cs$', '' }
    return "${ProjectName}Editor"
}

if (-not $EngineRoot) { $EngineRoot = Resolve-EngineRoot }
if (-not $EngineRoot) { Write-Problem 'Could not find the engine. Pass -EngineRoot.'; Exit-Script 3 }
$EngineRoot = [System.IO.Path]::GetFullPath($EngineRoot)
$BuildBat = Join-Path $EngineRoot 'Engine\Build\BatchFiles\Build.bat'
if (-not (Test-Path -LiteralPath $BuildBat)) { Write-Problem "Build.bat not found under $EngineRoot"; Exit-Script 3 }

if (-not $EditorExe) { $EditorExe = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe' }
if (-not $Configuration) { $Configuration = 'Development' }
if (-not $Target) { $Target = Resolve-Target }

# ---- Close the editor ------------------------------------------------------------------------------

# True when editor.json describes this live process. After a crash the file stays behind, and its pid
# may since have been reused by another process (even another Unreal Editor).
function Test-EditorInfoMatches($Process) {
    if (-not $editorInfo -or -not $editorInfo.pid -or [int]$editorInfo.pid -ne $Process.Id) { return $false }
    if ($Process.ProcessName -notlike 'UnrealEditor*') { return $false }
    try {
        $startedAt = $editorInfo.startedAt
        if ($startedAt -isnot [datetime]) {
            $startedAt = [datetime]::Parse($startedAt, [System.Globalization.CultureInfo]::InvariantCulture, [System.Globalization.DateTimeStyles]::RoundtripKind)
        }
        # The process must have started before the plugin wrote the file.
        return $Process.StartTime.ToUniversalTime() -le $startedAt.ToUniversalTime().AddSeconds(5)
    } catch {
        return $false
    }
}

# Returns @{ Process; Linked } where Linked means the plugin in that editor handles close requests.
function Find-Editor {
    if ($WaitForPid) {
        $p = Get-Process -Id $WaitForPid -ErrorAction SilentlyContinue
        if ($p) { return @{ Process = $p; Linked = $false } }
        return $null
    }
    if ($editorInfo -and $editorInfo.pid) {
        $p = Get-Process -Id ([int]$editorInfo.pid) -ErrorAction SilentlyContinue
        if ($p -and (Test-EditorInfoMatches $p)) { return @{ Process = $p; Linked = $true } }
    }
    $fileName = [System.IO.Path]::GetFileName($ProjectFile)
    $match = Get-CimInstance Win32_Process -Filter "Name LIKE 'UnrealEditor%'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -and $_.CommandLine -like "*$fileName*" } | Select-Object -First 1
    if ($match) {
        $p = Get-Process -Id $match.ProcessId -ErrorAction SilentlyContinue
        if ($p) { return @{ Process = $p; Linked = $false } }
    }
    return $null
}

$editor = Find-Editor
if ($editor) {
    $process = $editor.Process
    if ($WaitForPid -or $NoClose) {
        Write-Info "Waiting for the editor (pid $($process.Id)) to exit..."
    } elseif ($editor.Linked) {
        '{"requestedBy":"RebuildAndRestart.ps1"}' | Set-Content -LiteralPath $CloseRequestFile -Encoding ASCII
        Write-Info "Asked the editor (pid $($process.Id)) to close. Answer any save dialogs in the editor."
    } else {
        Write-Info "Sending a close request to the editor window (pid $($process.Id))."
        $process.CloseMainWindow() | Out-Null
    }

    if (-not $process.WaitForExit($CloseTimeoutSec * 1000)) {
        Remove-Item -LiteralPath $CloseRequestFile -ErrorAction SilentlyContinue
        Write-Problem "The editor did not close within $CloseTimeoutSec s (close cancelled or a dialog is waiting). Nothing was built."
        Exit-Script 2
    }
    Write-Info 'Editor closed.'
    Start-Sleep -Seconds 2   # let the OS release the module DLLs
}
Remove-Item -LiteralPath $CloseRequestFile -ErrorAction SilentlyContinue

# ---- Build -------------------------------------------------------------------------------------------

Write-Info "Building $Target Win64 $Configuration ..."
$started = Get-Date
$lines = New-Object System.Collections.Generic.List[string]
& $BuildBat $Target Win64 $Configuration "-Project=$ProjectFile" -WaitMutex 2>&1 | ForEach-Object {
    $line = "$_"
    $lines.Add($line)
    if ($Interactive) { Write-Host $line }
}
$exitCode = $LASTEXITCODE
$lines | Set-Content -LiteralPath $LogFile -Encoding UTF8
$succeeded = ($exitCode -eq 0)
$elapsed = [int]((Get-Date) - $started).TotalSeconds

if (-not $Interactive) {
    # Keep the output short for Claude: diagnostics and the summary only.
    $diagnostics = @($lines | Where-Object { $_ -match '(: (fatal )?error |error (C|LNK|MSB)\d+|: warning C\d+|Unable to build|ERROR:)' })
    if (-not $succeeded -and $diagnostics.Count -eq 0) {
        # Failures such as target-rules errors have no compiler-style line; show the end of the log instead.
        $lines | Select-Object -Last 40 | ForEach-Object { Write-Host $_ }
    } else {
        $diagnostics | Select-Object -First 80 | ForEach-Object { Write-Host $_ }
        $lines | Where-Object { $_ -match '^Result:|Total execution time' } | ForEach-Object { Write-Host $_ }
    }
}

Write-JsonFile $ResultFile ([ordered]@{
    success    = $succeeded
    exitCode   = $exitCode
    target     = $Target
    config     = $Configuration
    seconds    = $elapsed
    log        = $LogFile
    finishedAt = (Get-Date).ToString('o')
})

if (-not $succeeded) {
    Write-Problem "BUILD FAILED (exit code $exitCode, ${elapsed}s). Full log: $LogFile"
    Write-Problem 'The editor was not relaunched. Fix the errors and run this script again with -NoClose.'
    if ($Interactive) {
        Write-Info 'Attaching to the Claude session so you can ask it to fix the build...'
        & (Join-Path $PSScriptRoot 'ClaudeLink.ps1') -ProjectDir $ProjectDir -ProjectFile $ProjectFile
    }
    exit 1
}

Write-Info "BUILD SUCCEEDED (${elapsed}s)."

# ---- Relaunch ------------------------------------------------------------------------------------------

if (-not $NoRelaunch) {
    $commandLine = "`"$EditorExe`" `"$ProjectFile`""
    # Create the editor through WMI so it is not a child of this script (or of Claude's shell tool)
    # and is not killed when that process tree ends.
    $created = $null
    try {
        $created = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine = $commandLine; CurrentDirectory = $ProjectDir } -ErrorAction Stop
    } catch { $created = $null }

    if ($created -and $created.ReturnValue -eq 0) {
        Write-Info "Editor relaunched (pid $($created.ProcessId)). Its Terminal tab re-attaches to the Claude session automatically."
    } else {
        Start-Process -FilePath $EditorExe -ArgumentList "`"$ProjectFile`"" -WorkingDirectory $ProjectDir
        Write-Info 'Editor relaunched. Its Terminal tab re-attaches to the Claude session automatically.'
    }
}
exit 0
