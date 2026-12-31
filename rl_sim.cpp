// rl_sim.cpp: 本番ゲームと同一物理ルールで超高速・マルチスレッド動作するヘッドレス C++ 強化学習シミュレータ（DLL）。
// 30ステージ全種＋ランダム対称マップ＋全9種CPU＋同性能戦術AI＋Self-Play過去チェックポイント対戦に対応。
#ifndef RL_HEADLESS
#define RL_HEADLESS
#endif

#include "rl_policy.hpp"
#include "stages.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr float kDt = 1.0f / 60.0f;
constexpr float kMaxEpisodeTime = 35.0f;

constexpr float kTankRadius = 15.0f;
constexpr float kBulletRadius = 5.0f;
constexpr float kBaseBulletSpeed = 300.0f;
constexpr float kMaxBulletSubstepDist = 2.0f;
constexpr float kBulletSafeTime = 0.12f;
constexpr int kMaxBulletsPlayer = 5;
constexpr int kMaxBombsPlayer = 1;
constexpr float kBombRadius = 11.0f;
constexpr float kBombBlastRadius = 82.0f;
constexpr float kBombFuseTime = 4.5f;
constexpr float kBombArmTime = 0.15f;

constexpr float kPlayerMoveSpeed = 160.0f;
constexpr float kDirectionalTurnSpeed = 7.5f;
constexpr float kPlayerFireCooldown = 0.18f;
constexpr float kEnemyBodyTurnSpeed = 6.5f;
constexpr float kEnemyTurretTurnSpeed = 4.2f;

enum class SimCtrl {
    Agent,
    EnemyCpu,
    TacticalEqual,
    HumanHunter,
    SelfPlayNet
};

struct SimSpec {
    float moveSpeed;
    float bulletSpeed;
    int maxBounces;
    int maxBullets;
    int maxBombs;
    float fireCooldown;
    int moveType; // 0=Stat,1=Patrol,2=KeepDist,3=FastRand,4=SlowChase,5=Relentless,6=HighMob,7=Boss
    int aimType;  // 0=DirectSlow,1=DirectLOS,2=Ric1,3=Ric2
    bool canDodge;
    bool isStealth;
};

constexpr SimSpec kSimSpecs[9] = {
    {0.0f,   210.0f, 1, 1, 0, 2.4f,  0, 0, false, false}, // 1: Brown
    {85.0f,  300.0f, 1, 2, 0, 1.5f,  1, 1, false, false}, // 2: Gray
    {105.0f, 300.0f, 1, 2, 0, 1.4f,  2, 2, false, false}, // 3: SkyBlue
    {155.0f, 300.0f, 1, 2, 2, 1.6f,  3, 1, false, false}, // 4: Yellow
    {65.0f,  300.0f, 1, 8, 0, 0.24f, 4, 1, false, false}, // 5: Red
    {0.0f,   660.0f, 2, 2, 0, 2.1f,  0, 3, false, false}, // 6: Green
    {135.0f, 375.0f, 1, 3, 0, 1.1f,  5, 1, true,  false}, // 7: Purple
    {175.0f, 330.0f, 1, 3, 0, 1.25f, 6, 2, false, true},  // 8: White
    {180.0f, 660.0f, 2, 4, 2, 1.0f,  7, 3, true,  false}  // 9: Black
};

struct SimTank {
    int id = 0;
    SimCtrl ctrl = SimCtrl::EnemyCpu;
    int specIndex = -1;
    int netPoolIdx = -1;

    float x = 0.0f;
    float y = 0.0f;
    float prevX = 0.0f;
    float prevY = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float bodyAngle = 0.0f;
    float turretAngle = 0.0f;
    float radius = kTankRadius;

    float moveSpeed = kPlayerMoveSpeed;
    float bulletSpeed = kBaseBulletSpeed;
    int maxBounces = 1;
    int maxBullets = kMaxBulletsPlayer;
    int maxBombs = kMaxBombsPlayer;
    float fireInterval = kPlayerFireCooldown;
    float fireCooldown = 0.0f;
    bool canDodge = false;
    bool isStealth = false;
    bool alive = true;

    int killedById = -1;
    bool killedByMine = false;
    bool killedByBounce = false;

    float mineCooldown = 2.0f;
    float aiMoveTimer = 0.0f;
    float aiAimTimer = 0.0f;
    float aiDesiredMoveAngle = 0.0f;
    float aiDesiredAimAngle = 0.0f;
    bool aiHasShot = false;
    int aiStrafeSign = 1;
    int tacticalStyle = 0; // 0=Flank, 1=Rush, 2=Kite, 3=MineTrap

    int cachedActions[4] = {0, 31, 0, 0};
    int actionTimer = 0;
};

struct SimBullet {
    bool active = false;
    int ownerId = -1;
    float x = 0.0f;
    float y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float radius = kBulletRadius;
    int bouncesRemaining = 1;
    bool hasBounced = false;
    float safeTime = 0.0f;
};

struct SimBomb {
    bool active = false;
    int ownerId = -1;
    float x = 0.0f;
    float y = 0.0f;
    float radius = kBombRadius;
    float blastRadius = kBombBlastRadius;
    float fuseTimer = kBombFuseTime;
    float armTimer = kBombArmTime;
    bool ownerCleared = false;
};

inline float ClampF(float v, float lo, float hi) {
    return std::max(lo, std::min(v, hi));
}

inline float NormalizeAng(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

inline bool CheckCircleRec(float cx, float cy, float cr, const RlObstacle& r) {
    const float clx = ClampF(cx, r.x, r.x + r.w);
    const float cly = ClampF(cy, r.y, r.y + r.h);
    const float dx = cx - clx;
    const float dy = cy - cly;
    return (dx * dx + dy * dy) <= (cr * cr);
}

inline void PushCircleOutOfRect(float& cx, float& cy, float cr, const RlObstacle& r) {
    const float clx = ClampF(cx, r.x, r.x + r.w);
    const float cly = ClampF(cy, r.y, r.y + r.h);
    const float dx = cx - clx;
    const float dy = cy - cly;
    const float dSq = dx * dx + dy * dy;
    if (dSq >= cr * cr) return;
    if (dSq > 1e-4f) {
        const float d = std::sqrt(dSq);
        const float ov = cr - d;
        cx += (dx / d) * ov;
        cy += (dy / d) * ov;
    } else {
        const float lp = cx - r.x;
        const float rp = (r.x + r.w) - cx;
        const float tp = cy - r.y;
        const float bp = (r.y + r.h) - cy;
        const float mp = std::min(std::min(lp, rp), std::min(tp, bp));
        if (mp == lp) cx = r.x - cr;
        else if (mp == rp) cx = r.x + r.w + cr;
        else if (mp == tp) cy = r.y - cr;
        else cy = r.y + r.h + cr;
    }
}

struct SimEnv {
    std::mt19937 rng;
    std::vector<RlObstacle> obstacles;
    std::vector<SimTank> tanks;
    std::vector<SimBullet> bullets;
    std::vector<SimBomb> bombs;
    std::vector<RlSmokeClue> clues;
    float elapsedTime = 0.0f;
    int agentIdx = 0;
    int initialEnemies = 0;
    int enemiesKilledByAgent = 0;
    int currentStageId = 0;
    int currentOpponentType = 0; // 0=cpu, 1=tactical, 2=selfplay

    // Reuse scratch buffers for observation building
    std::vector<RlTank> rlTankBuf;
    std::vector<RlBullet> rlBulletBuf;
    std::vector<RlBomb> rlBombBuf;

    explicit SimEnv(std::uint32_t seed) : rng(seed) {}

    float RandF(float lo, float hi) {
        std::uniform_real_distribution<float> d(lo, hi);
        return d(rng);
    }

    int RandI(int lo, int hi) {
        std::uniform_int_distribution<int> d(lo, hi);
        return d(rng);
    }

    bool OverlapsTankObs(float x, float y, float r) const {
        for (const RlObstacle& o : obstacles) {
            if (!o.destroyed && CheckCircleRec(x, y, r, o)) return true;
        }
        return false;
    }

    bool OverlapsBulletObs(float x, float y, float r) const {
        for (const RlObstacle& o : obstacles) {
            if (!o.destroyed && o.type != 2 && CheckCircleRec(x, y, r, o)) return true;
        }
        return false;
    }

    bool HasLOS(float x0, float y0, float x1, float y1) const {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float dist = std::hypot(dx, dy);
        if (dist < 2.0f) return true;
        const int steps = std::max(2, static_cast<int>(std::ceil(dist / 8.0f)));
        for (int i = 1; i < steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(steps);
            if (OverlapsBulletObs(x0 + dx * t, y0 + dy * t, kBulletRadius)) return false;
        }
        return true;
    }

    int CountBullets(int ownerId) const {
        int c = 0;
        for (const SimBullet& b : bullets) if (b.active && b.ownerId == ownerId) ++c;
        return c;
    }

    int CountBombs(int ownerId) const {
        int c = 0;
        for (const SimBomb& m : bombs) if (m.active && m.ownerId == ownerId) ++c;
        return c;
    }

    int CountAliveEnemies() const {
        int c = 0;
        for (int i = 0; i < static_cast<int>(tanks.size()); ++i) {
            if (i != agentIdx && tanks[i].alive) ++c;
        }
        return c;
    }

    bool IsValidSpawn(float x, float y) const {
        if (x < 56.0f || x > 744.0f || y < 56.0f || y > 544.0f) return false;
        if (OverlapsTankObs(x, y, kTankRadius + 3.0f)) return false;
        for (const SimTank& t : tanks) {
            if (!t.alive) continue;
            const float dx = x - t.x;
            const float dy = y - t.y;
            if (dx * dx + dy * dy < 44.0f * 44.0f) return false;
        }
        return true;
    }

    void FindOpenPos(float px, float py, float& ox, float& oy) const {
        if (IsValidSpawn(px, py)) { ox = px; oy = py; return; }
        for (int ring = 1; ring <= 14; ++ring) {
            const float rad = static_cast<float>(ring) * 18.0f;
            const int samp = 8 + ring * 4;
            for (int s = 0; s < samp; ++s) {
                const float a = (kTwoPi * static_cast<float>(s)) / static_cast<float>(samp);
                const float cx = px + std::cos(a) * rad;
                const float cy = py + std::sin(a) * rad;
                if (IsValidSpawn(cx, cy)) { ox = cx; oy = cy; return; }
            }
        }
        ox = px; oy = py;
    }

    void BuildRandomArena(float density) {
        obstacles.clear();
        char grid[kGridRows][kGridCols];
        for (int r = 0; r < kGridRows; ++r) {
            for (int c = 0; c < kGridCols; ++c) {
                grid[r][c] = (r == 0 || r == kGridRows - 1 || c == 0 || c == kGridCols - 1) ? '#' : '.';
            }
        }
        // Symmetric interior blocks / bricks / pits so arenas are fair for 1v1 duels
        for (int r = 2; r < kGridRows - 2; ++r) {
            for (int c = 3; c < kGridCols / 2; ++c) {
                if (RandF(0.0f, 1.0f) < density) {
                    const float p = RandF(0.0f, 1.0f);
                    const char ch = (p < 0.58f) ? '#' : ((p < 0.84f) ? 'B' : 'O');
                    grid[r][c] = ch;
                    grid[kGridRows - 1 - r][kGridCols - 1 - c] = ch;
                }
            }
        }
        // Keep spawn margins open
        for (int r = 0; r < kGridRows; ++r) {
            for (int c = 0; c < kGridCols; ++c) {
                if (grid[r][c] == '.') continue;
                RlObstacle o;
                o.x = static_cast<float>(c * kRlTileSize);
                o.y = static_cast<float>(r * kRlTileSize);
                o.w = static_cast<float>(kRlTileSize);
                o.h = static_cast<float>(kRlTileSize);
                o.type = (grid[r][c] == '#') ? 0 : ((grid[r][c] == 'B') ? 1 : 2);
                o.destroyed = false;
                obstacles.push_back(o);
            }
        }
    }

    SimTank MakeAgent(float x, float y, float angle) {
        SimTank t;
        t.id = 0;
        t.ctrl = SimCtrl::Agent;
        t.specIndex = -1;
        t.x = x; t.y = y; t.prevX = x; t.prevY = y;
        t.bodyAngle = angle; t.turretAngle = angle;
        t.moveSpeed = kPlayerMoveSpeed;
        t.bulletSpeed = kBaseBulletSpeed;
        t.maxBounces = 1;
        t.maxBullets = kMaxBulletsPlayer;
        t.maxBombs = kMaxBombsPlayer;
        t.fireInterval = kPlayerFireCooldown;
        t.alive = true;
        return t;
    }

    SimTank MakeCpu(int id, int specIndex, float x, float y) {
        const int clamped = std::max(0, std::min(specIndex, 8));
        const SimSpec& sp = kSimSpecs[clamped];
        SimTank t;
        t.id = id;
        t.ctrl = SimCtrl::EnemyCpu;
        t.specIndex = clamped;
        t.x = x; t.y = y; t.prevX = x; t.prevY = y;
        t.bodyAngle = kPi; t.turretAngle = kPi;
        t.moveSpeed = sp.moveSpeed;
        t.bulletSpeed = sp.bulletSpeed;
        t.maxBounces = sp.maxBounces;
        t.maxBullets = sp.maxBullets;
        t.maxBombs = sp.maxBombs;
        t.fireInterval = sp.fireCooldown;
        t.fireCooldown = 0.5f + RandF(0.0f, 0.7f);
        t.canDodge = sp.canDodge;
        t.isStealth = sp.isStealth;
        t.mineCooldown = RandF(2.0f, 3.8f);
        t.aiDesiredMoveAngle = RandF(-kPi, kPi);
        t.aiStrafeSign = (RandF(0.0f, 1.0f) < 0.5f) ? -1 : 1;
        t.tacticalStyle = RandI(0, 3);
        t.alive = true;
        return t;
    }

    SimTank MakeEqualOpponent(int id, SimCtrl ctrl, int netPoolIdx, float x, float y, float angle) {
        SimTank t;
        t.id = id;
        t.ctrl = ctrl;
        t.netPoolIdx = netPoolIdx;
        t.specIndex = -1;
        t.x = x; t.y = y; t.prevX = x; t.prevY = y;
        t.bodyAngle = angle; t.turretAngle = angle;
        t.moveSpeed = kPlayerMoveSpeed;
        t.bulletSpeed = kBaseBulletSpeed;
        t.maxBounces = 1;
        t.maxBullets = kMaxBulletsPlayer;
        t.maxBombs = kMaxBombsPlayer;
        t.fireInterval = kPlayerFireCooldown;
        t.aiStrafeSign = (RandF(0.0f, 1.0f) < 0.5f) ? -1 : 1;
        t.tacticalStyle = RandI(0, 3);
        t.alive = true;
        return t;
    }

    void LoadStageArena(int stageIdx, bool spawnCpus) {
        obstacles.clear();
        tanks.clear();
        const StageDef& st = kStages[static_cast<std::size_t>(stageIdx)];
        int nextId = 1;
        float px = 100.0f, py = 300.0f;
        for (int r = 0; r < kGridRows; ++r) {
            const char* line = st.rows[static_cast<std::size_t>(r)];
            for (int c = 0; c < kGridCols; ++c) {
                const char ch = line[c];
                const float x = static_cast<float>(c * kRlTileSize);
                const float y = static_cast<float>(r * kRlTileSize);
                if (ch == '#' || ch == 'B' || ch == 'O') {
                    obstacles.push_back(RlObstacle{x, y, 40.0f, 40.0f,
                        (ch == '#') ? 0 : ((ch == 'B') ? 1 : 2), false});
                } else if (ch == 'P') {
                    px = x + 20.0f; py = y + 20.0f;
                } else if (spawnCpus && ((ch >= '1' && ch <= '9') || ch == 'E')) {
                    tanks.push_back(MakeCpu(nextId++, (ch == 'E') ? 0 : (ch - '1'), x + 20.0f, y + 20.0f));
                }
            }
        }
        float ax = px, ay = py;
        FindOpenPos(px, py, ax, ay);
        tanks.insert(tanks.begin(), MakeAgent(ax, ay, 0.0f));
        agentIdx = 0;
    }

    void ResetEpisode(int phase, int evalMode, int poolSize) {
        obstacles.clear();
        tanks.clear();
        bullets.clear();
        bombs.clear();
        clues.clear();
        elapsedTime = 0.0f;
        enemiesKilledByAgent = 0;
        currentOpponentType = 0;

        auto setupEqualDuel = [&](bool useStage, int stageMin, int stageMax, SimCtrl oppCtrl, int poolIdx) {
            if (useStage) {
                currentStageId = RandI(stageMin, stageMax);
                LoadStageArena(currentStageId, false);
                tanks.clear();
            } else {
                currentStageId = -1;
                BuildRandomArena(RandF(0.08f, 0.19f));
            }
            const bool swapSide = (RandF(0.0f, 1.0f) < 0.5f);
            float sx0 = swapSide ? 700.0f : 100.0f;
            float sy0 = RandF(110.0f, 490.0f);
            float sx1 = swapSide ? 100.0f : 700.0f;
            float sy1 = RandF(110.0f, 490.0f);
            float ax = sx0, ay = sy0, ox = sx1, oy = sy1;
            FindOpenPos(sx0, sy0, ax, ay);
            tanks.push_back(MakeAgent(ax, ay, swapSide ? kPi : 0.0f));
            FindOpenPos(sx1, sy1, ox, oy);
            tanks.push_back(MakeEqualOpponent(1, oppCtrl, poolIdx, ox, oy, swapSide ? 0.0f : kPi));
            agentIdx = 0;
        };

        if (evalMode == 1) {
            // Stage 1-30 CPU eval
            currentStageId = RandI(0, 29);
            LoadStageArena(currentStageId, true);
            currentOpponentType = 0;
        } else if (evalMode == 2) {
            // Equal-spec Tactical AI eval
            setupEqualDuel(RandF(0.0f, 1.0f) < 0.5f, 0, 29, SimCtrl::TacticalEqual, -1);
            currentOpponentType = 1;
        } else if (evalMode == 3) {
            // Hard stages (Worlds 4-6: Red/Green/Purple/White/Black)
            currentStageId = RandI(15, 29);
            LoadStageArena(currentStageId, true);
            currentOpponentType = 0;
        } else if (evalMode == 4) {
            // Self-play pool eval
            if (poolSize > 0) {
                const int pIdx = RandI(0, poolSize - 1);
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.5f, 0, 29, SimCtrl::SelfPlayNet, pIdx);
                currentOpponentType = 2;
            } else {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.5f, 0, 29, SimCtrl::TacticalEqual, -1);
                currentOpponentType = 1;
            }
        } else if (evalMode == 5) {
            // Brutal human-like corner-trapper hunter (100% equal chassis specs)
            setupEqualDuel(RandF(0.0f, 1.0f) < 0.5f, 0, 29, SimCtrl::HumanHunter, -1);
            currentOpponentType = 3;
        } else if (phase == 0) {
            // Phase 1: Foundation (light random arenas + early stages + tactical intro)
            const float r = RandF(0.0f, 1.0f);
            if (r < 0.45f) {
                currentStageId = -1;
                BuildRandomArena(RandF(0.04f, 0.13f));
                float ax = 100.0f, ay = 300.0f;
                FindOpenPos(RandF(80.0f, 220.0f), RandF(100.0f, 500.0f), ax, ay);
                tanks.push_back(MakeAgent(ax, ay, 0.0f));
                const int nEnemies = (RandF(0.0f, 1.0f) < 0.65f) ? 1 : 2;
                for (int e = 0; e < nEnemies; ++e) {
                    float ex = 660.0f, ey = 300.0f;
                    FindOpenPos(RandF(500.0f, 720.0f), RandF(100.0f, 500.0f), ex, ey);
                    const int spec = RandI(0, 3);
                    tanks.push_back(MakeCpu(1 + e, spec, ex, ey));
                }
                agentIdx = 0;
                currentOpponentType = 0;
            } else if (r < 0.80f) {
                currentStageId = RandI(0, 9);
                LoadStageArena(currentStageId, true);
                currentOpponentType = 0;
            } else {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.40f, 0, 29, SimCtrl::TacticalEqual, -1);
                currentOpponentType = 1;
            }
        } else if (phase == 1) {
            // Phase 2: Corner-trapper HumanHunter + Multi-Style Tactical + All 30 Stages
            const float r = RandF(0.0f, 1.0f);
            if (r < 0.35f) {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.50f, 0, 29, SimCtrl::HumanHunter, -1);
                currentOpponentType = 3;
            } else if (r < 0.65f) {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.45f, 0, 29, SimCtrl::TacticalEqual, -1);
                currentOpponentType = 1;
            } else {
                currentStageId = RandI(0, 29);
                LoadStageArena(currentStageId, true);
                currentOpponentType = 0;
            }
        } else if (phase == 2) {
            // Phase 3: 60Hz Grandmaster Self-Play (45% pool, 35% HumanHunter, 20% All 30 Stages)
            const float r = RandF(0.0f, 1.0f);
            if (poolSize > 0 && r < 0.45f) {
                const float u = RandF(0.0f, 1.0f);
                const int idx = std::min(poolSize - 1,
                    static_cast<int>(std::floor(std::pow(u, 0.35f) * static_cast<float>(poolSize))));
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.50f, 0, 29, SimCtrl::SelfPlayNet, idx);
                currentOpponentType = 2;
            } else if (r < 0.80f) {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.50f, 0, 29, SimCtrl::HumanHunter, -1);
                currentOpponentType = 3;
            } else {
                currentStageId = RandI(0, 29);
                LoadStageArena(currentStageId, true);
                currentOpponentType = 0;
            }
        } else {
            // Phase 4: Pure Secret Boss duel polish (50% pool, 35% HumanHunter, 15% Hard Worlds 4-6)
            const float r = RandF(0.0f, 1.0f);
            if (poolSize > 0 && r < 0.50f) {
                const float u = RandF(0.0f, 1.0f);
                const int idx = std::min(poolSize - 1,
                    static_cast<int>(std::floor(std::pow(u, 0.35f) * static_cast<float>(poolSize))));
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.50f, 0, 29, SimCtrl::SelfPlayNet, idx);
                currentOpponentType = 2;
            } else if (r < 0.85f) {
                setupEqualDuel(RandF(0.0f, 1.0f) < 0.50f, 0, 29, SimCtrl::HumanHunter, -1);
                currentOpponentType = 3;
            } else {
                currentStageId = RandI(15, 29);
                LoadStageArena(currentStageId, true);
                currentOpponentType = 0;
            }
        }

        initialEnemies = CountAliveEnemies();
    }

    RlArenaView BuildView() {
        rlTankBuf.resize(tanks.size());
        for (std::size_t i = 0; i < tanks.size(); ++i) {
            const SimTank& s = tanks[i];
            rlTankBuf[i] = RlTank{
                s.id, s.x, s.y, s.vx, s.vy, s.bodyAngle, s.turretAngle, s.radius,
                std::max(0, s.maxBullets - CountBullets(s.id)),
                s.fireCooldown,
                std::max(0, s.maxBombs - CountBombs(s.id)),
                s.alive, s.isStealth
            };
        }
        rlBulletBuf.clear();
        for (const SimBullet& b : bullets) {
            if (b.active) {
                rlBulletBuf.push_back(RlBullet{b.ownerId, b.x, b.y, b.vx, b.vy, b.radius, b.bouncesRemaining});
            }
        }
        rlBombBuf.clear();
        for (const SimBomb& m : bombs) {
            if (m.active) {
                rlBombBuf.push_back(RlBomb{m.ownerId, m.x, m.y, m.radius, m.blastRadius, m.fuseTimer, m.armTimer, m.ownerCleared});
            }
        }
        RlArenaView view;
        view.obstacles = obstacles.data();
        view.obstacleCount = static_cast<int>(obstacles.size());
        view.tanks = rlTankBuf.data();
        view.tankCount = static_cast<int>(rlTankBuf.size());
        view.bullets = rlBulletBuf.data();
        view.bulletCount = static_cast<int>(rlBulletBuf.size());
        view.bombs = rlBombBuf.data();
        view.bombCount = static_cast<int>(rlBombBuf.size());
        view.clues = clues.data();
        view.clueCount = static_cast<int>(clues.size());
        view.elapsedTime = elapsedTime;
        return view;
    }

    bool TryFire(SimTank& tank) {
        if (tank.fireCooldown > 0.0f) return false;
        if (CountBullets(tank.id) >= tank.maxBullets) return false;
        const float dx = std::cos(tank.turretAngle);
        const float dy = std::sin(tank.turretAngle);
        const float sx = tank.x + dx * (tank.radius + kBulletRadius + 2.0f);
        const float sy = tank.y + dy * (tank.radius + kBulletRadius + 2.0f);
        if (OverlapsBulletObs(sx, sy, kBulletRadius)) return false;

        SimBullet b;
        b.active = true;
        b.ownerId = tank.id;
        b.x = sx; b.y = sy;
        b.vx = dx * tank.bulletSpeed;
        b.vy = dy * tank.bulletSpeed;
        b.radius = kBulletRadius;
        b.bouncesRemaining = tank.maxBounces;
        b.hasBounced = false;
        b.safeTime = kBulletSafeTime;
        bullets.push_back(b);
        tank.fireCooldown = tank.fireInterval;

        if (tank.isStealth) {
            clues.push_back(RlSmokeClue{sx, sy});
            if (clues.size() > 8) clues.erase(clues.begin());
        }
        return true;
    }

    bool TryPlaceBomb(SimTank& tank) {
        if (CountBombs(tank.id) >= tank.maxBombs) return false;
        SimBomb m;
        m.active = true;
        m.ownerId = tank.id;
        m.x = tank.x; m.y = tank.y;
        m.radius = kBombRadius;
        m.blastRadius = kBombBlastRadius;
        m.fuseTimer = kBombFuseTime;
        m.armTimer = kBombArmTime;
        m.ownerCleared = false;
        bombs.push_back(m);
        return true;
    }

    bool ComputeDodge(const SimTank& tank, float& outDx, float& outDy) const {
        float bestT = 1.0e9f;
        bool found = false;
        for (const SimBullet& b : bullets) {
            if (!b.active) continue;
            if (b.ownerId == tank.id && b.safeTime > 0.0f) continue;
            const float spd = std::hypot(b.vx, b.vy);
            if (spd < 10.0f) continue;
            const float rx = tank.x - b.x;
            const float ry = tank.y - b.y;
            const float bvx = b.vx / spd;
            const float bvy = b.vy / spd;
            const float proj = rx * bvx + ry * bvy;
            if (proj <= 0.0f || proj > 240.0f) continue;
            const float perp = std::fabs(rx * (-bvy) + ry * bvx);
            if (perp > tank.radius + b.radius + 14.0f) continue;
            const float tti = proj / spd;
            if (tti < bestT) {
                bestT = tti;
                const float side = (rx * (-bvy) + ry * bvx >= 0.0f) ? 1.0f : -1.0f;
                outDx = -bvy * side;
                outDy = bvx * side;
                // Avoid dodging directly into a wall
                if (OverlapsTankObs(tank.x + outDx * 26.0f, tank.y + outDy * 26.0f, tank.radius)) {
                    outDx = -outDx;
                    outDy = -outDy;
                }
                found = true;
            }
        }
        return found;
    }

    bool ComputeMineEscape(const SimTank& tank, float& outDx, float& outDy) const {
        float ux = 0.0f, uy = 0.0f;
        bool danger = false;
        for (const SimBomb& m : bombs) {
            if (!m.active) continue;
            const float dx = tank.x - m.x;
            const float dy = tank.y - m.y;
            const float d = std::hypot(dx, dy);
            const float safe = m.blastRadius + tank.radius + 20.0f;
            if (d < safe && (m.ownerId != tank.id || m.ownerCleared || m.fuseTimer < 2.2f)) {
                const float inv = (d > 0.5f) ? (1.0f / d) : 1.0f;
                ux += dx * inv;
                uy += dy * inv;
                danger = true;
            }
        }
        if (!danger) return false;
        const float len = std::hypot(ux, uy);
        if (len > 1e-4f) { outDx = ux / len; outDy = uy / len; }
        else { outDx = 1.0f; outDy = 0.0f; }
        return true;
    }

    void ApplyMove(SimTank& t, float mx, float my, float maxTurnRate, float dt) {
        const float len = std::hypot(mx, my);
        if (len < 0.05f) return;
        const float nx = mx / len;
        const float ny = my / len;
        const float target = std::atan2(ny, nx);
        const float diff = NormalizeAng(target - t.bodyAngle);
        t.bodyAngle = NormalizeAng(t.bodyAngle + ClampF(diff, -maxTurnRate * dt, maxTurnRate * dt));
        const float newDiff = NormalizeAng(target - t.bodyAngle);
        const float align = std::max(0.0f, std::cos(newDiff));
        const float fx = std::cos(t.bodyAngle);
        const float fy = std::sin(t.bodyAngle);
        t.x += fx * t.moveSpeed * align * dt;
        t.y += fy * t.moveSpeed * align * dt;
    }

    void UpdateCpu(SimTank& t, float dt) {
        if (agentIdx < 0 || agentIdx >= static_cast<int>(tanks.size()) || !tanks[agentIdx].alive) return;
        const SimTank& target = tanks[agentIdx];
        const SimSpec& sp = kSimSpecs[std::max(0, std::min(t.specIndex, 8))];
        t.aiMoveTimer = std::max(0.0f, t.aiMoveTimer - dt);
        t.aiAimTimer = std::max(0.0f, t.aiAimTimer - dt);
        t.mineCooldown = std::max(0.0f, t.mineCooldown - dt);

        const float toX = target.x - t.x;
        const float toY = target.y - t.y;
        const float dist = std::hypot(toX, toY);
        const float angTo = std::atan2(toY, toX);

        float mx = 0.0f, my = 0.0f;
        bool dodging = false;
        if (t.canDodge) {
            if (ComputeMineEscape(t, mx, my) || ComputeDodge(t, mx, my)) dodging = true;
        }
        if (!dodging && t.moveSpeed > 1.0f) {
            if (sp.moveType == 1 || sp.moveType == 3 || sp.moveType == 6) {
                const float aheadX = t.x + std::cos(t.aiDesiredMoveAngle) * 32.0f;
                const float aheadY = t.y + std::sin(t.aiDesiredMoveAngle) * 32.0f;
                if (t.aiMoveTimer <= 0.0f || OverlapsTankObs(aheadX, aheadY, t.radius)) {
                    t.aiDesiredMoveAngle = NormalizeAng(t.aiDesiredMoveAngle + RandF(1.0f, 2.5f));
                    t.aiMoveTimer = RandF(0.6f, 1.5f);
                }
                mx = std::cos(t.aiDesiredMoveAngle);
                my = std::sin(t.aiDesiredMoveAngle);
            } else if (sp.moveType == 2) {
                if (t.aiMoveTimer <= 0.0f) { t.aiStrafeSign = -t.aiStrafeSign; t.aiMoveTimer = RandF(1.2f, 2.2f); }
                const float rad = (dist > 280.0f) ? 0.7f : ((dist < 190.0f) ? -0.7f : 0.0f);
                const float ux = toX / std::max(1.0f, dist);
                const float uy = toY / std::max(1.0f, dist);
                mx = ux * rad - uy * static_cast<float>(t.aiStrafeSign) * 0.85f;
                my = uy * rad + ux * static_cast<float>(t.aiStrafeSign) * 0.85f;
            } else {
                const float ux = toX / std::max(1.0f, dist);
                const float uy = toY / std::max(1.0f, dist);
                if (t.aiMoveTimer <= 0.0f) { t.aiStrafeSign = -t.aiStrafeSign; t.aiMoveTimer = RandF(1.0f, 1.8f); }
                mx = ux * 0.85f - uy * static_cast<float>(t.aiStrafeSign) * 0.45f;
                my = uy * 0.85f + ux * static_cast<float>(t.aiStrafeSign) * 0.45f;
            }
            if (sp.moveType == 3 || sp.moveType == 7) {
                if (t.mineCooldown <= 0.0f && CountBombs(t.id) < t.maxBombs) {
                    TryPlaceBomb(t);
                    t.mineCooldown = RandF(2.8f, 4.5f);
                }
            }
        }
        ApplyMove(t, mx, my, dodging ? kEnemyBodyTurnSpeed * 1.6f : kEnemyBodyTurnSpeed, dt);

        // Aim & fire
        const bool los = HasLOS(t.x, t.y, target.x, target.y);
        float desiredAim = angTo;
        bool shouldFire = los;
        if (!los && (sp.aimType == 2 || sp.aimType == 3)) {
            if (t.aiAimTimer <= 0.0f) {
                RlArenaView view = BuildView();
                float dummyObs[kRlObsDim];
                RlAimContext ctx;
                int selfIdx = static_cast<int>(&t - tanks.data());
                BuildRlObservation(view, selfIdx, dummyObs, nullptr, ctx);
                t.aiDesiredAimAngle = ctx.hasRicochet ? ctx.ricochetAngle : angTo;
                t.aiHasShot = ctx.hasRicochet;
                t.aiAimTimer = 0.25f;
            }
            desiredAim = t.aiDesiredAimAngle;
            shouldFire = t.aiHasShot;
        }
        const float td = NormalizeAng(desiredAim - t.turretAngle);
        t.turretAngle = NormalizeAng(t.turretAngle + ClampF(td, -kEnemyTurretTurnSpeed * dt, kEnemyTurretTurnSpeed * dt));
        if (shouldFire && t.fireCooldown <= 0.0f && std::fabs(td) < 0.14f) {
            TryFire(t);
        }
    }

    void UpdateTacticalEqual(SimTank& t, float dt) {
        if (agentIdx < 0 || agentIdx >= static_cast<int>(tanks.size()) || !tanks[agentIdx].alive) return;
        const SimTank& target = tanks[agentIdx];
        t.aiMoveTimer = std::max(0.0f, t.aiMoveTimer - dt);
        t.aiAimTimer = std::max(0.0f, t.aiAimTimer - dt);
        t.mineCooldown = std::max(0.0f, t.mineCooldown - dt);

        const float toX = target.x - t.x;
        const float toY = target.y - t.y;
        const float dist = std::hypot(toX, toY);
        const float angTo = std::atan2(toY, toX);
        const float ux = toX / std::max(1.0f, dist);
        const float uy = toY / std::max(1.0f, dist);

        float mx = 0.0f, my = 0.0f;
        bool dodging = ComputeMineEscape(t, mx, my) || ComputeDodge(t, mx, my);
        if (!dodging) {
            if (t.aiMoveTimer <= 0.0f) { t.aiStrafeSign = -t.aiStrafeSign; t.aiMoveTimer = RandF(0.8f, 1.7f); }
            float rad = 0.0f;
            float strafeW = 0.85f;
            if (t.tacticalStyle == 1) {
                // Aggressive rush
                rad = (dist > 95.0f) ? 1.0f : -0.35f;
                strafeW = 0.35f;
            } else if (t.tacticalStyle == 2) {
                // Evasive kite
                rad = (dist > 340.0f) ? 0.5f : ((dist < 240.0f) ? -0.9f : 0.0f);
                strafeW = 0.95f;
            } else if (t.tacticalStyle == 3) {
                // Mine trap
                const bool hasMine = (CountBombs(t.id) < t.maxBombs);
                rad = hasMine ? ((dist > 140.0f) ? 0.82f : -0.2f) : -0.75f;
                strafeW = 0.65f;
                if (hasMine && t.mineCooldown <= 0.0f) {
                    bool nearBrick = false;
                    for (const RlObstacle& o : obstacles) {
                        if (!o.destroyed && o.type == 1 && CheckCircleRec(t.x, t.y, t.radius + 32.0f, o)) {
                            nearBrick = true;
                            break;
                        }
                    }
                    if (nearBrick || dist < 175.0f) {
                        if (TryPlaceBomb(t)) t.mineCooldown = 2.6f;
                    }
                }
            } else {
                // Flank attack
                rad = (dist > 255.0f) ? 0.72f : ((dist < 170.0f) ? -0.55f : 0.1f);
                strafeW = 0.9f;
            }
            mx = ux * rad - uy * static_cast<float>(t.aiStrafeSign) * strafeW;
            my = uy * rad + ux * static_cast<float>(t.aiStrafeSign) * strafeW;
            if (OverlapsTankObs(t.x + mx * 28.0f, t.y + my * 28.0f, t.radius)) {
                t.aiStrafeSign = -t.aiStrafeSign;
                mx = ux * 0.25f - uy * static_cast<float>(t.aiStrafeSign) * 0.95f;
                my = uy * 0.25f + ux * static_cast<float>(t.aiStrafeSign) * 0.95f;
            }
        }
        // 公平のため回避時も人間 8-DIR と同じ旋回速度（kDirectionalTurnSpeed）に統一
        ApplyMove(t, mx, my, kDirectionalTurnSpeed, dt);

        const bool los = HasLOS(t.x, t.y, target.x, target.y);
        const bool wallClose = OverlapsBulletObs(t.x + ux * 46.0f, t.y + uy * 46.0f, kBulletRadius);
        float desiredAim = angTo;
        bool shouldFire = los && !wallClose;
        if (!los) {
            if (t.aiAimTimer <= 0.0f) {
                RlArenaView view = BuildView();
                float dummyObs[kRlObsDim];
                RlAimContext ctx;
                int selfIdx = static_cast<int>(&t - tanks.data());
                BuildRlObservation(view, selfIdx, dummyObs, nullptr, ctx);
                t.aiDesiredAimAngle = ctx.hasRicochet ? ctx.ricochetAngle : angTo;
                t.aiHasShot = ctx.hasRicochet;
                t.aiAimTimer = 0.22f;
            }
            desiredAim = t.aiDesiredAimAngle;
            shouldFire = t.aiHasShot;
        }
        const float td = NormalizeAng(desiredAim - t.turretAngle);
        t.turretAngle = NormalizeAng(t.turretAngle + ClampF(td, -6.5f * dt, 6.5f * dt));
        if (shouldFire && t.fireCooldown <= 0.0f && std::fabs(td) < 0.14f) {
            TryFire(t);
        }
    }

    // 熟練プレイヤーを模擬した追い込み特化 AI（機体性能は人間と完全同一、偏差撃ち・弾迎撃・地雷封じ・1回跳弾を使用）
    void UpdateHumanHunter(SimTank& t, float dt) {
        if (agentIdx < 0 || agentIdx >= static_cast<int>(tanks.size()) || !tanks[agentIdx].alive) return;
        const SimTank& target = tanks[agentIdx];
        t.aiMoveTimer = std::max(0.0f, t.aiMoveTimer - dt);
        t.aiAimTimer = std::max(0.0f, t.aiAimTimer - dt);
        t.mineCooldown = std::max(0.0f, t.mineCooldown - dt);

        RlArenaView view = BuildView();
        float dummyObs[kRlObsDim];
        RlAimContext ctx;
        const int selfIdx = static_cast<int>(&t - tanks.data());
        BuildRlObservation(view, selfIdx, dummyObs, nullptr, ctx);

        const float toX = target.x - t.x;
        const float toY = target.y - t.y;
        const float dist = std::hypot(toX, toY);
        const float ux = toX / std::max(1.0f, dist);
        const float uy = toY / std::max(1.0f, dist);

        float mx = 0.0f, my = 0.0f;
        if (ctx.currentSpotDanger > 0.35f && (std::fabs(ctx.bestSafeDirX) > 0.05f || std::fabs(ctx.bestSafeDirY) > 0.05f)) {
            mx = ctx.bestSafeDirX;
            my = ctx.bestSafeDirY;
        } else {
            if (t.aiMoveTimer <= 0.0f) {
                t.aiStrafeSign = -t.aiStrafeSign;
                t.aiMoveTimer = RandF(0.6f, 1.3f);
            }
            // 積極的に距離を詰めて壁際・角へ追い込む
            const float push = (dist > 145.0f) ? 0.90f : ((dist < 85.0f) ? -0.30f : 0.25f);
            mx = ux * push - uy * static_cast<float>(t.aiStrafeSign) * 0.65f;
            my = uy * push + ux * static_cast<float>(t.aiStrafeSign) * 0.65f;
            if (OverlapsTankObs(t.x + mx * 30.0f, t.y + my * 30.0f, t.radius)) {
                t.aiStrafeSign = -t.aiStrafeSign;
                mx = ctx.bestSafeDirX;
                my = ctx.bestSafeDirY;
            }
        }
        ApplyMove(t, mx, my, kDirectionalTurnSpeed, dt);

        // 接近戦で追い込んだら地雷で退路を塞ぐ
        if (dist < 135.0f && t.mineCooldown <= 0.0f && CountBombs(t.id) < t.maxBombs && ctx.currentSpotDanger < 0.25f) {
            if (TryPlaceBomb(t)) {
                t.mineCooldown = 3.0f;
            }
        }

        const bool los = ctx.hasDirectLOS;
        const bool wallClose = OverlapsBulletObs(t.x + ux * 44.0f, t.y + uy * 44.0f, kBulletRadius);
        float desiredAim = std::atan2(toY, toX);
        bool shouldFire = false;

        if (ctx.hasInterceptBullet && ctx.currentSpotDanger > 0.55f) {
            // 避けきれない飛来弾を撃ち落として相殺
            desiredAim = ctx.interceptAngle;
            shouldFire = true;
        } else if (ctx.hasSnipeMine) {
            desiredAim = ctx.snipeMineAngle;
            shouldFire = true;
        } else if (los && !wallClose) {
            // 偏差撃ち (+0.22s) + 扇状プレッシャー (-6° / 0° / +6°)
            const float lx = ClampF(target.x + target.vx * 0.22f, 40.0f, 760.0f);
            const float ly = ClampF(target.y + target.vy * 0.22f, 40.0f, 560.0f);
            const float fan = (RandF(0.0f, 1.0f) < 0.35f) ? ((t.aiStrafeSign > 0) ? 0.105f : -0.105f) : 0.0f;
            desiredAim = std::atan2(ly - t.y, lx - t.x) + fan;
            shouldFire = true;
        } else if (ctx.hasRicochet) {
            desiredAim = ctx.ricochetAngle;
            shouldFire = true;
        }

        // 人間のマウス操作と同じ即時照準（機体性能は完全同一）
        t.turretAngle = desiredAim;
        if (shouldFire && t.fireCooldown <= 0.0f) {
            TryFire(t);
        }
    }

    void ResolveCollisions() {
        for (int iter = 0; iter < 2; ++iter) {
            for (SimTank& t : tanks) {
                if (!t.alive) continue;
                for (const RlObstacle& o : obstacles) {
                    if (!o.destroyed) PushCircleOutOfRect(t.x, t.y, t.radius, o);
                }
            }
            for (std::size_t i = 0; i < tanks.size(); ++i) {
                if (!tanks[i].alive) continue;
                for (std::size_t j = i + 1; j < tanks.size(); ++j) {
                    if (!tanks[j].alive) continue;
                    const float dx = tanks[j].x - tanks[i].x;
                    const float dy = tanks[j].y - tanks[i].y;
                    const float minD = tanks[i].radius + tanks[j].radius;
                    const float dSq = dx * dx + dy * dy;
                    if (dSq < minD * minD) {
                        const float d = (dSq > 1e-4f) ? std::sqrt(dSq) : 1.0f;
                        const float nx = (dSq > 1e-4f) ? dx / d : 1.0f;
                        const float ny = (dSq > 1e-4f) ? dy / d : 0.0f;
                        const float ov = (minD - d) * 0.5f;
                        tanks[i].x -= nx * ov; tanks[i].y -= ny * ov;
                        tanks[j].x += nx * ov; tanks[j].y += ny * ov;
                    }
                }
            }
        }
    }

    void ReflectBullet(SimBullet& b, const RlObstacle& r) const {
        const float clx = ClampF(b.x, r.x, r.x + r.w);
        const float cly = ClampF(b.y, r.y, r.y + r.h);
        const float dx = b.x - clx;
        const float dy = b.y - cly;
        const float dSq = dx * dx + dy * dy;
        bool reflX = false;
        if (dSq > 1e-4f) {
            const float d = std::sqrt(dSq);
            const float ov = b.radius - d + 0.5f;
            const float nx = dx / d;
            const float ny = dy / d;
            b.x += nx * ov; b.y += ny * ov;
            reflX = std::fabs(nx) >= std::fabs(ny);
        } else {
            const float lp = b.x - r.x, rp = (r.x + r.w) - b.x;
            const float tp = b.y - r.y, bp = (r.y + r.h) - b.y;
            const float mp = std::min(std::min(lp, rp), std::min(tp, bp));
            if (mp == lp) { b.x = r.x - b.radius - 0.5f; reflX = true; }
            else if (mp == rp) { b.x = r.x + r.w + b.radius + 0.5f; reflX = true; }
            else if (mp == tp) { b.y = r.y - b.radius - 0.5f; reflX = false; }
            else { b.y = r.y + r.h + b.radius + 0.5f; reflX = false; }
        }
        if (reflX) b.vx = -b.vx; else b.vy = -b.vy;
    }

    void StepPhysics(const int agentActs[4], const std::vector<RlPolicyNet>& oppPool,
                     float& stepReward, float shapingScale) {
        elapsedTime += kDt;
        const RlArenaView preView = BuildView();
        float dummyObs[kRlObsDim];
        RlAimContext agentCtx;
        BuildRlObservation(preView, agentIdx, dummyObs, nullptr, agentCtx);

        SimTank& agent = tanks[agentIdx];
        RlVec2 agentMove{};
        float agentAim = agent.turretAngle;
        bool agentFire = false, agentMine = false;
        DecodeRlAction(agentActs[0], agentActs[1], agentActs[2], agentActs[3],
                       preView.tanks[agentIdx], agentCtx, agentMove, agentAim, agentFire, agentMine);

        for (std::size_t i = 0; i < tanks.size(); ++i) {
            SimTank& t = tanks[i];
            if (!t.alive) continue;
            t.prevX = t.x; t.prevY = t.y;
            t.fireCooldown = std::max(0.0f, t.fireCooldown - kDt);

            if (static_cast<int>(i) == agentIdx) {
                ApplyMove(t, agentMove.x, agentMove.y, kDirectionalTurnSpeed, kDt);
                // 人間のマウス照準と同じ即時スナップ
                t.turretAngle = agentAim;
                if (agentFire) {
                    if (IsShotSelfDangerous(preView, agentIdx, agentAim)) {
                        if (shapingScale > 0.0f) stepReward -= 0.015f * shapingScale;
                    } else if (TryFire(t)) {
                        if (shapingScale > 0.0f &&
                            (agentCtx.hasDirectLOS || agentCtx.hasRicochet || agentCtx.hasInterceptBullet || agentCtx.hasSnipeMine)) {
                            stepReward += 0.010f * shapingScale;
                        }
                    }
                }
                if (agentMine) TryPlaceBomb(t);
            } else if (t.ctrl == SimCtrl::SelfPlayNet && t.netPoolIdx >= 0 && t.netPoolIdx < static_cast<int>(oppPool.size())) {
                if (t.actionTimer <= 0) {
                    float oObs[kRlObsDim], oMask[kRlMaskDim];
                    RlAimContext oCtx;
                    BuildRlObservation(preView, static_cast<int>(i), oObs, oMask, oCtx);
                    oppPool[static_cast<std::size_t>(t.netPoolIdx)].SelectAction(
                        oObs, oMask, false, 0.12f, rng, t.cachedActions);
                    t.actionTimer = kRlFrameSkip;
                }
                --t.actionTimer;
                RlAimContext oCtx;
                float oObs[kRlObsDim];
                BuildRlObservation(preView, static_cast<int>(i), oObs, nullptr, oCtx);
                RlVec2 om{};
                float oa = t.turretAngle;
                bool of = false, omin = false;
                DecodeRlAction(t.cachedActions[0], t.cachedActions[1], t.cachedActions[2], t.cachedActions[3],
                               preView.tanks[i], oCtx, om, oa, of, omin);
                ApplyMove(t, om.x, om.y, kDirectionalTurnSpeed, kDt);
                t.turretAngle = oa;
                if (of && !IsShotSelfDangerous(preView, static_cast<int>(i), oa)) TryFire(t);
                if (omin) TryPlaceBomb(t);
            } else if (t.ctrl == SimCtrl::HumanHunter) {
                UpdateHumanHunter(t, kDt);
            } else if (t.ctrl == SimCtrl::TacticalEqual) {
                UpdateTacticalEqual(t, kDt);
            } else {
                UpdateCpu(t, kDt);
            }
        }

        ResolveCollisions();

        for (SimTank& t : tanks) {
            if (!t.alive) continue;
            t.vx = (t.x - t.prevX) / kDt;
            t.vy = (t.y - t.prevY) / kDt;
        }

        // Light early shaping: escape danger, aim alignment, avoid getting stuck on walls
        if (shapingScale > 0.0f && agent.alive) {
            const float moved = std::hypot(agent.x - agent.prevX, agent.y - agent.prevY);
            if (std::hypot(agentMove.x, agentMove.y) > 0.2f && moved < 0.35f) {
                stepReward -= 0.002f * shapingScale;
            }
            if (agentCtx.currentSpotDanger > 0.50f && std::hypot(agentMove.x, agentMove.y) > 0.2f) {
                const float dotSafe = agentMove.x * agentCtx.bestSafeDirX + agentMove.y * agentCtx.bestSafeDirY;
                if (dotSafe > 0.55f) stepReward += 0.0012f * shapingScale;
            }
            if (agentCtx.hasTarget) {
                const float dirA = std::atan2(agentCtx.targetPos.y - agent.y, agentCtx.targetPos.x - agent.x);
                const float align = std::cos(NormalizeAng(dirA - agent.turretAngle));
                if (align > 0.85f) stepReward += 0.0005f * shapingScale;
            }
        }

        // Bullets: synchronized substeps + bullet-vs-bullet cancellation
        std::vector<std::size_t> dets;
        float maxSpd = 0.0f;
        for (const SimBullet& b : bullets) if (b.active) maxSpd = std::max(maxSpd, std::hypot(b.vx, b.vy));
        if (maxSpd > 0.0f) {
            const int steps = std::max(4, static_cast<int>(std::ceil((maxSpd * kDt) / kMaxBulletSubstepDist)));
            const float subDt = kDt / static_cast<float>(steps);
            for (int st = 0; st < steps; ++st) {
                for (SimBullet& b : bullets) {
                    if (!b.active) continue;
                    b.x += b.vx * subDt;
                    b.y += b.vy * subDt;
                    if (b.safeTime > 0.0f) b.safeTime = std::max(0.0f, b.safeTime - subDt);

                    for (const RlObstacle& o : obstacles) {
                        if (o.destroyed || o.type == 2) continue;
                        if (CheckCircleRec(b.x, b.y, b.radius, o)) {
                            if (b.bouncesRemaining > 0) {
                                ReflectBullet(b, o);
                                --b.bouncesRemaining;
                                b.hasBounced = true;
                                b.safeTime = 0.0f;
                            } else {
                                b.active = false;
                            }
                            break;
                        }
                    }
                    if (!b.active) continue;

                    for (std::size_t bi = 0; bi < bombs.size(); ++bi) {
                        const SimBomb& m = bombs[bi];
                        if (!m.active) continue;
                        if (b.ownerId == m.ownerId && m.armTimer > 0.0f) continue;
                        const float dx = b.x - m.x, dy = b.y - m.y;
                        const float hr = b.radius + m.radius;
                        if (dx * dx + dy * dy <= hr * hr) {
                            b.active = false;
                            dets.push_back(bi);
                            break;
                        }
                    }
                    if (!b.active) continue;

                    for (SimTank& tk : tanks) {
                        if (!tk.alive) continue;
                        if (tk.id == b.ownerId && b.safeTime > 0.0f) continue;
                        const float dx = b.x - tk.x, dy = b.y - tk.y;
                        const float hr = b.radius + tk.radius;
                        if (dx * dx + dy * dy <= hr * hr) {
                            tk.alive = false;
                            tk.killedById = b.ownerId;
                            tk.killedByMine = false;
                            tk.killedByBounce = b.hasBounced;
                            b.active = false;
                            break;
                        }
                    }
                }
                for (std::size_t i = 0; i < bullets.size(); ++i) {
                    if (!bullets[i].active) continue;
                    for (std::size_t j = i + 1; j < bullets.size(); ++j) {
                        if (!bullets[j].active) continue;
                        const float dx = bullets[j].x - bullets[i].x;
                        const float dy = bullets[j].y - bullets[i].y;
                        const float hr = bullets[i].radius + bullets[j].radius;
                        if (dx * dx + dy * dy <= hr * hr) {
                            bullets[i].active = false;
                            bullets[j].active = false;
                            break;
                        }
                    }
                }
            }
        }

        // Bombs
        for (std::size_t bi = 0; bi < bombs.size(); ++bi) {
            SimBomb& m = bombs[bi];
            if (!m.active) continue;
            m.fuseTimer = std::max(0.0f, m.fuseTimer - kDt);
            m.armTimer = std::max(0.0f, m.armTimer - kDt);
            if (m.fuseTimer <= 0.0f) { dets.push_back(bi); continue; }
            for (const SimTank& tk : tanks) {
                if (!tk.alive) continue;
                const float dx = tk.x - m.x, dy = tk.y - m.y;
                const float dSq = dx * dx + dy * dy;
                const float td = m.radius + tk.radius;
                if (tk.id == m.ownerId && !m.ownerCleared) {
                    const float cd = td + 6.0f;
                    if (dSq > cd * cd) m.ownerCleared = true;
                    continue;
                }
                if (m.armTimer <= 0.0f && dSq <= td * td) { dets.push_back(bi); break; }
            }
        }

        // Chain detonations
        std::vector<bool> proc(bombs.size(), false);
        for (std::size_t cur = 0; cur < dets.size(); ++cur) {
            const std::size_t bi = dets[cur];
            if (bi >= bombs.size() || proc[bi] || !bombs[bi].active) continue;
            proc[bi] = true;
            SimBomb& m = bombs[bi];
            m.active = false;
            for (RlObstacle& o : obstacles) {
                if (!o.destroyed && o.type == 1 && CheckCircleRec(m.x, m.y, m.blastRadius, o)) {
                    o.destroyed = true;
                }
            }
            for (SimTank& tk : tanks) {
                if (!tk.alive) continue;
                const float dx = tk.x - m.x, dy = tk.y - m.y;
                const float hd = m.blastRadius + tk.radius;
                if (dx * dx + dy * dy <= hd * hd) {
                    tk.alive = false;
                    tk.killedById = m.ownerId;
                    tk.killedByMine = true;
                }
            }
            for (std::size_t oi = 0; oi < bombs.size(); ++oi) {
                if (proc[oi] || !bombs[oi].active) continue;
                const float dx = bombs[oi].x - m.x, dy = bombs[oi].y - m.y;
                const float hd = m.blastRadius + bombs[oi].radius;
                if (dx * dx + dy * dy <= hd * hd) dets.push_back(oi);
            }
        }

        obstacles.erase(std::remove_if(obstacles.begin(), obstacles.end(),
            [](const RlObstacle& o) { return o.destroyed; }), obstacles.end());
        bullets.erase(std::remove_if(bullets.begin(), bullets.end(),
            [](const SimBullet& b) { return !b.active; }), bullets.end());
        bombs.erase(std::remove_if(bombs.begin(), bombs.end(),
            [](const SimBomb& m) { return !m.active; }), bombs.end());
    }
};

struct RlVecEnv {
    std::vector<SimEnv> envs;
    std::vector<RlPolicyNet> oppPool;
    int phase = 0;
    int evalMode = 0;
    float shapingScale = 1.0f;
    int numThreads = 1;

    // Reusable worker pool for zero per-step thread spawn overhead
    std::vector<std::thread> workers;
    std::mutex mtx;
    std::condition_variable cvStart;
    std::condition_variable cvDone;
    std::atomic<bool> stopWorkers{false};
    int taskGen = 0;
    int activeWorkers = 0;

    const int* curActions = nullptr;
    float* curObs = nullptr;
    float* curMasks = nullptr;
    float* curRewards = nullptr;
    int* curDones = nullptr;
    int* curInfo = nullptr;
    bool curIsReset = false;

    RlVecEnv(int numEnvs, int threads, std::uint32_t seed)
        : numThreads(std::max(1, std::min(threads, numEnvs))) {
        envs.reserve(static_cast<std::size_t>(numEnvs));
        for (int i = 0; i < numEnvs; ++i) {
            envs.emplace_back(seed + static_cast<std::uint32_t>(i * 7919 + 17));
        }
        if (numThreads > 1) {
            for (int w = 0; w < numThreads; ++w) {
                workers.emplace_back(&RlVecEnv::WorkerLoop, this, w);
            }
        }
    }

    ~RlVecEnv() {
        stopWorkers.store(true);
        {
            std::lock_guard<std::mutex> lk(mtx);
            ++taskGen;
        }
        cvStart.notify_all();
        for (std::thread& th : workers) {
            if (th.joinable()) th.join();
        }
    }

    void RunEnvRange(int start, int end) {
        const int poolSz = static_cast<int>(oppPool.size());
        for (int i = start; i < end; ++i) {
            SimEnv& env = envs[static_cast<std::size_t>(i)];
            if (curIsReset) {
                env.ResetEpisode(phase, evalMode, poolSz);
                RlArenaView view = env.BuildView();
                RlAimContext ctx;
                BuildRlObservation(view, env.agentIdx,
                                   curObs + static_cast<std::size_t>(i * kRlObsDim),
                                   curMasks + static_cast<std::size_t>(i * kRlMaskDim), ctx);
                continue;
            }

            const int* acts = curActions + static_cast<std::size_t>(i * 4);
            float reward = -0.00025f;
            int done = 0;
            int win = 0, loss = 0, selfKill = 0, timeout = 0;
            const int aliveBefore = env.CountAliveEnemies();

            for (int f = 0; f < kRlFrameSkip; ++f) {
                env.StepPhysics(acts, oppPool, reward, shapingScale);
                const SimTank& ag = env.tanks[static_cast<std::size_t>(env.agentIdx)];
                const int aliveAfter = env.CountAliveEnemies();

                if (aliveAfter < aliveBefore && f == kRlFrameSkip - 1) {
                    // handled below cumulatively via diff tracking
                }
                if (!ag.alive) {
                    done = 1;
                    if (ag.killedById == ag.id) {
                        reward -= 2.4f;
                        selfKill = 1;
                    } else {
                        reward -= 1.0f;
                        loss = 1;
                    }
                    break;
                }
                if (aliveAfter == 0) {
                    done = 1;
                    reward += 1.0f;
                    win = 1;
                    break;
                }
                if (env.elapsedTime >= kMaxEpisodeTime) {
                    done = 1;
                    reward -= 0.3f;
                    timeout = 1;
                    break;
                }
            }

            // Reward kills (with optional ricochet bonus)
            const int aliveNow = env.CountAliveEnemies();
            const int newlyDead = aliveBefore - aliveNow;
            if (newlyDead > 0) {
                reward += 1.0f * static_cast<float>(newlyDead);
                for (int ti = 0; ti < static_cast<int>(env.tanks.size()); ++ti) {
                    if (ti == env.agentIdx) continue;
                    const SimTank& et = env.tanks[static_cast<std::size_t>(ti)];
                    if (!et.alive && et.killedById == env.tanks[static_cast<std::size_t>(env.agentIdx)].id && et.killedByBounce) {
                        reward += 0.15f * shapingScale;
                    }
                }
            }

            if (done) {
                env.ResetEpisode(phase, evalMode, poolSz);
            }
            RlArenaView view = env.BuildView();
            RlAimContext ctx;
            BuildRlObservation(view, env.agentIdx,
                               curObs + static_cast<std::size_t>(i * kRlObsDim),
                               curMasks + static_cast<std::size_t>(i * kRlMaskDim), ctx);
            curRewards[i] = reward;
            curDones[i] = done;
            curInfo[i * 4 + 0] = win;
            curInfo[i * 4 + 1] = loss;
            curInfo[i * 4 + 2] = selfKill;
            curInfo[i * 4 + 3] = timeout;
        }
    }

    void WorkerLoop(int workerId) {
        int seenGen = 0;
        const int total = static_cast<int>(envs.size());
        const int chunk = (total + numThreads - 1) / numThreads;
        const int start = workerId * chunk;
        const int end = std::min(total, start + chunk);

        while (true) {
            {
                std::unique_lock<std::mutex> lk(mtx);
                cvStart.wait(lk, [&] { return taskGen != seenGen || stopWorkers.load(); });
                if (stopWorkers.load()) return;
                seenGen = taskGen;
            }
            if (start < end) {
                RunEnvRange(start, end);
            }
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (--activeWorkers == 0) {
                    cvDone.notify_one();
                }
            }
        }
    }

    void Dispatch(bool isReset) {
        curIsReset = isReset;
        if (numThreads <= 1) {
            RunEnvRange(0, static_cast<int>(envs.size()));
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            activeWorkers = numThreads;
            ++taskGen;
        }
        cvStart.notify_all();
        std::unique_lock<std::mutex> lk(mtx);
        cvDone.wait(lk, [&] { return activeWorkers == 0; });
    }
};

} // namespace

extern "C" {

__declspec(dllexport) void* rl_env_create(int numEnvs, int numThreads, int seed) {
    if (numEnvs <= 0) numEnvs = 1;
    if (numThreads <= 0) numThreads = 1;
    return new RlVecEnv(numEnvs, numThreads, static_cast<std::uint32_t>(seed));
}

__declspec(dllexport) void rl_env_destroy(void* handle) {
    delete static_cast<RlVecEnv*>(handle);
}

__declspec(dllexport) void rl_env_set_phase(void* handle, int phase, float shapingScale) {
    if (!handle) return;
    RlVecEnv* vec = static_cast<RlVecEnv*>(handle);
    vec->phase = phase;
    vec->shapingScale = shapingScale;
}

__declspec(dllexport) void rl_env_set_eval_mode(void* handle, int evalMode) {
    if (!handle) return;
    static_cast<RlVecEnv*>(handle)->evalMode = evalMode;
}

__declspec(dllexport) int rl_env_push_opponent(void* handle, const void* data, int size) {
    if (!handle || !data || size <= 0) return -1;
    RlVecEnv* vec = static_cast<RlVecEnv*>(handle);
    RlPolicyNet net;
    if (!net.LoadFromMemory(data, static_cast<std::size_t>(size))) return -1;
    if (vec->oppPool.size() >= 16) {
        vec->oppPool.erase(vec->oppPool.begin());
    }
    vec->oppPool.push_back(std::move(net));
    return static_cast<int>(vec->oppPool.size()) - 1;
}

__declspec(dllexport) void rl_env_clear_opponents(void* handle) {
    if (!handle) return;
    static_cast<RlVecEnv*>(handle)->oppPool.clear();
}

__declspec(dllexport) void rl_env_reset_all(void* handle, float* outObs, float* outMasks) {
    if (!handle || !outObs || !outMasks) return;
    RlVecEnv* vec = static_cast<RlVecEnv*>(handle);
    vec->curObs = outObs;
    vec->curMasks = outMasks;
    vec->Dispatch(true);
}

__declspec(dllexport) void rl_env_step(
    void* handle,
    const int* actions,
    float* outObs,
    float* outMasks,
    float* outRewards,
    int* outDones,
    int* outInfo
) {
    if (!handle || !actions || !outObs || !outMasks || !outRewards || !outDones || !outInfo) return;
    RlVecEnv* vec = static_cast<RlVecEnv*>(handle);
    vec->curActions = actions;
    vec->curObs = outObs;
    vec->curMasks = outMasks;
    vec->curRewards = outRewards;
    vec->curDones = outDones;
    vec->curInfo = outInfo;
    vec->Dispatch(false);
}

__declspec(dllexport) int rl_test_forward(const void* weightsData, int weightsSize,
                                          const float* obs, float* outLogits) {
    if (!weightsData || weightsSize <= 0 || !obs || !outLogits) return 0;
    RlPolicyNet net;
    if (!net.LoadFromMemory(weightsData, static_cast<std::size_t>(weightsSize))) return 0;
    net.ForwardLogits(obs, outLogits);
    return 1;
}

} // extern "C"
