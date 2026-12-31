@echo off
chcp 65001 >nul
rem Windows build script (MinGW64 g++ + C:\raylib\raylib\src -> tank.exe)
rem 日本語説明: C++17 + raylib で tank.exe をビルドします（詳細は README.md を参照）
setlocal
set "RAYLIB_DIR=C:\raylib\raylib\src"
g++ -std=c++17 -O2 -Wall -Wextra -static-libgcc -static-libstdc++ "%~dp0main.cpp" "%~dp0game.cpp" "%~dp0ai.cpp" "%~dp0audio.cpp" "%~dp0api_server.cpp" "%~dp0replay.cpp" "%~dp0rl_policy.cpp" -o "%~dp0tank.exe" -isystem "%RAYLIB_DIR%" -L"%RAYLIB_DIR%" -lraylib -lopengl32 -lgdi32 -lwinmm -lws2_32 -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic
if errorlevel 1 (
    echo Build failed.
    exit /b %errorlevel%
)
echo Build succeeded: %~dp0tank.exe
