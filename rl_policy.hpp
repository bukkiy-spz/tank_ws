// rl_policy.hpp: 本番ゲーム（tank.exe）とヘッドレス学習環境（rl_sim.dll）で完全共有する
// 深層強化学習 V2（RLB2 / Masked PPO）の観測特徴抽出・行動デコード・純C++推論ネットワークの宣言。
// ※raylib.h への依存ゼロ。
#pragma once

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

inline constexpr int kRlArenaW = 800;
inline constexpr int kRlArenaH = 600;
inline constexpr int kRlTileSize = 40;
inline constexpr int kRlGridCols = 20;
inline constexpr int kRlGridRows = 15;

inline constexpr int kRlObsDim = 192;
inline constexpr int kRlActMove = 9;
inline constexpr int kRlActAim = 32;
inline constexpr int kRlActFire = 2;
inline constexpr int kRlActMine = 2;
inline constexpr int kRlMaskDim = kRlActMove + kRlActAim + kRlActFire + kRlActMine; // 45

inline constexpr int kRlHidden1 = 384;
inline constexpr int kRlHidden2 = 384;
inline constexpr int kRlHidden3 = 256;
inline constexpr int kRlFrameSkip = 1; // 60Hz 物理と完全同期（毎フレーム 16.7ms 反応・遅延最小）

struct RlVec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct RlObstacle {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    int type = 0; // 0 = Solid('#'), 1 = Destructible('B'), 2 = Pit('O')
    bool destroyed = false;
};

struct RlTank {
    int id = 0;
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float bodyAngle = 0.0f;
    float turretAngle = 0.0f;
    float radius = 15.0f;
    int ammoReady = 5;
    float fireCooldown = 0.0f;
    int minesReady = 1;
    bool alive = true;
    bool isStealth = false;
};

struct RlBullet {
    int ownerId = -1;
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float radius = 5.0f;
    int bouncesRemaining = 1;
};

struct RlBomb {
    int ownerId = -1;
    float x = 0.0f;
    float y = 0.0f;
    float radius = 11.0f;
    float blastRadius = 82.0f;
    float fuseTimer = 4.5f;
    float armTimer = 0.15f;
    bool ownerCleared = false;
};

struct RlSmokeClue {
    float x = 0.0f;
    float y = 0.0f;
};

// 観測ベクトル生成のためにゲーム本体/シミュレータから渡される読み取り専用ビュー。
struct RlArenaView {
    const RlObstacle* obstacles = nullptr;
    int obstacleCount = 0;
    const RlTank* tanks = nullptr;
    int tankCount = 0;
    const RlBullet* bullets = nullptr;
    int bulletCount = 0;
    const RlBomb* bombs = nullptr;
    int bombCount = 0;
    const RlSmokeClue* clues = nullptr;
    int clueCount = 0;
    float elapsedTime = 0.0f;
};

// 行動デコード時に参照するターゲット・跳弾・地雷狙撃・弾迎撃の補助コンテキスト。
struct RlAimContext {
    bool hasTarget = false;
    RlVec2 targetPos{};
    RlVec2 targetVel{};
    bool hasRicochet = false;
    float ricochetAngle = 0.0f;
    bool hasSnipeMine = false;
    float snipeMineAngle = 0.0f;
    bool hasInterceptBullet = false;
    float interceptAngle = 0.0f;
    bool hasDirectLOS = false;
    float muzzleWallDist = 0.0f;
    float currentSpotDanger = 0.0f;
    float bestSafeDirX = 0.0f;
    float bestSafeDirY = 0.0f;
};

// 指定射角で発射した際に至近壁反射・1回跳弾での自爆・危険地雷への誤射が起きるかを判定。
bool IsShotSelfDangerous(
    const RlArenaView& view,
    int selfIndex,
    float shotAngle
);

// 観測ベクトル(192)・行動マスク(45)・照準/危機補助情報を構築。
void BuildRlObservation(
    const RlArenaView& view,
    int selfIndex,
    float* outObs,
    float* outMask,
    RlAimContext& outCtx
);

// MultiDiscrete 行動インデックス(4要素)を移動方向・照準角・発射・地雷設置コマンドへ変換。
void DecodeRlAction(
    int moveAct,
    int aimAct,
    int fireAct,
    int mineAct,
    const RlTank& self,
    const RlAimContext& ctx,
    RlVec2& outMoveDir,
    float& outAimAngle,
    bool& outFire,
    bool& outMine
);

// 学習済み V2 ポリシーネットワーク（Linear+LayerNorm+Tanh × 3層 + Linear）。
// 独自バイナリ形式 "RLB2" を読み込み、外部ライブラリゼロで高速推論する。
class RlPolicyNet {
public:
    bool LoadFromFile(const std::string& path);
    bool LoadFromMemory(const void* data, std::size_t size);
    void Clear();

    bool IsLoaded() const { return loaded_; }
    void ForwardLogits(const float* obs, float* outLogits) const;
    void SelectAction(
        const float* obs,
        const float* mask,
        bool deterministic,
        float temperature,
        std::mt19937& rng,
        int outActions[4]
    ) const;

private:
    bool loaded_ = false;
    std::vector<float> w1_;    // [384 * 192]
    std::vector<float> b1_;    // [384]
    std::vector<float> ln1W_;  // [384]
    std::vector<float> ln1B_;  // [384]
    std::vector<float> w2_;    // [384 * 384]
    std::vector<float> b2_;    // [384]
    std::vector<float> ln2W_;  // [384]
    std::vector<float> ln2B_;  // [384]
    std::vector<float> w3_;    // [256 * 384]
    std::vector<float> b3_;    // [256]
    std::vector<float> ln3W_;  // [256]
    std::vector<float> ln3B_;  // [256]
    std::vector<float> wOut_;  // [45 * 256]
    std::vector<float> bOut_;  // [45]
};
