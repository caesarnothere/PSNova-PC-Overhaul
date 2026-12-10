<#
.SYNOPSIS
  Builds and installs the Phantasy Star Nova PC controls from your own Recomp Beta 4 installation.

.DESCRIPTION
  Nothing in the Recomp folder is changed. The client is compiled from the game files Recomp has already
  prepared, checked against the release's manifest, and kept in this folder with its own Player data
  (saves and settings) under client\Player.

.PARAMETER Recomp
  The Recomp Beta 4 folder: the one with "Phantasy Star Nova.exe", NovaData and engine.

.PARAMETER ImportSaves
  Copy the saves of the Recomp installation (NovaData\Player\savedata0) into the PC client once, when the
  PC client has none yet. The two then keep separate progress.

.PARAMETER Jobs
  Parallel compiler jobs (default 4).
#>
param(
    [Parameter(Mandatory = $true)][string]$Recomp,
    [switch]$ImportSaves,
    [int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$Recomp = (Resolve-Path -LiteralPath $Recomp).Path
$python = Join-Path $Recomp 'engine\python\python.exe'
if (-not (Test-Path -LiteralPath $python)) { throw "Recomp's Python was not found at $python. Pass the Recomp Beta 4 folder." }
$tools = Join-Path $root 'tools'

function Invoke-Tool([string]$tool, [string[]]$arguments) {
    $output = & $python -B -X utf8 (Join-Path $tools $tool) @arguments
    if ($LASTEXITCODE -ne 0) { throw "$tool $($arguments -join ' ') failed (exit $LASTEXITCODE)" }
    return $output
}

Write-Host 'Checking the Recomp installation and the game files...'
Invoke-Tool 'build.py' @('--installation', $Recomp, '--verify-inputs') | Write-Host
Write-Host 'Building the PC client (a few minutes)...'
Invoke-Tool 'build.py' @('player', '--installation', $Recomp, '--jobs', "$Jobs") | Write-Host
Write-Host 'Preparing the isolated client (copies the game assets once)...'
$candidate = (Invoke-Tool 'client.py' @('stage', 'player', '--installation', $Recomp) | Select-Object -Last 1).Trim()
Invoke-Tool 'client.py' @('activate', $candidate) | Out-Null

$player = Join-Path $root 'client\Player'
New-Item -ItemType Directory -Force -Path $player | Out-Null
$settings = Join-Path $player 'settings.ini'
if (-not (Test-Path -LiteralPath $settings)) {
    Set-Content -LiteralPath $settings -Value 'nova_pc_profile = 1' -Encoding ascii
}
if ($ImportSaves) {
    $saves = Join-Path $Recomp 'NovaData\Player\savedata0'
    $target = Join-Path $player 'savedata0'
    if (Test-Path -LiteralPath $target) {
        Write-Host 'The PC client already has saves: nothing imported.'
    } elseif (Test-Path -LiteralPath $saves) {
        Copy-Item -LiteralPath $saves -Destination $target -Recurse
        Write-Host "Imported the saves from $saves."
    } else {
        Write-Host "No saves at $saves."
    }
}
Set-Content -LiteralPath (Join-Path $root 'recomp-path.txt') -Value $Recomp -Encoding utf8
Write-Host "Installed client $candidate. Start the game with play.ps1."
