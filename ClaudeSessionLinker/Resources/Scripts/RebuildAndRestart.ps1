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

function Write-Info([string]$Message) { Write-Host "[Rebuild] $Message" -ForegroundColor Cyan }
function Write-Problem([string]$Message) { Write-Host "[Rebuild] $Message" -ForegroundColor Yellow }

function Exit-Script([int]$Code) {
    if ($Interactive -and $Code -ne 0) { Read-Host 'Press Enter to close this window' | Out-Null }
    exit $Code
}

# ---- Resolve the project ---------------------------------------------------------------------
if (-not $ProjectFile) {
    $found = Get-ChildItem -Path (Get-Location) -Filter *.uproject -File | Select-Object -First 1
    if (-not $found) { Write-Problem 'No -ProjectFile given and no .uproject in the current folder.'; Exit-Script 3 }
    $ProjectFile = $found.FullName
}
$ProjectFile = [System.IO.Path]::GetFullPath($ProjectFile)
if (-not (Test-Path -LiteralPath $ProjectFile)) { Write-Problem "Project file not found: $ProjectFile"; Exit-Script 3 }
$ProjectDir = Split-Path -Parent $ProjectFile
$ProjectName = [System.IO.Path]::GetFileNameWithoutExtension($ProjectFile)

$StateDir = Join-Path $ProjectDir 'Saved\ClaudeSessionLinker'
New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
$EditorInfoFile = Join-Path $StateDir 'editor.json'
$CloseRequestFile = Join-Path $StateDir 'close_request.json'
$LogFile = Join-Path $StateDir 'LastBuild.log'
$ResultFile = Join-Path $StateDir 'last_build.json'

# editor.json is written by the plugin while the editor runs.
$editorInfo = $null
if (Test-Path -LiteralPath $EditorInfoFile) {
    try { $editorInfo = Get-Content -LiteralPath $EditorInfoFile -Raw | ConvertFrom-Json } catch { $editorInfo = $null }
}
if ($editorInfo) {
    if (-not $EngineRoot) { $EngineRoot = $editorInfo.engineRoot }
    if (-not $EditorExe) { $EditorExe = $editorInfo.editorExe }
    if (-not $Target) { $Target = $editorInfo.target }
    if (-not $Configuration) { $Configuration = $editorInfo.configuration }
}

function Resolve-EngineRoot {
    $assoc = ''
    try { $assoc = (Get-Content -LiteralPath $ProjectFile -Raw | ConvertFrom-Json).EngineAssociation } catch {}
    if (-not $assoc) { return '' }

    # Relative or absolute path to a source engine.
    $asPath = if ([System.IO.Path]::IsPathRooted($assoc)) { $assoc } else { Join-Path $ProjectDir $assoc }
    if (Test-Path -LiteralPath (Join-Path $asPath 'Engine\Build\BatchFiles\Build.bat')) { return [System.IO.Path]::GetFullPath($asPath) }

    # Source build registered under a GUID.
    $builds = Get-ItemProperty 'HKCU:\SOFTWARE\Epic Games\Unreal Engine\Builds' -ErrorAction SilentlyContinue
    if ($builds -and $builds.$assoc) { return $builds.$assoc }

    # Launcher install, e.g. "5.8".
    $launcherFile = Join-Path $env:ProgramData 'Epic\UnrealEngineLauncher\LauncherInstalled.dat'
    if (Test-Path -LiteralPath $launcherFile) {
        try {
            $install = (Get-Content -LiteralPath $launcherFile -Raw | ConvertFrom-Json).InstallationList |
                Where-Object { $_.AppName -eq "UE_$assoc" } | Select-Object -First 1
            if ($install) { return $install.InstallLocation }
        } catch {}
    }
    $reg = Get-ItemProperty "HKLM:\SOFTWARE\EpicGames\Unreal Engine\$assoc" -ErrorAction SilentlyContinue
    if ($reg -and $reg.InstalledDirectory) { return $reg.InstalledDirectory }
    return ''
}

if (-not $EngineRoot) { $EngineRoot = Resolve-EngineRoot }
if (-not $EngineRoot) { Write-Problem 'Could not find the engine. Pass -EngineRoot.'; Exit-Script 3 }
$EngineRoot = [System.IO.Path]::GetFullPath($EngineRoot)
$BuildBat = Join-Path $EngineRoot 'Engine\Build\BatchFiles\Build.bat'
if (-not (Test-Path -LiteralPath $BuildBat)) { Write-Problem "Build.bat not found under $EngineRoot"; Exit-Script 3 }

if (-not $EditorExe) { $EditorExe = Join-Path $EngineRoot 'Engine\Binaries\Win64\UnrealEditor.exe' }
if (-not $Configuration) { $Configuration = 'Development' }
if (-not $Target) {
    $targetFile = Get-ChildItem -Path (Join-Path $ProjectDir 'Source') -Filter '*Editor.Target.cs' -File -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -First 1
    $Target = if ($targetFile) { $targetFile.Name -replace '\.Target\.cs$', '' } else { "${ProjectName}Editor" }
}

# ---- Close the editor --------------------------------------------------------------------------
function Get-EditorProcess {
    if ($WaitForPid) { return Get-Process -Id $WaitForPid -ErrorAction SilentlyContinue }
    if ($editorInfo -and $editorInfo.pid) {
        $p = Get-Process -Id ([int]$editorInfo.pid) -ErrorAction SilentlyContinue
        if ($p -and $p.ProcessName -like 'UnrealEditor*') { return $p }
    }
    $fileName = [System.IO.Path]::GetFileName($ProjectFile)
    $match = Get-CimInstance Win32_Process -Filter "Name LIKE 'UnrealEditor%'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -and $_.CommandLine -like "*$fileName*" } | Select-Object -First 1
    if ($match) { return Get-Process -Id $match.ProcessId -ErrorAction SilentlyContinue }
    return $null
}

$editor = Get-EditorProcess
if ($editor) {
    if (-not $WaitForPid -and -not $NoClose) {
        if ($editorInfo -and [int]$editorInfo.pid -eq $editor.Id) {
            '{"requestedBy":"RebuildAndRestart.ps1"}' | Set-Content -LiteralPath $CloseRequestFile -Encoding ASCII
            Write-Info "Asked the editor (pid $($editor.Id)) to close. Answer any save dialogs in the editor."
        } else {
            Write-Info "Sending a close request to the editor window (pid $($editor.Id))."
            $editor.CloseMainWindow() | Out-Null
        }
    } else {
        Write-Info "Waiting for the editor (pid $($editor.Id)) to exit..."
    }

    if (-not $editor.WaitForExit($CloseTimeoutSec * 1000)) {
        Remove-Item -LiteralPath $CloseRequestFile -ErrorAction SilentlyContinue
        Write-Problem "The editor did not close within $CloseTimeoutSec s (close cancelled or a dialog is waiting). Nothing was built."
        Exit-Script 2
    }
    Write-Info 'Editor closed.'
    Start-Sleep -Seconds 2   # let the OS release the module DLLs
}
Remove-Item -LiteralPath $CloseRequestFile -ErrorAction SilentlyContinue

# ---- Build -------------------------------------------------------------------------------------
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
$ok = ($exitCode -eq 0)
$elapsed = [int]((Get-Date) - $started).TotalSeconds

if (-not $Interactive) {
    # Keep the output short for Claude: diagnostics and the summary only.
    $important = $lines | Where-Object { $_ -match '(: (fatal )?error |error (C|LNK|MSB)\d+|: warning C\d+|^Result:|Total execution time|Unable to build|ERROR:)' }
    $important | Select-Object -First 80 | ForEach-Object { Write-Host $_ }
    if (-not $ok -and -not $important) { $lines | Select-Object -Last 40 | ForEach-Object { Write-Host $_ } }
}

[ordered]@{
    success    = $ok
    exitCode   = $exitCode
    target     = $Target
    config     = $Configuration
    seconds    = $elapsed
    log        = $LogFile
    finishedAt = (Get-Date).ToString('o')
} | ConvertTo-Json | Set-Content -LiteralPath $ResultFile -Encoding UTF8

if (-not $ok) {
    Write-Problem "BUILD FAILED (exit code $exitCode, ${elapsed}s). Full log: $LogFile"
    Write-Problem 'The editor was not relaunched. Fix the errors and run this script again with -NoClose.'
    if ($Interactive) {
        Write-Info 'Attaching to the Claude session so you can ask it to fix the build...'
        & (Join-Path $PSScriptRoot 'ClaudeLink.ps1') -ProjectDir $ProjectDir -ProjectFile $ProjectFile
        exit 1
    }
    exit 1
}

Write-Info "BUILD SUCCEEDED (${elapsed}s)."

# ---- Relaunch ----------------------------------------------------------------------------------
if (-not $NoRelaunch) {
    $commandLine = "`"$EditorExe`" `"$ProjectFile`""
    # Create the editor through WMI so it is not a child of this script (or of Claude's shell tool),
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
