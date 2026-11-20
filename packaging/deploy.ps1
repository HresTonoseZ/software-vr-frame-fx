<#
.SYNOPSIS
  Copies a FrameFX package to the Steam Frame over SSH and installs it.

.EXAMPLE
  .\packaging\deploy.ps1                       # newest dist\framefx-aarch64.tar.gz -> frame.local
  .\packaging\deploy.ps1 -FrameHost 192.168.1.50
  .\packaging\deploy.ps1 -Probe                # only run the read-only stage-0 probe
  .\packaging\deploy.ps1 -Uninstall
#>
param(
  [string]$FrameHost = 'frame.local',
  [string]$User = 'steamos',
  [string]$Package = '',
  [switch]$Probe,
  [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$target = "$User@$FrameHost"

if ($Probe) {
  scp "$PSScriptRoot\probe.sh" "${target}:/tmp/framefx-probe.sh"
  if ($LASTEXITCODE -ne 0) { throw "scp failed" }
  ssh $target 'bash /tmp/framefx-probe.sh'
  exit $LASTEXITCODE
}

if ($Uninstall) {
  ssh $target 'bash "${XDG_DATA_HOME:-$HOME/.local/share}/framefx/install.sh" --uninstall'
  exit $LASTEXITCODE
}

if (-not $Package) {
  $found = Get-ChildItem (Join-Path $root 'dist') -Filter 'framefx-*.tar.gz' -ErrorAction SilentlyContinue |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
  if (-not $found) { throw "No package in dist\. Build one first (see README) or pass -Package." }
  $Package = $found.FullName
}
Write-Host "Package: $Package -> $target"

scp $Package "${target}:/tmp/framefx-pkg.tar.gz"
if ($LASTEXITCODE -ne 0) { throw "scp failed" }
ssh $target 'set -e; rm -rf ~/framefx-pkg; mkdir -p ~/framefx-pkg; tar -xzf /tmp/framefx-pkg.tar.gz -C ~/framefx-pkg; bash ~/framefx-pkg/framefx/install.sh'
exit $LASTEXITCODE
