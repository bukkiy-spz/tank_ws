// ai.cpp: CPU敵戦車（全9種）および外部LLM向けの階層型戦術AI。レイキャスト跳弾予測・弾避け・地雷回避/狙撃を実装。
#include "game.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace {

bool RayIntersectAABB(Vector2 origin, Vector2 dir, const Rectangle& rect,
                      float maxDist, float& outDist, Vector2& outNormal) {
    float tMin = 0.0f;
    float tMax = maxDist;
    Vector2 hitNormal = Vector2{0.0f, 0.0f};

    // X slab
    if (std::fabs(dir.x) < 1e-6f) {
        if (origin.x < rect.x || origin.x > rect.x + rect.width) {
            return false;
        }
    } else {
        const float invX = 1.0f / dir.x;
        float t1 = (rect.x - origin.x) * invX;
        float t2 = (rect.x + rect.width - origin.x) * invX;
        float nSign = -1.0f;
        if (t1 > t2) {
            std::swap(t1, t2);
            nSign = 1.0f;
        }
        if (t1 > tMin) {
            tMin = t1;
            hitNormal = Vector2{nSign, 0.0f};
        }
        tMax = std::min(tMax, t2);
        if (tMin > tMax) {
            return false;
        }
    }

    // Y slab
    if (std::fabs(dir.y) < 1e-6f) {
        if (origin.y < rect.y || origin.y > rect.y + rect.height) {
            return false;
        }
    } else {
        const float invY = 1.0f / dir.y;
        float t1 = (rect.y - origin.y) * invY;
        float t2 = (rect.y + rect.height - origin.y) * invY;
        float nSign = -1.0f;
        if (t1 > t2) {
            std::swap(t1, t2);
            nSign = 1.0f;
        }
        if (t1 > tMin) {
            tMin = t1;
            hitNormal = Vector2{0.0f, nSign};
        }
        tMax = std::min(tMax, t2);
        if (tMin > tMax) {
            return false;
        }
    }

    if (tMin <= 0.001f || tMin > maxDist) {
        return false;
    }
    outDist = tMin;
    outNormal = hitNormal;
    return true;
}

bool RayIntersectCircle(Vector2 origin, Vector2 dir, Vector2 center, float radius,
                        float maxDist, float& outDist) {
    const float ocX = origin.x - center.x;
    const float ocY = origin.y - center.y;
    const float b = ocX * dir.x + ocY * dir.y;
    const float c = ocX * ocX + ocY * ocY - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f) {
        return false;
    }
    const float sqrtDisc = std::sqrt(disc);
    float t = -b - sqrtDisc;
    if (t < 0.001f) {
        t = -b + sqrtDisc;
    }
    if (t < 0.001f || t > maxDist) {
        return false;
    }
    outDist = t;
    return true;
}

} // namespace

float TankGame::RandFloat(float lo, float hi) {
    std::uniform_real_distribution<float> dist(lo, hi);
    return dist(rng_);
}

// 直線（射撃）が壁に遮られずターゲットまで通るかを判定。
bool TankGame::HasDirectLineOfSight(Vector2 from, Vector2 to, float bulletRadius) const {
    const float dx = to.x - from.x;
    const float dy = to.y - from.y;
    const float dist = std::hypot(dx, dy);
    if (dist < 1.0f) {
        return true;
    }
    const Vector2 dir = Vector2{dx / dist, dy / dist};

    for (const Obstacle& obs : obstacles_) {
        if (!obs.BlocksBullet()) {
            continue;
        }
        const Rectangle expanded = Rectangle{
            obs.rect.x - bulletRadius,
            obs.rect.y - bulletRadius,
            obs.rect.width + bulletRadius * 2.0f,
            obs.rect.height + bulletRadius * 2.0f
        };
        float hitDist = 0.0f;
        Vector2 hitNormal = Vector2{0.0f, 0.0f};
        if (RayIntersectAABB(from, dir, expanded, dist - 1.0f, hitDist, hitNormal)) {
            return false;
        }
    }
    return true;
}

// Returns:  1 = hits targetId, -1 = hits shooter (after bounce) or another tank, 0 = miss.
// 仮想レイキャストで壁反射（1〜2回）をシミュレートし、命中可否（敵/自分/外れ）を返す。
int TankGame::SimulateShotRay(Vector2 origin, float angle, int maxBounces,
                              int shooterId, int targetId, float bulletRadius) const {
    Vector2 pos = origin;
    Vector2 dir = AngleToDir(angle);
    constexpr float kMaxSegmentDist = 1100.0f;

    for (int seg = 0; seg <= maxBounces; ++seg) {
        float bestWallDist = kMaxSegmentDist;
        Vector2 bestNormal = Vector2{0.0f, 0.0f};
        bool hitWall = false;

        for (const Obstacle& obs : obstacles_) {
            if (!obs.BlocksBullet()) {
                continue;
            }
            const Rectangle expanded = Rectangle{
                obs.rect.x - bulletRadius,
                obs.rect.y - bulletRadius,
                obs.rect.width + bulletRadius * 2.0f,
                obs.rect.height + bulletRadius * 2.0f
            };
            float d = 0.0f;
            Vector2 n = Vector2{0.0f, 0.0f};
            if (RayIntersectAABB(pos, dir, expanded, bestWallDist, d, n)) {
                bestWallDist = d;
                bestNormal = n;
                hitWall = true;
            }
        }

        float bestTankDist = bestWallDist;
        int hitTankId = -1;
        for (const Tank& tank : tanks_) {
            if (!tank.alive) {
                continue;
            }
            // Shooter is safe only on segment 0 (before first bounce).
            if (seg == 0 && tank.id == shooterId) {
                continue;
            }
            float d = 0.0f;
            if (RayIntersectCircle(pos, dir, tank.pos, tank.radius + bulletRadius, bestTankDist, d)) {
                bestTankDist = d;
                hitTankId = tank.id;
            }
        }

        if (hitTankId != -1) {
            return (hitTankId == targetId) ? 1 : -1;
        }

        if (!hitWall || seg == maxBounces) {
            return 0;
        }

        // Advance slightly off the wall surface and reflect across normal.
        pos.x += dir.x * bestWallDist + bestNormal.x * 0.6f;
        pos.y += dir.y * bestWallDist + bestNormal.y * 0.6f;
        const float dot = dir.x * bestNormal.x + dir.y * bestNormal.y;
        dir.x -= 2.0f * dot * bestNormal.x;
        dir.y -= 2.0f * dot * bestNormal.y;
        const float len = std::hypot(dir.x, dir.y);
        if (len > 1e-5f) {
            dir.x /= len;
            dir.y /= len;
        }
    }

    return 0;
}

// 1〜2回跳弾で敵に命中する安全な射角を全方位探索。
bool TankGame::FindRicochetAimAngle(const Tank& tank, const Tank& target, int maxBounces, float& outAngle) const {
    const float directAngle = std::atan2(target.pos.y - tank.pos.y, target.pos.x - tank.pos.x);
    const Vector2 directDir = AngleToDir(directAngle);
    const Vector2 directOrigin = Vector2{
        tank.pos.x + directDir.x * (tank.radius + kBulletRadius + 2.0f),
        tank.pos.y + directDir.y * (tank.radius + kBulletRadius + 2.0f)
    };

    // Prefer clean direct shot when unobstructed.
    if (!OverlapsBulletBlockingObstacle(directOrigin, kBulletRadius) &&
        SimulateShotRay(directOrigin, directAngle, 0, tank.id, target.id, kBulletRadius) == 1) {
        outAngle = directAngle;
        return true;
    }

    // Coarse full-circle virtual raycast search (never drawn on screen).
    const int samples = (maxBounces >= 2) ? 120 : 72;
    const float stepAngle = (2.0f * kPi) / static_cast<float>(samples);
    const float refineRange = (maxBounces >= 2) ? 2.5f : 4.0f;
    const float refineStep = (maxBounces >= 2) ? 0.5f : 1.0f;

    float bestAngle = 0.0f;
    float bestScore = std::numeric_limits<float>::infinity();
    bool found = false;

    for (int i = 0; i < samples; ++i) {
        const float ang = -kPi + static_cast<float>(i) * stepAngle;
        const Vector2 dir = AngleToDir(ang);
        const Vector2 origin = Vector2{
            tank.pos.x + dir.x * (tank.radius + kBulletRadius + 2.0f),
            tank.pos.y + dir.y * (tank.radius + kBulletRadius + 2.0f)
        };
        if (OverlapsBulletBlockingObstacle(origin, kBulletRadius)) {
            continue;
        }
        if (SimulateShotRay(origin, ang, maxBounces, tank.id, target.id, kBulletRadius) == 1) {
            // Refine locally to center inside the hit window.
            float sumSin = 0.0f;
            float sumCos = 0.0f;
            int hitCount = 0;
            for (float offsetDeg = -refineRange; offsetDeg <= refineRange + 0.01f; offsetDeg += refineStep) {
                const float subAng = NormalizeAngle(ang + offsetDeg * (kPi / 180.0f));
                const Vector2 sDir = AngleToDir(subAng);
                const Vector2 sOrig = Vector2{
                    tank.pos.x + sDir.x * (tank.radius + kBulletRadius + 2.0f),
                    tank.pos.y + sDir.y * (tank.radius + kBulletRadius + 2.0f)
                };
                if (!OverlapsBulletBlockingObstacle(sOrig, kBulletRadius) &&
                    SimulateShotRay(sOrig, subAng, maxBounces, tank.id, target.id, kBulletRadius) == 1) {
                    sumSin += std::sin(subAng);
                    sumCos += std::cos(subAng);
                    ++hitCount;
                }
            }
            const float centerAng = (hitCount > 0) ? std::atan2(sumSin, sumCos) : ang;
            const float turnPenalty = std::fabs(NormalizeAngle(centerAng - tank.turretAngle));
            // Prefer wider, more reliable windows close to current turret angle.
            const float score = turnPenalty - static_cast<float>(hitCount) * 0.08f;
            if (score < bestScore) {
                bestScore = score;
                bestAngle = centerAng;
                found = true;
            }
        }
    }

    if (found) {
        outAngle = bestAngle;
    }
    return found;
}

// 飛来する弾（反射予測含む）の進行方向に対して垂直な緊急回避方向を計算。
bool TankGame::ComputeBulletDodgeDir(const Tank& tank, Vector2& outDir) const {
    float bestTtc = 0.80f;
    bool dangerFound = false;
    Vector2 dodgeChoice = Vector2{0.0f, 0.0f};

    auto evalSegment = [&](Vector2 segPos, Vector2 segDir, float speed, float bulletRadius,
                           float baseTime, float maxTtc) {
        const float toTankX = tank.pos.x - segPos.x;
        const float toTankY = tank.pos.y - segPos.y;
        const float proj = toTankX * segDir.x + toTankY * segDir.y;
        if (proj <= 0.0f) {
            return;
        }
        const float ttc = baseTime + (proj / speed);
        if (ttc >= bestTtc || ttc > maxTtc) {
            return;
        }

        const Vector2 closest = Vector2{segPos.x + segDir.x * proj, segPos.y + segDir.y * proj};
        const float missDist = std::hypot(tank.pos.x - closest.x, tank.pos.y - closest.y);
        if (missDist > tank.radius + bulletRadius + 20.0f) {
            return;
        }
        if (!HasDirectLineOfSight(segPos, closest, bulletRadius)) {
            return;
        }

        const Vector2 left = Vector2{-segDir.y, segDir.x};
        const Vector2 right = Vector2{segDir.y, -segDir.x};
        const float probeDist = 32.0f;
        const Vector2 leftPos = Vector2{tank.pos.x + left.x * probeDist, tank.pos.y + left.y * probeDist};
        const Vector2 rightPos = Vector2{tank.pos.x + right.x * probeDist, tank.pos.y + right.y * probeDist};

        const bool leftSafe = !OverlapsTankBlockingObstacle(leftPos, tank.radius) &&
                              !IsNearActiveMine(leftPos, kBombRadius + tank.radius + 8.0f, -1);
        const bool rightSafe = !OverlapsTankBlockingObstacle(rightPos, tank.radius) &&
                               !IsNearActiveMine(rightPos, kBombRadius + tank.radius + 8.0f, -1);
        if (!leftSafe && !rightSafe) {
            return;
        }

        if (leftSafe && !rightSafe) {
            dodgeChoice = left;
        } else if (!leftSafe && rightSafe) {
            dodgeChoice = right;
        } else {
            const float cross = toTankX * left.x + toTankY * left.y;
            dodgeChoice = (cross >= 0.0f) ? left : right;
        }

        bestTtc = ttc;
        dangerFound = true;
    };

    for (const Bullet& bullet : bullets_) {
        if (!bullet.active) {
            continue;
        }
        const float speed = std::hypot(bullet.vel.x, bullet.vel.y);
        if (speed < 1.0f) {
            continue;
        }
        const Vector2 bDir = Vector2{bullet.vel.x / speed, bullet.vel.y / speed};

        // Direct segment (ignore own bullet only during brief muzzle safeTime).
        if (!(bullet.ownerId == tank.id && bullet.safeTime > 0.0f)) {
            evalSegment(bullet.pos, bDir, speed, bullet.radius, 0.0f, 0.70f);
        }

        // Predict 1-bounce ricochet threat for bullets with bounce remaining (catches self-ricochets too!).
        if (bullet.bouncesRemaining > 0) {
            float bestWallDist = speed * 0.70f;
            Vector2 hitNormal = Vector2{0.0f, 0.0f};
            bool hitWall = false;
            for (const Obstacle& obs : obstacles_) {
                if (!obs.BlocksBullet()) {
                    continue;
                }
                const Rectangle expanded = Rectangle{
                    obs.rect.x - bullet.radius,
                    obs.rect.y - bullet.radius,
                    obs.rect.width + bullet.radius * 2.0f,
                    obs.rect.height + bullet.radius * 2.0f
                };
                float d = 0.0f;
                Vector2 n = Vector2{0.0f, 0.0f};
                if (RayIntersectAABB(bullet.pos, bDir, expanded, bestWallDist, d, n)) {
                    bestWallDist = d;
                    hitNormal = n;
                    hitWall = true;
                }
            }
            if (hitWall) {
                const float ttc1 = bestWallDist / speed;
                const Vector2 bouncePos = Vector2{
                    bullet.pos.x + bDir.x * bestWallDist + hitNormal.x * 0.6f,
                    bullet.pos.y + bDir.y * bestWallDist + hitNormal.y * 0.6f
                };
                const float dot = bDir.x * hitNormal.x + bDir.y * hitNormal.y;
                Vector2 rDir = Vector2{bDir.x - 2.0f * dot * hitNormal.x, bDir.y - 2.0f * dot * hitNormal.y};
                const float rLen = std::hypot(rDir.x, rDir.y);
                if (rLen > 1e-5f) {
                    rDir.x /= rLen;
                    rDir.y /= rLen;
                    evalSegment(bouncePos, rDir, speed, bullet.radius, ttc1, 0.80f);
                }
            }
        }
    }

    if (dangerFound) {
        outDir = dodgeChoice;
    }
    return dangerFound;
}

// 爆発間近または危険範囲内の地雷から離れる回避ベクトルを計算。
bool TankGame::ComputeMineEscapeDir(const Tank& tank, Vector2& outDir) const {
    float bestDist = std::numeric_limits<float>::infinity();
    Vector2 escapeVec = Vector2{0.0f, 0.0f};
    bool mustEscape = false;

    for (const Bomb& bomb : bombs_) {
        if (!bomb.active) {
            continue;
        }
        const bool isOwnUncleared = (bomb.ownerId == tank.id && !bomb.ownerCleared);
        const float dx = tank.pos.x - bomb.pos.x;
        const float dy = tank.pos.y - bomb.pos.y;
        const float dist = std::hypot(dx, dy);
        const float dangerRadius = bomb.blastRadius + tank.radius + 16.0f;

        if (dist >= dangerRadius) {
            continue;
        }
        // Escape ticking mines (<2.3s) or any armed mine we are dangerously close to.
        const bool imminent = (bomb.fuseTimer < 2.3f) || (!isOwnUncleared && dist < bomb.blastRadius * 0.9f);
        if (!imminent) {
            continue;
        }
        if (dist < bestDist) {
            bestDist = dist;
            escapeVec = (dist > 0.5f) ? Vector2{dx / dist, dy / dist} : Vector2{1.0f, 0.0f};
            mustEscape = true;
        }
    }

    if (mustEscape) {
        outDir = ComputeSteeredDirection(tank, escapeVec);
    }
    return mustEscape;
}

// 敵が爆風内にいて自分は安全な地雷があれば、その狙撃起爆角度を返す。
bool TankGame::FindDetonatableMineAngle(const Tank& tank, Vector2 targetPos, float& outAngle) const {
    float bestDist = std::numeric_limits<float>::infinity();
    bool found = false;

    for (const Bomb& bomb : bombs_) {
        if (!bomb.active) {
            continue;
        }
        if (bomb.ownerId == tank.id && bomb.armTimer > 0.0f) {
            continue;
        }
        const float targetDist = std::hypot(targetPos.x - bomb.pos.x, targetPos.y - bomb.pos.y);
        if (targetDist > bomb.blastRadius + kTankRadius) {
            continue;
        }
        const float selfDist = std::hypot(tank.pos.x - bomb.pos.x, tank.pos.y - bomb.pos.y);
        if (selfDist <= bomb.blastRadius + tank.radius + 12.0f) {
            continue;
        }
        if (!HasDirectLineOfSight(tank.pos, bomb.pos, kBulletRadius)) {
            continue;
        }
        if (selfDist < bestDist) {
            bestDist = selfDist;
            outAngle = std::atan2(bomb.pos.y - tank.pos.y, bomb.pos.x - tank.pos.x);
            found = true;
        }
    }
    return found;
}

bool TankGame::WouldHitDangerousMine(Vector2 origin, float angle, const Tank& shooter) const {
    const Vector2 dir = AngleToDir(angle);
    for (const Bomb& bomb : bombs_) {
        if (!bomb.active) {
            continue;
        }
        if (bomb.ownerId == shooter.id && bomb.armTimer > 0.0f) {
            continue;
        }
        const float selfDist = std::hypot(shooter.pos.x - bomb.pos.x, shooter.pos.y - bomb.pos.y);
        if (selfDist > bomb.blastRadius + shooter.radius + 8.0f) {
            continue;
        }
        float hitDist = 0.0f;
        if (RayIntersectCircle(origin, dir, bomb.pos, bomb.radius + kBulletRadius, 240.0f, hitDist)) {
            if (HasDirectLineOfSight(origin, bomb.pos, kBulletRadius)) {
                return true;
            }
        }
    }
    return false;
}

Vector2 TankGame::ComputeSteeredDirection(const Tank& tank, Vector2 desiredDir) const {
    const float desiredLen = std::hypot(desiredDir.x, desiredDir.y);
    if (desiredLen < 0.01f) {
        return Vector2{0.0f, 0.0f};
    }

    const float baseAngle = std::atan2(desiredDir.y, desiredDir.x);
    constexpr std::array<float, 7> kOffsetsDeg = {{0.0f, 32.0f, -32.0f, 65.0f, -65.0f, 110.0f, -110.0f}};
    const float probeDist = 30.0f;

    for (float offDeg : kOffsetsDeg) {
        const float ang = baseAngle + offDeg * (kPi / 180.0f);
        const Vector2 dir = AngleToDir(ang);
        const Vector2 probe = Vector2{tank.pos.x + dir.x * probeDist, tank.pos.y + dir.y * probeDist};
        if (!OverlapsTankBlockingObstacle(probe, tank.radius + 1.0f) &&
            !IsNearActiveMine(probe, kBombRadius + tank.radius + 10.0f, tank.id)) {
            return dir;
        }
    }

    return Vector2{desiredDir.x / desiredLen, desiredDir.y / desiredLen};
}

// 全9種の敵戦車スペックに応じた移動・回避・地雷設置・照準・射撃AI。
void TankGame::UpdateEnemyAI(Tank& tank, float dt) {
    const Tank* player = FindPlayerTank();
    if (player == nullptr || !player->alive) {
        return;
    }

    const float toPlayerX = player->pos.x - tank.pos.x;
    const float toPlayerY = player->pos.y - tank.pos.y;
    const float distToPlayer = std::hypot(toPlayerX, toPlayerY);
    const float angleToPlayer = std::atan2(toPlayerY, toPlayerX);

    tank.aiMoveTimer = std::max(0.0f, tank.aiMoveTimer - dt);
    tank.aiAimTimer = std::max(0.0f, tank.aiAimTimer - dt);

    // 1. Movement behavior (mine escape + ricochet bullet dodge for Purple, White & Black).
    const bool isEliteMover = (tank.specIndex == 6 || tank.specIndex == 7 || tank.specIndex == 8);
    if (tank.moveSpeed > 0.0f && tank.moveType != MoveType::Stationary) {
        Vector2 desiredMove = Vector2{0.0f, 0.0f};
        bool dodging = false;

        if (isEliteMover) {
            Vector2 escapeDir = Vector2{0.0f, 0.0f};
            if (ComputeMineEscapeDir(tank, escapeDir)) {
                desiredMove = escapeDir;
                dodging = true;
            }
        }

        if (!dodging && (tank.canDodgeBullets || isEliteMover)) {
            Vector2 dodgeDir = Vector2{0.0f, 0.0f};
            if (ComputeBulletDodgeDir(tank, dodgeDir)) {
                desiredMove = dodgeDir;
                dodging = true;
            }
        }

        if (!dodging) {
            switch (tank.moveType) {
                case MoveType::WallPatrol: {
                    const Vector2 probeDir = AngleToDir(tank.aiDesiredMoveAngle);
                    const Vector2 probePos = Vector2{
                        tank.pos.x + probeDir.x * 30.0f,
                        tank.pos.y + probeDir.y * 30.0f
                    };
                    if (tank.aiMoveTimer <= 0.0f || OverlapsTankBlockingObstacle(probePos, tank.radius + 1.0f)) {
                        // Turn 90 degrees along walls with occasional reversal.
                        const float turnDir = (RandFloat(0.0f, 1.0f) < 0.7f) ? 1.0f : -1.0f;
                        tank.aiDesiredMoveAngle = NormalizeAngle(tank.aiDesiredMoveAngle + turnDir * (kPi * 0.5f));
                        tank.aiMoveTimer = RandFloat(1.6f, 2.8f);
                    }
                    desiredMove = AngleToDir(tank.aiDesiredMoveAngle);
                    break;
                }
                case MoveType::KeepDistance: {
                    if (tank.aiMoveTimer <= 0.0f) {
                        tank.aiStrafeSign = -tank.aiStrafeSign;
                        tank.aiMoveTimer = RandFloat(1.4f, 2.6f);
                    }
                    const Vector2 dirToPlayer = (distToPlayer > 1.0f)
                        ? Vector2{toPlayerX / distToPlayer, toPlayerY / distToPlayer}
                        : Vector2{1.0f, 0.0f};
                    const Vector2 strafe = Vector2{-dirToPlayer.y * static_cast<float>(tank.aiStrafeSign),
                                                   dirToPlayer.x * static_cast<float>(tank.aiStrafeSign)};
                    float radial = 0.0f;
                    if (distToPlayer > 280.0f) {
                        radial = 0.7f;
                    } else if (distToPlayer < 190.0f) {
                        radial = -0.85f;
                    }
                    desiredMove = Vector2{strafe.x + dirToPlayer.x * radial, strafe.y + dirToPlayer.y * radial};
                    break;
                }
                case MoveType::FastRandom:
                case MoveType::HighMobility: {
                    const Vector2 probeDir = AngleToDir(tank.aiDesiredMoveAngle);
                    const Vector2 probePos = Vector2{
                        tank.pos.x + probeDir.x * 28.0f,
                        tank.pos.y + probeDir.y * 28.0f
                    };
                    if (tank.aiMoveTimer <= 0.0f || OverlapsTankBlockingObstacle(probePos, tank.radius + 1.0f)) {
                        tank.aiDesiredMoveAngle = RandFloat(-kPi, kPi);
                        tank.aiMoveTimer = (tank.moveType == MoveType::HighMobility)
                            ? RandFloat(0.65f, 1.35f)
                            : RandFloat(0.8f, 1.6f);
                    }
                    desiredMove = AngleToDir(tank.aiDesiredMoveAngle);
                    break;
                }
                case MoveType::SlowChase:
                case MoveType::RelentlessChase: {
                    if (distToPlayer > 60.0f) {
                        desiredMove = Vector2{toPlayerX / distToPlayer, toPlayerY / distToPlayer};
                    }
                    break;
                }
                case MoveType::BossFast: {
                    if (tank.aiMoveTimer <= 0.0f) {
                        tank.aiStrafeSign = -tank.aiStrafeSign;
                        tank.aiMoveTimer = RandFloat(0.9f, 1.7f);
                    }
                    const Vector2 dirToPlayer = (distToPlayer > 1.0f)
                        ? Vector2{toPlayerX / distToPlayer, toPlayerY / distToPlayer}
                        : Vector2{1.0f, 0.0f};
                    const Vector2 strafe = Vector2{-dirToPlayer.y * static_cast<float>(tank.aiStrafeSign),
                                                   dirToPlayer.x * static_cast<float>(tank.aiStrafeSign)};
                    const float radial = (distToPlayer > 220.0f) ? 0.75f : ((distToPlayer < 130.0f) ? -0.6f : 0.2f);
                    desiredMove = Vector2{dirToPlayer.x * radial + strafe.x * 0.85f,
                                          dirToPlayer.y * radial + strafe.y * 0.85f};
                    break;
                }
                case MoveType::Stationary:
                    break;
            }
        }

        const Vector2 moveDir = dodging ? desiredMove : ComputeSteeredDirection(tank, desiredMove);
        if (std::hypot(moveDir.x, moveDir.y) > 0.05f) {
            const float targetBodyAngle = std::atan2(moveDir.y, moveDir.x);
            const float diff = NormalizeAngle(targetBodyAngle - tank.bodyAngle);
            const float maxTurn = (dodging ? kEnemyBodyTurnSpeed * 1.8f : kEnemyBodyTurnSpeed) * dt;
            tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxTurn, maxTurn));

            const float speedScale = dodging ? 1.25f : std::max(0.25f, std::cos(diff));
            tank.pos.x += moveDir.x * tank.moveSpeed * speedScale * dt;
            tank.pos.y += moveDir.y * tank.moveSpeed * speedScale * dt;
        }
    }

    // 2. Mine-laying behavior (Yellow & Black).
    if (tank.maxBombs > 0) {
        tank.mineCooldown = std::max(0.0f, tank.mineCooldown - dt);
        if (tank.mineCooldown <= 0.0f && CountActiveBombs(tank.id) < tank.maxBombs) {
            if (!IsNearActiveMine(tank.pos, 72.0f, -1)) {
                if (TryPlaceBomb(tank)) {
                    tank.mineCooldown = RandFloat(3.4f, 5.2f);
                }
            } else {
                tank.mineCooldown = 0.8f;
            }
        }
    }

    // 3. Aiming & firing behavior.
    const bool isEliteShooter = (tank.specIndex >= 5 && tank.specIndex <= 8);
    const bool hasLOS = HasDirectLineOfSight(tank.pos, player->pos, kBulletRadius);
    bool shouldFire = false;
    float targetTurretAngle = angleToPlayer;

    // Green (5) & Black (8) opportunistically snipe mines when the player is inside blast radius!
    float mineSnipeAngle = angleToPlayer;
    if ((tank.specIndex == 5 || tank.specIndex == 8) &&
        FindDetonatableMineAngle(tank, player->pos, mineSnipeAngle)) {
        targetTurretAngle = mineSnipeAngle;
        shouldFire = true;
    } else if (tank.aimType == AimType::DirectSlow) {
        targetTurretAngle = angleToPlayer;
        shouldFire = true;
    } else if (tank.aimType == AimType::DirectLOS) {
        targetTurretAngle = angleToPlayer;
        if (tank.specIndex == 4) {
            // Red barrage: fire rapidly whenever LOS is open, with slight spread.
            shouldFire = hasLOS;
            if (shouldFire) {
                targetTurretAngle += RandFloat(-0.07f, 0.07f);
            }
        } else {
            shouldFire = hasLOS;
        }
    } else {
        // Ricochet1 (SkyBlue, White) or Ricochet2 (Green, Black).
        const int bounces = (tank.aimType == AimType::Ricochet2) ? 2 : 1;
        if (tank.aiAimTimer <= 0.0f) {
            float foundAngle = angleToPlayer;
            if (FindRicochetAimAngle(tank, *player, bounces, foundAngle)) {
                tank.aiDesiredAimAngle = foundAngle;
                tank.aiHasShot = true;
            } else {
                tank.aiDesiredAimAngle = angleToPlayer;
                tank.aiHasShot = false;
            }
            tank.aiAimTimer = (tank.aimType == AimType::Ricochet2) ? 0.28f : 0.22f;
        }
        targetTurretAngle = tank.aiDesiredAimAngle;
        shouldFire = tank.aiHasShot;
    }

    const float turretDiff = NormalizeAngle(targetTurretAngle - tank.turretAngle);
    const float maxTurretStep = kEnemyTurretTurnSpeed * dt;
    tank.turretAngle = NormalizeAngle(tank.turretAngle + ClampFloat(turretDiff, -maxTurretStep, maxTurretStep));

    if (shouldFire && tank.fireCooldown <= 0.0f && std::fabs(turretDiff) <= kEnemyAimTolerance) {
        const Vector2 fDir = AngleToDir(tank.turretAngle);
        const Vector2 spawnOrigin = Vector2{
            tank.pos.x + fDir.x * (tank.radius + kBulletRadius + 2.0f),
            tank.pos.y + fDir.y * (tank.radius + kBulletRadius + 2.0f)
        };
        const bool mineHazard = isEliteShooter && WouldHitDangerousMine(spawnOrigin, tank.turretAngle, tank);
        if (!mineHazard && TryFireBullet(tank)) {
            tank.fireCooldown = tank.fireInterval;
            // White stealth tank: shoot-and-scoot immediately after firing to leave muzzle smoke behind!
            if (tank.specIndex == 7) {
                const float side = (RandFloat(0.0f, 1.0f) < 0.5f) ? 1.0f : -1.0f;
                tank.aiDesiredMoveAngle = NormalizeAngle(tank.turretAngle + side * RandFloat(1.3f, 2.0f));
                tank.aiMoveTimer = RandFloat(0.75f, 1.3f);
            }
        }
    }
}

// 外部LLMの戦略指示（strategy）を受け取り、60FPSで回避・移動・跳弾射撃・地雷起爆を行う階層型AI。
void TankGame::UpdateExternalTacticalAI(Tank& tank, float dt) {
    // 1. Choose target tank (explicit target_id or nearest visible opponent).
    const Tank* target = nullptr;
    Vector2 targetPos = tank.pos;
    bool hasRealTarget = false;

    if (tank.extTargetId >= 0) {
        for (const Tank& other : tanks_) {
            if (other.id == tank.extTargetId && other.id != tank.id && other.alive && !other.isStealth) {
                target = &other;
                targetPos = other.pos;
                hasRealTarget = true;
                break;
            }
        }
    }
    if (target == nullptr) {
        float bestDistSq = std::numeric_limits<float>::infinity();
        for (const Tank& other : tanks_) {
            if (other.id == tank.id || !other.alive || other.isStealth) {
                continue;
            }
            const float dx = other.pos.x - tank.pos.x;
            const float dy = other.pos.y - tank.pos.y;
            const float dSq = dx * dx + dy * dy;
            if (dSq < bestDistSq) {
                bestDistSq = dSq;
                target = &other;
                targetPos = other.pos;
                hasRealTarget = true;
            }
        }
    }

    // Fall back to latest smoke/tread clue when hunting invisible White tanks.
    if (!hasRealTarget) {
        if (!smokeParticles_.empty()) {
            targetPos = smokeParticles_.back().pos;
            hasRealTarget = true;
        } else if (!treadMarks_.empty()) {
            targetPos = treadMarks_.back().pos;
            hasRealTarget = true;
        }
    }

    tank.aiMoveTimer = std::max(0.0f, tank.aiMoveTimer - dt);
    tank.aiAimTimer = std::max(0.0f, tank.aiAimTimer - dt);
    tank.mineCooldown = std::max(0.0f, tank.mineCooldown - dt);

    const float toTargetX = targetPos.x - tank.pos.x;
    const float toTargetY = targetPos.y - tank.pos.y;
    const float dist = std::hypot(toTargetX, toTargetY);
    const float angleToTarget = hasRealTarget ? std::atan2(toTargetY, toTargetX) : tank.bodyAngle;
    const Vector2 dirToTarget = (dist > 1.0f)
        ? Vector2{toTargetX / dist, toTargetY / dist}
        : AngleToDir(tank.bodyAngle);

    // 2. Smooth 60FPS mine escape + bullet dodge override.
    Vector2 desiredMove = Vector2{0.0f, 0.0f};
    bool dodging = false;
    if (tank.extDodgeBullets) {
        Vector2 escapeDir = Vector2{0.0f, 0.0f};
        if (ComputeMineEscapeDir(tank, escapeDir)) {
            desiredMove = escapeDir;
            dodging = true;
        } else {
            Vector2 dodgeDir = Vector2{0.0f, 0.0f};
            if (ComputeBulletDodgeDir(tank, dodgeDir)) {
                desiredMove = dodgeDir;
                dodging = true;
            }
        }
    }

    // 3. Continuous 60FPS movement driven by the LLM's high-level strategy.
    if (!dodging && hasRealTarget) {
        if (tank.aiMoveTimer <= 0.0f) {
            tank.aiStrafeSign = -tank.aiStrafeSign;
            tank.aiMoveTimer = RandFloat(1.0f, 2.0f);
        }
        const Vector2 strafe = Vector2{
            -dirToTarget.y * static_cast<float>(tank.aiStrafeSign),
            dirToTarget.x * static_cast<float>(tank.aiStrafeSign)
        };

        switch (tank.extStrategy) {
            case TacticalStrategy::FlankAttack: {
                const float radial = (dist > 250.0f) ? 0.75f : ((dist < 170.0f) ? -0.5f : 0.15f);
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.9f,
                                      dirToTarget.y * radial + strafe.y * 0.9f};
                break;
            }
            case TacticalStrategy::AggressiveRush: {
                const float radial = (dist > 95.0f) ? 1.0f : -0.35f;
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.35f,
                                      dirToTarget.y * radial + strafe.y * 0.35f};
                break;
            }
            case TacticalStrategy::KeepDistance: {
                const float radial = (dist > 310.0f) ? 0.65f : ((dist < 230.0f) ? -0.85f : 0.0f);
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.85f,
                                      dirToTarget.y * radial + strafe.y * 0.85f};
                break;
            }
            case TacticalStrategy::RicochetSnipe: {
                const float radial = (dist > 340.0f) ? 0.45f : ((dist < 220.0f) ? -0.75f : 0.0f);
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.75f,
                                      dirToTarget.y * radial + strafe.y * 0.75f};
                break;
            }
            case TacticalStrategy::MineTrap: {
                const bool hasMine = (CountActiveBombs(tank.id) < tank.maxBombs);
                const float radial = hasMine ? ((dist > 140.0f) ? 0.85f : -0.2f) : -0.75f;
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.65f,
                                      dirToTarget.y * radial + strafe.y * 0.65f};
                if (hasMine && tank.mineCooldown <= 0.0f && !IsNearActiveMine(tank.pos, 72.0f, -1)) {
                    // Drop mine near destructible walls or when close to an enemy.
                    bool nearBrick = false;
                    for (const Obstacle& obs : obstacles_) {
                        if (!obs.destroyed && obs.type == TileType::Destructible &&
                            CheckCollisionCircleRec(tank.pos, tank.radius + 32.0f, obs.rect)) {
                            nearBrick = true;
                            break;
                        }
                    }
                    if (nearBrick || dist < 175.0f) {
                        if (TryPlaceBomb(tank)) {
                            tank.mineCooldown = 2.5f;
                        }
                    }
                }
                break;
            }
            case TacticalStrategy::EvasiveKite: {
                const float radial = (dist > 360.0f) ? 0.4f : ((dist < 270.0f) ? -0.95f : -0.1f);
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 1.0f,
                                      dirToTarget.y * radial + strafe.y * 1.0f};
                break;
            }
            case TacticalStrategy::DetonateMine: {
                const float radial = (dist > 280.0f) ? 0.4f : ((dist < 170.0f) ? -0.8f : 0.0f);
                desiredMove = Vector2{dirToTarget.x * radial + strafe.x * 0.7f,
                                      dirToTarget.y * radial + strafe.y * 0.7f};
                break;
            }
            case TacticalStrategy::Direct:
                break;
        }
    }

    const Vector2 moveDir = dodging ? desiredMove : ComputeSteeredDirection(tank, desiredMove);
    if (std::hypot(moveDir.x, moveDir.y) > 0.05f) {
        const float targetBodyAngle = std::atan2(moveDir.y, moveDir.x);
        const float diff = NormalizeAngle(targetBodyAngle - tank.bodyAngle);
        const float maxTurn = (dodging ? kEnemyBodyTurnSpeed * 1.8f : kDirectionalTurnSpeed) * dt;
        tank.bodyAngle = NormalizeAngle(tank.bodyAngle + ClampFloat(diff, -maxTurn, maxTurn));

        const float speedScale = dodging ? 1.15f : std::max(0.25f, std::cos(diff));
        tank.pos.x += moveDir.x * tank.moveSpeed * speedScale * dt;
        tank.pos.y += moveDir.y * tank.moveSpeed * speedScale * dt;
    }

    // 4. Continuous 60FPS aiming & safe firing (direct LOS or ricochet bank shot).
    if (!hasRealTarget) {
        return;
    }

    float desiredAim = angleToTarget;
    bool safeShot = false;
    const bool directLOS = HasDirectLineOfSight(tank.pos, targetPos, kBulletRadius);

    // Check close wall clearance to avoid point-blank ricochet self-kills.
    const Vector2 aimCheckPos = Vector2{
        tank.pos.x + dirToTarget.x * 46.0f,
        tank.pos.y + dirToTarget.y * 46.0f
    };
    const bool wallTooClose = OverlapsBulletBlockingObstacle(aimCheckPos, kBulletRadius);

    float mineAngle = angleToTarget;
    if (tank.extStrategy == TacticalStrategy::DetonateMine) {
        if (FindDetonatableMineAngle(tank, targetPos, mineAngle)) {
            desiredAim = mineAngle;
            safeShot = true;
        } else {
            // Fall back to shooting any safe mine in line of sight.
            for (const Bomb& bomb : bombs_) {
                if (!bomb.active || (bomb.ownerId == tank.id && bomb.armTimer > 0.0f)) {
                    continue;
                }
                const float sd = std::hypot(tank.pos.x - bomb.pos.x, tank.pos.y - bomb.pos.y);
                if (sd > bomb.blastRadius + tank.radius + 14.0f &&
                    HasDirectLineOfSight(tank.pos, bomb.pos, kBulletRadius)) {
                    desiredAim = std::atan2(bomb.pos.y - tank.pos.y, bomb.pos.x - tank.pos.x);
                    safeShot = true;
                    break;
                }
            }
        }
    } else if (tank.extStrategy == TacticalStrategy::RicochetSnipe || (!directLOS && target != nullptr)) {
        if (tank.aiAimTimer <= 0.0f) {
            float foundAngle = angleToTarget;
            if (target != nullptr && FindRicochetAimAngle(tank, *target, 1, foundAngle)) {
                tank.aiDesiredAimAngle = foundAngle;
                tank.aiHasShot = true;
            } else {
                tank.aiDesiredAimAngle = angleToTarget;
                tank.aiHasShot = false;
            }
            tank.aiAimTimer = 0.22f;
        }
        desiredAim = tank.aiDesiredAimAngle;
        safeShot = tank.aiHasShot;
    } else if (directLOS && !wallTooClose) {
        desiredAim = angleToTarget;
        safeShot = true;
    }

    const float tDiff = NormalizeAngle(desiredAim - tank.turretAngle);
    const float maxTurretStep = 6.5f * dt;
    tank.turretAngle = NormalizeAngle(tank.turretAngle + ClampFloat(tDiff, -maxTurretStep, maxTurretStep));

    if ((safeShot || tank.extFirePending) && tank.fireCooldown <= 0.0f && std::fabs(tDiff) <= 0.14f) {
        if (TryFireBullet(tank)) {
            tank.fireCooldown = std::max(tank.fireInterval, 0.42f);
            tank.extFirePending = false;
        }
    }

    if (tank.extMinePending) {
        TryPlaceBomb(tank);
        tank.extMinePending = false;
    }
}
