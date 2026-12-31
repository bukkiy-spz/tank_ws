# PowerShell 用ビルドスクリプト（MinGW64 g++ + C:\raylib を使用して tank.exe を生成）
# Build tank.exe using MinGW64 g++ and raylib installed at C:\raylib
$ErrorActionPreference = "Stop"

$raylibDir = "C:\raylib\raylib\src"
$sources = @(
    (Join-Path $PSScriptRoot "main.cpp"),
    (Join-Path $PSScriptRoot "game.cpp"),
    (Join-Path $PSScriptRoot "ai.cpp"),
    (Join-Path $PSScriptRoot "audio.cpp"),
    (Join-Path $PSScriptRoot "api_server.cpp"),
    (Join-Path $PSScriptRoot "replay.cpp"),
    (Join-Path $PSScriptRoot "rl_policy.cpp")
)
$output = Join-Path $PSScriptRoot "tank.exe"

g++ -std=c++17 -O2 -Wall -Wextra -static-libgcc -static-libstdc++ @sources -o $output -isystem $raylibDir "-L$raylibDir" -lraylib -lopengl32 -lgdi32 -lwinmm -lws2_32 "-Wl,-Bstatic" -lwinpthread "-Wl,-Bdynamic"

if ($LASTEXITCODE -ne 0) {
    Write-Host "Build failed (exit code $LASTEXITCODE)." -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "Build succeeded: $output" -ForegroundColor Green
