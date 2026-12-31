// game.cpp: TankGame の本体実装。ステージ読込、入力/API反映、物理衝突、弾・地雷処理、BGM連動、描画を担当。
#include "game.hpp"
#include "stages.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>

namespace {

Color DarkenColor(Color c, float factor) {
    return Color{
        static_cast<unsigned char>(ClampFloat(static_cast<float>(c.r) * factor, 0.0f, 255.0f)),
        static_cast<unsigned char>(ClampFloat(static_cast<float>(c.g) * factor, 0.0f, 255.0f)),
        static_cast<unsigned char>(ClampFloat(static_cast<float>(c.b) * factor, 0.0f, 255.0f)),
        255
    };
}

std::string EscapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

const char* MoveTypeName(MoveType m) {
    switch (m) {
        case MoveType::Stationary: return "stationary";
        case MoveType::WallPatrol: return "wall_patrol";
        case MoveType::KeepDistance: return "keep_distance";
        case MoveType::FastRandom: return "fast_random";
        case MoveType::SlowChase: return "slow_chase";
        case MoveType::RelentlessChase: return "relentless_chase";
        case MoveType::HighMobility: return "high_mobility";
        case MoveType::BossFast: return "boss_fast";
    }
    return "unknown";
}

TacticalStrategy ParseTacticalStrategy(const std::string& s) {
    if (s == "flank_attack") return TacticalStrategy::FlankAttack;
    if (s == "aggressive_rush") return TacticalStrategy::AggressiveRush;
    if (s == "keep_distance") return TacticalStrategy::KeepDistance;
    if (s == "ricochet_snipe") return TacticalStrategy::RicochetSnipe;
    if (s == "mine_trap") return TacticalStrategy::MineTrap;
    if (s == "evasive_kite") return TacticalStrategy::EvasiveKite;
    if (s == "detonate_mine") return TacticalStrategy::DetonateMine;
    return TacticalStrategy::Direct;
}

// 上部 HUD のクリック/タップ可能なボタン領域
constexpr Rectangle kPrevStageBtn = Rectangle{6.0f, 6.0f, 18.0f, 22.0f};
constexpr Rectangle kNextStageBtn = Rectangle{26.0f, 6.0f, 18.0f, 22.0f};
constexpr Rectangle kTopModeBtn = Rectangle{504.0f, 4.0f, 88.0f, 26.0f};
constexpr Rectangle kTopRetryBtn = Rectangle{598.0f, 4.0f, 88.0f, 26.0f};
constexpr Rectangle kTopMuteBtn = Rectangle{692.0f, 4.0f, 100.0f, 26.0f};

// タッチ操作 UI の配置定数（800x600 仮想座標）
constexpr float kTouchPadRadius = 56.0f;
constexpr float kTouchDeadzone = 8.0f;
constexpr Vector2 kMineBtnCenter = Vector2{734.0f, 512.0f};
constexpr float kMineBtnRadius = 36.0f;
constexpr float kMineBtnHitRadius = 46.0f;

#ifndef __EMSCRIPTEN__
std::string MakeTimestampFilename() {
    const std::time_t now = std::time(nullptr);
    std::tm tmBuf{};
    localtime_s(&tmBuf, &now);
    std::ostringstream oss;
    oss << "replays/replay_"
        << std::put_time(&tmBuf, "%Y%m%d_%H%M%S")
        << ".trp";
    return oss.str();
}
#endif

} // namespace

TankGame::TankGame() : rng_(std::random_device{}()) {
    ReloadRlBossModel();
    LoadStage(0);
}

bool TankGame::ReloadRlBossModel() {
    rlBossLoaded_ = rlBossNet_.LoadFromFile("models/rl_boss.bin");
    return rlBossLoaded_;
}

void TankGame::InitAudio() {
    audio_.Init();
}

bool TankGame::StartApi(int port) {
    const bool ok = apiServer_.Start(port);
    if (ok) {
        apiServer_.UpdateStateJson(BuildStateJson());
    }
    return ok;
}

void TankGame::Shutdown() {
    apiServer_.Stop();
    audio_.Shutdown();
}

void TankGame::SetGameMode(GameMode mode, int fighters) {
    gameMode_ = mode;
    aiFighters_ = std::max(2, std::min(fighters, 4));
    lives_ = kInitialLives;
    milestoneAwarded_.fill(false);
    lastClearGrantedLife_ = false;
    campaignCleared_ = false;
    LoadStage(currentStageIndex_);
}

void TankGame::SetStepSync(bool enabled) {
    stepSyncMode_ = enabled;
    stepBudget_ = 0.0f;
    statusToast_ = enabled ? "STEP-SYNC: ON (F8)" : "STEP-SYNC: OFF (F8)";
    statusToastTimer_ = 2.0f;
}

bool TankGame::StartReplayFromFile(const std::string& path) {
    if (!replayPlayer_.LoadFile(path)) {
        statusToast_ = "Failed to load replay!";
        statusToastTimer_ = 2.0f;
        return false;
    }
    inReplayMode_ = true;
    lastReplayPath_ = path;
    return true;
}

void TankGame::SaveCurrentReplay(bool timestamped) {
    if (recorder_.Empty()) {
        return;
    }
#ifdef __EMSCRIPTEN__
    if (timestamped) {
        statusToast_ = "Replay ready in memory (Press P)";
        statusToastTimer_ = 2.5f;
    }
#else
    const std::string latestPath = "replays/latest.trp";
    if (recorder_.SaveToFile(latestPath)) {
        lastReplayPath_ = latestPath;
        if (timestamped) {
            const std::string tsPath = MakeTimestampFilename();
            if (recorder_.SaveToFile(tsPath)) {
                lastReplayPath_ = tsPath;
            }
        }
        statusToast_ = "Replay saved: " + lastReplayPath_ + " (Press P)";
        statusToastTimer_ = 3.0f;
    }
#endif
}

void TankGame::PlaySfx(SoundId id) {
    switch (id) {
        case SoundId::Shoot: frameSfxFlags_ |= kSfxShoot; break;
        case SoundId::Bounce: frameSfxFlags_ |= kSfxBounce; break;
        case SoundId::Explosion: frameSfxFlags_ |= kSfxExplosion; break;
        case SoundId::PlaceMine: frameSfxFlags_ |= kSfxPlaceMine; break;
        case SoundId::Clear: frameSfxFlags_ |= kSfxClear; break;
        case SoundId::Count: break;
    }
    if (!stepSyncMode_) {
        audio_.Play(id);
    }
}

ReplayFrame TankGame::CaptureReplayFrame() const {
    const StageDef& stage = kStages[static_cast<std::size_t>(currentStageIndex_)];
    ReplayFrame f;
    f.stageIndex = currentStageIndex_;
    f.lives = lives_;
    f.gameMode = static_cast<int>(gameMode_);
    f.gameState = static_cast<int>(state_);
    f.simTime = elapsedTime_;
    f.sfxFlags = frameSfxFlags_;
    f.stageName = stage.name;
    f.winnerName = winnerName_;
    f.grid.fill('.');
    for (const Obstacle& obs : obstacles_) {
        if (obs.destroyed) {
            continue;
        }
        const int c = static_cast<int>(obs.rect.x / kTileSize);
        const int r = static_cast<int>(obs.rect.y / kTileSize);
        if (r >= 0 && r < kGridRows && c >= 0 && c < kGridCols) {
            f.grid[static_cast<std::size_t>(r * kGridCols + c)] =
                (obs.type == TileType::Solid) ? '#' : ((obs.type == TileType::Destructible) ? 'B' : 'O');
        }
    }
    f.tanks.reserve(tanks_.size());
    for (const Tank& t : tanks_) {
        ReplayTankSnap s;
        s.pos = t.pos;
        s.bodyAngle = t.bodyAngle;
        s.turretAngle = t.turretAngle;
        s.radius = t.radius;
        s.bodyLength = t.bodyLength;
        s.bodyWidth = t.bodyWidth;
        s.bodyColor = t.bodyColor;
        s.turretColor = t.turretColor;
        s.treadColor = t.treadColor;
        s.specIndex = t.specIndex;
        s.alive = t.alive;
        s.isStealth = t.isStealth;
        s.displayName = t.displayName;
        s.comment = t.extComment;
        f.tanks.push_back(std::move(s));
    }
    f.bullets = bullets_;
    f.bombs = bombs_;
    f.explosions = explosions_;
    f.treadMarks = treadMarks_;
    f.smokeParticles = smokeParticles_;
    return f;
}

void TankGame::StartNewCampaign(int startStage) {
    lives_ = kInitialLives;
    milestoneAwarded_.fill(false);
    lastClearGrantedLife_ = false;
    campaignCleared_ = false;
    LoadStage(startStage);
}

Tank TankGame::CreateEnemyFromSpec(int specIndex, Vector2 pos) {
    const int clamped = std::max(0, std::min(specIndex, kEnemySpecCount - 1));
    const TankSpec& spec = kEnemySpecs[static_cast<std::size_t>(clamped)];

    Tank enemy;
    enemy.id = nextTankId_++;
    enemy.specIndex = clamped;
    enemy.control = ControlType::EnemyAI;
    enemy.pos = pos;
    enemy.prevPos = pos;
    enemy.bodyAngle = kPi;
    enemy.turretAngle = kPi;
    enemy.radius = kTankRadius;
    enemy.bodyLength = kTankBodyLength;
    enemy.bodyWidth = kTankBodyWidth;

    enemy.moveSpeed = spec.moveSpeed;
    enemy.turnSpeed = kEnemyBodyTurnSpeed;
    enemy.bulletSpeed = spec.bulletSpeed;
    enemy.maxBounces = spec.maxBounces;
    enemy.maxBullets = spec.maxActiveBullets;
    enemy.maxBombs = spec.maxActiveMines;
    enemy.fireInterval = spec.fireCooldown;
    enemy.fireCooldown = 0.6f + RandFloat(0.0f, 0.8f);
    enemy.moveType = spec.moveType;
    enemy.aimType = spec.aimType;
    enemy.canDodgeBullets = spec.canDodgeBullets;
    enemy.isStealth = spec.isStealth;
    enemy.alive = true;

    enemy.bodyColor = spec.bodyColor;
    if (clamped == 8) {
        enemy.turretColor = Color{68, 74, 88, 255};
        enemy.treadColor = Color{18, 20, 24, 255};
    } else {
        enemy.turretColor = DarkenColor(spec.bodyColor, 0.72f);
        enemy.treadColor = Color{52, 48, 48, 255};
    }

    enemy.mineCooldown = RandFloat(2.0f, 3.8f);
    enemy.aiMoveTimer = 0.0f;
    enemy.aiAimTimer = 0.0f;
    enemy.aiDesiredMoveAngle = RandFloat(-kPi, kPi);
    enemy.aiDesiredAimAngle = kPi;
    enemy.aiHasShot = false;
    enemy.aiStrafeSign = (RandFloat(0.0f, 1.0f) < 0.5f) ? -1 : 1;
    enemy.treadDistAccum = 0.0f;
    return enemy;
}

Tank TankGame::CreateExternalFighter(int slot, Vector2 pos) {
    struct Palette {
        const char* label;
        Color body;
        Color turret;
        float angle;
    };
    constexpr Palette kPalettes[4] = {
        {"AI-1", Color{58, 128, 204, 255}, Color{36, 84, 150, 255}, 0.0f},
        {"AI-2", Color{204, 68, 64, 255}, Color{140, 42, 40, 255}, kPi},
        {"AI-3", Color{64, 168, 92, 255}, Color{38, 114, 58, 255}, 0.0f},
        {"AI-4", Color{226, 178, 46, 255}, Color{164, 120, 24, 255}, kPi}
    };
    const Palette& p = kPalettes[slot % 4];

    Tank t;
    t.id = nextTankId_++;
    t.specIndex = -1;
    t.control = ControlType::ExternalAI;
    t.displayName = p.label;
    t.pos = pos;
    t.prevPos = pos;
    t.bodyAngle = p.angle;
    t.turretAngle = p.angle;
    t.extTurretAngle = p.angle;
    t.radius = kTankRadius;
    t.bodyLength = kTankBodyLength;
    t.bodyWidth = kTankBodyWidth;
    t.moveSpeed = kPlayerMoveSpeed;
    t.turnSpeed = kTankTurnSpeed;
    t.bulletSpeed = kBaseBulletSpeed;
    t.maxBounces = 1;
    t.maxBullets = kMaxBulletsPerTank;
    t.maxBombs = kMaxBombsPerTank;
    t.fireInterval = kPlayerFireCooldown;
    t.fireCooldown = 0.0f;
    t.alive = true;
    t.bodyColor = p.body;
    t.turretColor = p.turret;
    t.treadColor = Color{52, 54, 58, 255};
    return t;
}

// ステージデータ（20x15）を解析して地形・プレイヤー・敵・外部AI戦車を配置。
// preserveDefeatedEnemies が true のときは同一ステージで既に倒した CPU 敵を配置せず再開する。
void TankGame::LoadStage(int index, bool preserveDefeatedEnemies) {
    if (kStageCount <= 0) {
        return;
    }
    const int normalizedIndex = ((index % kStageCount) + kStageCount) % kStageCount;
    const bool keepDefeated = preserveDefeatedEnemies &&
                              (normalizedIndex == currentStageIndex_) &&
                              IsCampaignMode();
    if (!keepDefeated) {
        defeatedEnemySlots_.clear();
    }
    currentStageIndex_ = normalizedIndex;
    const StageDef& stage = kStages[static_cast<std::size_t>(currentStageIndex_)];

    obstacles_.clear();
    tanks_.clear();
    bullets_.clear();
    bombs_.clear();
    explosions_.clear();
    treadMarks_.clear();
    smokeParticles_.clear();
    nextTankId_ = IsCampaignMode() ? 1 : 0;
    elapsedTime_ = 0.0f;
    lastClearGrantedLife_ = false;
    winnerName_.clear();
    state_ = GameState::Playing;
    stepBudget_ = 0.0f;
    frameSfxFlags_ = kSfxNone;
    recorder_.Clear();
    replaySavedForMatch_ = false;

    int enemySlot = 0;
    int skippedEnemies = 0;
    for (int row = 0; row < kGridRows; ++row) {
        const char* line = stage.rows[static_cast<std::size_t>(row)];
        for (int col = 0; col < kGridCols; ++col) {
            const char ch = line[col];
            const float x = static_cast<float>(col) * kTileSize;
            const float y = static_cast<float>(row) * kTileSize;
            const Vector2 center = Vector2{x + kTileSize * 0.5f, y + kTileSize * 0.5f};

            if (ch == '#') {
                obstacles_.push_back(Obstacle{Rectangle{x, y, kTileSize, kTileSize}, TileType::Solid, false});
            } else if (ch == 'B') {
                obstacles_.push_back(Obstacle{Rectangle{x, y, kTileSize, kTileSize}, TileType::Destructible, false});
            } else if (ch == 'O') {
                obstacles_.push_back(Obstacle{Rectangle{x, y, kTileSize, kTileSize}, TileType::Pit, false});
            } else if (gameMode_ == GameMode::Normal || gameMode_ == GameMode::AIVsCpu) {
                if (ch == 'P') {
                    Tank hero;
                    hero.id = 0;
                    hero.specIndex = -1;
                    hero.control = (gameMode_ == GameMode::AIVsCpu)
                        ? ControlType::ExternalAI
                        : ControlType::Player;
                    if (gameMode_ == GameMode::AIVsCpu) {
                        hero.displayName = "AI-1";
                    }
                    hero.pos = center;
                    hero.prevPos = center;
                    hero.bodyAngle = 0.0f;
                    hero.turretAngle = 0.0f;
                    hero.extTurretAngle = 0.0f;
                    hero.moveSpeed = kPlayerMoveSpeed;
                    hero.turnSpeed = kTankTurnSpeed;
                    hero.bulletSpeed = kBaseBulletSpeed;
                    hero.maxBounces = 1;
                    hero.maxBullets = kMaxBulletsPerTank;
                    hero.maxBombs = kMaxBombsPerTank;
                    hero.fireInterval = kPlayerFireCooldown;
                    hero.fireCooldown = 0.0f;
                    hero.alive = true;
                    hero.bodyColor = Color{58, 128, 204, 255};
                    hero.turretColor = Color{36, 84, 150, 255};
                    hero.treadColor = Color{52, 56, 62, 255};
                    tanks_.push_back(hero);
                } else if ((ch >= '1' && ch <= '9') || ch == 'E') {
                    const int slot = enemySlot++;
                    if (keepDefeated &&
                        slot < static_cast<int>(defeatedEnemySlots_.size()) &&
                        defeatedEnemySlots_[static_cast<std::size_t>(slot)]) {
                        ++skippedEnemies;
                        continue;
                    }
                    Tank enemy = CreateEnemyFromSpec((ch == 'E') ? 0 : (ch - '1'), center);
                    enemy.stageEnemySlot = slot;
                    tanks_.push_back(enemy);
                }
            }
        }
    }

    if (IsCampaignMode()) {
        if (defeatedEnemySlots_.size() < static_cast<std::size_t>(enemySlot)) {
            defeatedEnemySlots_.resize(static_cast<std::size_t>(enemySlot), false);
        }
        // 全敵撃破済みで敵0体開始になってしまう事態を防ぐための安全ガード
        if (keepDefeated && enemySlot > 0 && CountAliveEnemies() == 0) {
            defeatedEnemySlots_.clear();
            LoadStage(currentStageIndex_, false);
            return;
        }
    }

    if (gameMode_ == GameMode::AIBattle || gameMode_ == GameMode::HumanVsAI ||
        gameMode_ == GameMode::SecretBoss || gameMode_ == GameMode::AIVsOmega) {
        const Vector2 corners[4] = {
            Vector2{100.0f, 300.0f},
            Vector2{700.0f, 300.0f},
            Vector2{100.0f, 100.0f},
            Vector2{700.0f, 500.0f}
        };
        const Vector2 fourCorners[4] = {
            Vector2{100.0f, 100.0f},
            Vector2{700.0f, 500.0f},
            Vector2{100.0f, 500.0f},
            Vector2{700.0f, 100.0f}
        };
        const bool isSecret = (gameMode_ == GameMode::SecretBoss);
        const bool isAiVsOmega = (gameMode_ == GameMode::AIVsOmega);
        const bool hasOmega = (isSecret || isAiVsOmega);
        const int count = hasOmega ? 2 : aiFighters_;
        const Vector2* spawns = (count >= 3) ? fourCorners : corners;
        for (int i = 0; i < count; ++i) {
            const Vector2 pos = FindNearestOpenPos(spawns[i]);
            if ((gameMode_ == GameMode::HumanVsAI || isSecret) && i == 0) {
                Tank hero;
                hero.id = 0;
                hero.specIndex = -1;
                hero.control = ControlType::Player;
                hero.displayName = "PLAYER";
                hero.pos = pos;
                hero.prevPos = pos;
                hero.bodyAngle = 0.0f;
                hero.turretAngle = 0.0f;
                hero.extTurretAngle = 0.0f;
                hero.moveSpeed = kPlayerMoveSpeed;
                hero.turnSpeed = kTankTurnSpeed;
                hero.bulletSpeed = kBaseBulletSpeed;
                hero.maxBounces = 1;
                hero.maxBullets = kMaxBulletsPerTank;
                hero.maxBombs = kMaxBombsPerTank;
                hero.fireInterval = kPlayerFireCooldown;
                hero.fireCooldown = 0.0f;
                hero.alive = true;
                hero.bodyColor = Color{58, 128, 204, 255};
                hero.turretColor = Color{36, 84, 150, 255};
                hero.treadColor = Color{52, 56, 62, 255};
                tanks_.push_back(hero);
                nextTankId_ = 1;
            } else if (hasOmega && i == 1) {
                // 裏ボス: 機体性能はプレイヤー・外部AIと完全同一、頭脳のみ深層強化学習モデル（OMEGA [RL]）
                Tank boss = CreateExternalFighter(1, pos);
                boss.id = 1;
                boss.control = ControlType::RlBoss;
                boss.isRlBoss = true;
                boss.displayName = rlBossLoaded_ ? "OMEGA [RL]" : "OMEGA [AI]";
                boss.bodyColor = Color{28, 16, 26, 255};
                boss.turretColor = Color{186, 46, 78, 255};
                boss.treadColor = Color{26, 24, 30, 255};
                boss.extStrategy = TacticalStrategy::FlankAttack;
                boss.extDodgeBullets = true;
                boss.rlActionStep = 0;
                boss.rlCachedActions[0] = 0;
                boss.rlCachedActions[1] = 31;
                boss.rlCachedActions[2] = 0;
                boss.rlCachedActions[3] = 0;
                tanks_.push_back(boss);
                nextTankId_ = 2;
            } else {
                Tank aiTank = CreateExternalFighter(i, pos);
                if (gameMode_ == GameMode::HumanVsAI) {
                    aiTank.displayName = (aiFighters_ == 2) ? "AI" : ("AI-" + std::to_string(i));
                    aiTank.extStrategy = TacticalStrategy::FlankAttack;
                    aiTank.extDodgeBullets = true;
                } else if (isAiVsOmega && i == 0) {
                    aiTank.id = 0;
                    aiTank.displayName = "AI-1";
                    nextTankId_ = 1;
                }
                tanks_.push_back(aiTank);
            }
        }
        if (isAiVsOmega) {
            statusToast_ = rlBossLoaded_
                ? ("AI vs OMEGA [RL] (SAME SPECS) - Stage " + std::to_string(currentStageIndex_ + 1))
                : ("AI vs OMEGA [fallback AI: models/rl_boss.bin not found]");
        } else if (isSecret) {
            statusToast_ = rlBossLoaded_
                ? ("SECRET BOSS: OMEGA [RL] (SAME SPECS) - Stage " + std::to_string(currentStageIndex_ + 1))
                : ("SECRET BOSS [fallback AI: models/rl_boss.bin not found]");
        } else if (gameMode_ == GameMode::HumanVsAI) {
            statusToast_ = (aiFighters_ > 2)
                ? ("HUMAN vs " + std::to_string(aiFighters_ - 1) + " AI - Stage " +
                   std::to_string(currentStageIndex_ + 1))
                : ("HUMAN vs AI - Stage " + std::to_string(currentStageIndex_ + 1));
        } else {
            statusToast_ = "AI BATTLE (" + std::to_string(aiFighters_) + " tanks) - Stage " +
                           std::to_string(currentStageIndex_ + 1);
        }
    } else if (keepDefeated && skippedEnemies > 0) {
        statusToast_ = "Retry Stage " + std::to_string(currentStageIndex_ + 1) + ": " + stage.name +
                       " (" + std::to_string(CountAliveEnemies()) + " left)";
    } else if (gameMode_ == GameMode::AIVsCpu) {
        statusToast_ = "AI vs CPU - Stage " + std::to_string(currentStageIndex_ + 1) + ": " + stage.name;
    } else {
        statusToast_ = "Stage " + std::to_string(currentStageIndex_ + 1) + ": " + stage.name;
    }
    statusToastTimer_ = 2.0f;
}

void TankGame::Reset() {
    LoadStage(currentStageIndex_);
}

bool TankGame::IsValidSpawnPos(Vector2 pos) const {
    if (pos.x < kTileSize + kTankRadius || pos.x > static_cast<float>(kScreenWidth) - kTileSize - kTankRadius ||
        pos.y < kTileSize + kTankRadius || pos.y > static_cast<float>(kScreenHeight) - kTileSize - kTankRadius) {
        return false;
    }
    if (OverlapsTankBlockingObstacle(pos, kTankRadius + 1.0f)) {
        return false;
    }
    for (const Tank& tank : tanks_) {
        if (!tank.alive) {
            continue;
        }
        const float dx = pos.x - tank.pos.x;
        const float dy = pos.y - tank.pos.y;
        const float minDist = (kTankRadius * 2.0f) + 2.0f;
        if (dx * dx + dy * dy < minDist * minDist) {
            return false;
        }
    }
    return true;
}

Vector2 TankGame::FindNearestOpenPos(Vector2 preferred) const {
    if (IsValidSpawnPos(preferred)) {
        return preferred;
    }
    for (int ring = 1; ring <= 14; ++ring) {
        const float radius = static_cast<float>(ring) * 18.0f;
        const int samples = 8 + ring * 4;
        for (int s = 0; s < samples; ++s) {
            const float ang = (2.0f * kPi * static_cast<float>(s)) / static_cast<float>(samples);
            const Vector2 candidate = Vector2{
                preferred.x + std::cos(ang) * radius,
                preferred.y + std::sin(ang) * radius
            };
            if (IsValidSpawnPos(candidate)) {
                return candidate;
            }
        }
    }
    return preferred;
}

bool TankGame::DebugSpawnEnemy(int specIndex) {
    if (specIndex < 0 || specIndex >= kEnemySpecCount) {
        return false;
    }

    const Vector2 mousePos = GetMousePosition();
    const Vector2 spawnPos = FindNearestOpenPos(mousePos);
    if (!IsValidSpawnPos(spawnPos)) {
        statusToast_ = "No open space to spawn!";
        statusToastTimer_ = 1.5f;
        return false;
    }

    tanks_.push_back(CreateEnemyFromSpec(specIndex, spawnPos));

    const Tank* player = FindPlayerTank();
    if (player != nullptr && player->alive && state_ == GameState::Victory && IsCampaignMode()) {
        state_ = GameState::Playing;
    }

    statusToast_ = "Spawned [" + std::to_string(specIndex + 1) + "] " +
                   kEnemySpecs[static_cast<std::size_t>(specIndex)].name;
    statusToastTimer_ = 2.0f;
    return true;
}

// HTTP API サーバーに溜まったリセット・操作・Step-Sync 進行コマンドをメインスレッドへ反映。
void TankGame::ApplyApiCommands() {
    ApiResetCmd resetCmd;
    if (apiServer_.ConsumeReset(resetCmd)) {
        if (resetCmd.hasStepSync) {
            stepSyncMode_ = resetCmd.stepSync;
            stepBudget_ = 0.0f;
        }
        bool modeChanged = false;
        if (resetCmd.hasMode) {
            GameMode nextMode = GameMode::Normal;
            if (resetCmd.mode == 5) {
                nextMode = GameMode::AIVsOmega;
            } else if (resetCmd.mode == 4) {
                nextMode = GameMode::SecretBoss;
            } else if (resetCmd.mode == 3) {
                nextMode = GameMode::HumanVsAI;
            } else if (resetCmd.mode == 2) {
                nextMode = GameMode::AIBattle;
            } else if (resetCmd.mode == 1) {
                nextMode = GameMode::AIVsCpu;
            }
            modeChanged = (nextMode != gameMode_);
            gameMode_ = nextMode;
            aiFighters_ = resetCmd.fighters;
        }
        const int targetStage = (resetCmd.stageIndex >= 0) ? resetCmd.stageIndex : currentStageIndex_;
        const bool retryFromFail = (!resetCmd.newRun && !modeChanged &&
                                    state_ == GameState::StageFailed &&
                                    targetStage == currentStageIndex_ &&
                                    IsCampaignMode());
        if (resetCmd.newRun || modeChanged) {
            StartNewCampaign(targetStage);
        } else {
            LoadStage(targetStage, retryFromFail);
        }
    }

    float addedStep = 0.0f;
    if (apiServer_.ConsumeStep(addedStep)) {
        stepBudget_ = std::min(5.0f, stepBudget_ + addedStep);
    }

    std::vector<ApiActionCmd> actions;
    apiServer_.DrainActions(actions);
    for (const ApiActionCmd& cmd : actions) {
        Tank* tank = FindTankById(cmd.tankId);
        if (tank == nullptr || !tank->alive) {
            continue;
        }
        if (tank->control == ControlType::EnemyAI || tank->control == ControlType::RlBoss) {
            continue; // External API only drives Player (tank 0) or ExternalAI tanks.
        }
        if (gameMode_ == GameMode::HumanVsAI && tank->control == ControlType::Player) {
            continue; // Human vs AI ではプレイヤー操作機（id=0）への外部上書きを防ぐ
        }

        if (!cmd.label.empty()) {
            tank->displayName = cmd.label;
        }

        if (!cmd.strategy.empty()) {
            tank->extStrategy = ParseTacticalStrategy(cmd.strategy);
        } else if (cmd.hasMoveTarget || cmd.hasMoveAngle || cmd.hasThrottle || cmd.hasTurn) {
            tank->extStrategy = TacticalStrategy::Direct;
        }
        if (cmd.hasTargetId) {
            tank->extTargetId = cmd.targetId;
        }
        if (cmd.hasDodgeBullets) {
            tank->extDodgeBullets = cmd.dodgeBullets;
        }
        if (!cmd.comment.empty()) {
            tank->extComment = cmd.comment;
        }

        tank->extActionTimer = cmd.duration;
        tank->extUseMoveTarget = cmd.hasMoveTarget;
        tank->extUseMoveAngle = cmd.hasMoveAngle;
        if (cmd.hasMoveTarget) {
            tank->extMoveX = cmd.moveX;
            tank->extMoveY = cmd.moveY;
        } else if (cmd.hasMoveAngle) {
            tank->extMoveAngle = cmd.moveAngle;
        }
        tank->extThrottle = cmd.hasThrottle ? ClampFloat(cmd.throttle, -1.0f, 1.0f) : 0.0f;
        tank->extTurn = cmd.hasTurn ? ClampFloat(cmd.turn, -1.0f, 1.0f) : 0.0f;

        if (cmd.hasAimTarget) {
            tank->extUseAimTarget = true;
            tank->extAimX = cmd.aimX;
            tank->extAimY = cmd.aimY;
        } else if (cmd.hasTurretAngle) {
            tank->extUseAimTarget = false;
            tank->extTurretAngle = cmd.turretAngle;
        }

        if (cmd.fire) {
            tank->extFirePending = true;
        }
        if (cmd.placeMine) {
            tank->extMinePending = true;
        }
    }
}

void TankGame::EnterVictory(const std::string& winner) {
    if (state_ == GameState::Victory) {
        return;
    }
    state_ = GameState::Victory;
    winnerName_ = winner;
    PlaySfx(SoundId::Clear);
}

// 1フレーム分の物理更新・AI更新・弾/地雷判定・勝敗判定・リプレイ記録を実行。
void TankGame::StepSimulation(float dt) {
    frameSfxFlags_ = kSfxNone;
    elapsedTime_ += dt;

    UpdateExplosions(dt);
    UpdateTreadMarks(dt);
    UpdateSmokeParticles(dt);

    for (Tank& tank : tanks_) {
        if (!tank.alive) {
            continue;
        }
        tank.prevPos = tank.pos;
        tank.fireCooldown = std::max(0.0f, tank.fireCooldown - dt);

        if (tank.control == ControlType::Player) {
            UpdatePlayerTank(tank, dt);
        } else if (tank.control == ControlType::RlBoss) {
            UpdateRlBossTank(tank, dt);
        } else if (tank.control == ControlType::ExternalAI) {
            UpdateExternalAITank(tank, dt);
        } else {
            UpdateEnemyAI(tank, dt);
        }
    }

    ResolveTankCollisions();

    for (Tank& tank : tanks_) {
        if (!tank.alive) {
            continue;
        }
        const float dx = tank.pos.x - tank.prevPos.x;
        const float dy = tank.pos.y - tank.prevPos.y;
        const float moved = std::sqrt(dx * dx + dy * dy);
        if (moved > 0.05f) {
            tank.treadDistAccum += moved;
            if (tank.treadDistAccum >= kTreadEmitDistance) {
                tank.treadDistAccum = std::fmod(tank.treadDistAccum, kTreadEmitDistance);
                EmitTreadMark(tank);
            }
        }
    }

    std::vector<std::size_t> pendingDetonations;
    UpdateBullets(dt, pendingDetonations);
    UpdateBombs(dt, pendingDetonations);
    ProcessDetonations(pendingDetonations);

    obstacles_.erase(
        std::remove_if(obstacles_.begin(), obstacles_.end(),
                       [](const Obstacle& obs) { return obs.destroyed; }),
        obstacles_.end());

    bullets_.erase(
        std::remove_if(bullets_.begin(), bullets_.end(),
                       [](const Bullet& b) { return !b.active; }),
        bullets_.end());

    bombs_.erase(
        std::remove_if(bombs_.begin(), bombs_.end(),
                       [](const Bomb& bomb) { return !bomb.active; }),
        bombs_.end());

    // vs CPU モードでは、他に生存敵がいる限り撃破済みスロットを記録してリトライ時に復活させない。
    if (IsCampaignMode() && CountAliveEnemies() > 0) {
        for (const Tank& tank : tanks_) {
            if (tank.control == ControlType::EnemyAI && !tank.alive && tank.stageEnemySlot >= 0) {
                const std::size_t slot = static_cast<std::size_t>(tank.stageEnemySlot);
                if (slot < defeatedEnemySlots_.size()) {
                    defeatedEnemySlots_[slot] = true;
                }
            }
        }
    }

    if (gameMode_ == GameMode::AIBattle || gameMode_ == GameMode::HumanVsAI ||
        gameMode_ == GameMode::SecretBoss || gameMode_ == GameMode::AIVsOmega) {
        const int alive = CountAliveTanks();
        if (alive <= 1) {
            std::string winner = "DRAW";
            for (const Tank& tank : tanks_) {
                if (tank.alive) {
                    winner = tank.displayName.empty()
                        ? ("Tank " + std::to_string(tank.id))
                        : tank.displayName;
                    break;
                }
            }
            EnterVictory(winner);
        }
    } else {
        const Tank* player = FindPlayerTank();
        if (player == nullptr || !player->alive) {
            lives_ = std::max(0, lives_ - 1);
            if (lives_ > 0) {
                state_ = GameState::StageFailed;
            } else {
                state_ = GameState::GameOver;
            }
        } else if (CountAliveEnemies() == 0) {
            const int clearedStageNum = currentStageIndex_ + 1;
            if (clearedStageNum % kExtraLifeInterval == 0 &&
                clearedStageNum < kStageCount &&
                !milestoneAwarded_[static_cast<std::size_t>(currentStageIndex_)]) {
                milestoneAwarded_[static_cast<std::size_t>(currentStageIndex_)] = true;
                ++lives_;
                lastClearGrantedLife_ = true;
                statusToast_ = "1-UP! EXTRA LIFE (+1)";
                statusToastTimer_ = 2.6f;
            }
            campaignCleared_ = (clearedStageNum == kStageCount);
            const std::string winner = (gameMode_ == GameMode::AIVsCpu && !player->displayName.empty())
                ? player->displayName
                : "PLAYER";
            EnterVictory(winner);
        }
    }

    recorder_.PushFrame(CaptureReplayFrame());

    if (state_ != GameState::Playing && !replaySavedForMatch_ && recorder_.FrameCount() >= 15) {
        SaveCurrentReplay(stepSyncMode_);
        replaySavedForMatch_ = true;
    }
}

void TankGame::CycleGameMode() {
    GameMode nextMode = GameMode::Normal;
#ifdef __EMSCRIPTEN__
    // Web ビルドは外部HTTP APIを使わないため、単体で遊べる3モードを循環。
    if (gameMode_ == GameMode::Normal) {
        nextMode = GameMode::HumanVsAI;
    } else if (gameMode_ == GameMode::HumanVsAI) {
        nextMode = GameMode::SecretBoss;
    } else {
        nextMode = GameMode::Normal;
    }
#else
    if (gameMode_ == GameMode::Normal) {
        nextMode = GameMode::HumanVsAI;
    } else if (gameMode_ == GameMode::HumanVsAI) {
        nextMode = GameMode::SecretBoss;
    } else if (gameMode_ == GameMode::SecretBoss) {
        nextMode = GameMode::AIVsOmega;
    } else if (gameMode_ == GameMode::AIVsOmega) {
        nextMode = GameMode::AIVsCpu;
    } else if (gameMode_ == GameMode::AIVsCpu) {
        nextMode = GameMode::AIBattle;
    } else {
        nextMode = GameMode::Normal;
    }
#endif
    SetGameMode(nextMode, aiFighters_);
}

void TankGame::TriggerRetryAction() {
    if (state_ == GameState::GameOver) {
        StartNewCampaign(0);
    } else if (state_ == GameState::StageFailed && IsCampaignMode()) {
        LoadStage(currentStageIndex_, true);
    } else {
        Reset();
    }
}

void TankGame::TriggerContinueAction() {
    if (state_ == GameState::Victory) {
        if (campaignCleared_ && IsCampaignMode()) {
            // 全30ステージクリア後の継続で裏ボス戦（OMEGA [RL]）へ挑戦
            SetGameMode(GameMode::SecretBoss, 2);
        } else {
            LoadStage((currentStageIndex_ + 1) % kStageCount);
        }
        return;
    }
    if (state_ == GameState::StageFailed) {
        LoadStage(currentStageIndex_, IsCampaignMode());
        return;
    }
    if (state_ == GameState::GameOver) {
        StartNewCampaign(0);
    }
}

// マルチタッチ入力からバーチャルパッド（左移動・右照準/離し撃ち・右下地雷・上部ボタン）を更新。
void TankGame::UpdateTouchControls(float dt) {
    touchMineFlash_ = std::max(0.0f, touchMineFlash_ - dt);

    const int rawCount = GetTouchPointCount();
    const int count = std::min(rawCount, 10);
    if (count > 0) {
        touchControlsActive_ = true;
    }
    if (!touchControlsActive_) {
        return;
    }

    std::vector<TouchPointSnap> curTouches;
    curTouches.reserve(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        curTouches.push_back(TouchPointSnap{GetTouchPointId(i), GetTouchPosition(i)});
    }

    auto findPrev = [this](int id) -> const TouchPointSnap* {
        for (const TouchPointSnap& tp : prevTouches_) {
            if (tp.id == id) {
                return &tp;
            }
        }
        return nullptr;
    };
    auto findCur = [&curTouches](int id) -> const TouchPointSnap* {
        for (const TouchPointSnap& tp : curTouches) {
            if (tp.id == id) {
                return &tp;
            }
        }
        return nullptr;
    };

    const Tank* player = FindPlayerTank();

    // 終了したタッチポイントを先に処理（右スティック離し時に発射）
    if (moveTouchId_ >= 0 && findCur(moveTouchId_) == nullptr) {
        moveTouchId_ = -1;
        touchMoveVec_ = Vector2{0.0f, 0.0f};
    }
    if (aimTouchId_ >= 0 && findCur(aimTouchId_) == nullptr) {
        if (!inReplayMode_ && state_ == GameState::Playing && player != nullptr && player->alive) {
            touchFireQueued_ = true;
        }
        aimTouchId_ = -1;
        touchAimActive_ = false;
    }
    if (mineTouchId_ >= 0 && findCur(mineTouchId_) == nullptr) {
        mineTouchId_ = -1;
    }

    // 新規タッチと継続タッチを処理
    for (const TouchPointSnap& tp : curTouches) {
        const bool isNew = (findPrev(tp.id) == nullptr);
        if (isNew) {
            // 上部バーボタン（タッチしやすいよう y <= 40px まで許容）
            if (tp.pos.y <= 40.0f) {
                if (tp.pos.x < 25.0f) {
                    LoadStage(currentStageIndex_ - 1);
                    prevTouches_ = std::move(curTouches);
                    return;
                }
                if (tp.pos.x < 48.0f) {
                    LoadStage(currentStageIndex_ + 1);
                    prevTouches_ = std::move(curTouches);
                    return;
                }
                if (tp.pos.x >= 500.0f && tp.pos.x <= 594.0f) {
                    if (inReplayMode_) {
                        inReplayMode_ = false;
                    } else {
                        CycleGameMode();
                    }
                    prevTouches_ = std::move(curTouches);
                    return;
                }
                if (tp.pos.x >= 595.0f && tp.pos.x <= 689.0f) {
                    if (inReplayMode_) {
                        inReplayMode_ = false;
                    } else {
                        TriggerRetryAction();
                    }
                    prevTouches_ = std::move(curTouches);
                    return;
                }
                if (tp.pos.x >= 690.0f) {
                    audio_.ToggleMute();
                    statusToast_ = audio_.IsMuted() ? "SFX: MUTED" : "SFX: ON";
                    statusToastTimer_ = 1.2f;
                    continue;
                }
            }

            if (inReplayMode_) {
                replayPlayer_.TogglePause();
                continue;
            }

            if (state_ != GameState::Playing) {
                if (tp.pos.y > 40.0f) {
                    TriggerContinueAction();
                    prevTouches_ = std::move(curTouches);
                    return;
                }
                continue;
            }

            // 右下地雷ボタン判定
            const float mdx = tp.pos.x - kMineBtnCenter.x;
            const float mdy = tp.pos.y - kMineBtnCenter.y;
            if (mdx * mdx + mdy * mdy <= kMineBtnHitRadius * kMineBtnHitRadius) {
                mineTouchId_ = tp.id;
                touchMineQueued_ = true;
                touchMineFlash_ = 0.25f;
                continue;
            }

            // 左半分ドラッグ = 移動バーチャルパッド
            if (tp.pos.x < 400.0f && moveTouchId_ == -1) {
                moveTouchId_ = tp.id;
                moveOrigin_ = Vector2{
                    ClampFloat(tp.pos.x, 72.0f, 340.0f),
                    ClampFloat(tp.pos.y, 96.0f, 512.0f)
                };
                moveCurrent_ = tp.pos;
            } else if (tp.pos.x >= 400.0f && aimTouchId_ == -1) {
                // 右半分ドラッグ = 砲塔照準＆指を離した瞬間に発射
                aimTouchId_ = tp.id;
                aimOrigin_ = Vector2{
                    ClampFloat(tp.pos.x, 450.0f, 690.0f),
                    ClampFloat(tp.pos.y, 96.0f, 490.0f)
                };
                aimCurrent_ = tp.pos;
                touchAimActive_ = true;
                if (player != nullptr && player->alive) {
                    touchAimAngle_ = std::atan2(tp.pos.y - player->pos.y, tp.pos.x - player->pos.x);
                }
            }
        }

        if (tp.id == moveTouchId_) {
            moveCurrent_ = tp.pos;
            const float dx = tp.pos.x - moveOrigin_.x;
            const float dy = tp.pos.y - moveOrigin_.y;
            const float dist = std::hypot(dx, dy);
            if (dist < kTouchDeadzone) {
                touchMoveVec_ = Vector2{0.0f, 0.0f};
            } else {
                const float norm = std::min(1.0f, dist / kTouchPadRadius);
                touchMoveVec_ = Vector2{(dx / dist) * norm, (dy / dist) * norm};
            }
        } else if (tp.id == aimTouchId_) {
            aimCurrent_ = tp.pos;
            const float dx = tp.pos.x - aimOrigin_.x;
            const float dy = tp.pos.y - aimOrigin_.y;
            const float dist = std::hypot(dx, dy);
            if (dist >= 10.0f) {
                touchAimAngle_ = std::atan2(dy, dx);
            } else if (player != nullptr && player->alive) {
                touchAimAngle_ = std::atan2(tp.pos.y - player->pos.y, tp.pos.x - player->pos.x);
            }
        }
    }

    prevTouches_ = std::move(curTouches);
}

// 入力処理（モード切替・ステージ遷移・デバッグスポーン・ミュート等）と Step-Sync 進行制御。
void TankGame::Update(float dt) {
    if (statusToastTimer_ > 0.0f) {
        statusToastTimer_ = std::max(0.0f, statusToastTimer_ - dt);
    }

    // Web 環境などでの最初のクリック・タッチ・キー入力でオーディオを確実に有効化。
    if (GetTouchPointCount() > 0 ||
        IsMouseButtonPressed(MOUSE_BUTTON_LEFT) ||
        IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) ||
        GetKeyPressed() != 0) {
        audio_.EnsureUnlocked();
    }

    UpdateTouchControls(dt);

    if (inReplayMode_) {
        if (IsKeyPressed(KEY_P) || IsKeyPressed(KEY_ESCAPE)) {
            inReplayMode_ = false;
            return;
        }
        replayPlayer_.Update(dt, audio_);
        UpdateInteractiveBgm();
        return;
    }

    ApplyApiCommands();

    if (IsKeyPressed(KEY_M)) {
        audio_.ToggleMute();
        statusToast_ = audio_.IsMuted() ? "SFX: MUTED" : "SFX: ON";
        statusToastTimer_ = 1.2f;
    }

    if (IsKeyPressed(KEY_F8)) {
        SetStepSync(!stepSyncMode_);
    }

    if (IsKeyPressed(KEY_F10)) {
        SaveCurrentReplay(true);
    }

    if (IsKeyPressed(KEY_P)) {
        if (!recorder_.Empty()) {
            replayPlayer_.Load(recorder_, "Current Match");
            inReplayMode_ = true;
            return;
        }
#ifdef __EMSCRIPTEN__
        statusToast_ = "No replay recorded yet";
        statusToastTimer_ = 1.8f;
#else
        if (StartReplayFromFile("replays/latest.trp")) {
            return;
        }
#endif
    }

    if (IsKeyPressed(KEY_F9)) {
        const bool ok = ReloadRlBossModel();
        statusToast_ = ok ? "RL Model Reloaded: models/rl_boss.bin" : "RL Model Not Found: models/rl_boss.bin";
        statusToastTimer_ = 2.0f;
    }

    if (IsKeyPressed(KEY_TAB)) {
        CycleGameMode();
        return;
    }

    if (IsKeyPressed(KEY_C)) {
        controlMode_ = (controlMode_ == ControlMode::Tank)
            ? ControlMode::Directional
            : ControlMode::Tank;
    }

    // 画面上部ボタンのマウスクリック（タッチ操作中は UpdateTouchControls で一元処理）
#ifdef __EMSCRIPTEN__
    constexpr bool kAlwaysShowTopButtons = true;
#else
    constexpr bool kAlwaysShowTopButtons = false;
#endif
    const bool showTopButtons = touchControlsActive_ || kAlwaysShowTopButtons;
    const Vector2 hudMouse = GetMousePosition();
    if (!touchControlsActive_ && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        if (CheckCollisionPointRec(hudMouse, kPrevStageBtn)) {
            LoadStage(currentStageIndex_ - 1);
            return;
        }
        if (CheckCollisionPointRec(hudMouse, kNextStageBtn)) {
            LoadStage(currentStageIndex_ + 1);
            return;
        }
        if (showTopButtons) {
            if (CheckCollisionPointRec(hudMouse, kTopModeBtn)) {
                CycleGameMode();
                return;
            }
            if (CheckCollisionPointRec(hudMouse, kTopRetryBtn)) {
                TriggerRetryAction();
                return;
            }
            if (CheckCollisionPointRec(hudMouse, kTopMuteBtn)) {
                audio_.ToggleMute();
                statusToast_ = audio_.IsMuted() ? "SFX: MUTED" : "SFX: ON";
                statusToastTimer_ = 1.2f;
                return;
            }
        }
    }

    // どのキーボード配列（JIS / US / 60% / ノートPC）でも確実に動作するステージ切替キー。
    if (IsKeyPressed(KEY_LEFT) || IsKeyPressed(KEY_COMMA) || IsKeyPressed(KEY_LEFT_BRACKET)) {
        LoadStage(currentStageIndex_ - 1);
        return;
    }
    if (IsKeyPressed(KEY_RIGHT) || IsKeyPressed(KEY_PERIOD) || IsKeyPressed(KEY_RIGHT_BRACKET)) {
        LoadStage(currentStageIndex_ + 1);
        return;
    }
    if (IsKeyPressed(KEY_DOWN) || IsKeyPressed(KEY_PAGE_UP)) {
        LoadStage(currentStageIndex_ - 5);
        return;
    }
    if (IsKeyPressed(KEY_UP) || IsKeyPressed(KEY_PAGE_DOWN)) {
        LoadStage(currentStageIndex_ + 5);
        return;
    }
    const bool shiftHeld = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    const bool ctrlHeld = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    const bool altHeld = IsKeyDown(KEY_LEFT_ALT) || IsKeyDown(KEY_RIGHT_ALT);
    const bool anyModHeld = shiftHeld || ctrlHeld || altHeld;
    // F1-F6 または Shift+1-6 で各ワールド先頭（ステージ 1, 6, 11, 16, 21, 26）へジャンプ。
    for (int i = 0; i < 6; ++i) {
        const int target = i * 5;
        if (target < kStageCount &&
            (IsKeyPressed(KEY_F1 + i) || (shiftHeld && IsKeyPressed(KEY_ONE + i)))) {
            LoadStage(target);
            return;
        }
    }

    if (IsKeyPressed(KEY_R)) {
        TriggerRetryAction();
        return;
    }

    // 修飾キーなしでの数字キー 1-9 のみデバッグ敵スポーンを実行（Shift+1-6 と競合させない）。
    if (IsCampaignMode() && !anyModHeld) {
        for (int i = 0; i < kEnemySpecCount; ++i) {
            if (IsKeyPressed(KEY_ONE + i)) {
                DebugSpawnEnemy(i);
            }
        }
    }

    if (IsKeyPressed(KEY_ENTER)) {
        TriggerContinueAction();
        return;
    }

    UpdateInteractiveBgm();

    if (state_ == GameState::Playing) {
        if (stepSyncMode_) {
            constexpr float kFixedDt = 1.0f / 60.0f;
            int stepsThisFrame = 0;
            while (stepBudget_ > 0.0001f && stepsThisFrame < 6 && state_ == GameState::Playing) {
                const float simDt = std::min(stepBudget_, kFixedDt);
                stepBudget_ = std::max(0.0f, stepBudget_ - simDt);
                StepSimulation(simDt);
                ++stepsThisFrame;
            }
        } else {
            StepSimulation(dt);
        }
    }

    if (apiServer_.IsRunning()) {
        apiServer_.UpdateStateJson(BuildStateJson());
    }
}

// 盤面・障害物・キャタピラ痕・戦車・弾・地雷・爆発・HUD の一括描画。
void TankGame::Draw() const {
    if (inReplayMode_) {
        replayPlayer_.Draw();
        return;
    }

    ClearBackground(Color{230, 224, 210, 255});

    const Color gridColor = Color{216, 209, 194, 255};
    for (int x = static_cast<int>(kTileSize); x < kScreenWidth; x += static_cast<int>(kTileSize)) {
        DrawLine(x, 0, x, kScreenHeight, gridColor);
    }
    for (int y = static_cast<int>(kTileSize); y < kScreenHeight; y += static_cast<int>(kTileSize)) {
        DrawLine(0, y, kScreenWidth, y, gridColor);
    }

    for (const Obstacle& obs : obstacles_) {
        if (!obs.destroyed && obs.type == TileType::Pit) {
            obs.Draw();
        }
    }

    for (const TreadMark& mark : treadMarks_) {
        mark.Draw();
    }

    for (const Obstacle& obs : obstacles_) {
        if (!obs.destroyed && obs.type != TileType::Pit) {
            obs.Draw();
        }
    }

    for (const Tank& tank : tanks_) {
        if (!tank.alive) {
            tank.DrawWreck();
        }
    }

    for (const Bomb& bomb : bombs_) {
        if (bomb.active) {
            bomb.Draw();
        }
    }

    for (const Tank& tank : tanks_) {
        if (tank.alive) {
            tank.Draw();
        }
    }

    for (const Bullet& bullet : bullets_) {
        if (bullet.active) {
            bullet.Draw();
        }
    }

    for (const SmokeParticle& smoke : smokeParticles_) {
        smoke.Draw();
    }

    for (const Explosion& explosion : explosions_) {
        explosion.Draw();
    }

    DrawCrosshair();
    DrawTouchControls();
    DrawHud();

    if (state_ != GameState::Playing) {
        DrawEndOverlay();
    }
}

bool TankGame::IsCampaignMode() const {
    return gameMode_ == GameMode::Normal || gameMode_ == GameMode::AIVsCpu;
}

const Tank* TankGame::FindPlayerTank() const {
    for (const Tank& tank : tanks_) {
        if (tank.control == ControlType::Player) {
            return &tank;
        }
    }
    if (gameMode_ == GameMode::AIVsCpu) {
        for (const Tank& tank : tanks_) {
            if (tank.control == ControlType::ExternalAI) {
                return &tank;
            }
        }
    }
    return nullptr;
}

Tank* TankGame::FindTankById(int id) {
    for (Tank& tank : tanks_) {
        if (tank.id == id) {
            return &tank;
        }
    }
    return nullptr;
}

int TankGame::CountAliveTanks() const {
    int count = 0;
    for (const Tank& tank : tanks_) {
        if (tank.alive) {
            ++count;
        }
    }
    return count;
}

int TankGame::CountAliveEnemies() const {
    int count = 0;
    for (const Tank& tank : tanks_) {
        if (tank.control == ControlType::EnemyAI && tank.alive) {
            ++count;
        }
    }
    return count;
}

int TankGame::CountAliveExternalAIs() const {
    int count = 0;
    for (const Tank& tank : tanks_) {
        if (tank.control == ControlType::ExternalAI && tank.alive) {
            ++count;
        }
    }
    return count;
}

int TankGame::CountActiveBullets(int ownerId) const {
    int count = 0;
    for (const Bullet& bullet : bullets_) {
        if (bullet.active && bullet.ownerId == ownerId) {
            ++count;
        }
    }
    return count;
}

int TankGame::CountActiveBombs(int ownerId) const {
    int count = 0;
    for (const Bomb& bomb : bombs_) {
        if (bomb.active && bomb.ownerId == ownerId) {
            ++count;
        }
    }
    return count;
}

// 生存中の敵ランクおよび思考ポーズ状態から 6トラック BGM の目標ゲインをロックフリー更新。
void TankGame::UpdateInteractiveBgm() {
    if (inReplayMode_ || state_ != GameState::Playing) {
        audio_.SetBgmMix({0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}, false, false);
        return;
    }

    const bool pausedThinking = (stepSyncMode_ && stepBudget_ <= 0.0001f);
    std::array<float, SoundSystem::kBgmTrackCount> targets = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};

    if (gameMode_ == GameMode::SecretBoss || gameMode_ == GameMode::AIVsOmega) {
        // 裏ボス戦は全6トラックフル稼働（緊迫アルペジオ＋スナイパー警報＋ボス重厚コード＆キック）
        targets = {1.0f, pausedThinking ? 0.15f : 1.0f, 1.0f, 0.85f, pausedThinking ? 1.0f : 0.0f, 1.0f};
    } else if (gameMode_ == GameMode::AIBattle || gameMode_ == GameMode::HumanVsAI) {
        targets[0] = 1.0f;
        targets[1] = pausedThinking ? 0.15f : 1.0f;
        targets[2] = 0.85f;
        targets[3] = 0.0f;
        targets[4] = pausedThinking ? 1.0f : 0.0f;
        targets[5] = 0.0f;
    } else {
        bool hasTense = false;
        bool hasGreen = false;
        bool hasWhite = false;
        bool hasBlack = false;
        for (const Tank& tank : tanks_) {
            if (!tank.alive || tank.control != ControlType::EnemyAI) {
                continue;
            }
            if (tank.specIndex == 2 || tank.specIndex == 4 || tank.specIndex == 6) {
                hasTense = true;
            } else if (tank.specIndex == 5) {
                hasGreen = true;
            } else if (tank.specIndex == 7) {
                hasWhite = true;
            } else if (tank.specIndex == 8) {
                hasBlack = true;
            }
        }
        targets[0] = 1.0f;
        targets[1] = pausedThinking ? 0.15f : 1.0f;
        targets[2] = hasTense ? 1.0f : 0.0f;
        targets[3] = hasGreen ? 1.0f : 0.0f;
        targets[4] = (hasWhite || pausedThinking) ? 1.0f : 0.0f;
        targets[5] = hasBlack ? 1.0f : 0.0f;
    }

    audio_.SetBgmMix(targets, pausedThinking, true);
}

// 外部AI戦車の更新（戦術モード時は ai.cpp の階層型AIへ委譲）。
void TankGame::UpdateExternalAITank(Tank& tank, float dt) {
    if (tank.extStrategy != TacticalStrategy::Direct) {
        UpdateExternalTacticalAI(tank, dt);
        return;
    }
    if (tank.extActionTimer > 0.0f) {
        tank.extActionTimer = std::max(0.0f, tank.extActionTimer - dt);

        if (tank.extUseMoveTarget) {
            const float dx = tank.extMoveX - tank.pos.x;
            const float dy = tank.extMoveY - tank.pos.y;
            const float dist = std::hypot(dx, dy);
            if (dist > 6.0f) {
                const float targetAngle = std::atan2(dy, dx);
                const float diff = NormalizeAngle(targetAngle - tank.bodyAngle);
                const float maxStep = kDirectionalTurnSpeed * dt;
                tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxStep, maxStep));
                const float alignment = std::max(0.0f, std::cos(NormalizeAngle(targetAngle - tank.bodyAngle)));
                const Vector2 forward = AngleToDir(tank.bodyAngle);
                tank.pos.x += forward.x * tank.moveSpeed * alignment * dt;
                tank.pos.y += forward.y * tank.moveSpeed * alignment * dt;
            }
        } else if (tank.extUseMoveAngle) {
            const float diff = NormalizeAngle(tank.extMoveAngle - tank.bodyAngle);
            const float maxStep = kDirectionalTurnSpeed * dt;
            tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxStep, maxStep));
            const float alignment = std::max(0.0f, std::cos(NormalizeAngle(tank.extMoveAngle - tank.bodyAngle)));
            const Vector2 forward = AngleToDir(tank.bodyAngle);
            tank.pos.x += forward.x * tank.moveSpeed * alignment * dt;
            tank.pos.y += forward.y * tank.moveSpeed * alignment * dt;
        } else {
            if (std::fabs(tank.extTurn) > 0.01f) {
                tank.bodyAngle = NormalizeAngle(tank.bodyAngle + tank.extTurn * tank.turnSpeed * dt);
            }
            if (std::fabs(tank.extThrottle) > 0.01f) {
                const Vector2 forward = AngleToDir(tank.bodyAngle);
                tank.pos.x += forward.x * tank.extThrottle * tank.moveSpeed * dt;
                tank.pos.y += forward.y * tank.extThrottle * tank.moveSpeed * dt;
            }
        }
    }

    const float targetTurret = tank.extUseAimTarget
        ? std::atan2(tank.extAimY - tank.pos.y, tank.extAimX - tank.pos.x)
        : tank.extTurretAngle;
    const float tDiff = NormalizeAngle(targetTurret - tank.turretAngle);
    const float maxTStep = 6.5f * dt;
    tank.turretAngle = NormalizeAngle(tank.turretAngle + ClampFloat(tDiff, -maxTStep, maxTStep));

    if (tank.extFirePending && std::fabs(tDiff) <= 0.14f) {
        if (TryFireBullet(tank)) {
            tank.fireCooldown = tank.fireInterval;
            tank.extFirePending = false;
        }
    }

    if (tank.extMinePending) {
        TryPlaceBomb(tank);
        tank.extMinePending = false;
    }
}

// 深層強化学習モデル（OMEGA [RL]）による戦車制御。機体性能はプレイヤーと完全同一。
void TankGame::UpdateRlBossTank(Tank& tank, float dt) {
    if (!rlBossLoaded_) {
        UpdateExternalTacticalAI(tank, dt);
        return;
    }

    // 本番ゲームの盤面を rl_policy 共通構造体へスナップショット変換
    std::vector<RlObstacle> rlObs;
    rlObs.reserve(obstacles_.size());
    for (const Obstacle& o : obstacles_) {
        if (o.destroyed) continue;
        const int t = (o.type == TileType::Solid) ? 0 : ((o.type == TileType::Destructible) ? 1 : 2);
        rlObs.push_back(RlObstacle{o.rect.x, o.rect.y, o.rect.width, o.rect.height, t, false});
    }

    std::vector<RlTank> rlTanks;
    rlTanks.reserve(tanks_.size());
    int selfIdx = -1;
    const float invDt = (dt > 1e-4f) ? (1.0f / dt) : 60.0f;
    for (std::size_t i = 0; i < tanks_.size(); ++i) {
        const Tank& tk = tanks_[i];
        if (tk.id == tank.id) {
            selfIdx = static_cast<int>(i);
        }
        rlTanks.push_back(RlTank{
            tk.id, tk.pos.x, tk.pos.y,
            (tk.pos.x - tk.prevPos.x) * invDt,
            (tk.pos.y - tk.prevPos.y) * invDt,
            tk.bodyAngle, tk.turretAngle, tk.radius,
            std::max(0, tk.maxBullets - CountActiveBullets(tk.id)),
            tk.fireCooldown,
            std::max(0, tk.maxBombs - CountActiveBombs(tk.id)),
            tk.alive, tk.isStealth
        });
    }

    std::vector<RlBullet> rlBullets;
    rlBullets.reserve(bullets_.size());
    for (const Bullet& b : bullets_) {
        if (b.active) {
            rlBullets.push_back(RlBullet{b.ownerId, b.pos.x, b.pos.y, b.vel.x, b.vel.y, b.radius, b.bouncesRemaining});
        }
    }

    std::vector<RlBomb> rlBombs;
    rlBombs.reserve(bombs_.size());
    for (const Bomb& m : bombs_) {
        if (m.active) {
            rlBombs.push_back(RlBomb{m.ownerId, m.pos.x, m.pos.y, m.radius, m.blastRadius, m.fuseTimer, m.armTimer, m.ownerCleared});
        }
    }

    std::vector<RlSmokeClue> rlClues;
    if (!smokeParticles_.empty()) {
        rlClues.push_back(RlSmokeClue{smokeParticles_.back().pos.x, smokeParticles_.back().pos.y});
    } else if (!treadMarks_.empty()) {
        rlClues.push_back(RlSmokeClue{treadMarks_.back().pos.x, treadMarks_.back().pos.y});
    }

    RlArenaView view;
    view.obstacles = rlObs.data();
    view.obstacleCount = static_cast<int>(rlObs.size());
    view.tanks = rlTanks.data();
    view.tankCount = static_cast<int>(rlTanks.size());
    view.bullets = rlBullets.data();
    view.bulletCount = static_cast<int>(rlBullets.size());
    view.bombs = rlBombs.data();
    view.bombCount = static_cast<int>(rlBombs.size());
    view.clues = rlClues.data();
    view.clueCount = static_cast<int>(rlClues.size());
    view.elapsedTime = elapsedTime_;

    float obs[kRlObsDim]{};
    float mask[kRlMaskDim]{};
    RlAimContext ctx{};
    BuildRlObservation(view, selfIdx, obs, mask, ctx);

    if (tank.rlActionStep <= 0) {
        // 60Hz 最速反応・決定論モードで最高精度の手を選択
        rlBossNet_.SelectAction(obs, mask, true, 0.0f, rng_, tank.rlCachedActions);
        tank.rlActionStep = kRlFrameSkip;
    }
    --tank.rlActionStep;

    RlVec2 moveDir{};
    float aimAngle = tank.turretAngle;
    bool fire = false;
    bool placeMine = false;
    DecodeRlAction(tank.rlCachedActions[0], tank.rlCachedActions[1],
                   tank.rlCachedActions[2], tank.rlCachedActions[3],
                   rlTanks[static_cast<std::size_t>(selfIdx)], ctx,
                   moveDir, aimAngle, fire, placeMine);

    // プレイヤーと完全に同一の移動物理（8-DIR 相当）・砲塔速度・発射・地雷制限
    if (std::hypot(moveDir.x, moveDir.y) > 0.05f) {
        const float targetAngle = std::atan2(moveDir.y, moveDir.x);
        const float diff = NormalizeAngle(targetAngle - tank.bodyAngle);
        const float maxStep = kDirectionalTurnSpeed * dt;
        tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxStep, maxStep));
        const float newDiff = NormalizeAngle(targetAngle - tank.bodyAngle);
        const float alignment = std::max(0.0f, std::cos(newDiff));
        const Vector2 forward = AngleToDir(tank.bodyAngle);
        tank.pos.x += forward.x * tank.moveSpeed * alignment * dt;
        tank.pos.y += forward.y * tank.moveSpeed * alignment * dt;
    }

    // プレイヤーのマウス照準と同一の即時スナップ照準（機体性能は完全同一）
    tank.turretAngle = aimAngle;

    // 自爆弾（至近壁跳弾・1回反射自撃・危険地雷誤射）を安全ガード
    if (fire && !IsShotSelfDangerous(view, selfIdx, aimAngle) && TryFireBullet(tank)) {
        tank.fireCooldown = tank.fireInterval;
    }
    if (placeMine) {
        TryPlaceBomb(tank);
    }
}

// プレイヤー戦車の更新（TANK 操縦 / 8-DIR 画面方向移動・マウス照準・タッチ操作・発射・地雷設置）。
void TankGame::UpdatePlayerTank(Tank& tank, float dt) {
    const Vector2 mousePos = GetMousePosition();
    const bool overTopHud = (mousePos.y < 34.0f);
    const bool firePressed = !touchControlsActive_ && !overTopHud && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    const bool minePressed = IsKeyPressed(KEY_SPACE) || (!touchControlsActive_ && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT));
    const bool keyMoveInput = IsKeyDown(KEY_W) || IsKeyDown(KEY_A) || IsKeyDown(KEY_S) || IsKeyDown(KEY_D);
    const bool touchInput = touchControlsActive_ &&
                            (moveTouchId_ >= 0 || touchAimActive_ || touchFireQueued_ || touchMineQueued_);
    const bool humanInput = keyMoveInput || firePressed || minePressed || touchInput;

    if (humanInput) {
        tank.extActionTimer = 0.0f;
        tank.extFirePending = false;
        tank.extMinePending = false;
    } else if (tank.extActionTimer > 0.0f || tank.extFirePending || tank.extMinePending) {
        UpdateExternalAITank(tank, dt);
        return;
    }

    if (touchControlsActive_ && !keyMoveInput &&
        (std::fabs(touchMoveVec_.x) > 0.01f || std::fabs(touchMoveVec_.y) > 0.01f)) {
        const float targetAngle = std::atan2(touchMoveVec_.y, touchMoveVec_.x);
        const float diff = NormalizeAngle(targetAngle - tank.bodyAngle);
        const float maxStep = kDirectionalTurnSpeed * dt;
        tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxStep, maxStep));

        const float newDiff = NormalizeAngle(targetAngle - tank.bodyAngle);
        const float alignment = std::max(0.0f, std::cos(newDiff));
        const float magnitude = std::min(1.0f, std::hypot(touchMoveVec_.x, touchMoveVec_.y));
        const Vector2 forward = AngleToDir(tank.bodyAngle);
        tank.pos.x += forward.x * tank.moveSpeed * alignment * magnitude * dt;
        tank.pos.y += forward.y * tank.moveSpeed * alignment * magnitude * dt;
    } else if (controlMode_ == ControlMode::Tank) {
        if (IsKeyDown(KEY_A)) {
            tank.bodyAngle = NormalizeAngle(tank.bodyAngle - tank.turnSpeed * dt);
        }
        if (IsKeyDown(KEY_D)) {
            tank.bodyAngle = NormalizeAngle(tank.bodyAngle + tank.turnSpeed * dt);
        }

        float throttle = 0.0f;
        if (IsKeyDown(KEY_W)) {
            throttle += 1.0f;
        }
        if (IsKeyDown(KEY_S)) {
            throttle -= kTankReverseFactor;
        }
        if (throttle != 0.0f) {
            const Vector2 forward = AngleToDir(tank.bodyAngle);
            tank.pos.x += forward.x * throttle * tank.moveSpeed * dt;
            tank.pos.y += forward.y * throttle * tank.moveSpeed * dt;
        }
    } else {
        float ix = 0.0f;
        float iy = 0.0f;
        if (IsKeyDown(KEY_D)) {
            ix += 1.0f;
        }
        if (IsKeyDown(KEY_A)) {
            ix -= 1.0f;
        }
        if (IsKeyDown(KEY_S)) {
            iy += 1.0f;
        }
        if (IsKeyDown(KEY_W)) {
            iy -= 1.0f;
        }

        if (ix != 0.0f || iy != 0.0f) {
            const float targetAngle = std::atan2(iy, ix);
            const float diff = NormalizeAngle(targetAngle - tank.bodyAngle);
            const float maxStep = kDirectionalTurnSpeed * dt;
            tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxStep, maxStep));

            const float newDiff = NormalizeAngle(targetAngle - tank.bodyAngle);
            const float alignment = std::max(0.0f, std::cos(newDiff));
            const Vector2 forward = AngleToDir(tank.bodyAngle);
            tank.pos.x += forward.x * tank.moveSpeed * alignment * dt;
            tank.pos.y += forward.y * tank.moveSpeed * alignment * dt;
        }
    }

    if (touchControlsActive_) {
        if (touchAimActive_) {
            tank.turretAngle = touchAimAngle_;
        }
        if (touchFireQueued_) {
            tank.turretAngle = touchAimAngle_;
            if (TryFireBullet(tank)) {
                tank.fireCooldown = tank.fireInterval;
            }
            touchFireQueued_ = false;
        }
        if (touchMineQueued_) {
            TryPlaceBomb(tank);
            touchMineQueued_ = false;
        }
    } else {
        tank.turretAngle = std::atan2(mousePos.y - tank.pos.y, mousePos.x - tank.pos.x);
        if (firePressed) {
            if (TryFireBullet(tank)) {
                tank.fireCooldown = tank.fireInterval;
            }
        }
    }

    if (minePressed) {
        TryPlaceBomb(tank);
    }
}

bool TankGame::TryFireBullet(Tank& tank) {
    if (tank.fireCooldown > 0.0f) {
        return false;
    }
    if (CountActiveBullets(tank.id) >= tank.maxBullets) {
        return false;
    }

    const Vector2 dir = AngleToDir(tank.turretAngle);
    Vector2 spawnPos = Vector2{
        tank.pos.x + dir.x * (tank.radius + kBulletRadius + 2.0f),
        tank.pos.y + dir.y * (tank.radius + kBulletRadius + 2.0f)
    };

    if (OverlapsBulletBlockingObstacle(spawnPos, kBulletRadius)) {
        spawnPos = Vector2{
            tank.pos.x + dir.x * (tank.radius - kBulletRadius),
            tank.pos.y + dir.y * (tank.radius - kBulletRadius)
        };
    }

    Bullet bullet;
    bullet.pos = spawnPos;
    bullet.vel = Vector2{dir.x * tank.bulletSpeed, dir.y * tank.bulletSpeed};
    bullet.radius = kBulletRadius;
    bullet.ownerId = tank.id;
    bullet.bouncesRemaining = tank.maxBounces;
    bullet.safeTime = kBulletSafeTime;
    bullet.highSpeed = (tank.bulletSpeed > kBaseBulletSpeed * 1.8f);
    bullet.active = true;
    bullets_.push_back(bullet);

    SpawnMuzzleSmoke(tank);
    PlaySfx(SoundId::Shoot);
    return true;
}

bool TankGame::TryPlaceBomb(Tank& tank) {
    if (CountActiveBombs(tank.id) >= tank.maxBombs) {
        return false;
    }

    Bomb bomb;
    bomb.pos = tank.pos;
    bomb.ownerId = tank.id;
    bomb.radius = kBombRadius;
    bomb.blastRadius = kBombBlastRadius;
    bomb.fuseTimer = kBombFuseTime;
    bomb.armTimer = kBombArmTime;
    bomb.ownerCleared = false;
    bomb.active = true;
    bombs_.push_back(bomb);

    PlaySfx(SoundId::PlaceMine);
    return true;
}

bool TankGame::OverlapsTankBlockingObstacle(Vector2 center, float radius) const {
    for (const Obstacle& obs : obstacles_) {
        if (obs.BlocksTank() && CheckCollisionCircleRec(center, radius, obs.rect)) {
            return true;
        }
    }
    return false;
}

bool TankGame::OverlapsBulletBlockingObstacle(const Vector2& center, float radius) const {
    for (const Obstacle& obs : obstacles_) {
        if (obs.BlocksBullet() && CheckCollisionCircleRec(center, radius, obs.rect)) {
            return true;
        }
    }
    return false;
}

bool TankGame::IsNearActiveMine(Vector2 pos, float minDist, int ignoreOwnerId) const {
    const float minDistSq = minDist * minDist;
    for (const Bomb& bomb : bombs_) {
        if (!bomb.active) {
            continue;
        }
        if (ignoreOwnerId >= 0 && bomb.ownerId == ignoreOwnerId && !bomb.ownerCleared) {
            continue;
        }
        const float dx = pos.x - bomb.pos.x;
        const float dy = pos.y - bomb.pos.y;
        if (dx * dx + dy * dy < minDistSq) {
            return true;
        }
    }
    return false;
}

void TankGame::PushCircleOutOfRect(Vector2& center, float radius, const Rectangle& rect) const {
    const float closestX = ClampFloat(center.x, rect.x, rect.x + rect.width);
    const float closestY = ClampFloat(center.y, rect.y, rect.y + rect.height);
    const float dx = center.x - closestX;
    const float dy = center.y - closestY;
    const float distSq = dx * dx + dy * dy;

    if (distSq >= radius * radius) {
        return;
    }

    if (distSq > 0.0001f) {
        const float dist = std::sqrt(distSq);
        const float overlap = radius - dist;
        center.x += (dx / dist) * overlap;
        center.y += (dy / dist) * overlap;
    } else {
        const float leftPen = center.x - rect.x;
        const float rightPen = (rect.x + rect.width) - center.x;
        const float topPen = center.y - rect.y;
        const float bottomPen = (rect.y + rect.height) - center.y;
        const float minPen = std::min(std::min(leftPen, rightPen), std::min(topPen, bottomPen));

        if (minPen == leftPen) {
            center.x = rect.x - radius;
        } else if (minPen == rightPen) {
            center.x = rect.x + rect.width + radius;
        } else if (minPen == topPen) {
            center.y = rect.y - radius;
        } else {
            center.y = rect.y + rect.height + radius;
        }
    }
}

void TankGame::ResolveTankCollisions() {
    for (int iter = 0; iter < 2; ++iter) {
        for (Tank& tank : tanks_) {
            if (!tank.alive) {
                continue;
            }
            for (const Obstacle& obs : obstacles_) {
                if (obs.BlocksTank()) {
                    PushCircleOutOfRect(tank.pos, tank.radius, obs.rect);
                }
            }
        }

        for (std::size_t i = 0; i < tanks_.size(); ++i) {
            if (!tanks_[i].alive) {
                continue;
            }
            for (std::size_t j = i + 1; j < tanks_.size(); ++j) {
                if (!tanks_[j].alive) {
                    continue;
                }
                const float dx = tanks_[j].pos.x - tanks_[i].pos.x;
                const float dy = tanks_[j].pos.y - tanks_[i].pos.y;
                const float minDist = tanks_[i].radius + tanks_[j].radius;
                const float distSq = dx * dx + dy * dy;
                if (distSq < minDist * minDist) {
                    const float dist = (distSq > 0.0001f) ? std::sqrt(distSq) : 1.0f;
                    const float nx = (distSq > 0.0001f) ? (dx / dist) : 1.0f;
                    const float ny = (distSq > 0.0001f) ? (dy / dist) : 1.0f;
                    const float overlap = (minDist - dist) * 0.5f;
                    tanks_[i].pos.x -= nx * overlap;
                    tanks_[i].pos.y -= ny * overlap;
                    tanks_[j].pos.x += nx * overlap;
                    tanks_[j].pos.y += ny * overlap;
                }
            }
        }
    }
}

void TankGame::EmitTreadMark(Tank& tank) {
    TreadMark mark;
    mark.pos = tank.pos;
    mark.angle = tank.bodyAngle;
    mark.age = 0.0f;
    mark.lifetime = kTreadMarkLifetime;
    treadMarks_.push_back(mark);
}

void TankGame::SpawnMuzzleSmoke(const Tank& tank) {
    const Vector2 dir = AngleToDir(tank.turretAngle);
    const Vector2 muzzle = Vector2{
        tank.pos.x + dir.x * (tank.radius + 9.0f),
        tank.pos.y + dir.y * (tank.radius + 9.0f)
    };

    const int count = tank.isStealth ? 7 : 5;
    for (int i = 0; i < count; ++i) {
        const float spreadAngle = tank.turretAngle + RandFloat(-0.65f, 0.65f);
        const float speed = RandFloat(18.0f, tank.isStealth ? 62.0f : 46.0f);
        SmokeParticle puff;
        puff.pos = Vector2{
            muzzle.x + RandFloat(-3.0f, 3.0f),
            muzzle.y + RandFloat(-3.0f, 3.0f)
        };
        puff.vel = Vector2{std::cos(spreadAngle) * speed, std::sin(spreadAngle) * speed};
        puff.radius = tank.isStealth ? RandFloat(4.5f, 7.5f) : RandFloat(3.5f, 5.5f);
        puff.growRate = tank.isStealth ? 15.0f : 11.0f;
        puff.age = 0.0f;
        puff.lifetime = tank.isStealth ? RandFloat(0.75f, 1.15f) : RandFloat(0.45f, 0.72f);
        puff.baseColor = tank.isStealth
            ? Color{255, 255, 255, 235}
            : Color{242, 240, 236, 195};
        smokeParticles_.push_back(puff);
    }
}

void TankGame::SpawnDeathSmoke(Vector2 pos) {
    for (int i = 0; i < 10; ++i) {
        const float ang = RandFloat(0.0f, 2.0f * kPi);
        const float speed = RandFloat(14.0f, 58.0f);
        SmokeParticle puff;
        puff.pos = Vector2{pos.x + RandFloat(-5.0f, 5.0f), pos.y + RandFloat(-5.0f, 5.0f)};
        puff.vel = Vector2{std::cos(ang) * speed, std::sin(ang) * speed};
        puff.radius = RandFloat(5.0f, 9.0f);
        puff.growRate = 14.0f;
        puff.age = 0.0f;
        puff.lifetime = RandFloat(0.65f, 1.25f);
        const unsigned char tone = static_cast<unsigned char>(RandFloat(70.0f, 155.0f));
        puff.baseColor = Color{tone, tone, tone, 210};
        smokeParticles_.push_back(puff);
    }
}

void TankGame::KillTank(Tank& tank, bool playSfx) {
    if (!tank.alive) {
        return;
    }
    tank.alive = false;
    SpawnDeathSmoke(tank.pos);
    if (playSfx) {
        PlaySfx(SoundId::Explosion);
    }
}

void TankGame::ReflectBulletOffRect(Bullet& bullet, const Rectangle& rect) const {
    const float closestX = ClampFloat(bullet.pos.x, rect.x, rect.x + rect.width);
    const float closestY = ClampFloat(bullet.pos.y, rect.y, rect.y + rect.height);
    const float dx = bullet.pos.x - closestX;
    const float dy = bullet.pos.y - closestY;
    const float distSq = dx * dx + dy * dy;

    bool reflectX = false;
    if (distSq > 0.0001f) {
        const float dist = std::sqrt(distSq);
        const float overlap = bullet.radius - dist + 0.5f;
        const float nx = dx / dist;
        const float ny = dy / dist;
        bullet.pos.x += nx * overlap;
        bullet.pos.y += ny * overlap;
        reflectX = std::fabs(nx) >= std::fabs(ny);
    } else {
        const float leftPen = bullet.pos.x - rect.x;
        const float rightPen = (rect.x + rect.width) - bullet.pos.x;
        const float topPen = bullet.pos.y - rect.y;
        const float bottomPen = (rect.y + rect.height) - bullet.pos.y;
        const float minPen = std::min(std::min(leftPen, rightPen), std::min(topPen, bottomPen));

        if (minPen == leftPen) {
            bullet.pos.x = rect.x - bullet.radius - 0.5f;
            reflectX = true;
        } else if (minPen == rightPen) {
            bullet.pos.x = rect.x + rect.width + bullet.radius + 0.5f;
            reflectX = true;
        } else if (minPen == topPen) {
            bullet.pos.y = rect.y - bullet.radius - 0.5f;
            reflectX = false;
        } else {
            bullet.pos.y = rect.y + rect.height + bullet.radius + 0.5f;
            reflectX = false;
        }
    }

    if (reflectX) {
        bullet.vel.x = -bullet.vel.x;
    } else {
        bullet.vel.y = -bullet.vel.y;
    }
}

// 全弾同期サブステップで移動・壁反射・地雷起爆・戦車命中・弾同士の相殺消滅を判定。
void TankGame::UpdateBullets(float dt, std::vector<std::size_t>& detonations) {
    float maxSpeed = 0.0f;
    for (const Bullet& bullet : bullets_) {
        if (!bullet.active) {
            continue;
        }
        const float speed = std::hypot(bullet.vel.x, bullet.vel.y);
        if (speed > maxSpeed) {
            maxSpeed = speed;
        }
    }
    if (maxSpeed <= 0.0f) {
        return;
    }

    const int maxSteps = std::max(4, static_cast<int>(std::ceil((maxSpeed * dt) / kMaxBulletSubstepDist)));
    const float subDt = dt / static_cast<float>(maxSteps);

    for (int step = 0; step < maxSteps; ++step) {
        for (Bullet& bullet : bullets_) {
            if (!bullet.active) {
                continue;
            }

            bullet.pos.x += bullet.vel.x * subDt;
            bullet.pos.y += bullet.vel.y * subDt;
            if (bullet.safeTime > 0.0f) {
                bullet.safeTime = std::max(0.0f, bullet.safeTime - subDt);
            }

            for (const Obstacle& obs : obstacles_) {
                if (!obs.BlocksBullet()) {
                    continue;
                }
                if (CheckCollisionCircleRec(bullet.pos, bullet.radius, obs.rect)) {
                    if (bullet.bouncesRemaining > 0) {
                        ReflectBulletOffRect(bullet, obs.rect);
                        --bullet.bouncesRemaining;
                        bullet.safeTime = 0.0f;
                        PlaySfx(SoundId::Bounce);
                    } else {
                        bullet.active = false;
                    }
                    break;
                }
            }

            if (!bullet.active) {
                continue;
            }

            for (std::size_t bi = 0; bi < bombs_.size(); ++bi) {
                const Bomb& bomb = bombs_[bi];
                if (!bomb.active) {
                    continue;
                }
                if (bullet.ownerId == bomb.ownerId && bomb.armTimer > 0.0f) {
                    continue;
                }
                const float dx = bullet.pos.x - bomb.pos.x;
                const float dy = bullet.pos.y - bomb.pos.y;
                const float hitRadius = bullet.radius + bomb.radius;
                if (dx * dx + dy * dy <= hitRadius * hitRadius) {
                    bullet.active = false;
                    detonations.push_back(bi);
                    break;
                }
            }

            if (!bullet.active) {
                continue;
            }

            for (Tank& tank : tanks_) {
                if (!tank.alive) {
                    continue;
                }
                if (tank.id == bullet.ownerId && bullet.safeTime > 0.0f) {
                    continue;
                }
                const float dx = bullet.pos.x - tank.pos.x;
                const float dy = bullet.pos.y - tank.pos.y;
                const float hitRadius = bullet.radius + tank.radius;
                if (dx * dx + dy * dy <= hitRadius * hitRadius) {
                    KillTank(tank, true);
                    bullet.active = false;
                    break;
                }
            }
        }

        // Bullet-vs-bullet cancellation: colliding shells both vanish with a small spark puff.
        for (std::size_t i = 0; i < bullets_.size(); ++i) {
            if (!bullets_[i].active) {
                continue;
            }
            for (std::size_t j = i + 1; j < bullets_.size(); ++j) {
                if (!bullets_[j].active) {
                    continue;
                }
                const float dx = bullets_[j].pos.x - bullets_[i].pos.x;
                const float dy = bullets_[j].pos.y - bullets_[i].pos.y;
                const float hitRadius = bullets_[i].radius + bullets_[j].radius;
                if (dx * dx + dy * dy <= hitRadius * hitRadius) {
                    const Vector2 mid = Vector2{
                        (bullets_[i].pos.x + bullets_[j].pos.x) * 0.5f,
                        (bullets_[i].pos.y + bullets_[j].pos.y) * 0.5f
                    };
                    bullets_[i].active = false;
                    bullets_[j].active = false;
                    for (int p = 0; p < 3; ++p) {
                        const float ang = RandFloat(0.0f, 2.0f * kPi);
                        const float spd = RandFloat(20.0f, 65.0f);
                        SmokeParticle spark;
                        spark.pos = mid;
                        spark.vel = Vector2{std::cos(ang) * spd, std::sin(ang) * spd};
                        spark.radius = RandFloat(2.5f, 4.5f);
                        spark.growRate = 8.0f;
                        spark.age = 0.0f;
                        spark.lifetime = RandFloat(0.20f, 0.36f);
                        spark.baseColor = Color{255, 232, 160, 225};
                        smokeParticles_.push_back(spark);
                    }
                    PlaySfx(SoundId::Bounce);
                    break;
                }
            }
        }
    }
}

// 地雷の時限カウントダウン・設置者離脱確認・接近起爆トリガーを判定。
void TankGame::UpdateBombs(float dt, std::vector<std::size_t>& detonations) {
    for (std::size_t bi = 0; bi < bombs_.size(); ++bi) {
        Bomb& bomb = bombs_[bi];
        if (!bomb.active) {
            continue;
        }

        bomb.fuseTimer = std::max(0.0f, bomb.fuseTimer - dt);
        bomb.armTimer = std::max(0.0f, bomb.armTimer - dt);

        if (bomb.fuseTimer <= 0.0f) {
            detonations.push_back(bi);
            continue;
        }

        for (const Tank& tank : tanks_) {
            if (!tank.alive) {
                continue;
            }
            const float dx = tank.pos.x - bomb.pos.x;
            const float dy = tank.pos.y - bomb.pos.y;
            const float distSq = dx * dx + dy * dy;
            const float triggerDist = bomb.radius + tank.radius;

            if (tank.id == bomb.ownerId && !bomb.ownerCleared) {
                const float clearDist = triggerDist + 6.0f;
                if (distSq > clearDist * clearDist) {
                    bomb.ownerCleared = true;
                }
                continue;
            }

            if (bomb.armTimer <= 0.0f && distSq <= triggerDist * triggerDist) {
                detonations.push_back(bi);
                break;
            }
        }
    }
}

// 起爆キューを処理し、壊せる壁の破壊・爆風ダメージ・他地雷への連鎖爆発を実行。
void TankGame::ProcessDetonations(std::vector<std::size_t>& detonations) {
    std::vector<bool> processed(bombs_.size(), false);
    std::size_t cursor = 0;

    while (cursor < detonations.size()) {
        const std::size_t bi = detonations[cursor++];
        if (bi >= bombs_.size() || processed[bi] || !bombs_[bi].active) {
            continue;
        }
        processed[bi] = true;

        Bomb& bomb = bombs_[bi];
        bomb.active = false;
        PlaySfx(SoundId::Explosion);

        Explosion exp;
        exp.pos = bomb.pos;
        exp.maxRadius = bomb.blastRadius;
        exp.timer = 0.0f;
        exp.duration = kExplosionDuration;
        explosions_.push_back(exp);

        for (Obstacle& obs : obstacles_) {
            if (!obs.destroyed && obs.type == TileType::Destructible &&
                CheckCollisionCircleRec(bomb.pos, bomb.blastRadius, obs.rect)) {
                obs.destroyed = true;
            }
        }

        for (Tank& tank : tanks_) {
            if (!tank.alive) {
                continue;
            }
            const float dx = tank.pos.x - bomb.pos.x;
            const float dy = tank.pos.y - bomb.pos.y;
            const float hitDist = bomb.blastRadius + tank.radius;
            if (dx * dx + dy * dy <= hitDist * hitDist) {
                KillTank(tank, false);
            }
        }

        for (std::size_t oi = 0; oi < bombs_.size(); ++oi) {
            if (processed[oi] || !bombs_[oi].active) {
                continue;
            }
            const float dx = bombs_[oi].pos.x - bomb.pos.x;
            const float dy = bombs_[oi].pos.y - bomb.pos.y;
            const float hitDist = bomb.blastRadius + bombs_[oi].radius;
            if (dx * dx + dy * dy <= hitDist * hitDist) {
                detonations.push_back(oi);
            }
        }
    }
}

void TankGame::UpdateExplosions(float dt) {
    for (Explosion& exp : explosions_) {
        exp.timer += dt;
    }
    explosions_.erase(
        std::remove_if(explosions_.begin(), explosions_.end(),
                       [](const Explosion& exp) { return exp.IsFinished(); }),
        explosions_.end());
}

void TankGame::UpdateTreadMarks(float dt) {
    for (TreadMark& mark : treadMarks_) {
        mark.age += dt;
    }
    treadMarks_.erase(
        std::remove_if(treadMarks_.begin(), treadMarks_.end(),
                       [](const TreadMark& mark) { return mark.IsFinished(); }),
        treadMarks_.end());
}

void TankGame::UpdateSmokeParticles(float dt) {
    const float drag = std::max(0.0f, 1.0f - 2.2f * dt);
    for (SmokeParticle& puff : smokeParticles_) {
        puff.age += dt;
        puff.pos.x += puff.vel.x * dt;
        puff.pos.y += puff.vel.y * dt;
        puff.vel.x *= drag;
        puff.vel.y *= drag;
    }
    smokeParticles_.erase(
        std::remove_if(smokeParticles_.begin(), smokeParticles_.end(),
                       [](const SmokeParticle& puff) { return puff.IsFinished(); }),
        smokeParticles_.end());
}

// 外部API（GET /state）向けに盤面・戦車・弾・地雷・痕跡を JSON 文字列化（白ステルスは非公開）。
std::string TankGame::BuildStateJson() const {
    const StageDef& stage = kStages[static_cast<std::size_t>(currentStageIndex_)];
    const char* modeStr = (gameMode_ == GameMode::AIVsOmega)
        ? "ai_vs_omega"
        : ((gameMode_ == GameMode::SecretBoss)
               ? "secret_boss"
               : ((gameMode_ == GameMode::AIBattle)
                      ? "ai_battle"
                      : ((gameMode_ == GameMode::HumanVsAI)
                             ? "human_vs_ai"
                             : ((gameMode_ == GameMode::AIVsCpu) ? "ai_vs_cpu" : "normal"))));
    const char* stateStr = "playing";
    if (state_ == GameState::Victory) {
        stateStr = "victory";
    } else if (state_ == GameState::StageFailed) {
        stateStr = "stage_failed";
    } else if (state_ == GameState::GameOver) {
        stateStr = "game_over";
    }

    // Build live 20x15 tile grid reflecting destroyed walls.
    std::string grid[kGridRows];
    for (int r = 0; r < kGridRows; ++r) {
        grid[r].assign(kGridCols, '.');
    }
    for (const Obstacle& obs : obstacles_) {
        if (obs.destroyed) {
            continue;
        }
        const int c = static_cast<int>(obs.rect.x / kTileSize);
        const int r = static_cast<int>(obs.rect.y / kTileSize);
        if (r >= 0 && r < kGridRows && c >= 0 && c < kGridCols) {
            grid[r][static_cast<std::size_t>(c)] =
                (obs.type == TileType::Solid) ? '#' : ((obs.type == TileType::Destructible) ? 'B' : 'O');
        }
    }

    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1);
    oss << "{\"stage_index\":" << currentStageIndex_
        << ",\"stage_count\":" << kStageCount
        << ",\"stage_name\":\"" << EscapeJson(stage.name) << "\""
        << ",\"lives\":" << lives_
        << ",\"mode\":\"" << modeStr << "\""
        << ",\"state\":\"" << stateStr << "\""
        << ",\"step_sync\":" << (stepSyncMode_ ? "true" : "false")
        << ",\"step_waiting\":" << ((stepSyncMode_ && state_ == GameState::Playing && stepBudget_ <= 0.0001f) ? "true" : "false")
        << ",\"recording_frames\":" << recorder_.FrameCount()
        << ",\"last_replay\":\"" << EscapeJson(lastReplayPath_) << "\""
        << ",\"winner\":\"" << EscapeJson(winnerName_) << "\""
        << ",\"time\":" << elapsedTime_
        << ",\"arena\":{\"width\":" << kScreenWidth
        << ",\"height\":" << kScreenHeight
        << ",\"tile_size\":" << static_cast<int>(kTileSize)
        << ",\"cols\":" << kGridCols
        << ",\"rows\":" << kGridRows << "}"
        << ",\"grid\":[";
    for (int r = 0; r < kGridRows; ++r) {
        if (r > 0) {
            oss << ',';
        }
        oss << '"' << grid[r] << '"';
    }
    oss << "],\"tanks\":[";
    bool firstTank = true;
    for (const Tank& t : tanks_) {
        // Keep stealth White tanks genuinely hidden from AI queries while alive.
        if (t.alive && t.isStealth) {
            continue;
        }
        if (!firstTank) {
            oss << ',';
        }
        firstTank = false;

        const char* role = (t.control == ControlType::Player)
            ? "player"
            : ((t.control == ControlType::ExternalAI)
                   ? "external_ai"
                   : ((t.control == ControlType::RlBoss) ? "rl_boss" : "enemy_ai"));
        const char* specName = (t.control == ControlType::RlBoss)
            ? "OMEGA [RL]"
            : ((t.specIndex >= 0 && t.specIndex < kEnemySpecCount)
                   ? kEnemySpecs[static_cast<std::size_t>(t.specIndex)].name
                   : (t.control == ControlType::Player ? "Player" : "Fighter"));
        const int ammoLeft = std::max(0, t.maxBullets - CountActiveBullets(t.id));
        const int minesLeft = std::max(0, t.maxBombs - CountActiveBombs(t.id));

        oss << "{\"id\":" << t.id
            << ",\"name\":\"" << EscapeJson(t.displayName.empty() ? specName : t.displayName) << "\""
            << ",\"role\":\"" << role << "\""
            << ",\"spec\":\"" << EscapeJson(specName) << "\""
            << ",\"alive\":" << (t.alive ? "true" : "false")
            << ",\"x\":" << t.pos.x
            << ",\"y\":" << t.pos.y
            << ",\"body_angle\":" << std::setprecision(3) << t.bodyAngle
            << ",\"turret_angle\":" << t.turretAngle
            << std::setprecision(1)
            << ",\"move_type\":\"" << MoveTypeName(t.moveType) << "\""
            << ",\"ammo_left\":" << ammoLeft
            << ",\"mines_left\":" << minesLeft << '}';
    }
    oss << "],\"bullets\":[";
    bool firstBullet = true;
    for (const Bullet& b : bullets_) {
        if (!b.active) {
            continue;
        }
        if (!firstBullet) {
            oss << ',';
        }
        firstBullet = false;
        oss << "{\"owner_id\":" << b.ownerId
            << ",\"x\":" << b.pos.x
            << ",\"y\":" << b.pos.y
            << ",\"vx\":" << b.vel.x
            << ",\"vy\":" << b.vel.y
            << ",\"bounces_left\":" << b.bouncesRemaining << '}';
    }
    oss << "],\"mines\":[";
    bool firstMine = true;
    for (const Bomb& m : bombs_) {
        if (!m.active) {
            continue;
        }
        if (!firstMine) {
            oss << ',';
        }
        firstMine = false;
        oss << "{\"owner_id\":" << m.ownerId
            << ",\"x\":" << m.pos.x
            << ",\"y\":" << m.pos.y
            << ",\"fuse_left\":" << std::setprecision(2) << m.fuseTimer
            << ",\"owner_cleared\":" << (m.ownerCleared ? "true" : "false")
            << ",\"blast_radius\":" << std::setprecision(1) << m.blastRadius << '}';
    }
    oss << "],\"recent_treads\":[";
    const std::size_t treadStart = (treadMarks_.size() > 12) ? (treadMarks_.size() - 12) : 0;
    for (std::size_t i = treadStart; i < treadMarks_.size(); ++i) {
        if (i > treadStart) {
            oss << ',';
        }
        oss << "{\"x\":" << treadMarks_[i].pos.x
            << ",\"y\":" << treadMarks_[i].pos.y
            << ",\"age\":" << std::setprecision(2) << treadMarks_[i].age << std::setprecision(1) << '}';
    }
    oss << "],\"recent_smoke\":[";
    const std::size_t smokeStart = (smokeParticles_.size() > 10) ? (smokeParticles_.size() - 10) : 0;
    for (std::size_t i = smokeStart; i < smokeParticles_.size(); ++i) {
        if (i > smokeStart) {
            oss << ',';
        }
        oss << "{\"x\":" << smokeParticles_[i].pos.x
            << ",\"y\":" << smokeParticles_[i].pos.y
            << ",\"age\":" << std::setprecision(2) << smokeParticles_[i].age << std::setprecision(1) << '}';
    }
    oss << "]}";
    return oss.str();
}

void TankGame::DrawCrosshair() const {
    if (touchControlsActive_ || state_ != GameState::Playing ||
        (gameMode_ != GameMode::Normal && gameMode_ != GameMode::HumanVsAI && gameMode_ != GameMode::SecretBoss)) {
        return;
    }
    const Vector2 mouse = GetMousePosition();
    const int mx = static_cast<int>(mouse.x);
    const int my = static_cast<int>(mouse.y);
    const Color color = Color{40, 40, 40, 190};
    DrawCircleLines(mx, my, 8.0f, color);
    DrawLine(mx - 12, my, mx - 4, my, color);
    DrawLine(mx + 4, my, mx + 12, my, color);
    DrawLine(mx, my - 12, mx, my - 4, color);
    DrawLine(mx, my + 4, mx, my + 12, color);
}

// タッチ操作検知時に表示する半透明バーチャルパッド（左移動・右照準/発射・右下地雷）。
void TankGame::DrawTouchControls() const {
    if (!touchControlsActive_ || state_ != GameState::Playing) {
        return;
    }
    if (gameMode_ != GameMode::Normal && gameMode_ != GameMode::HumanVsAI && gameMode_ != GameMode::SecretBoss) {
        return;
    }
    const Tank* player = FindPlayerTank();
    if (player == nullptr || !player->alive) {
        return;
    }

    // 左スティック（移動）
    const Vector2 mCenter = (moveTouchId_ >= 0) ? moveOrigin_ : Vector2{112.0f, 476.0f};
    Vector2 mKnob = mCenter;
    if (moveTouchId_ >= 0) {
        const float dx = moveCurrent_.x - moveOrigin_.x;
        const float dy = moveCurrent_.y - moveOrigin_.y;
        const float dist = std::hypot(dx, dy);
        if (dist > 0.1f) {
            const float clamped = std::min(dist, kTouchPadRadius);
            mKnob = Vector2{mCenter.x + (dx / dist) * clamped, mCenter.y + (dy / dist) * clamped};
        }
    }
    const unsigned char mFillA = (moveTouchId_ >= 0) ? 110u : 62u;
    const unsigned char mRimA = (moveTouchId_ >= 0) ? 185u : 105u;
    const unsigned char mKnobA = (moveTouchId_ >= 0) ? 165u : 88u;
    DrawCircleV(mCenter, kTouchPadRadius, Color{24, 30, 40, mFillA});
    DrawCircleLines(static_cast<int>(mCenter.x), static_cast<int>(mCenter.y),
                    kTouchPadRadius, Color{220, 235, 255, mRimA});
    DrawCircleV(mKnob, 22.0f, Color{140, 200, 255, mKnobA});
    const int moveW = MeasureText("MOVE", 11);
    DrawText("MOVE", static_cast<int>(mCenter.x) - moveW / 2, static_cast<int>(mCenter.y - kTouchPadRadius) - 16,
             11, Color{230, 240, 255, 165});

    // 右スティック（砲塔照準＆指を離して発射）
    const Vector2 aCenter = (aimTouchId_ >= 0) ? aimOrigin_ : Vector2{616.0f, 476.0f};
    Vector2 aKnob = aCenter;
    if (aimTouchId_ >= 0) {
        const float dx = aimCurrent_.x - aimOrigin_.x;
        const float dy = aimCurrent_.y - aimOrigin_.y;
        const float dist = std::hypot(dx, dy);
        if (dist > 0.1f) {
            const float clamped = std::min(dist, kTouchPadRadius);
            aKnob = Vector2{aCenter.x + (dx / dist) * clamped, aCenter.y + (dy / dist) * clamped};
        }
        // ドラッグ中は自機から照準方向へ薄いガイド線を表示
        const Vector2 dir = AngleToDir(touchAimAngle_);
        for (int s = 1; s <= 7; ++s) {
            const float d0 = 24.0f + static_cast<float>(s - 1) * 26.0f;
            const float d1 = d0 + 14.0f;
            DrawLineEx(Vector2{player->pos.x + dir.x * d0, player->pos.y + dir.y * d0},
                       Vector2{player->pos.x + dir.x * d1, player->pos.y + dir.y * d1},
                       2.0f, Color{255, 165, 100, 145});
        }
    }
    const unsigned char aFillA = (aimTouchId_ >= 0) ? 115u : 62u;
    const unsigned char aRimA = (aimTouchId_ >= 0) ? 195u : 105u;
    const unsigned char aKnobA = (aimTouchId_ >= 0) ? 175u : 88u;
    DrawCircleV(aCenter, kTouchPadRadius, Color{42, 26, 26, aFillA});
    DrawCircleLines(static_cast<int>(aCenter.x), static_cast<int>(aCenter.y),
                    kTouchPadRadius, Color{255, 195, 150, aRimA});
    DrawCircleV(aKnob, 22.0f, Color{255, 128, 96, aKnobA});
    const int aimW = MeasureText("AIM/FIRE", 11);
    DrawText("AIM/FIRE", static_cast<int>(aCenter.x) - aimW / 2, static_cast<int>(aCenter.y - kTouchPadRadius) - 16,
             11, Color{255, 224, 200, 165});

    // 右下地雷ボタン
    const int bombsLeft = std::max(0, player->maxBombs - CountActiveBombs(player->id));
    const bool ready = (bombsLeft > 0);
    const Color fillCol = (touchMineFlash_ > 0.0f)
        ? Color{255, 220, 110, 195}
        : (ready ? Color{36, 90, 138, 125} : Color{56, 56, 62, 78});
    const Color rimCol = ready ? Color{140, 220, 255, 195} : Color{150, 150, 158, 110};
    DrawCircleV(kMineBtnCenter, kMineBtnRadius, fillCol);
    DrawCircleLines(static_cast<int>(kMineBtnCenter.x), static_cast<int>(kMineBtnCenter.y), kMineBtnRadius, rimCol);
    const int mineW = MeasureText("MINE", 12);
    DrawText("MINE", static_cast<int>(kMineBtnCenter.x) - mineW / 2, static_cast<int>(kMineBtnCenter.y) - 6,
             12, ready ? RAYWHITE : Color{190, 190, 196, 150});
}

// 画面上部・下部のステータス表示（ステージ・残機・弾数・ボム・モード・API・ミュート等）。
void TankGame::DrawHud() const {
    const StageDef& stage = kStages[static_cast<std::size_t>(currentStageIndex_)];

    DrawRectangle(0, 0, kScreenWidth, 34, Color{24, 22, 20, 185});
    DrawRectangle(0, kScreenHeight - 30, kScreenWidth, 30, Color{24, 22, 20, 185});

    // クリック可能なステージ切替ボタン（< / >）を左上に描画。
    const Vector2 mouse = GetMousePosition();
    const bool prevHover = CheckCollisionPointRec(mouse, kPrevStageBtn);
    const bool nextHover = CheckCollisionPointRec(mouse, kNextStageBtn);
    DrawRectangleRec(kPrevStageBtn, prevHover ? Color{78, 72, 62, 235} : Color{48, 44, 38, 220});
    DrawRectangleLinesEx(kPrevStageBtn, 1.0f, prevHover ? GOLD : Color{120, 112, 98, 200});
    DrawText("<", static_cast<int>(kPrevStageBtn.x) + 6, static_cast<int>(kPrevStageBtn.y) + 5, 13, prevHover ? GOLD : RAYWHITE);
    DrawRectangleRec(kNextStageBtn, nextHover ? Color{78, 72, 62, 235} : Color{48, 44, 38, 220});
    DrawRectangleLinesEx(kNextStageBtn, 1.0f, nextHover ? GOLD : Color{120, 112, 98, 200});
    DrawText(">", static_cast<int>(kNextStageBtn.x) + 6, static_cast<int>(kNextStageBtn.y) + 5, 13, nextHover ? GOLD : RAYWHITE);

    const std::string stageText = "[" + std::to_string(currentStageIndex_ + 1) + "/" +
                                  std::to_string(kStageCount) + "] " + stage.name;
    // 最長ステージ名（25文字）でも x=216 の表示と重ならないサイズ（12px, width<=162）で描画。
    DrawText(stageText.c_str(), 48, 11, 12, GOLD);

    if (gameMode_ == GameMode::AIBattle) {
        const std::string aliveText = "AI BATTLE  ALIVE:" + std::to_string(CountAliveTanks());
        DrawText(aliveText.c_str(), 225, 10, 14, Color{160, 235, 255, 255});
    } else if (gameMode_ == GameMode::AIVsOmega) {
        const Tank* aiChallenger = nullptr;
        for (const Tank& t : tanks_) {
            if (t.control == ControlType::ExternalAI) {
                aiChallenger = &t;
                break;
            }
        }
        const int remainingAmmo = (aiChallenger != nullptr)
            ? std::max(0, aiChallenger->maxBullets - CountActiveBullets(aiChallenger->id))
            : 0;
        const int remainingBombs = (aiChallenger != nullptr)
            ? std::max(0, aiChallenger->maxBombs - CountActiveBombs(aiChallenger->id))
            : 0;
        const std::string ammoText = "A:" + std::to_string(remainingAmmo) + "/" +
                                     std::to_string(kMaxBulletsPerTank);
        const std::string bombText = "B:" + std::to_string(remainingBombs);

        DrawText("OMEGA", 216, 10, 14, Color{255, 206, 86, 255});
        DrawText(ammoText.c_str(), 274, 10, 14, RAYWHITE);
        DrawText(bombText.c_str(), 322, 10, 14, (remainingBombs > 0) ? SKYBLUE : GRAY);
        DrawText(rlBossLoaded_ ? "RL" : "AI", 358, 10, 14, rlBossLoaded_ ? Color{95, 240, 255, 255} : ORANGE);
    } else if (gameMode_ == GameMode::SecretBoss) {
        const Tank* player = FindPlayerTank();
        const int remainingAmmo = (player != nullptr)
            ? std::max(0, player->maxBullets - CountActiveBullets(player->id))
            : 0;
        const int remainingBombs = (player != nullptr)
            ? std::max(0, player->maxBombs - CountActiveBombs(player->id))
            : 0;
        const std::string ammoText = "A:" + std::to_string(remainingAmmo) + "/" +
                                     std::to_string(kMaxBulletsPerTank);
        const std::string bombText = "B:" + std::to_string(remainingBombs);

        DrawText("OMEGA", 216, 10, 14, Color{255, 206, 86, 255});
        DrawText(ammoText.c_str(), 274, 10, 14, RAYWHITE);
        DrawText(bombText.c_str(), 322, 10, 14, (remainingBombs > 0) ? SKYBLUE : GRAY);
        DrawText(rlBossLoaded_ ? "RL" : "AI", 358, 10, 14, rlBossLoaded_ ? Color{95, 240, 255, 255} : ORANGE);
    } else if (gameMode_ == GameMode::HumanVsAI) {
        const Tank* player = FindPlayerTank();
        const int remainingAmmo = (player != nullptr)
            ? std::max(0, player->maxBullets - CountActiveBullets(player->id))
            : 0;
        const int remainingBombs = (player != nullptr)
            ? std::max(0, player->maxBombs - CountActiveBombs(player->id))
            : 0;
        const std::string ammoText = "A:" + std::to_string(remainingAmmo) + "/" +
                                     std::to_string(kMaxBulletsPerTank);
        const std::string bombText = "B:" + std::to_string(remainingBombs);
        const std::string aiText = "AI:" + std::to_string(CountAliveExternalAIs());

        DrawText("PvAI", 216, 10, 14, Color{160, 235, 255, 255});
        DrawText(ammoText.c_str(), 264, 10, 14, RAYWHITE);
        DrawText(bombText.c_str(), 312, 10, 14, (remainingBombs > 0) ? SKYBLUE : GRAY);
        DrawText(aiText.c_str(), 348, 10, 14, Color{255, 140, 130, 255});
    } else {
        const Tank* player = FindPlayerTank();
        const int remainingAmmo = (player != nullptr)
            ? std::max(0, player->maxBullets - CountActiveBullets(player->id))
            : 0;
        const int remainingBombs = (player != nullptr)
            ? std::max(0, player->maxBombs - CountActiveBombs(player->id))
            : 0;
        const std::string lifeText = "LIFE:" + std::to_string(lives_);
        const std::string ammoText = "A:" + std::to_string(remainingAmmo) + "/" +
                                     std::to_string(kMaxBulletsPerTank);
        const std::string bombText = "B:" + std::to_string(remainingBombs);
        const std::string enemyText = "E:" + std::to_string(CountAliveEnemies());

        DrawText(lifeText.c_str(), 216, 10, 14, (lives_ <= 1) ? Color{255, 105, 95, 255} : Color{140, 255, 175, 255});
        DrawText(ammoText.c_str(), 274, 10, 14, RAYWHITE);
        DrawText(bombText.c_str(), 322, 10, 14, (remainingBombs > 0) ? SKYBLUE : GRAY);
        DrawText(enemyText.c_str(), 356, 10, 14, Color{255, 140, 130, 255});
    }

    const std::string modeTag = (gameMode_ == GameMode::AIBattle)
        ? "AIxAI"
        : ((gameMode_ == GameMode::AIVsOmega)
               ? "AIvRL"
               : ((gameMode_ == GameMode::AIVsCpu)
                      ? "AIvCPU"
                      : ((controlMode_ == ControlMode::Tank) ? "TANK[C]" : "8-DIR[C]")));
    DrawText(modeTag.c_str(), 398, 10, 14, Color{160, 235, 170, 255});

#ifdef __EMSCRIPTEN__
    constexpr bool kAlwaysShowTopButtons = true;
#else
    constexpr bool kAlwaysShowTopButtons = false;
#endif
    const bool showTopButtons = touchControlsActive_ || kAlwaysShowTopButtons;
    if (showTopButtons) {
        auto drawTopBtn = [&mouse](const Rectangle& rect, const char* label, Color textColor, bool active) {
            const bool hover = CheckCollisionPointRec(mouse, rect);
            DrawRectangleRec(rect, active ? Color{76, 68, 52, 230}
                                          : (hover ? Color{70, 76, 86, 235} : Color{44, 48, 56, 220}));
            DrawRectangleLinesEx(rect, 1.0f, hover ? GOLD : Color{130, 138, 150, 210});
            const int tw = MeasureText(label, 12);
            DrawText(label,
                     static_cast<int>(rect.x + (rect.width - static_cast<float>(tw)) * 0.5f),
                     static_cast<int>(rect.y + 7.0f),
                     12,
                     hover ? GOLD : textColor);
        };
        const char* modeBtnLabel = (gameMode_ == GameMode::SecretBoss)
            ? "MODE:RL"
            : ((gameMode_ == GameMode::HumanVsAI) ? "MODE:PvAI" : "MODE:CPU");
        drawTopBtn(kTopModeBtn, modeBtnLabel, Color{160, 235, 255, 255}, gameMode_ == GameMode::SecretBoss);
        drawTopBtn(kTopRetryBtn, "RETRY", RAYWHITE, false);
        drawTopBtn(kTopMuteBtn, audio_.IsMuted() ? "SFX:OFF" : "SFX:ON",
                   audio_.IsMuted() ? Color{255, 150, 140, 255} : Color{140, 255, 175, 255},
                   audio_.IsMuted());
    } else {
        std::string apiText = "API:OFF";
        if (apiServer_.IsRunning()) {
            const int rx = apiServer_.ReceivedActionCount();
            apiText = "API:" + std::to_string(apiServer_.Port());
            if (rx > 0) {
                apiText += " RX:" + std::to_string(rx);
            }
        }
        DrawText(apiText.c_str(), 480, 10, 14, apiServer_.IsRunning() ? Color{140, 255, 175, 255} : GRAY);

        const std::string sfxText = audio_.IsMuted() ? "SFX:OFF[M]" : "SFX:ON[M]";
        const int sfxW = MeasureText(sfxText.c_str(), 14);
        DrawText(sfxText.c_str(), kScreenWidth - sfxW - 10, 10, 14, audio_.IsMuted() ? Color{255, 150, 140, 255} : RAYWHITE);
    }

    const char* hint = touchControlsActive_
        ? "Left Drag: Move  |  Right Drag & Release: Aim & Fire  |  MINE: Bomb  |  Top: Stage / Mode / Retry / Mute"
        : ((gameMode_ == GameMode::AIBattle)
               ? "AI vs AI | Tab:Mode | F8:StepSync | P:Replay | F10:Save | Arrows:Stage | M:Mute"
               : ((gameMode_ == GameMode::AIVsOmega)
                      ? "AI vs OMEGA [RL] | Tab:Mode | F8:StepSync | P:Replay | F9:ReloadRL | Arrows:Stage | M:Mute"
                      : ((gameMode_ == GameMode::SecretBoss)
                             ? "SECRET BOSS [SAME SPECS] | WASD:Move LClick:Fire Space:Bomb C:Ctrl R:Rematch F9:ReloadRL"
                             : ((gameMode_ == GameMode::HumanVsAI)
                                    ? "Human vs AI | WASD:Move LClick:Fire Space:Bomb C:Ctrl Tab:Mode R:Rematch Arrows:Stage"
                                    : ((gameMode_ == GameMode::AIVsCpu)
                                           ? "AI vs CPU | Tab:Mode | F8:StepSync | P:Replay | 1-9:Spawn | Arrows:Stage | M:Mute"
                                           : "WASD:Move LClick:Fire Space:Bomb C:Ctrl Tab:Mode F8:StepSync P:Replay M:Mute")))));
    const int hintWidth = MeasureText(hint, 13);
    DrawText(hint, (kScreenWidth - hintWidth) / 2, kScreenHeight - 21, 13, Color{230, 230, 230, 255});

    if (stepSyncMode_) {
        const bool waiting = (state_ == GameState::Playing && stepBudget_ <= 0.0001f);
        const char* ssLabel = waiting ? "STEP-SYNC [WAITING AI] REC" : "STEP-SYNC [STEPPING] REC";
        const Color ssColor = waiting ? Color{255, 220, 110, 255} : Color{135, 240, 255, 255};
        const int ssW = MeasureText(ssLabel, 13);
        DrawRectangle(10, kScreenHeight - 54, ssW + 14, 20, Color{20, 24, 34, 200});
        DrawRectangleLines(10, kScreenHeight - 54, ssW + 14, 20, Color{ssColor.r, ssColor.g, ssColor.b, 150});
        DrawText(ssLabel, 17, kScreenHeight - 50, 13, ssColor);
    }

    if (statusToastTimer_ > 0.0f && !statusToast_.empty()) {
        const int toastWidth = MeasureText(statusToast_.c_str(), 15);
        const int boxW = toastWidth + 20;
        const int boxX = (kScreenWidth - boxW) / 2;
        const int boxY = 44;
        const float fade = ClampFloat(statusToastTimer_ / 0.5f, 0.0f, 1.0f);
        DrawRectangle(boxX, boxY, boxW, 26, Color{24, 22, 20, static_cast<unsigned char>(185.0f * fade)});
        DrawText(statusToast_.c_str(), boxX + 10, boxY + 5, 15,
                 Color{255, 228, 120, static_cast<unsigned char>(255.0f * fade)});
    }
}

void TankGame::DrawEndOverlay() const {
    DrawRectangle(0, 0, kScreenWidth, kScreenHeight, Color{0, 0, 0, 130});

    std::string title;
    std::string subtitle;
    Color titleColor = GOLD;

    if (state_ == GameState::Victory) {
        if (gameMode_ == GameMode::AIBattle) {
            title = (winnerName_ == "DRAW") ? "DRAW!" : (winnerName_ + " WINS!");
            subtitle = "ENTER: Next Stage  |  R: Rematch  |  Tab: Mode";
        } else if (gameMode_ == GameMode::HumanVsAI) {
            if (winnerName_ == "DRAW") {
                title = "DRAW!";
                titleColor = LIGHTGRAY;
            } else if (winnerName_ == "PLAYER") {
                title = "PLAYER WINS!";
                titleColor = GOLD;
            } else {
                title = winnerName_ + " WINS!";
                titleColor = Color{255, 115, 105, 255};
            }
            subtitle = "ENTER: Next Stage  |  R: Rematch  |  Tab: Mode";
        } else if (gameMode_ == GameMode::AIVsOmega) {
            if (winnerName_ == "DRAW") {
                title = "DRAW!";
                titleColor = LIGHTGRAY;
            } else if (winnerName_.find("OMEGA") != std::string::npos) {
                title = winnerName_ + " WINS!";
                titleColor = Color{255, 86, 120, 255};
            } else {
                title = winnerName_ + " DEFEATED OMEGA!";
                titleColor = Color{95, 245, 255, 255};
            }
            subtitle = "ENTER: Next Arena  |  R: Rematch  |  Tab: Mode";
        } else if (gameMode_ == GameMode::SecretBoss) {
            if (winnerName_ == "DRAW") {
                title = "DRAW!";
                titleColor = LIGHTGRAY;
            } else if (winnerName_ == "PLAYER") {
                title = "OMEGA [RL] DEFEATED!";
                titleColor = Color{95, 245, 255, 255};
            } else {
                title = winnerName_ + " WINS!";
                titleColor = Color{255, 86, 120, 255};
            }
            subtitle = "ENTER: Next Arena  |  R: Rematch  |  Tab: Mode";
        } else if (campaignCleared_) {
            title = "ALL 30 STAGES CLEAR!";
            subtitle = "ENTER: Challenge Secret Boss (OMEGA [RL])  |  R: Stage 1";
        } else {
            title = "STAGE CLEAR!";
            subtitle = "ENTER: Next Stage  |  R: Replay  |  1-9: Spawn";
        }
    } else if (state_ == GameState::StageFailed) {
        title = "TANK DESTROYED";
        titleColor = Color{255, 165, 85, 255};
        subtitle = "Remaining Lives: " + std::to_string(lives_) +
                   "  |  Enemies Left: " + std::to_string(CountAliveEnemies()) +
                   "  |  ENTER / R: Retry";
    } else {
        title = "GAME OVER";
        titleColor = Color{255, 95, 90, 255};
        subtitle = "Reached Stage " + std::to_string(currentStageIndex_ + 1) + "/" +
                   std::to_string(kStageCount) + "   |   ENTER / R: Restart Stage 1";
    }

    if (touchControlsActive_) {
        if (state_ == GameState::Victory) {
            subtitle = "TAP SCREEN: Next / Rematch  |  Top MODE: Switch Mode";
        } else if (state_ == GameState::StageFailed) {
            subtitle = "Lives: " + std::to_string(lives_) +
                       "  |  Enemies Left: " + std::to_string(CountAliveEnemies()) +
                       "  |  TAP SCREEN: Retry";
        } else {
            subtitle = "Reached Stage " + std::to_string(currentStageIndex_ + 1) + "/" +
                       std::to_string(kStageCount) + "  |  TAP SCREEN: Restart Stage 1";
        }
    }

    const int titleSize = 46;
    const int subtitleSize = 19;
    const int titleWidth = MeasureText(title.c_str(), titleSize);
    const int subtitleWidth = MeasureText(subtitle.c_str(), subtitleSize);

    DrawText(title.c_str(), (kScreenWidth - titleWidth) / 2, kScreenHeight / 2 - 48, titleSize, titleColor);
    if (state_ == GameState::Victory && lastClearGrantedLife_) {
        const char* bonus = "1-UP!  EXTRA LIFE (+1)  ->  LIVES: ";
        const std::string bonusText = std::string(bonus) + std::to_string(lives_);
        const int bonusW = MeasureText(bonusText.c_str(), 20);
        DrawText(bonusText.c_str(), (kScreenWidth - bonusW) / 2, kScreenHeight / 2 + 4, 20, Color{140, 255, 165, 255});
        DrawText(subtitle.c_str(), (kScreenWidth - subtitleWidth) / 2, kScreenHeight / 2 + 36, subtitleSize, RAYWHITE);
    } else {
        DrawText(subtitle.c_str(), (kScreenWidth - subtitleWidth) / 2, kScreenHeight / 2 + 22, subtitleSize, RAYWHITE);
    }
}
