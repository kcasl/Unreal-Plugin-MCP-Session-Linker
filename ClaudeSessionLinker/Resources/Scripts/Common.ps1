# Shared helpers for ClaudeLink.ps1 and RebuildAndRestart.ps1. Dot-source it: . (Join-Path $PSScriptRoot 'Common.ps1')
# Keep this file ASCII-only: Windows PowerShell 5.1 reads BOM-less scripts in the ANSI code page.

$script:LogPrefix = '[ClaudeLink]'

function Write-Info([string]$Message) { Write-Host "$script:LogPrefix $Message" -ForegroundColor Cyan }
function Write-Problem([string]$Message) { Write-Host "$script:LogPrefix $Message" -ForegroundColor Yellow }

# <Project>/Saved/ClaudeSessionLinker, created if missing. File names match UE::ClaudeSessionLinker::StateFile.
function Get-StateDir([string]$ProjectDir) {
    $dir = Join-Path $ProjectDir 'Saved\ClaudeSessionLinker'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    return $dir
}

function Read-JsonFile([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return $null }
    try { return Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json } catch { return $null }
}

function Write-JsonFile([string]$Path, $Value) {
    $Value | ConvertTo-Json | Set-Content -LiteralPath $Path -Encoding UTF8
}

function Find-ProjectFile([string]$Dir) {
    $found = Get-ChildItem -LiteralPath $Dir -Filter *.uproject -File -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.FullName }
    return ''
}

# Runs claude and returns its output lines (stdout and stderr) as strings.
# claude writes UTF-8; without this, Windows PowerShell decodes it in the OEM code page and mangles
# non-ASCII session names and paths.
function Invoke-Claude([string[]]$Arguments) {
    $previous = $null
    try { $previous = [Console]::OutputEncoding; [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { $previous = $null }
    try {
        return @(& claude @Arguments 2>&1 | ForEach-Object { "$_" })
    } finally {
        if ($previous) { try { [Console]::OutputEncoding = $previous } catch {} }
    }
}
