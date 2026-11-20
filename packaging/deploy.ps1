<#
.SYNOPSIS
  Installs or removes FrameFX on the Steam Frame over SSH (used by Install.bat / Uninstall.bat).

.DESCRIPTION
  Install: takes the newest package (from the `builds` branch via git, or dist\),
  streams it to the headset over ONE ssh connection (so a password is asked at
  most once), unpacks it in /tmp, runs install.sh and deletes the temporary files.

.EXAMPLE
  .\packaging\deploy.ps1                         # asks for the headset address
  .\packaging\deploy.ps1 -FrameHost 192.168.1.50
  .\packaging\deploy.ps1 -Uninstall
  .\packaging\deploy.ps1 -Probe                  # read-only diagnostics
#>
param(
  [string]$FrameHost = '',
  [string]$User = 'steamos',
  [string]$Package = '',
  [switch]$Uninstall,
  [switch]$Probe
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

if (-not (Get-Command ssh -ErrorAction SilentlyContinue)) {
  throw "ssh is not available. Enable 'OpenSSH Client' in Windows Settings > Optional features."
}
if (-not $FrameHost) {
  $answer = Read-Host "Headset address [frame.local]"
  $FrameHost = if ($answer) { $answer.Trim() } else { 'frame.local' }
}
$target = "$User@$FrameHost"

# Runs ssh with an optional file as its stdin. The file is attached with cmd's
# `<` redirection: Windows OpenSSH corrupts binary data written to a stdin pipe.
# `$Command` must not contain double quotes.
function Invoke-Remote([string]$Command, [string]$StdinFile = '', [switch]$Tty) {
  $ttyArg = if ($Tty) { '-t ' } else { '' }
  $ssh = "ssh $ttyArg-o ConnectTimeout=15 $target `"$Command`""
  if ($StdinFile) { $ssh += " < `"$StdinFile`"" }
  $psi = New-Object System.Diagnostics.ProcessStartInfo 'cmd.exe', "/d /s /c `"$ssh`""
  $psi.UseShellExecute = $false
  $p = [System.Diagnostics.Process]::Start($psi)
  $p.WaitForExit()
  return $p.ExitCode
}

function Find-Git {
  $g = Get-Command git -ErrorAction SilentlyContinue
  if ($g) { return $g.Source }
  $desk = Get-ChildItem "$env:LOCALAPPDATA\GitHubDesktop\app-*\resources\app\git\cmd\git.exe" -ErrorAction SilentlyContinue |
    Sort-Object FullName -Descending | Select-Object -First 1
  if ($desk) { return $desk.FullName }
  return $null
}

# Newest package: the `builds` branch (CI output) if git can reach it, else dist\.
function Get-Package {
  $dist = Join-Path $root 'dist'
  $out = Join-Path $dist 'framefx-aarch64.tar.gz'
  $git = Find-Git
  if ($git -and (Test-Path (Join-Path $root '.git'))) {
    Write-Host "Fetching the latest build..."
    & $git -C $root fetch -q origin builds 2>$null
    if ($LASTEXITCODE -eq 0) {
      New-Item -ItemType Directory -Force $dist | Out-Null
      $psi = New-Object System.Diagnostics.ProcessStartInfo $git, "-C `"$root`" show origin/builds:framefx-aarch64.tar.gz"
      $psi.UseShellExecute = $false
      $psi.RedirectStandardOutput = $true
      $p = [System.Diagnostics.Process]::Start($psi)
      $fs = [IO.File]::Create("$out.tmp")
      try { $p.StandardOutput.BaseStream.CopyTo($fs) } finally { $fs.Close() }
      $p.WaitForExit()
      if ($p.ExitCode -eq 0 -and (Get-Item "$out.tmp").Length -gt 0) {
        Move-Item -Force "$out.tmp" $out
        return $out
      }
      Remove-Item "$out.tmp" -ErrorAction SilentlyContinue
    }
    Write-Host "Could not fetch the builds branch; using the local package if there is one."
  }
  if (Test-Path $out) { return $out }
  throw "No package found. Build one (see README) or put framefx-aarch64.tar.gz into dist\."
}

if ($Probe) {
  Write-Host "Running read-only diagnostics on $target ..."
  exit (Invoke-Remote 'bash -s' (Join-Path $PSScriptRoot 'probe.sh'))
}

if ($Uninstall) {
  Write-Host "Removing FrameFX from $target ..."
  $rc = Invoke-Remote 'f=~/.local/share/framefx/install.sh; if [ -f $f ]; then bash $f --uninstall; else echo FrameFX is not installed.; fi'
  exit $rc
}

if (-not $Package) { $Package = Get-Package }
Write-Host "Installing $(Split-Path -Leaf $Package) on $target ..."
# Unpacked straight from stdin into /tmp (RAM) and deleted afterwards.
$cmd = 'rm -rf /tmp/framefx-pkg && mkdir -p /tmp/framefx-pkg && tar -xzf - -C /tmp/framefx-pkg && bash /tmp/framefx-pkg/framefx/install.sh; rc=$?; rm -rf /tmp/framefx-pkg; exit $rc'
exit (Invoke-Remote $cmd $Package)
