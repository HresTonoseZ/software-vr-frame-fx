<#
.SYNOPSIS
  Builds the aarch64 FrameFX package locally with Docker (QEMU emulation).
  Output: dist\framefx-aarch64.tar.gz
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
  throw "Docker is not installed. Install Docker Desktop, or use the GitHub Actions build (see README)."
}
Push-Location $root
try {
  docker buildx build --platform linux/arm64 -f docker/Dockerfile --target export -o dist .
  if ($LASTEXITCODE -ne 0) { throw "docker build failed" }
  Get-ChildItem dist -Filter 'framefx-*.tar.gz' | ForEach-Object { Write-Host "built $($_.FullName)" }
} finally {
  Pop-Location
}
