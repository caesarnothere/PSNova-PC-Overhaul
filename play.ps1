<#
.SYNOPSIS
  Starts Phantasy Star Nova with the PC controls (run install.ps1 once first).
#>
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$pathFile = Join-Path $root 'recomp-path.txt'
if (-not (Test-Path -LiteralPath $pathFile)) { throw 'Run install.ps1 first.' }
$Recomp = (Get-Content -LiteralPath $pathFile -Encoding utf8 | Select-Object -First 1).Trim()
$python = Join-Path $Recomp 'engine\python\python.exe'
& $python -B -X utf8 (Join-Path $root 'tools\client.py') play
exit $LASTEXITCODE
