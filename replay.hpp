// replay.hpp: 60FPS バイナリリプレイ（.trp）のフレーム記録構造と再生クラスの宣言。
#pragma once

#include "audio.hpp"
#include "types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// 1フレーム分の戦車スナップショット（ステルス状態やAIコメントも含む）。
struct ReplayTankSnap {
    Vector2 pos = Vector2{0.0f, 0.0f};
    float bodyAngle = 0.0f;
    float turretAngle = 0.0f;
    float radius = kTankRadius;
    float bodyLength = kTankBodyLength;
    float bodyWidth = kTankBodyWidth;
    Color bodyColor = BLUE;
    Color turretColor = DARKBLUE;
    Color treadColor = DARKGRAY;
    int specIndex = -1;
    bool alive = true;
    bool isStealth = false;
    std::string displayName;
    std::string comment;
};

// 1フレーム分の盤面・全エンティティ・効果音フラグのスナップショット。
struct ReplayFrame {
    int stageIndex = 0;
    int lives = kInitialLives;
    int gameMode = 0;
    int gameState = 0;
    float simTime = 0.0f;
    std::uint32_t sfxFlags = 0;
    std::string stageName;
    std::string winnerName;
    std::array<char, kGridCols * kGridRows> grid{};
    std::vector<ReplayTankSnap> tanks;
    std::vector<Bullet> bullets;
    std::vector<Bomb> bombs;
    std::vector<Explosion> explosions;
    std::vector<TreadMark> treadMarks;
    std::vector<SmokeParticle> smokeParticles;
};

// リプレイデータの蓄積およびバイナリファイル（.trp）への保存・読込クラス。
class ReplayData {
public:
    static constexpr std::size_t kMaxFrames = 18000; // 5 minutes at 60 FPS

    void Clear();
    void PushFrame(ReplayFrame frame);

    bool SaveToFile(const std::string& path) const;
    bool LoadFromFile(const std::string& path);

    const std::vector<ReplayFrame>& Frames() const { return frames_; }
    bool Empty() const { return frames_.empty(); }
    std::size_t FrameCount() const { return frames_.size(); }

private:
    std::vector<ReplayFrame> frames_;
};

// 記録済みリプレイの再生・一時停止・倍速・シーク・HUD描画を担当するクラス。
class ReplayPlayer {
public:
    void Load(const ReplayData& data, const std::string& sourceLabel = "Latest Match");
    bool LoadFile(const std::string& path);

    void Update(float dt, SoundSystem& audio);
    void Draw() const;

    bool HasData() const { return !data_.Empty(); }
    bool IsPaused() const { return paused_; }
    void TogglePause() { paused_ = !paused_; }
    float Speed() const { return speed_; }

private:
    ReplayData data_;
    std::string sourceLabel_;
    double frameCursor_ = 0.0;
    int lastPlayedFrame_ = -1;
    bool paused_ = false;
    float speed_ = 1.0f;

    void TriggerFrameSfx(std::uint32_t flags, SoundSystem& audio) const;
};
