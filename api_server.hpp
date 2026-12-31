// api_server.hpp: 外部AI（LLM / Bot）と通信するローカル HTTP/JSON API サーバーの宣言。
// ※ヘッダー依存を抑えるため raylib.h / winsock2.h は include しない。
#pragma once

#include <atomic>
#include <cstdint>
#ifndef __EMSCRIPTEN__
#include <mutex>
#endif
#include <string>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif
#include <vector>

// POST /action で受け取る戦車操作コマンド（直接指定と階層型戦術指定の両対応）。
struct ApiActionCmd {
    int tankId = 0;

    bool hasThrottle = false;
    float throttle = 0.0f;
    bool hasTurn = false;
    float turn = 0.0f;

    bool hasMoveAngle = false;
    float moveAngle = 0.0f;
    bool hasMoveTarget = false;
    float moveX = 0.0f;
    float moveY = 0.0f;

    bool hasTurretAngle = false;
    float turretAngle = 0.0f;
    bool hasAimTarget = false;
    float aimX = 0.0f;
    float aimY = 0.0f;

    bool fire = false;
    bool placeMine = false;
    float duration = 0.8f;
    std::string label;

    // Hierarchical tactical AI fields (60FPS continuous control).
    std::string strategy;
    bool hasTargetId = false;
    int targetId = -1;
    bool hasDodgeBullets = false;
    bool dodgeBullets = true;
    std::string comment;
};

// POST /reset で受け取るモード・ステージ・Step-Sync リセット要求。
struct ApiResetCmd {
    int stageIndex = -1; // -1 = keep current stage
    bool hasMode = false;
    int mode = 0;        // 0 = normal, 1 = ai_vs_cpu, 2 = ai_battle, 3 = human_vs_ai, 4 = secret_boss, 5 = ai_vs_omega
    int fighters = 2;
    bool newRun = false;
    bool hasStepSync = false;
    bool stepSync = false;
};

// Windows ウィンドウの IME を無効化して、GLFW キー入力の取りこぼし（VK_PROCESSKEY）を防ぐ。
void DisableWindowIme(void* nativeWindowHandle);

// バックグラウンドスレッドで HTTP 要求を受け付け、メインスレッドへ安全に受け渡すサーバー。
class ApiServer {
public:
    ApiServer() = default;
    ~ApiServer();

    ApiServer(const ApiServer&) = delete;
    ApiServer& operator=(const ApiServer&) = delete;

    bool Start(int port = 8765);
    void Stop();

    bool IsRunning() const { return running_.load(); }
    int Port() const { return port_; }
    int ReceivedActionCount() const { return rxActionCount_.load(); }
    int LastError() const { return lastError_.load(); }

    void UpdateStateJson(std::string json);
    void DrainActions(std::vector<ApiActionCmd>& outActions);
    bool ConsumeReset(ApiResetCmd& outReset);
    bool ConsumeStep(float& outSeconds);

private:
    std::atomic<bool> running_{false};
    std::atomic<int> rxActionCount_{0};
    std::atomic<int> lastError_{0};
    int port_ = 8765;
#ifndef __EMSCRIPTEN__
    std::uintptr_t listenSocket_ = static_cast<std::uintptr_t>(~std::uintptr_t{0});
    bool wsaInitialized_ = false;
    std::thread serverThread_;

    mutable std::mutex stateMutex_;
    std::string stateJson_ = "{\"state\":\"init\"}";

    std::mutex cmdMutex_;
    std::vector<ApiActionCmd> pendingActions_;
    bool hasPendingReset_ = false;
    ApiResetCmd pendingReset_{};
    float pendingStepSeconds_ = 0.0f;

    void ServerLoop();
    void HandleClient(std::uintptr_t clientSocket);
    std::string GetStateJson() const;
#endif
};
