@echo off
chcp 65001 >nul
rem Build headless RL simulator DLL (rl_sim.dll) for train_rl.py
rem 日本語説明: PyTorch ROCm 学習用の高速ヘッドレス C++ シミュレータ DLL をビルドします
setlocal
g++ -shared -O3 -std=c++17 -Wall -Wextra -Wpedantic -Werror -DRL_HEADLESS -static-libgcc -static-libstdc++ "%~dp0rl_sim.cpp" "%~dp0rl_policy.cpp" -o "%~dp0rl_sim.dll" -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic
if errorlevel 1 (
    echo Build failed.
    exit /b %errorlevel%
)
echo Build succeeded: %~dp0rl_sim.dll
