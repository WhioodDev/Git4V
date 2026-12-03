<#
Builds the Release exe and the installer (dist\Git4V-Setup.exe).
  .\tools\make_installer.ps1            build + installer
  .\tools\make_installer.ps1 -Publish   ... and publish it as GitHub release v<version> (what the
                                        in-app updater downloads). Bump src\app\version.h first.
Needs: Visual Studio (CMake), Inno Setup 6 (winget install JRSoftware.InnoSetup), gh CLI for -Publish.
#>
param([switch]$Publish)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root

$version = (Select-String -Path src\app\version.h -Pattern 'GIT4V_VERSION_STR "([^"]+)"').Matches[0].Groups[1].Value
Write-Host "Git4V $version"

$cmake = (Get-Command cmake -ErrorAction SilentlyContinue).Source
if (-not $cmake) { $cmake = (Select-String -Path build\CMakeCache.txt -Pattern '^CMAKE_COMMAND:INTERNAL=(.+)$').Matches[0].Groups[1].Value }
& $cmake --build build --config Release --target gitp4
if ($LASTEXITCODE -ne 0) { throw 'build failed' }

$iscc = @((Get-Command iscc -ErrorAction SilentlyContinue).Source,
          "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe",
          "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
          "$env:ProgramFiles\Inno Setup 6\ISCC.exe") | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup not found: winget install JRSoftware.InnoSetup' }
& $iscc "/DAppVersion=$version" tools\Git4V.iss
if ($LASTEXITCODE -ne 0) { throw 'installer build failed' }
Write-Host "Installer: $root\dist\Git4V-Setup.exe"

if ($Publish) {
    gh release create "v$version" dist\Git4V-Setup.exe --title "Git4V $version" --generate-notes
    if ($LASTEXITCODE -ne 0) { throw 'gh release failed' }
}
