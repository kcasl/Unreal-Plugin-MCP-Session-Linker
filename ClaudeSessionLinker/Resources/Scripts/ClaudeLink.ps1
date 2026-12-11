<#
.SYNOPSIS
  Attaches this terminal to the project's Claude Code background session.

.DESCRIPTION
  The Claude session runs as a Claude Code background session (claude --bg), outside the
  Unreal Editor process, so it survives the editor closing. This script:
    1. re-attaches to the linked session if it is still running,
    2. otherwise revives it in the background with --resume (same session id, full history),
    3. otherwise creates a new background session,
  and then runs `claude attach <id>` in this terminal.
  The linked session id is kept in <Project>/Saved/ClaudeSessionLinker/session.json.
#>
param(
    [Parameter(Mandatory = $true)][string]$ProjectDir,
    [string]$ProjectFile = '',
    [string]$SessionName = '',
    [string]$ExtraArgs = '',
    [switch]$New,
    [switch]$NoAttach
)

$ErrorActionPreference = 'Continue'

function Write-Info([string]$Message) { Write-Host "[ClaudeLink] $Message" -ForegroundColor Cyan }
function Write-Problem([string]$Message) { Write-Host "[ClaudeLink] $Message" -ForegroundColor Yellow }

$ProjectDir = [System.IO.Path]::GetFullPath($ProjectDir)
if (-not $ProjectFile) {
    $found = Get-ChildItem -LiteralPath $ProjectDir -Filter *.uproject -File | Select-Object -First 1
    if ($found) { $ProjectFile = $found.FullName }
}
if (-not $SessionName) { $SessionName = 'UE-' + (Split-Path -Leaf $ProjectDir) }

$StateDir = Join-Path $ProjectDir 'Saved\ClaudeSessionLinker'
$StateFile = Join-Path $StateDir 'session.json'
New-Item -ItemType Directory -Force -Path $StateDir | Out-Null
Set-Location -LiteralPath $ProjectDir

if (-not (Get-Command claude -ErrorAction SilentlyContinue)) {
    Write-Problem 'The claude CLI is not on PATH. Install Claude Code, then run ClaudeLink.Attach again.'
    exit 1
}

function Get-BackgroundSessions {
    $json = (& claude agents --json 2>$null) -join "`n"
    $list = @()
    if (-not $json.Trim()) { return $list }
    try { $parsed = $json | ConvertFrom-Json } catch { return $list }
    foreach ($entry in $parsed) {
        if ($entry.kind -eq 'background') { $list += $entry }
    }
    return $list
}

function Find-Session([string]$ShortId, [string]$SessionId) {
    for ($i = 0; $i -lt 20; $i++) {
        foreach ($s in (Get-BackgroundSessions)) {
            if ($SessionId -and $s.sessionId -eq $SessionId) { return $s }
            if ($ShortId -and ($s.id -eq $ShortId -or ($s.sessionId -and $s.sessionId.StartsWith($ShortId)))) { return $s }
        }
        Start-Sleep -Milliseconds 500
    }
    return $null
}

# Runs `claude --bg ...` and returns the short id it prints, or $null.
function Start-BackgroundSession([string[]]$ClaudeArgs) {
    $lines = & claude @ClaudeArgs 2>&1 | ForEach-Object { "$_" }
    $text = $lines -join "`n"
    foreach ($line in $lines) {
        if ($line -match 'backgrounded|note:|warning:|error') { Write-Host "  $line" }
    }
    if ($text -match 'not trusted') {
        Write-Problem "This folder is not trusted by Claude Code yet. Run 'claude' once in $ProjectDir, accept the trust prompt, exit, then run ClaudeLink.Attach again."
        return $null
    }
    if ($text -match 'backgrounded\W+([0-9a-f]{6,})') { return $Matches[1] }
    Write-Problem 'Could not start the background session. Output:'
    Write-Host $text
    return $null
}

function Save-State($Session) {
    [ordered]@{
        sessionId  = $Session.sessionId
        shortId    = $Session.id
        name       = $SessionName
        projectDir = $ProjectDir
        updatedAt  = (Get-Date).ToString('o')
    } | ConvertTo-Json | Set-Content -LiteralPath $StateFile -Encoding UTF8
}

$state = $null
if ($New) {
    Remove-Item -LiteralPath $StateFile -ErrorAction SilentlyContinue
} elseif (Test-Path -LiteralPath $StateFile) {
    try { $state = Get-Content -LiteralPath $StateFile -Raw | ConvertFrom-Json } catch { $state = $null }
}

$session = $null

if ($state -and $state.sessionId) {
    $session = Get-BackgroundSessions | Where-Object { $_.sessionId -eq $state.sessionId } | Select-Object -First 1
    if ($session) {
        Write-Info "Re-attaching to running session $($session.id) ($($session.name))."
    } else {
        Write-Info "Session $($state.sessionId) is not running. Reviving it in the background..."
        $short = Start-BackgroundSession @('--bg', '--resume', $state.sessionId)
        if ($short) { $session = Find-Session $short $state.sessionId }
        if (-not $session) { Write-Problem 'Could not revive the previous session; starting a new one.' }
    }
}

if (-not $session) {
    $rebuildScript = Join-Path $PSScriptRoot 'RebuildAndRestart.ps1'
    $note = "You run as a Claude Code background session that the ClaudeSessionLinker plugin attaches to the Unreal Editor Terminal tab. " +
            "This session keeps running when the editor closes, and the editor re-attaches to it when it starts again. " +
            "When C++ changes need a full build instead of Live Coding (new UCLASS/USTRUCT/UPROPERTY layout changes, new modules, Build.cs edits), run: " +
            "powershell -NoProfile -ExecutionPolicy Bypass -File '$rebuildScript' -ProjectFile '$ProjectFile' " +
            "It asks the editor to close (the user may have to answer save dialogs), builds the editor target, prints compiler errors and relaunches the editor if the build succeeds. " +
            "Fix any errors and run it again (add -NoClose when the editor is already closed). " +
            "The Unreal MCP tools are unavailable while the editor is closed; if they still fail after the relaunch, ask the user to reconnect the server with /mcp."

    $claudeArgs = @('--bg', '-n', $SessionName, '--append-system-prompt', $note)
    if ($ExtraArgs.Trim()) { $claudeArgs += ($ExtraArgs.Trim() -split '\s+') }

    Write-Info "Starting a new background session '$SessionName'..."
    $short = Start-BackgroundSession $claudeArgs
    if ($short) { $session = Find-Session $short $null }
}

if (-not $session) {
    Write-Problem 'No Claude background session is available. Falling back to a normal (editor-bound) session.'
    if (-not $NoAttach) { & claude }
    exit 1
}

Save-State $session

if ($NoAttach) {
    Write-Info "Session ready: $($session.id)"
    exit 0
}

Write-Info "Attaching to $($session.id). Ctrl+Z detaches; the session keeps running outside the editor."
& claude attach $session.id
Write-Info "Detached. Re-attach with: claude attach $($session.id)"
