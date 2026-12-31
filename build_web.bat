@echo off
chcp 65001 >nul
rem Windows -> Emscripten (WebAssembly) build script -> web\index.html
rem 日本語説明: C++17 + raylib (Web) + Emscripten でブラウザ版をビルドします。
setlocal
pushd "%~dp0"

set "RAYLIB_DIR=C:\raylib\raylib\src"
set "EMSDK_ENV=C:\raylib\emsdk\emsdk_env.bat"

where em++ >nul 2>&1
if errorlevel 1 (
    if exist "%EMSDK_ENV%" (
        call "%EMSDK_ENV%"
    ) else (
        echo [ERROR] em++ not found and "%EMSDK_ENV%" does not exist.
        popd
        exit /b 1
    )
)

if not exist "web" mkdir "web"
if not exist "%RAYLIB_DIR%\libraylib.web.a" (
    echo [ERROR] Missing "%RAYLIB_DIR%\libraylib.web.a".
    popd
    exit /b 1
)
if not exist "models\rl_boss.bin" (
    echo [ERROR] Missing "models\rl_boss.bin".
    popd
    exit /b 1
)

em++ -std=c++17 -O2 -Wall -Wextra -DPLATFORM_WEB ^
    main.cpp game.cpp ai.cpp audio.cpp api_server.cpp replay.cpp rl_policy.cpp ^
    -o web/index.html ^
    -isystem "%RAYLIB_DIR%" "%RAYLIB_DIR%\libraylib.web.a" ^
    -sUSE_GLFW=3 ^
    -sINITIAL_MEMORY=67108864 ^
    -sFORCE_FILESYSTEM=1 ^
    -sEXPORTED_RUNTIME_METHODS=ccall ^
    -sMINIFY_HTML=0 ^
    --shell-file web/shell.html ^
    --preload-file models/rl_boss.bin

if errorlevel 1 (
    echo Web build failed.
    popd
    exit /b %errorlevel%
)

echo.
echo Web build succeeded: web\index.html
echo Local test server:   python -m http.server 8000 --directory web
popd
