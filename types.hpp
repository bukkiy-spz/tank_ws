// types.hpp: ゲーム全体の定数、列挙型、全9種の敵戦車スペック、地形・戦車・弾・地雷等の構造体と図形描画を定義。
#pragma once

#include "raylib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

constexpr int kScreenWidth = 800;
constexpr int kScreenHeight = 600;
constexpr int kTargetFps = 60;

constexpr float kTileSize = 40.0f;
constexpr int kGridCols = 20;
constexpr int kGridRows = 15;

constexpr float kPi = 3.14159265f;
constexpr float kRad2Deg = 180.0f / kPi;

constexpr float kBulletRadius = 5.0f;
constexpr float kBaseBulletSpeed = 300.0f;
constexpr float kMaxBulletSubstepDist = 2.0f;
constexpr float kBulletSafeTime = 0.12f;
constexpr int kMaxBulletsPerTank = 5;

constexpr int kMaxBombsPerTank = 1;
constexpr float kBombRadius = 11.0f;
constexpr float kBombBlastRadius = 82.0f;
constexpr float kBombFuseTime = 4.5f;
constexpr float kBombArmTime = 0.15f;
constexpr float kExplosionDuration = 0.45f;

constexpr float kTreadMarkLifetime = 3.5f;
constexpr float kTreadEmitDistance = 10.0f;

constexpr float kTankRadius = 15.0f;
constexpr float kTankBodyLength = 34.0f;
constexpr float kTankBodyWidth = 26.0f;

constexpr float kPlayerMoveSpeed = 160.0f;
constexpr float kTankTurnSpeed = 2.9f;
constexpr float kDirectionalTurnSpeed = 7.5f;
constexpr float kTankReverseFactor = 0.85f;
constexpr float kPlayerFireCooldown = 0.18f;

constexpr int kInitialLives = 3;
constexpr int kExtraLifeInterval = 5;

constexpr float kEnemyTurretTurnSpeed = 4.2f;
constexpr float kEnemyBodyTurnSpeed = 6.5f;
constexpr float kEnemyAimTolerance = 0.10f;

inline float ClampFloat(float value, float minVal, float maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

inline float NormalizeAngle(float angle) {
    while (angle > kPi) {
        angle -= 2.0f * kPi;
    }
    while (angle < -kPi) {
        angle += 2.0f * kPi;
    }
    return angle;
}

inline Vector2 AngleToDir(float angleRad) {
    return Vector2{std::cos(angleRad), std::sin(angleRad)};
}

// 地形タイルの種別（通常壁・破壊可能な壁・穴）。
enum class TileType {
    Solid,
    Destructible,
    Pit
};

// 戦車の操作主体（人間・CPU敵AI・外部HTTP API AI）。
enum class ControlType {
    Player,
    EnemyAI,
    ExternalAI,
    RlBoss
};

enum class GameMode {
    Normal,
    AIVsCpu,
    AIBattle,
    HumanVsAI,
    SecretBoss,
    AIVsOmega
};

enum class ControlMode {
    Tank,
    Directional
};

enum class GameState {
    Playing,
    Victory,
    StageFailed,
    GameOver
};

enum class MoveType {
    Stationary,
    WallPatrol,
    KeepDistance,
    FastRandom,
    SlowChase,
    RelentlessChase,
    HighMobility,
    BossFast
};

enum class AimType {
    DirectSlow,
    DirectLOS,
    Ricochet1,
    Ricochet2
};

enum class TacticalStrategy {
    Direct,
    FlankAttack,
    AggressiveRush,
    KeepDistance,
    RicochetSnipe,
    MineTrap,
    EvasiveKite,
    DetonateMine
};

enum SfxFlag : unsigned int {
    kSfxNone = 0u,
    kSfxShoot = 1u << 0,
    kSfxBounce = 1u << 1,
    kSfxExplosion = 1u << 2,
    kSfxPlaceMine = 1u << 3,
    kSfxClear = 1u << 4
};

// データ駆動の敵戦車スペック定義（全9種を kEnemySpecs 配列で管理）。
struct TankSpec {
    const char* name;
    Color bodyColor;
    float moveSpeed;
    float bulletSpeed;
    int maxBounces;
    int maxActiveBullets;
    int maxActiveMines;
    float fireCooldown;
    MoveType moveType;
    AimType aimType;
    bool canDodgeBullets;
    bool isStealth;
};

inline constexpr std::array<TankSpec, 9> kEnemySpecs = {{
    // 1. Brown: Fixed turret, slow shell, 1 bounce, 1 active bullet.
    {"Brown", BROWN, 0.0f, 210.0f, 1, 1, 0, 2.4f, MoveType::Stationary, AimType::DirectSlow, false, false},
    // 2. Gray: Wall patrol, normal shell, 1 bounce, LOS direct shot.
    {"Gray", GRAY, 85.0f, 300.0f, 1, 2, 0, 1.5f, MoveType::WallPatrol, AimType::DirectLOS, false, false},
    // 3. SkyBlue: Keep distance & strafe, normal shell, 1-bounce ricochet prediction AI.
    {"SkyBlue", SKYBLUE, 105.0f, 300.0f, 1, 2, 0, 1.4f, MoveType::KeepDistance, AimType::Ricochet1, false, false},
    // 4. Yellow: Fast random movement, normal shell + mine laying (max 2 active mines).
    {"Yellow", Color{245, 212, 48, 255}, 155.0f, 300.0f, 1, 2, 2, 1.6f, MoveType::FastRandom, AimType::DirectLOS, false, false},
    // 5. Red: Slow chase, normal shell barrage (max 8 active bullets).
    {"Red", RED, 65.0f, 300.0f, 1, 8, 0, 0.24f, MoveType::SlowChase, AimType::DirectLOS, false, false},
    // 6. Green: Fixed turret, 2.2x high-speed shell, 2 bounces, 2-bounce ricochet prediction AI (no laser).
    {"Green", DARKGREEN, 0.0f, 660.0f, 2, 2, 0, 2.1f, MoveType::Stationary, AimType::Ricochet2, false, false},
    // 7. Purple: Relentless chase, faster shell, bullet-dodging AI.
    {"Purple", PURPLE, 135.0f, 375.0f, 1, 3, 0, 1.1f, MoveType::RelentlessChase, AimType::DirectLOS, true, false},
    // 8. White: High mobility, 1-bounce ricochet prediction AI, fully stealth (leaves treads & smoke).
    {"White", RAYWHITE, 175.0f, 330.0f, 1, 3, 0, 1.25f, MoveType::HighMobility, AimType::Ricochet1, false, true},
    // 9. Black: Boss with fast movement, dodge, 2.2x shell, 2-bounce prediction, and mine laying (max 2).
    {"Black", Color{32, 34, 40, 255}, 180.0f, 660.0f, 2, 4, 2, 1.0f, MoveType::BossFast, AimType::Ricochet2, true, false}
}};

inline constexpr int kEnemySpecCount = static_cast<int>(kEnemySpecs.size());

// マップ上の障害物タイル（壁・壊せる壁・穴）と当たり判定・描画処理。
struct Obstacle {
    Rectangle rect;
    TileType type = TileType::Solid;
    bool destroyed = false;

    bool BlocksTank() const {
        return !destroyed;
    }

    bool BlocksBullet() const {
        return !destroyed && type != TileType::Pit;
    }

    void Draw() const {
        if (destroyed) {
            return;
        }

        const int x = static_cast<int>(rect.x);
        const int y = static_cast<int>(rect.y);
        const int w = static_cast<int>(rect.width);
        const int h = static_cast<int>(rect.height);

        if (type == TileType::Solid) {
            DrawRectangleRec(rect, Color{96, 92, 86, 255});
            DrawLine(x + 2, y + 2, x + w - 3, y + 2, Color{128, 122, 114, 255});
            DrawLine(x + 2, y + 2, x + 2, y + h - 3, Color{128, 122, 114, 255});
            DrawRectangleLinesEx(rect, 2.0f, Color{58, 54, 50, 255});
        } else if (type == TileType::Destructible) {
            DrawRectangleRec(rect, Color{172, 108, 66, 255});
            const Color mortar = Color{112, 66, 38, 255};
            DrawLine(x + 2, y + h / 2, x + w - 2, y + h / 2, mortar);
            DrawLine(x + w / 2, y + 2, x + w / 2, y + h / 2, mortar);
            DrawLine(x + w / 4, y + h / 2, x + w / 4, y + h - 2, mortar);
            DrawLine(x + (w * 3) / 4, y + h / 2, x + (w * 3) / 4, y + h - 2, mortar);
            DrawRectangleLinesEx(rect, 2.0f, Color{96, 54, 30, 255});
        } else {
            // Sunken pit: recessed floor lip, inner cliff shadows, and deep dark void.
            const Rectangle outerLip = Rectangle{rect.x, rect.y, rect.width, rect.height};
            DrawRectangleRec(outerLip, Color{174, 158, 132, 255});

            const Rectangle cliffTop = Rectangle{rect.x + 2.0f, rect.y + 2.0f, rect.width - 4.0f, 8.0f};
            DrawRectangleRec(cliffTop, Color{68, 58, 48, 255});

            const Rectangle cliffLeft = Rectangle{rect.x + 2.0f, rect.y + 2.0f, 4.0f, rect.height - 4.0f};
            DrawRectangleRec(cliffLeft, Color{54, 46, 38, 255});

            const Rectangle abyss = Rectangle{rect.x + 6.0f, rect.y + 10.0f, rect.width - 10.0f, rect.height - 13.0f};
            DrawRectangleRec(abyss, Color{16, 24, 38, 255});

            const Rectangle innerVoid = Rectangle{rect.x + 10.0f, rect.y + 15.0f, rect.width - 18.0f, rect.height - 21.0f};
            DrawRectangleRec(innerVoid, Color{8, 12, 20, 255});

            // Subtle inset rim lines for crisp depth perception.
            DrawLine(x + 2, y + 2, x + w - 3, y + 2, Color{38, 32, 26, 255});
            DrawLine(x + 2, y + 2, x + 2, y + h - 3, Color{38, 32, 26, 255});
            DrawLine(x + 2, y + h - 3, x + w - 3, y + h - 3, Color{206, 192, 168, 255});
            DrawLine(x + w - 3, y + 2, x + w - 3, y + h - 3, Color{192, 178, 154, 255});
            DrawRectangleLinesEx(Rectangle{rect.x + 6.0f, rect.y + 10.0f, rect.width - 10.0f, rect.height - 13.0f},
                                 1.0f, Color{34, 44, 62, 255});
        }
    }
};

// 移動時に残るキャタピラ痕（時間経過でフェードアウト）。
struct TreadMark {
    Vector2 pos = Vector2{0.0f, 0.0f};
    float angle = 0.0f;
    float age = 0.0f;
    float lifetime = kTreadMarkLifetime;

    bool IsFinished() const {
        return age >= lifetime;
    }

    void Draw() const {
        const float fade = 1.0f - ClampFloat(age / lifetime, 0.0f, 1.0f);
        const unsigned char alpha = static_cast<unsigned char>(95.0f * fade);
        const Color color = Color{72, 66, 56, alpha};

        const float deg = angle * kRad2Deg;
        const Vector2 forward = AngleToDir(angle);
        const Vector2 right = Vector2{-forward.y, forward.x};
        const float treadOffset = 10.5f;
        const float markLen = 6.0f;
        const float markThick = 4.5f;
        const Vector2 origin = Vector2{markLen * 0.5f, markThick * 0.5f};

        const Rectangle leftMark = Rectangle{
            pos.x - right.x * treadOffset,
            pos.y - right.y * treadOffset,
            markLen,
            markThick
        };
        const Rectangle rightMark = Rectangle{
            pos.x + right.x * treadOffset,
            pos.y + right.y * treadOffset,
            markLen,
            markThick
        };
        DrawRectanglePro(leftMark, origin, deg, color);
        DrawRectanglePro(rightMark, origin, deg, color);
    }
};

// 発射煙・撃破煙・弾相殺時の火花に使う共通パーティクル。
struct SmokeParticle {
    Vector2 pos = Vector2{0.0f, 0.0f};
    Vector2 vel = Vector2{0.0f, 0.0f};
    float radius = 4.0f;
    float growRate = 12.0f;
    float age = 0.0f;
    float lifetime = 0.7f;
    Color baseColor = Color{240, 240, 240, 255};

    bool IsFinished() const {
        return age >= lifetime;
    }

    void Draw() const {
        const float t = ClampFloat(age / lifetime, 0.0f, 1.0f);
        const float fade = 1.0f - t;
        const unsigned char alpha = static_cast<unsigned char>(static_cast<float>(baseColor.a) * fade);
        DrawCircleV(pos, radius + growRate * age, Color{baseColor.r, baseColor.g, baseColor.b, alpha});
    }
};

// 砲弾データ（反射回数・自爆防止タイマー・高速弾用描画を含む）。
struct Bullet {
    Vector2 pos = Vector2{0.0f, 0.0f};
    Vector2 vel = Vector2{0.0f, 0.0f};
    float radius = kBulletRadius;
    int ownerId = -1;
    int bouncesRemaining = 1;
    float safeTime = kBulletSafeTime;
    bool highSpeed = false;
    bool active = true;

    void Draw() const {
        Color coreColor;
        Color rimColor;
        if (highSpeed) {
            coreColor = (bouncesRemaining > 0) ? Color{190, 250, 255, 255} : Color{255, 130, 90, 255};
            rimColor = (bouncesRemaining > 0) ? Color{20, 120, 145, 255} : MAROON;
        } else {
            coreColor = (bouncesRemaining > 0) ? GOLD : ORANGE;
            rimColor = (bouncesRemaining > 0) ? DARKBROWN : MAROON;
        }
        DrawCircleV(pos, radius + 1.0f, rimColor);
        DrawCircleV(pos, radius - 0.5f, coreColor);
    }
};

// 設置型ボム / 地雷（時限起爆・射撃起爆・接近起爆に対応）。
struct Bomb {
    Vector2 pos = Vector2{0.0f, 0.0f};
    int ownerId = -1;
    float radius = kBombRadius;
    float blastRadius = kBombBlastRadius;
    float fuseTimer = kBombFuseTime;
    float armTimer = kBombArmTime;
    bool ownerCleared = false;
    bool active = true;

    void Draw() const {
        if (!active) {
            return;
        }

        const int cx = static_cast<int>(pos.x);
        const int cy = static_cast<int>(pos.y);

        if (fuseTimer < 1.5f) {
            const float pulse = 0.5f + 0.5f * std::sin(fuseTimer * 18.0f);
            const unsigned char alpha = static_cast<unsigned char>(60.0f + pulse * 100.0f);
            DrawCircleLines(cx, cy, blastRadius, Color{220, 50, 40, alpha});
        }

        DrawCircleV(pos, radius, Color{48, 50, 54, 255});
        DrawCircleLines(cx, cy, radius, Color{24, 26, 28, 255});
        DrawCircleV(pos, radius * 0.65f, Color{78, 82, 88, 255});

        const float elapsed = kBombFuseTime - fuseTimer;
        const float blinkFreq = 2.0f + elapsed * 2.5f;
        const bool ledOn = std::sin(elapsed * blinkFreq * 2.0f * kPi) >= 0.0f;
        const Color ledColor = ledOn ? Color{255, 70, 55, 255} : Color{110, 28, 24, 255};
        DrawCircleV(pos, 4.0f, ledColor);
    }
};

// 爆発エフェクト（爆風半径の拡大アニメーション）。
struct Explosion {
    Vector2 pos = Vector2{0.0f, 0.0f};
    float maxRadius = kBombBlastRadius;
    float timer = 0.0f;
    float duration = kExplosionDuration;

    bool IsFinished() const {
        return timer >= duration;
    }

    void Draw() const {
        const float t = ClampFloat(timer / duration, 0.0f, 1.0f);
        const float alphaFactor = 1.0f - t;
        const float outerRadius = maxRadius * (0.25f + 0.75f * t);
        const float midRadius = outerRadius * 0.68f;
        const float coreRadius = outerRadius * 0.35f;

        const unsigned char outerA = static_cast<unsigned char>(210.0f * alphaFactor);
        const unsigned char midA = static_cast<unsigned char>(235.0f * alphaFactor);
        const unsigned char coreA = static_cast<unsigned char>(255.0f * alphaFactor);

        DrawCircleV(pos, outerRadius, Color{235, 92, 32, outerA});
        DrawCircleV(pos, midRadius, Color{255, 196, 54, midA});
        DrawCircleV(pos, coreRadius, Color{255, 248, 210, coreA});
        DrawCircleLines(static_cast<int>(pos.x), static_cast<int>(pos.y),
                        outerRadius, Color{255, 230, 140, outerA});
    }
};

// 戦車エンティティ（プレイヤー・CPU敵・外部AI共通）。
struct Tank {
    int id = 0;
    int specIndex = -1;
    // ステージ初期配置の敵スロット番号（リトライ時の撃破済み管理用、デバッグ生成は -1）
    int stageEnemySlot = -1;
    ControlType control = ControlType::Player;
    Vector2 pos = Vector2{0.0f, 0.0f};
    Vector2 prevPos = Vector2{0.0f, 0.0f};
    float bodyAngle = 0.0f;
    float turretAngle = 0.0f;
    float radius = kTankRadius;
    float bodyLength = kTankBodyLength;
    float bodyWidth = kTankBodyWidth;

    float moveSpeed = 0.0f;
    float turnSpeed = 0.0f;
    float bulletSpeed = kBaseBulletSpeed;
    int maxBounces = 1;
    int maxBullets = kMaxBulletsPerTank;
    int maxBombs = kMaxBombsPerTank;
    float fireInterval = kPlayerFireCooldown;
    float fireCooldown = 0.0f;
    MoveType moveType = MoveType::Stationary;
    AimType aimType = AimType::DirectLOS;
    bool canDodgeBullets = false;
    bool isStealth = false;
    bool isRlBoss = false;
    int rlActionStep = 0;
    int rlCachedActions[4] = {0, 31, 0, 0};
    bool alive = true;

    Color bodyColor = BLUE;
    Color turretColor = DARKBLUE;
    Color treadColor = DARKGRAY;

    // Runtime AI & effect state.
    float mineCooldown = 2.0f;
    float aiMoveTimer = 0.0f;
    float aiAimTimer = 0.0f;
    float aiDesiredMoveAngle = 0.0f;
    float aiDesiredAimAngle = 0.0f;
    bool aiHasShot = false;
    int aiStrafeSign = 1;
    float treadDistAccum = 0.0f;

    // External API / LLM real-time control state.
    std::string displayName;
    float extActionTimer = 0.0f;
    bool extUseMoveAngle = false;
    float extMoveAngle = 0.0f;
    bool extUseMoveTarget = false;
    float extMoveX = 0.0f;
    float extMoveY = 0.0f;
    float extThrottle = 0.0f;
    float extTurn = 0.0f;
    bool extUseAimTarget = false;
    float extAimX = 0.0f;
    float extAimY = 0.0f;
    float extTurretAngle = 0.0f;
    bool extFirePending = false;
    bool extMinePending = false;
    TacticalStrategy extStrategy = TacticalStrategy::Direct;
    int extTargetId = -1;
    bool extDodgeBullets = true;
    std::string extComment;

    void DrawWreck() const {
        // Scorch mark + small crisp X mark on the ground.
        DrawCircleV(pos, radius * 0.85f, Color{48, 44, 40, 145});
        const float half = 7.0f;
        const Color xColor = Color{185, 58, 48, 225};
        DrawLineEx(Vector2{pos.x - half, pos.y - half}, Vector2{pos.x + half, pos.y + half}, 3.0f, xColor);
        DrawLineEx(Vector2{pos.x + half, pos.y - half}, Vector2{pos.x - half, pos.y + half}, 3.0f, xColor);
    }

    void Draw() const {
        if (!alive) {
            DrawWreck();
            return;
        }
        // Stealth tanks (White) are completely invisible while alive.
        if (isStealth) {
            return;
        }

        const float bodyDeg = bodyAngle * kRad2Deg;
        const float turretDeg = turretAngle * kRad2Deg;
        const Vector2 forward = AngleToDir(bodyAngle);
        const Vector2 right = Vector2{-forward.y, forward.x};

        const float treadWidth = 6.0f;
        const float treadOffset = (bodyWidth * 0.5f) - (treadWidth * 0.5f) + 2.0f;
        const Rectangle leftTread = Rectangle{
            pos.x - right.x * treadOffset,
            pos.y - right.y * treadOffset,
            bodyLength + 4.0f,
            treadWidth
        };
        const Rectangle rightTread = Rectangle{
            pos.x + right.x * treadOffset,
            pos.y + right.y * treadOffset,
            bodyLength + 4.0f,
            treadWidth
        };
        const Vector2 treadOrigin = Vector2{(bodyLength + 4.0f) * 0.5f, treadWidth * 0.5f};
        DrawRectanglePro(leftTread, treadOrigin, bodyDeg, treadColor);
        DrawRectanglePro(rightTread, treadOrigin, bodyDeg, treadColor);

        const float hullOffset = bodyLength * 0.5f;
        const Rectangle hull = Rectangle{pos.x, pos.y, bodyLength, bodyWidth};
        const Vector2 hullOrigin = Vector2{hullOffset, bodyWidth * 0.5f};
        if (isRlBoss) {
            const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(GetTime()) * 6.5f);
            DrawCircleLines(static_cast<int>(pos.x), static_cast<int>(pos.y),
                            radius + 5.0f + pulse * 3.0f,
                            Color{95, 235, 255, static_cast<unsigned char>(90.0f + 95.0f * pulse)});
            DrawRectanglePro(hull, hullOrigin, bodyDeg, Color{28, 16, 26, 255});
            const Rectangle goldTrim = Rectangle{pos.x, pos.y, bodyLength - 3.0f, bodyWidth - 3.0f};
            const Vector2 trimOrigin = Vector2{(bodyLength - 3.0f) * 0.5f, (bodyWidth - 3.0f) * 0.5f};
            DrawRectanglePro(goldTrim, trimOrigin, bodyDeg, Color{212, 164, 52, 255});
            const Rectangle innerHull = Rectangle{pos.x, pos.y, bodyLength - 7.0f, bodyWidth - 7.0f};
            const Vector2 innerOrigin = Vector2{(bodyLength - 7.0f) * 0.5f, (bodyWidth - 7.0f) * 0.5f};
            DrawRectanglePro(innerHull, innerOrigin, bodyDeg, Color{42, 18, 34, 255});
        } else {
            DrawRectanglePro(hull, hullOrigin, bodyDeg, bodyColor);
        }

        const float stripeOffset = bodyLength * 0.34f;
        const Rectangle frontStripe = Rectangle{
            pos.x + forward.x * stripeOffset,
            pos.y + forward.y * stripeOffset,
            4.5f,
            bodyWidth * 0.65f
        };
        const Vector2 stripeOrigin = Vector2{2.25f, (bodyWidth * 0.65f) * 0.5f};
        DrawRectanglePro(frontStripe, stripeOrigin, bodyDeg, Color{240, 240, 235, 220});

        const float barrelLength = 23.0f;
        const float barrelWidth = 6.0f;
        const Rectangle barrel = Rectangle{pos.x, pos.y, barrelLength, barrelWidth};
        const Vector2 barrelOrigin = Vector2{0.0f, barrelWidth * 0.5f};
        DrawRectanglePro(barrel, barrelOrigin, turretDeg, treadColor);

        const float turretRadius = 9.5f;
        DrawCircleV(pos, turretRadius, turretColor);
        const Color rimColor = isRlBoss
            ? Color{238, 198, 72, 255}
            : ((specIndex == 8) ? Color{120, 128, 146, 230} : Color{20, 20, 20, 200});
        DrawCircleLines(static_cast<int>(pos.x), static_cast<int>(pos.y), turretRadius, rimColor);
        if (isRlBoss) {
            const float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(GetTime()) * 8.0f);
            DrawCircleV(pos, 3.8f + pulse * 1.2f, Color{90, 245, 255, 240});
            DrawCircleV(pos, 2.0f, RAYWHITE);
        }

        if (!displayName.empty()) {
            const int fontSize = 12;
            const int textW = MeasureText(displayName.c_str(), fontSize);
            const int tx = static_cast<int>(pos.x) - textW / 2;
            const int ty = static_cast<int>(pos.y - radius) - 18;
            DrawRectangle(tx - 4, ty - 2, textW + 8, fontSize + 4, Color{20, 20, 22, 185});
            DrawText(displayName.c_str(), tx, ty, fontSize, RAYWHITE);
        }

        if (!extComment.empty()) {
            const int cFont = 11;
            const int cW = MeasureText(extComment.c_str(), cFont);
            const int cx = static_cast<int>(pos.x) - cW / 2;
            const int cy = static_cast<int>(pos.y - radius) - 36;
            DrawRectangle(cx - 4, cy - 2, cW + 8, cFont + 4, Color{24, 34, 48, 205});
            DrawText(extComment.c_str(), cx, cy, cFont, Color{255, 232, 130, 255});
        }
    }
};
