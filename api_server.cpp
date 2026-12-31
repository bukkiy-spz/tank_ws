// api_server.cpp: Winsock2 による軽量 HTTP/JSON API サーバー実装（外部AI連携用）。
#include "api_server.hpp"

#ifdef __EMSCRIPTEN__

// Emscripten (Web) ビルド時は HTTP/Winsock2 サーバーおよび Win32 IME API を空スタブ化。
ApiServer::~ApiServer() = default;

bool ApiServer::Start(int) {
    return false;
}

void ApiServer::Stop() {}

void ApiServer::UpdateStateJson(std::string) {}

void ApiServer::DrainActions(std::vector<ApiActionCmd>&) {}

bool ApiServer::ConsumeReset(ApiResetCmd&) {
    return false;
}

bool ApiServer::ConsumeStep(float&) {
    return false;
}

void DisableWindowIme(void*) {}

#else

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace {

bool SkipWs(const std::string& s, std::size_t& pos) {
    while (pos < s.size() && std::isspace(static_cast<unsigned char>(s[pos]))) {
        ++pos;
    }
    return pos < s.size();
}

bool FindJsonValueStart(const std::string& json, const std::string& key, std::size_t& outPos) {
    const std::string pattern = "\"" + key + "\"";
    std::size_t searchFrom = 0;
    while (true) {
        const std::size_t found = json.find(pattern, searchFrom);
        if (found == std::string::npos) {
            return false;
        }
        std::size_t pos = found + pattern.size();
        if (!SkipWs(json, pos)) {
            return false;
        }
        if (json[pos] == ':') {
            ++pos;
            if (!SkipWs(json, pos)) {
                return false;
            }
            outPos = pos;
            return true;
        }
        searchFrom = found + pattern.size();
    }
}

bool TryGetJsonNumber(const std::string& json, const std::string& key, float& outVal) {
    std::size_t pos = 0;
    if (!FindJsonValueStart(json, key, pos)) {
        return false;
    }
    const char* start = json.c_str() + pos;
    char* end = nullptr;
    const float val = std::strtof(start, &end);
    if (end == start) {
        return false;
    }
    outVal = val;
    return true;
}

bool TryGetJsonInt(const std::string& json, const std::string& key, int& outVal) {
    float f = 0.0f;
    if (!TryGetJsonNumber(json, key, f)) {
        return false;
    }
    outVal = static_cast<int>(f);
    return true;
}

bool TryGetJsonBool(const std::string& json, const std::string& key, bool& outVal) {
    std::size_t pos = 0;
    if (!FindJsonValueStart(json, key, pos)) {
        return false;
    }
    if (json.compare(pos, 4, "true") == 0) {
        outVal = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        outVal = false;
        return true;
    }
    return false;
}

bool TryGetJsonString(const std::string& json, const std::string& key, std::string& outVal) {
    std::size_t pos = 0;
    if (!FindJsonValueStart(json, key, pos)) {
        return false;
    }
    if (json[pos] != '"') {
        return false;
    }
    ++pos;
    std::string result;
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '\\' && pos < json.size()) {
            const char esc = json[pos++];
            switch (esc) {
                case '"': result.push_back('"'); break;
                case '\\': result.push_back('\\'); break;
                case 'n': result.push_back('\n'); break;
                case 'r': result.push_back('\r'); break;
                case 't': result.push_back('\t'); break;
                default: result.push_back(esc); break;
            }
        } else if (c == '"') {
            outVal = result;
            return true;
        } else {
            result.push_back(c);
        }
    }
    return false;
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::string BuildHttpResponse(int statusCode, const char* statusText,
                              const std::string& body,
                              const char* contentType = "application/json") {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << statusCode << " " << statusText << "\r\n"
        << "Content-Type: " << contentType << "\r\n"
        << "Access-Control-Allow-Origin: *\r\n"
        << "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        << "Access-Control-Allow-Headers: Content-Type\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    return oss.str();
}

void SendAll(SOCKET sock, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int chunk = send(sock, data.data() + sent, static_cast<int>(data.size() - sent), 0);
        if (chunk <= 0) {
            break;
        }
        sent += static_cast<std::size_t>(chunk);
    }
}

bool ReadHttpRequest(SOCKET sock, std::string& outRequest, std::string& outBody) {
    DWORD timeoutMs = 400;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));

    std::string buffer;
    buffer.reserve(1024);
    char chunk[2048];
    std::size_t headerEnd = std::string::npos;
    std::size_t contentLength = 0;

    while (buffer.size() < 65536) {
        const int n = recv(sock, chunk, static_cast<int>(sizeof(chunk)), 0);
        if (n <= 0) {
            break;
        }
        buffer.append(chunk, static_cast<std::size_t>(n));

        if (headerEnd == std::string::npos) {
            headerEnd = buffer.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                const std::string lowerHeaders = ToLowerAscii(buffer.substr(0, headerEnd));
                const std::size_t clPos = lowerHeaders.find("content-length:");
                if (clPos != std::string::npos) {
                    const char* numStart = lowerHeaders.c_str() + clPos + 15;
                    contentLength = static_cast<std::size_t>(std::max(0L, std::strtol(numStart, nullptr, 10)));
                }
            }
        }

        if (headerEnd != std::string::npos) {
            const std::size_t bodyStart = headerEnd + 4;
            if (buffer.size() - bodyStart >= contentLength) {
                outRequest = buffer.substr(0, headerEnd);
                outBody = buffer.substr(bodyStart, contentLength);
                return true;
            }
        }
    }

    if (headerEnd != std::string::npos) {
        outRequest = buffer.substr(0, headerEnd);
        outBody = buffer.substr(headerEnd + 4);
        return true;
    }
    return false;
}

} // namespace

ApiServer::~ApiServer() {
    Stop();
}

// 指定ポート（デフォルト 127.0.0.1:8765）で待ち受けソケットを開き、受信スレッドを起動。
bool ApiServer::Start(int port) {
    if (running_.load()) {
        return true;
    }

    WSADATA wsaData{};
    const int wsaRes = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (wsaRes != 0) {
        lastError_.store(wsaRes);
        return false;
    }
    wsaInitialized_ = true;

    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        lastError_.store(WSAGetLastError());
        WSACleanup();
        wsaInitialized_ = false;
        return false;
    }

    int opt = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u_short>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // 127.0.0.1 only

    if (bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        lastError_.store(WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        wsaInitialized_ = false;
        return false;
    }

    if (listen(sock, 8) == SOCKET_ERROR) {
        lastError_.store(WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        wsaInitialized_ = false;
        return false;
    }

    lastError_.store(0);
    rxActionCount_.store(0);
    port_ = port;
    listenSocket_ = static_cast<std::uintptr_t>(sock);
    running_.store(true);
    serverThread_ = std::thread(&ApiServer::ServerLoop, this);
    return true;
}

void ApiServer::Stop() {
    const bool wasRunning = running_.exchange(false);
    if (serverThread_.joinable()) {
        serverThread_.join();
    }

    const SOCKET sock = static_cast<SOCKET>(listenSocket_);
    if (wasRunning && sock != INVALID_SOCKET) {
        closesocket(sock);
    }
    listenSocket_ = static_cast<std::uintptr_t>(INVALID_SOCKET);

    if (wsaInitialized_) {
        WSACleanup();
        wsaInitialized_ = false;
    }
}

void ApiServer::UpdateStateJson(std::string json) {
    std::lock_guard<std::mutex> lock(stateMutex_);
    stateJson_ = std::move(json);
}

std::string ApiServer::GetStateJson() const {
    std::lock_guard<std::mutex> lock(stateMutex_);
    return stateJson_;
}

void ApiServer::DrainActions(std::vector<ApiActionCmd>& outActions) {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (pendingActions_.empty()) {
        return;
    }
    outActions.insert(outActions.end(), pendingActions_.begin(), pendingActions_.end());
    pendingActions_.clear();
}

bool ApiServer::ConsumeReset(ApiResetCmd& outReset) {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (!hasPendingReset_) {
        return false;
    }
    outReset = pendingReset_;
    hasPendingReset_ = false;
    return true;
}

bool ApiServer::ConsumeStep(float& outSeconds) {
    std::lock_guard<std::mutex> lock(cmdMutex_);
    if (pendingStepSeconds_ <= 0.0f) {
        return false;
    }
    outSeconds = pendingStepSeconds_;
    pendingStepSeconds_ = 0.0f;
    return true;
}

// クライアント接続を受け付けるバックグラウンドループ。
void ApiServer::ServerLoop() {
    const SOCKET listenSock = static_cast<SOCKET>(listenSocket_);
    while (running_.load()) {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(listenSock, &readSet);

        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 100000; // 100ms timeout so Stop() returns promptly

        const int ready = select(0, &readSet, nullptr, nullptr, &tv);
        if (ready <= 0) {
            continue;
        }

        SOCKET client = accept(listenSock, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            continue;
        }

        HandleClient(static_cast<std::uintptr_t>(client));
        closesocket(client);
    }
}

// HTTP エンドポイント（/health, /state, /action, /reset, /step）を振り分けて応答。
void ApiServer::HandleClient(std::uintptr_t clientSocket) {
    const SOCKET sock = static_cast<SOCKET>(clientSocket);
    std::string header;
    std::string body;
    if (!ReadHttpRequest(sock, header, body)) {
        return;
    }

    const std::size_t lineEnd = header.find("\r\n");
    const std::string requestLine = (lineEnd == std::string::npos) ? header : header.substr(0, lineEnd);
    std::istringstream iss(requestLine);
    std::string method;
    std::string rawTarget;
    iss >> method >> rawTarget;

    const std::size_t qPos = rawTarget.find('?');
    const std::string path = (qPos == std::string::npos) ? rawTarget : rawTarget.substr(0, qPos);

    if (method == "OPTIONS") {
        SendAll(sock, BuildHttpResponse(204, "No Content", ""));
        return;
    }

    if (method == "GET" && path == "/health") {
        SendAll(sock, BuildHttpResponse(200, "OK", "{\"status\":\"ok\"}"));
        return;
    }

    if (method == "GET" && path == "/state") {
        SendAll(sock, BuildHttpResponse(200, "OK", GetStateJson()));
        return;
    }

    if (method == "POST" && path == "/action") {
        ApiActionCmd cmd;
        TryGetJsonInt(body, "tank_id", cmd.tankId);
        cmd.hasThrottle = TryGetJsonNumber(body, "throttle", cmd.throttle);
        cmd.hasTurn = TryGetJsonNumber(body, "turn", cmd.turn);
        cmd.hasMoveAngle = TryGetJsonNumber(body, "move_angle", cmd.moveAngle);
        float mx = 0.0f;
        float my = 0.0f;
        if (TryGetJsonNumber(body, "move_x", mx) && TryGetJsonNumber(body, "move_y", my)) {
            cmd.hasMoveTarget = true;
            cmd.moveX = mx;
            cmd.moveY = my;
        }
        cmd.hasTurretAngle = TryGetJsonNumber(body, "turret_angle", cmd.turretAngle);
        float ax = 0.0f;
        float ay = 0.0f;
        if (TryGetJsonNumber(body, "aim_x", ax) && TryGetJsonNumber(body, "aim_y", ay)) {
            cmd.hasAimTarget = true;
            cmd.aimX = ax;
            cmd.aimY = ay;
        }
        TryGetJsonBool(body, "fire", cmd.fire);
        TryGetJsonBool(body, "place_mine", cmd.placeMine);
        float dur = 0.8f;
        if (TryGetJsonNumber(body, "duration", dur)) {
            cmd.duration = std::max(0.05f, std::min(dur, 5.0f));
        }
        TryGetJsonString(body, "name", cmd.label);
        TryGetJsonString(body, "strategy", cmd.strategy);
        cmd.hasTargetId = TryGetJsonInt(body, "target_id", cmd.targetId);
        cmd.hasDodgeBullets = TryGetJsonBool(body, "dodge_bullets", cmd.dodgeBullets);
        TryGetJsonString(body, "comment", cmd.comment);
        if (cmd.comment.size() > 64) {
            cmd.comment.resize(64);
        }

        {
            std::lock_guard<std::mutex> lock(cmdMutex_);
            if (pendingActions_.size() < 64) {
                pendingActions_.push_back(std::move(cmd));
            }
        }
        rxActionCount_.fetch_add(1);
        SendAll(sock, BuildHttpResponse(200, "OK", "{\"ok\":true}"));
        return;
    }

    if (method == "POST" && path == "/step") {
        float seconds = 0.4f;
        TryGetJsonNumber(body, "seconds", seconds);
        seconds = std::max(0.05f, std::min(seconds, 2.0f));
        {
            std::lock_guard<std::mutex> lock(cmdMutex_);
            pendingStepSeconds_ = std::min(5.0f, pendingStepSeconds_ + seconds);
        }
        SendAll(sock, BuildHttpResponse(200, "OK", "{\"ok\":true}"));
        return;
    }

    if (method == "POST" && path == "/reset") {
        ApiResetCmd reset;
        TryGetJsonInt(body, "stage", reset.stageIndex);
        std::string mode;
        if (TryGetJsonString(body, "mode", mode)) {
            const std::string lm = ToLowerAscii(mode);
            reset.hasMode = true;
            if (lm == "ai_vs_omega" || lm == "llm_vs_omega" || lm == "ai_vs_rl") {
                reset.mode = 5;
            } else if (lm == "secret_boss" || lm == "rl_boss" || lm == "omega") {
                reset.mode = 4;
            } else if (lm == "ai_battle") {
                reset.mode = 2;
            } else if (lm == "human_vs_ai" || lm == "player_vs_ai" || lm == "p_vs_ai") {
                reset.mode = 3;
            } else if (lm == "ai_vs_cpu" || lm == "ai_vs_ai_cpu") {
                reset.mode = 1;
            } else {
                reset.mode = 0;
            }
        }
        int fighters = 2;
        if (TryGetJsonInt(body, "fighters", fighters)) {
            reset.fighters = std::max(2, std::min(fighters, 4));
        }
        TryGetJsonBool(body, "new_run", reset.newRun);
        reset.hasStepSync = TryGetJsonBool(body, "step_sync", reset.stepSync);
        {
            std::lock_guard<std::mutex> lock(cmdMutex_);
            pendingReset_ = reset;
            hasPendingReset_ = true;
        }
        SendAll(sock, BuildHttpResponse(200, "OK", "{\"ok\":true}"));
        return;
    }

    SendAll(sock, BuildHttpResponse(404, "Not Found", "{\"error\":\"not_found\"}"));
}

void DisableWindowIme(void* nativeWindowHandle) {
    if (nativeWindowHandle == nullptr) {
        return;
    }
    HMODULE imm32 = LoadLibraryA("imm32.dll");
    if (imm32 == nullptr) {
        return;
    }
    using ImmAssociateContextFn = void* (__stdcall *)(HWND, void*);
    const FARPROC rawProc = GetProcAddress(imm32, "ImmAssociateContext");
    if (rawProc != nullptr) {
        ImmAssociateContextFn fn = nullptr;
        static_assert(sizeof(fn) == sizeof(rawProc), "Unexpected function pointer size");
        std::memcpy(&fn, &rawProc, sizeof(fn));
        fn(static_cast<HWND>(nativeWindowHandle), nullptr);
    }
    FreeLibrary(imm32);
}

#endif // __EMSCRIPTEN__
