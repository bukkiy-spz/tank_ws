// main.cpp: エントリーポイント。コマンドライン引数の解析、ウィンドウ初期化、メインループを担当。
#include "game.hpp"
#include "raylib.h"
#include "types.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>

namespace {

TankGame* g_webGame = nullptr;

void WebMainLoop() {
    if (g_webGame == nullptr) {
        return;
    }
    const float dt = ClampFloat(GetFrameTime(), 0.0f, 0.05f);
    g_webGame->Update(dt);

    BeginDrawing();
    g_webGame->Draw();
    EndDrawing();
}

} // namespace
#endif

int main(int argc, char* argv[]) {
    int apiPort = 8765;
    GameMode startMode = GameMode::Normal;
    int fighters = 2;
    int startStage = 0;
    bool stepSync = false;
    std::string replayPath;

    // コマンドライン引数（モード・対戦数・ステージ・APIポート・Step-Sync・リプレイ）を解析。
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            apiPort = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--ai-battle") == 0) {
            startMode = GameMode::AIBattle;
        } else if (std::strcmp(argv[i], "--ai-vs-cpu") == 0) {
            startMode = GameMode::AIVsCpu;
        } else if (std::strcmp(argv[i], "--human-vs-ai") == 0) {
            startMode = GameMode::HumanVsAI;
        } else if (std::strcmp(argv[i], "--rl-boss") == 0 || std::strcmp(argv[i], "--secret-boss") == 0) {
            startMode = GameMode::SecretBoss;
        } else if (std::strcmp(argv[i], "--ai-vs-omega") == 0 ||
                   std::strcmp(argv[i], "--llm-vs-omega") == 0 ||
                   std::strcmp(argv[i], "--ai-vs-rl") == 0) {
            startMode = GameMode::AIVsOmega;
        } else if (std::strcmp(argv[i], "--fighters") == 0 && i + 1 < argc) {
            fighters = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--stage") == 0 && i + 1 < argc) {
            startStage = std::max(0, std::atoi(argv[++i]) - 1);
        } else if (std::strcmp(argv[i], "--step-sync") == 0) {
            stepSync = true;
        } else if (std::strcmp(argv[i], "--replay") == 0 && i + 1 < argc) {
            replayPath = argv[++i];
        }
    }

    // raylib ウィンドウと音響システムを初期化し、起動オプションを反映。
    InitWindow(kScreenWidth, kScreenHeight, "Tank Arena - Raylib");
#ifndef __EMSCRIPTEN__
    DisableWindowIme(GetWindowHandle());
    SetTargetFPS(kTargetFps);
#endif

    TankGame game;
#ifndef __EMSCRIPTEN__
    game.InitAudio();
#endif
    if (startMode != GameMode::Normal) {
        game.SetGameMode(startMode, fighters);
    }
    if (startStage > 0) {
        game.LoadStage(startStage);
    }
    if (stepSync) {
        game.SetStepSync(true);
    }
    if (!replayPath.empty()) {
        if (game.StartReplayFromFile(replayPath)) {
            std::cout << "[REPLAY] Playing " << replayPath << std::endl;
        } else {
            std::cerr << "[REPLAY] Failed to load " << replayPath << std::endl;
        }
    }
#ifdef __EMSCRIPTEN__
    (void)apiPort;
    g_webGame = &game;
    emscripten_set_main_loop(WebMainLoop, 0, 1);
    g_webGame = nullptr;
#else
    if (game.StartApi(apiPort)) {
        std::cout << "[API] Listening on http://127.0.0.1:" << apiPort << std::endl;
    } else {
        std::cerr << "[API] Failed to start on port " << apiPort << std::endl;
    }

    // メインループ: フレーム経過時間を取得してゲーム状態更新・描画を実行。
    while (!WindowShouldClose()) {
        const float dt = ClampFloat(GetFrameTime(), 0.0f, 0.05f);
        game.Update(dt);

        BeginDrawing();
        game.Draw();
        EndDrawing();
    }
#endif

    game.Shutdown();
    CloseWindow();
    return 0;
}
