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
. (Join-Path $PSScriptRoot 'Common.ps1')

$ProjectDir = [System.IO.Path]::GetFullPath($ProjectDir)
if (-not $ProjectFile) { $ProjectFile = Find-ProjectFile $ProjectDir }
if (-not $SessionName) { $SessionName = 'UE-' + (Split-Path -Leaf $ProjectDir) }
$StateFile = Join-Path (Get-StateDir $ProjectDir) 'session.json'
Set-Location -LiteralPath $ProjectDir

if (-not (Get-Command claude -ErrorAction SilentlyContinue)) {
    Write-Problem 'The claude CLI is not on PATH. Install Claude Code, then run ClaudeLink.Attach again.'
    exit 1
}

# ---- Background session helpers ----------------------------------------------------------------

function Get-BackgroundSessions {
    $json = (Invoke-Claude @('agents', '--json')) -join "`n"
    $sessions = @()
    if (-not $json.Trim()) { return $sessions }
    try { $parsed = $json | ConvertFrom-Json } catch { return $sessions }
    # Enumerate explicitly: Windows PowerShell passes a parsed JSON array down the pipeline as one object.
    foreach ($entry in $parsed) {
        if ($entry.kind -eq 'background') { $sessions += $entry }
    }
    return $sessions
}

# Waits until the background service lists the session; matches the full session id or the short id.
function Find-Session([string]$ShortId, [string]$SessionId) {
    for ($attempt = 0; $attempt -lt 20; $attempt++) {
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
    $lines = Invoke-Claude $ClaudeArgs
    $text = $lines -join "`n"
    $lines | Where-Object { $_ -match 'backgrounded|note:|warning:|error' } | ForEach-Object { Write-Host "  $_" }

    if ($text -match 'not trusted') {
        Write-Problem "Claude Code does not trust this folder yet. Run 'claude' once in $ProjectDir, accept the trust prompt, exit, then run ClaudeLink.Attach again."
        return $null
    }
    if ($text -match 'backgrounded\W+([0-9a-f]{6,})') { return $Matches[1] }

    Write-Problem 'Could not start the background session. Output:'
    Write-Host $text
    return $null
}

function Get-SessionNote {
    $rebuildScript = Join-Path $PSScriptRoot 'RebuildAndRestart.ps1'
    return "You run as a Claude Code background session that the ClaudeSessionLinker plugin attaches to the Unreal Editor Terminal tab. " +
           "This session keeps running when the editor closes, and the editor re-attaches to it when it starts again. " +
           "When C++ changes need a full build instead of Live Coding (new UCLASS/USTRUCT/UPROPERTY layout changes, new modules, Build.cs edits), run: " +
           "powershell -NoProfile -ExecutionPolicy Bypass -File '$rebuildScript' -ProjectFile '$ProjectFile' " +
           "It asks the editor to close (the user may have to answer save dialogs), builds the editor target, prints compiler errors and relaunches the editor if the build succeeds. " +
           "Fix any errors and run it again (add -NoClose when the editor is already closed). " +
           "The Unreal MCP tools are unavailable while the editor is closed; if they still fail after the relaunch, ask the user to reconnect the server with /mcp."
}

function Resume-LinkedSession($State) {
    $running = Get-BackgroundSessions | Where-Object { $_.sessionId -eq $State.sessionId } | Select-Object -First 1
    if ($running) {
        Write-Info "Re-attaching to running session $($running.id) ($($running.name))."
        return $running
    }

    Write-Info "Session $($State.sessionId) is not running. Reviving it in the background..."
    $short = Start-BackgroundSession @('--bg', '--resume', $State.sessionId)
    if ($short) {
        $revived = Find-Session $short $State.sessionId
        if ($revived) { return $revived }
    }
    Write-Problem 'Could not revive the previous session; starting a new one.'
    return $null
}

function New-LinkedSession {
    $claudeArgs = @('--bg', '-n', $SessionName, '--append-system-prompt', (Get-SessionNote))
    if ($ExtraArgs.Trim()) { $claudeArgs += ($ExtraArgs.Trim() -split '\s+') }

    Write-Info "Starting a new background session '$SessionName'..."
    $short = Start-BackgroundSession $claudeArgs
    if ($short) { return Find-Session $short $null }
    return $null
}

# ---- Main ----------------------------------------------------------------------------------------

$state = $null
if ($New) {
    Remove-Item -LiteralPath $StateFile -ErrorAction SilentlyContinue
} else {
    $state = Read-JsonFile $StateFile
}

$session = $null
if ($state -and $state.sessionId) { $session = Resume-LinkedSession $state }
if (-not $session) { $session = New-LinkedSession }

if (-not $session) {
    Write-Problem 'No Claude background session is available.'
    if (-not $NoAttach) {
        Write-Problem 'Starting a normal Claude session instead; it closes with the editor.'
        & claude
    }
    exit 1
}

Write-JsonFile $StateFile ([ordered]@{
    sessionId  = $session.sessionId
    shortId    = $session.id
    name       = $SessionName
    projectDir = $ProjectDir
    updatedAt  = (Get-Date).ToString('o')
})

if ($NoAttach) {
    Write-Info "Session ready: $($session.id)"
    exit 0
}

Write-Info "Attaching to $($session.id). Ctrl+Z detaches; the session keeps running outside the editor."
& claude attach $session.id
Write-Info "Detached. Re-attach with: claude attach $($session.id)"
