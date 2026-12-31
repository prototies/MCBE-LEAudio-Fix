param(
    [switch]$Package
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$srcDir   = Join-Path $repoRoot "src"
$distDir  = Join-Path $repoRoot "dist"
$modDir   = Join-Path $distDir "MCBE-LEAudio-Fix"

New-Item -ItemType Directory -Force -Path $modDir | Out-Null

$cxx = $env:CXX
if (-not $cxx) { $cxx = "g++" }

$outDll = Join-Path $modDir "mcbe_leaudio_fix.dll"
$srcCpp = Join-Path $srcDir "mcbe_leaudio_fix.cpp"

& $cxx `
    -shared -O3 -std=c++17 `
    -fno-exceptions -fno-rtti `
    -ffunction-sections -fdata-sections `
    "-ffile-prefix-map=$repoRoot=." `
    -Wall -Wextra -Wno-unused-parameter `
    -static-libgcc -static-libstdc++ `
    "-Wl,--gc-sections" -s `
    -o $outDll `
    $srcCpp `
    -lole32

if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }

Copy-Item (Join-Path $repoRoot "manifest.json") (Join-Path $modDir "manifest.json") -Force
Copy-Item (Join-Path $repoRoot "mcbe_leaudio_fix.ini") (Join-Path $modDir "mcbe_leaudio_fix.ini") -Force

Write-Host "Built (O3 stripped): $outDll"

if ($Package) {
    $stageDir = Join-Path $distDir "stage"
    if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path (Join-Path $stageDir "MCBE-LEAudio-Fix") | Out-Null

    Copy-Item (Join-Path $modDir "manifest.json") (Join-Path $stageDir "MCBE-LEAudio-Fix\manifest.json") -Force
    Copy-Item (Join-Path $modDir "mcbe_leaudio_fix.dll") (Join-Path $stageDir "MCBE-LEAudio-Fix\mcbe_leaudio_fix.dll") -Force
    Copy-Item (Join-Path $modDir "mcbe_leaudio_fix.ini") (Join-Path $stageDir "MCBE-LEAudio-Fix\mcbe_leaudio_fix.ini") -Force
    Copy-Item (Join-Path $repoRoot "CHANGELOG.md") (Join-Path $stageDir "CHANGELOG.md") -Force
    Copy-Item (Join-Path $repoRoot "LICENSE") (Join-Path $stageDir "LICENSE") -Force
    Copy-Item (Join-Path $repoRoot "README.md") (Join-Path $stageDir "README.md") -Force
    Copy-Item (Join-Path $repoRoot "README_zh.md") (Join-Path $stageDir "README_zh.md") -Force

    $zipPath = Join-Path $distDir "MCBE-LEAudio-Fix-client-windows-x64.zip"
    if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
    Compress-Archive -Path (Join-Path $stageDir "*") -DestinationPath $zipPath -CompressionLevel Optimal
    Remove-Item $stageDir -Recurse -Force

    Write-Host "Packaged LIP zip: $zipPath"
}
