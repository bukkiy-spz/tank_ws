// rl_policy.cpp: V2（RLB2）観測特徴抽出（192次元: 24方向Lidar・8方向危機センサー・弾迎撃・跳弾探索）・行動デコード・純C++3層MLP推論。
#include "rl_policy.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 2.0f * kPi;
constexpr std::uint32_t kRlMagicV2 = 0x32424C52u; // "RLB2" little-endian
constexpr std::uint32_t kRlVersionV2 = 2u;

inline float ClampF(float v, float lo, float hi) {
    return std::max(lo, std::min(v, hi));
}

inline float NormalizeAng(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

bool RayAABB(float ox, float oy, float dx, float dy,
             const RlObstacle& r, float maxDist,
             float& outDist, float& outNx, float& outNy) {
    float tMin = 0.0f;
    float tMax = maxDist;
    float nx = 0.0f;
    float ny = 0.0f;

    if (std::fabs(dx) < 1e-6f) {
        if (ox < r.x || ox > r.x + r.w) return false;
    } else {
        const float invX = 1.0f / dx;
        float t1 = (r.x - ox) * invX;
        float t2 = (r.x + r.w - ox) * invX;
        float s = -1.0f;
        if (t1 > t2) {
            std::swap(t1, t2);
            s = 1.0f;
        }
        if (t1 > tMin) {
            tMin = t1;
            nx = s;
            ny = 0.0f;
        }
        tMax = std::min(tMax, t2);
        if (tMin > tMax) return false;
    }

    if (std::fabs(dy) < 1e-6f) {
        if (oy < r.y || oy > r.y + r.h) return false;
    } else {
        const float invY = 1.0f / dy;
        float t1 = (r.y - oy) * invY;
        float t2 = (r.y + r.h - oy) * invY;
        float s = -1.0f;
        if (t1 > t2) {
            std::swap(t1, t2);
            s = 1.0f;
        }
        if (t1 > tMin) {
            tMin = t1;
            nx = 0.0f;
            ny = s;
        }
        tMax = std::min(tMax, t2);
        if (tMin > tMax) return false;
    }

    if (tMin <= 0.001f || tMin > maxDist) return false;
    outDist = tMin;
    outNx = nx;
    outNy = ny;
    return true;
}

bool RayCircle(float ox, float oy, float dx, float dy,
               float cx, float cy, float radius,
               float maxDist, float& outDist) {
    const float ocX = ox - cx;
    const float ocY = oy - cy;
    const float b = ocX * dx + ocY * dy;
    const float c = ocX * ocX + ocY * ocY - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f) return false;
    const float t = -b - std::sqrt(disc);
    if (t <= 0.001f || t > maxDist) return false;
    outDist = t;
    return true;
}

float CastWallDistance(const RlArenaView& view, float ox, float oy, float dx, float dy,
                       float maxDist, bool includePits, int* outType = nullptr,
                       float* outNx = nullptr, float* outNy = nullptr) {
    float best = maxDist;
    int bestType = -2;
    float bestNx = 0.0f;
    float bestNy = 0.0f;
    for (int i = 0; i < view.obstacleCount; ++i) {
        const RlObstacle& o = view.obstacles[i];
        if (o.destroyed) continue;
        if (!includePits && o.type == 2) continue;
        float d = 0.0f, nx = 0.0f, ny = 0.0f;
        if (RayAABB(ox, oy, dx, dy, o, best, d, nx, ny)) {
            best = d;
            bestType = o.type;
            bestNx = nx;
            bestNy = ny;
        }
    }
    if (outType) *outType = bestType;
    if (outNx) *outNx = bestNx;
    if (outNy) *outNy = bestNy;
    return best;
}

bool HasLOS(const RlArenaView& view, float x0, float y0, float x1, float y1) {
    const float vx = x1 - x0;
    const float vy = y1 - y0;
    const float dist = std::hypot(vx, vy);
    if (dist < 1.0f) return true;
    const float dx = vx / dist;
    const float dy = vy / dist;
    const float hit = CastWallDistance(view, x0, y0, dx, dy, dist, false);
    return hit >= dist - 2.0f;
}

// 1回反射予測ライン（今後 0.55 秒間の弾道）
struct BulletSeg {
    float x0 = 0.0f, y0 = 0.0f;
    float x1 = 0.0f, y1 = 0.0f;
    float t0 = 0.0f, t1 = 0.0f;
};

float PointToSegDist(float px, float py, const BulletSeg& s) {
    const float vx = s.x1 - s.x0;
    const float vy = s.y1 - s.y0;
    const float lenSq = vx * vx + vy * vy;
    if (lenSq < 1e-4f) return std::hypot(px - s.x0, py - s.y0);
    const float t = ClampF(((px - s.x0) * vx + (py - s.y0) * vy) / lenSq, 0.0f, 1.0f);
    return std::hypot(px - (s.x0 + vx * t), py - (s.y0 + vy * t));
}

int BuildBulletSegments(const RlArenaView& view, int selfId, BulletSeg* outSegs, int maxSegs) {
    int count = 0;
    constexpr float kHorizon = 0.55f;
    for (int i = 0; i < view.bulletCount && count < maxSegs; ++i) {
        const RlBullet& b = view.bullets[i];
        const float spd = std::hypot(b.vx, b.vy);
        if (spd < 10.0f) continue;

        float ox = b.x;
        float oy = b.y;
        float dx = b.vx / spd;
        float dy = b.vy / spd;
        float remTime = kHorizon;
        float curT = 0.0f;
        const int maxB = std::min(1, std::max(0, b.bouncesRemaining));

        for (int bounce = 0; bounce <= maxB && count < maxSegs && remTime > 0.01f; ++bounce) {
            const float maxD = spd * remTime;
            float nx = 0.0f, ny = 0.0f;
            int wType = -2;
            const float hitD = CastWallDistance(view, ox, oy, dx, dy, maxD, false, &wType, &nx, &ny);
            const float segDt = hitD / spd;

            // 自弾の直後（反射前 0.12s 以内）は脅威から除外
            const bool skipOwnEarly = (b.ownerId == selfId && bounce == 0);
            if (!skipOwnEarly) {
                outSegs[count++] = BulletSeg{ox, oy, ox + dx * hitD, oy + dy * hitD, curT, curT + segDt};
            }

            if (wType == -2 || bounce == maxB) break;
            ox += dx * (hitD - 1.5f);
            oy += dy * (hitD - 1.5f);
            const float dot = dx * nx + dy * ny;
            dx -= 2.0f * dot * nx;
            dy -= 2.0f * dot * ny;
            const float len = std::hypot(dx, dy);
            if (len < 1e-5f) break;
            dx /= len;
            dy /= len;
            curT += segDt;
            remTime -= segDt;
        }
    }
    return count;
}

float ComputePointDanger(float px, float py, float selfRadius, int selfId,
                         const RlArenaView& view, const BulletSeg* segs, int segCount) {
    float danger = 0.0f;
    for (int i = 0; i < segCount; ++i) {
        const float d = PointToSegDist(px, py, segs[i]);
        const float warnR = selfRadius + 24.0f;
        if (d < warnR) {
            const float timeW = 1.0f - ClampF(segs[i].t0 / 0.55f, 0.0f, 0.65f);
            const float proxW = 1.0f - (d / warnR);
            danger = std::max(danger, ClampF(proxW * 1.25f * timeW, 0.0f, 1.0f));
        }
    }
    for (int i = 0; i < view.bombCount; ++i) {
        const RlBomb& m = view.bombs[i];
        const bool threatens = (m.ownerId != selfId || m.ownerCleared || m.fuseTimer < 2.2f);
        if (!threatens) continue;
        const float d = std::hypot(px - m.x, py - m.y);
        const float blastWarn = m.blastRadius + selfRadius + 18.0f;
        if (d < blastWarn) {
            const float urgency = (m.fuseTimer < 1.2f) ? 1.0f : 0.72f;
            danger = std::max(danger, ClampF((1.0f - d / blastWarn) * 1.35f * urgency, 0.0f, 1.0f));
        }
    }
    return danger;
}

// 1回跳弾でターゲットへ命中し、自爆しない射角か判定（2=敵命中, 1=自爆, 0=外れ）。
int Simulate1Bounce(const RlArenaView& view, int selfIndex, int targetIndex, float angle) {
    const RlTank& self = view.tanks[selfIndex];
    const RlTank& tgt = view.tanks[targetIndex];
    float ox = self.x;
    float oy = self.y;
    float dx = std::cos(angle);
    float dy = std::sin(angle);
    const float hitRad = tgt.radius + 3.5f;
    const float selfRad = self.radius + 3.5f;

    for (int bounce = 0; bounce <= 1; ++bounce) {
        float nx = 0.0f, ny = 0.0f;
        int wType = -2;
        const float wallDist = CastWallDistance(view, ox, oy, dx, dy, 920.0f, false, &wType, &nx, &ny);

        float enemyDist = std::numeric_limits<float>::infinity();
        const bool hitEnemy = RayCircle(ox, oy, dx, dy, tgt.x, tgt.y, hitRad, wallDist, enemyDist);

        float selfDist = std::numeric_limits<float>::infinity();
        const bool hitSelf = (bounce >= 1) && RayCircle(ox, oy, dx, dy, self.x, self.y, selfRad, wallDist, selfDist);

        if (hitSelf && (!hitEnemy || selfDist < enemyDist)) {
            return 1;
        }
        if (hitEnemy) {
            return (bounce >= 1) ? 2 : 0;
        }
        if (bounce == 1 || wType == -2) {
            break;
        }
        ox += dx * (wallDist - 1.5f);
        oy += dy * (wallDist - 1.5f);
        const float dot = dx * nx + dy * ny;
        dx -= 2.0f * dot * nx;
        dy -= 2.0f * dot * ny;
        const float len = std::hypot(dx, dy);
        if (len < 1e-5f) break;
        dx /= len;
        dy /= len;
    }
    return 0;
}

bool FindBestRicochet(const RlArenaView& view, int selfIndex, int targetIndex, float& outAngle) {
    const RlTank& self = view.tanks[selfIndex];
    const RlTank& tgt = view.tanks[targetIndex];
    const float base = std::atan2(tgt.y - self.y, tgt.x - self.x);
    constexpr int kSamples = 36;
    for (int i = 1; i < kSamples; ++i) {
        const float ang = NormalizeAng(base + (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSamples));
        if (Simulate1Bounce(view, selfIndex, targetIndex, ang) == 2) {
            outAngle = ang;
            return true;
        }
    }
    return false;
}

void ApplyLayerNorm(float* x, int n, const float* w, const float* b) {
    float mean = 0.0f;
    for (int i = 0; i < n; ++i) mean += x[i];
    mean /= static_cast<float>(n);
    float var = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float d = x[i] - mean;
        var += d * d;
    }
    var /= static_cast<float>(n);
    const float invStd = 1.0f / std::sqrt(var + 1e-5f);
    for (int i = 0; i < n; ++i) {
        x[i] = ((x[i] - mean) * invStd) * w[i] + b[i];
    }
}

int SampleCategorical(const float* logits, const float* mask, int n,
                      bool deterministic, float temperature, std::mt19937& rng) {
    int bestIdx = 0;
    float maxLogit = -std::numeric_limits<float>::infinity();
    for (int i = 0; i < n; ++i) {
        if (mask && mask[i] < 0.5f) continue;
        if (logits[i] > maxLogit) {
            maxLogit = logits[i];
            bestIdx = i;
        }
    }
    if (deterministic || temperature <= 1e-4f) {
        return bestIdx;
    }

    const float invT = 1.0f / temperature;
    float probs[64]{};
    float sum = 0.0f;
    for (int i = 0; i < n; ++i) {
        if (mask && mask[i] < 0.5f) {
            probs[i] = 0.0f;
            continue;
        }
        const float e = std::exp(ClampF((logits[i] - maxLogit) * invT, -30.0f, 0.0f));
        probs[i] = e;
        sum += e;
    }
    if (sum <= 1e-12f) {
        return bestIdx;
    }
    std::uniform_real_distribution<float> dist(0.0f, sum);
    float r = dist(rng);
    for (int i = 0; i < n; ++i) {
        if (probs[i] <= 0.0f) continue;
        r -= probs[i];
        if (r <= 0.0f) return i;
    }
    return bestIdx;
}

} // namespace

void BuildRlObservation(
    const RlArenaView& view,
    int selfIndex,
    float* outObs,
    float* outMask,
    RlAimContext& outCtx
) {
    std::fill(outObs, outObs + kRlObsDim, 0.0f);
    outCtx = RlAimContext{};

    if (outMask) {
        std::fill(outMask, outMask + kRlMaskDim, 1.0f);
    }
    if (selfIndex < 0 || selfIndex >= view.tankCount) {
        return;
    }

    const RlTank& self = view.tanks[selfIndex];
    int p = 0;

    // 1. 自機状態 (10次元)
    outObs[p++] = self.x / 400.0f - 1.0f;
    outObs[p++] = self.y / 300.0f - 1.0f;
    outObs[p++] = std::cos(self.bodyAngle);
    outObs[p++] = std::sin(self.bodyAngle);
    outObs[p++] = std::cos(self.turretAngle);
    outObs[p++] = std::sin(self.turretAngle);
    outObs[p++] = static_cast<float>(self.ammoReady) / 5.0f;
    outObs[p++] = ClampF(self.fireCooldown / 0.25f, 0.0f, 1.0f);
    outObs[p++] = (self.minesReady > 0) ? 1.0f : 0.0f;
    outObs[p++] = ClampF(view.elapsedTime / 60.0f, 0.0f, 1.0f);

    // 2. 24方向 360度 Lidar (24 x 2 = 48次元)
    for (int i = 0; i < 24; ++i) {
        const float ang = (kTwoPi * static_cast<float>(i)) / 24.0f;
        const float dx = std::cos(ang);
        const float dy = std::sin(ang);
        int hitType = -2;
        const float dist = CastWallDistance(view, self.x, self.y, dx, dy, 400.0f, true, &hitType);
        outObs[p++] = dist / 400.0f;
        float typeVal = 0.0f;
        if (hitType == 2) typeVal = -1.0f;
        else if (hitType == 1) typeVal = 1.0f;
        outObs[p++] = typeVal;
    }

    // 3. 近い可視の生存敵 3体 (3 x 10 = 30次元)
    struct DistIdx { float distSq; int idx; };
    std::array<DistIdx, 16> enemies{};
    int enemyCount = 0;
    for (int i = 0; i < view.tankCount; ++i) {
        if (i == selfIndex) continue;
        const RlTank& t = view.tanks[i];
        if (!t.alive || t.isStealth) continue;
        const float dx = t.x - self.x;
        const float dy = t.y - self.y;
        if (enemyCount < static_cast<int>(enemies.size())) {
            enemies[enemyCount++] = DistIdx{dx * dx + dy * dy, i};
        }
    }
    std::sort(enemies.begin(), enemies.begin() + enemyCount,
              [](const DistIdx& a, const DistIdx& b) { return a.distSq < b.distSq; });

    int primaryTargetIdx = -1;
    float targetDist = 999.0f;
    if (enemyCount > 0) {
        primaryTargetIdx = enemies[0].idx;
        const RlTank& tgt = view.tanks[primaryTargetIdx];
        outCtx.hasTarget = true;
        outCtx.targetPos = RlVec2{tgt.x, tgt.y};
        outCtx.targetVel = RlVec2{tgt.vx, tgt.vy};
        outCtx.hasDirectLOS = HasLOS(view, self.x, self.y, tgt.x, tgt.y);
        targetDist = std::hypot(tgt.x - self.x, tgt.y - self.y);
    } else if (view.clueCount > 0) {
        const RlSmokeClue& clue = view.clues[view.clueCount - 1];
        outCtx.hasTarget = true;
        outCtx.targetPos = RlVec2{clue.x, clue.y};
        outCtx.targetVel = RlVec2{0.0f, 0.0f};
        outCtx.hasDirectLOS = HasLOS(view, self.x, self.y, clue.x, clue.y);
        targetDist = std::hypot(clue.x - self.x, clue.y - self.y);
    }

    for (int slot = 0; slot < 3; ++slot) {
        if (slot < enemyCount) {
            const RlTank& t = view.tanks[enemies[slot].idx];
            const float dx = t.x - self.x;
            const float dy = t.y - self.y;
            const float dist = std::hypot(dx, dy);
            const bool los = (slot == 0) ? outCtx.hasDirectLOS : HasLOS(view, self.x, self.y, t.x, t.y);
            const float approach = (dist > 1.0f) ? (-(t.vx * dx + t.vy * dy) / (dist * 200.0f)) : 0.0f;
            outObs[p++] = 1.0f;
            outObs[p++] = ClampF(dx / 400.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(dy / 300.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(dist / 600.0f, 0.0f, 2.0f);
            outObs[p++] = ClampF(t.vx / 200.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(t.vy / 200.0f, -2.0f, 2.0f);
            outObs[p++] = std::cos(t.turretAngle);
            outObs[p++] = std::sin(t.turretAngle);
            outObs[p++] = los ? 1.0f : 0.0f;
            outObs[p++] = ClampF(approach, -1.5f, 1.5f);
        } else if (slot == 0 && enemyCount == 0 && view.clueCount > 0) {
            const RlSmokeClue& clue = view.clues[view.clueCount - 1];
            const float dx = clue.x - self.x;
            const float dy = clue.y - self.y;
            const float dist = std::hypot(dx, dy);
            outObs[p++] = 0.5f;
            outObs[p++] = ClampF(dx / 400.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(dy / 300.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(dist / 600.0f, 0.0f, 2.0f);
            outObs[p++] = 0.0f;
            outObs[p++] = 0.0f;
            outObs[p++] = 0.0f;
            outObs[p++] = 0.0f;
            outObs[p++] = outCtx.hasDirectLOS ? 1.0f : 0.0f;
            outObs[p++] = 0.0f;
        } else {
            p += 10;
        }
    }

    // 4. 跳弾チャンス & 砲口前クリアランス (4次元)
    const float muzzleDist = CastWallDistance(
        view, self.x, self.y, std::cos(self.turretAngle), std::sin(self.turretAngle), 400.0f, false);
    outCtx.muzzleWallDist = muzzleDist;
    if (primaryTargetIdx >= 0 && !outCtx.hasDirectLOS) {
        float ricAngle = 0.0f;
        if (FindBestRicochet(view, selfIndex, primaryTargetIdx, ricAngle)) {
            outCtx.hasRicochet = true;
            outCtx.ricochetAngle = ricAngle;
        }
    }
    outObs[p++] = outCtx.hasRicochet ? 1.0f : 0.0f;
    outObs[p++] = outCtx.hasRicochet ? std::cos(outCtx.ricochetAngle) : 0.0f;
    outObs[p++] = outCtx.hasRicochet ? std::sin(outCtx.ricochetAngle) : 0.0f;
    outObs[p++] = muzzleDist / 400.0f;

    // 5. 近い/脅威度が高い弾 8発 (8 x 7 = 56次元) + 最接近迎撃対象弾を検出
    struct BulletRank { float score; int idx; };
    std::array<BulletRank, 64> bRanks{};
    int bCount = 0;
    float bestInterceptDist = 220.0f;
    for (int i = 0; i < view.bulletCount; ++i) {
        const RlBullet& b = view.bullets[i];
        const float dx = b.x - self.x;
        const float dy = b.y - self.y;
        const float d = std::hypot(dx, dy);
        const float speed = std::hypot(b.vx, b.vy);
        float score = d;
        float toward = 0.0f;
        if (speed > 1.0f && d > 1.0f) {
            toward = -(b.vx * dx + b.vy * dy) / (speed * d);
            if (toward > 0.35f) score *= 0.55f;
        }
        // 自機に向かってくる敵弾を撃ち落として相殺できる角度を記憶
        if (b.ownerId != self.id && toward > 0.65f && d > 28.0f && d < bestInterceptDist) {
            if (HasLOS(view, self.x, self.y, b.x, b.y)) {
                bestInterceptDist = d;
                outCtx.hasInterceptBullet = true;
                outCtx.interceptAngle = std::atan2(b.y - self.y, b.x - self.x);
            }
        }
        if (bCount < static_cast<int>(bRanks.size())) {
            bRanks[bCount++] = BulletRank{score, i};
        }
    }
    std::sort(bRanks.begin(), bRanks.begin() + bCount,
              [](const BulletRank& a, const BulletRank& b) { return a.score < b.score; });

    for (int slot = 0; slot < 8; ++slot) {
        if (slot < bCount) {
            const RlBullet& b = view.bullets[bRanks[slot].idx];
            outObs[p++] = 1.0f;
            outObs[p++] = ClampF((b.x - self.x) / 400.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF((b.y - self.y) / 300.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(b.vx / 400.0f, -2.5f, 2.5f);
            outObs[p++] = ClampF(b.vy / 400.0f, -2.5f, 2.5f);
            outObs[p++] = (b.ownerId == self.id) ? 1.0f : -1.0f;
            outObs[p++] = ClampF(static_cast<float>(b.bouncesRemaining) / 2.0f, 0.0f, 1.5f);
        } else {
            p += 7;
        }
    }

    // 6. 近い地雷 3個 (3 x 5 = 15次元) + 狙撃起爆できる地雷の検出
    std::array<DistIdx, 32> mRanks{};
    int mCount = 0;
    bool selfInMineBlast = false;
    for (int i = 0; i < view.bombCount; ++i) {
        const RlBomb& m = view.bombs[i];
        const float dx = m.x - self.x;
        const float dy = m.y - self.y;
        const float dSq = dx * dx + dy * dy;
        const float selfDist = std::sqrt(dSq);
        if (selfDist < m.blastRadius + self.radius + 14.0f) {
            selfInMineBlast = true;
        }
        if (mCount < static_cast<int>(mRanks.size())) {
            mRanks[mCount++] = DistIdx{dSq, i};
        }
        if (outCtx.hasTarget && !outCtx.hasSnipeMine) {
            const float enemyDist = std::hypot(outCtx.targetPos.x - m.x, outCtx.targetPos.y - m.y);
            const bool armedForBullet = (m.ownerId != self.id || m.armTimer <= 0.0f);
            if (armedForBullet &&
                selfDist > m.blastRadius + self.radius + 16.0f &&
                enemyDist <= m.blastRadius + 24.0f &&
                HasLOS(view, self.x, self.y, m.x, m.y)) {
                outCtx.hasSnipeMine = true;
                outCtx.snipeMineAngle = std::atan2(m.y - self.y, m.x - self.x);
            }
        }
    }
    std::sort(mRanks.begin(), mRanks.begin() + mCount,
              [](const DistIdx& a, const DistIdx& b) { return a.distSq < b.distSq; });

    for (int slot = 0; slot < 3; ++slot) {
        if (slot < mCount) {
            const RlBomb& m = view.bombs[mRanks[slot].idx];
            const float dist = std::sqrt(mRanks[slot].distSq);
            const bool danger = (dist < m.blastRadius + self.radius + 18.0f) &&
                                (m.ownerId != self.id || m.ownerCleared || m.fuseTimer < 2.0f);
            outObs[p++] = 1.0f;
            outObs[p++] = ClampF((m.x - self.x) / 400.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF((m.y - self.y) / 300.0f, -2.0f, 2.0f);
            outObs[p++] = ClampF(m.fuseTimer / 4.5f, 0.0f, 1.0f);
            outObs[p++] = danger ? 1.0f : 0.0f;
        } else {
            p += 5;
        }
    }

    // 7. V2追加: 8方向 脱出・危機センサー (8 x 2 = 16次元)
    BulletSeg segs[64];
    const int segCount = BuildBulletSegments(view, self.id, segs, 64);
    const float currentDanger = ComputePointDanger(self.x, self.y, self.radius, self.id, view, segs, segCount);
    outCtx.currentSpotDanger = currentDanger;

    int blockedCount = 0;
    float bestSafeScore = -1.0e9f;
    float bestDx = 0.0f, bestDy = 0.0f;
    for (int d = 0; d < 8; ++d) {
        const float ang = (kTwoPi * static_cast<float>(d)) / 8.0f;
        const float dx = std::cos(ang);
        const float dy = std::sin(ang);
        const float wallD = CastWallDistance(view, self.x, self.y, dx, dy, 120.0f, true);
        if (wallD < 52.0f) ++blockedCount;
        const float clearance = ClampF(wallD / 120.0f, 0.0f, 1.0f);
        const float probeDist = std::min(34.0f, std::max(0.0f, wallD - self.radius - 2.0f));
        const float px = self.x + dx * probeDist;
        const float py = self.y + dy * probeDist;
        const float dirDanger = ComputePointDanger(px, py, self.radius, self.id, view, segs, segCount);
        outObs[p++] = clearance;
        outObs[p++] = dirDanger;

        const float score = clearance * 0.45f - dirDanger * 1.6f;
        if (wallD > 26.0f && score > bestSafeScore) {
            bestSafeScore = score;
            bestDx = dx;
            bestDy = dy;
        }
    }
    outCtx.bestSafeDirX = bestDx;
    outCtx.bestSafeDirY = bestDy;

    // 8. V2追加: 接近戦・迎撃・退路・自機速度特徴 (13次元)
    const float corneredScore = static_cast<float>(blockedCount) / 8.0f;
    float leadAngle = self.turretAngle;
    if (outCtx.hasTarget) {
        const float lx = ClampF(outCtx.targetPos.x + outCtx.targetVel.x * 0.25f, 40.0f, 760.0f);
        const float ly = ClampF(outCtx.targetPos.y + outCtx.targetVel.y * 0.25f, 40.0f, 560.0f);
        leadAngle = std::atan2(ly - self.y, lx - self.x);
    }
    const bool safeToFire = (muzzleDist > 38.0f) && !selfInMineBlast;

    outObs[p++] = currentDanger;
    outObs[p++] = outCtx.hasInterceptBullet ? 1.0f : 0.0f;
    outObs[p++] = outCtx.hasInterceptBullet ? std::cos(outCtx.interceptAngle) : 0.0f;
    outObs[p++] = outCtx.hasInterceptBullet ? std::sin(outCtx.interceptAngle) : 0.0f;
    outObs[p++] = corneredScore;
    outObs[p++] = ClampF(self.vx / 200.0f, -2.0f, 2.0f);
    outObs[p++] = ClampF(self.vy / 200.0f, -2.0f, 2.0f);
    outObs[p++] = bestDx;
    outObs[p++] = bestDy;
    outObs[p++] = std::cos(leadAngle);
    outObs[p++] = std::sin(leadAngle);
    outObs[p++] = (targetDist < 170.0f) ? 1.0f : 0.0f;
    outObs[p++] = safeToFire ? 1.0f : 0.0f;

    // 行動マスク (弾切れ発射・地雷切れ設置・追い込まれ/被弾危機時の自殺地雷を禁止)
    if (outMask) {
        outMask[kRlActMove + kRlActAim + 1] = (self.ammoReady > 0 && self.fireCooldown <= 0.0f) ? 1.0f : 0.0f;
        const bool suicidalMine = (corneredScore >= 0.625f || currentDanger >= 0.45f);
        outMask[kRlActMove + kRlActAim + kRlActFire + 1] = (self.minesReady > 0 && !suicidalMine) ? 1.0f : 0.0f;
    }
}

bool IsShotSelfDangerous(const RlArenaView& view, int selfIndex, float shotAngle) {
    if (!view.tanks || selfIndex < 0 || selfIndex >= view.tankCount) {
        return false;
    }
    const RlTank& self = view.tanks[selfIndex];
    float ox = self.x;
    float oy = self.y;
    float dx = std::cos(shotAngle);
    float dy = std::sin(shotAngle);

    // 1. 至近距離の壁への射撃（跳弾自爆リスク大）をブロック
    const float firstWall = CastWallDistance(view, ox, oy, dx, dy, 400.0f, false);
    if (firstWall < 36.0f) {
        return true;
    }

    const float predX = self.x + self.vx * 0.16f;
    const float predY = self.y + self.vy * 0.16f;
    const float selfDangerRad = self.radius + 14.0f;

    for (int bounce = 0; bounce <= 1; ++bounce) {
        float nx = 0.0f, ny = 0.0f;
        int wType = -2;
        const float maxD = (bounce == 0) ? 920.0f : 420.0f;
        const float wallDist = CastWallDistance(view, ox, oy, dx, dy, maxD, false, &wType, &nx, &ny);

        // 自分が爆風圏内にいる地雷を誤射して自爆しないようチェック
        for (int mi = 0; mi < view.bombCount; ++mi) {
            const RlBomb& m = view.bombs[mi];
            const bool armedForBullet = (m.ownerId != self.id || m.armTimer <= 0.0f);
            if (!armedForBullet) continue;
            const float selfMineDist = std::hypot(self.x - m.x, self.y - m.y);
            if (selfMineDist > m.blastRadius + self.radius + 16.0f) continue;
            float md = 0.0f;
            if (RayCircle(ox, oy, dx, dy, m.x, m.y, m.radius + 6.0f, wallDist, md)) {
                return true;
            }
        }

        if (bounce == 1) {
            float oppDist = std::numeric_limits<float>::infinity();
            for (int ti = 0; ti < view.tankCount; ++ti) {
                if (ti == selfIndex || !view.tanks[ti].alive) continue;
                float od = 0.0f;
                if (RayCircle(ox, oy, dx, dy, view.tanks[ti].x, view.tanks[ti].y,
                              view.tanks[ti].radius + 4.0f, wallDist, od)) {
                    oppDist = std::min(oppDist, od);
                }
            }
            float sdNow = std::numeric_limits<float>::infinity();
            float sdPred = std::numeric_limits<float>::infinity();
            const bool hitNow = RayCircle(ox, oy, dx, dy, self.x, self.y, selfDangerRad, wallDist, sdNow);
            const bool hitPred = RayCircle(ox, oy, dx, dy, predX, predY, selfDangerRad, wallDist, sdPred);
            const float bestSelf = std::min(hitNow ? sdNow : std::numeric_limits<float>::infinity(),
                                            hitPred ? sdPred : std::numeric_limits<float>::infinity());
            if (bestSelf < oppDist) {
                return true;
            }
        }

        if (bounce == 1 || wType == -2) break;
        ox += dx * (wallDist - 1.5f);
        oy += dy * (wallDist - 1.5f);
        const float dot = dx * nx + dy * ny;
        dx -= 2.0f * dot * nx;
        dy -= 2.0f * dot * ny;
        const float len = std::hypot(dx, dy);
        if (len < 1e-5f) break;
        dx /= len;
        dy /= len;
    }
    return false;
}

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
) {
    moveAct = std::max(0, std::min(moveAct, kRlActMove - 1));
    aimAct = std::max(0, std::min(aimAct, kRlActAim - 1));

    if (moveAct == 0) {
        outMoveDir = RlVec2{0.0f, 0.0f};
    } else {
        const float ang = (kTwoPi * static_cast<float>(moveAct - 1)) / 8.0f;
        outMoveDir = RlVec2{std::cos(ang), std::sin(ang)};
    }

    const float directAngle = ctx.hasTarget
        ? std::atan2(ctx.targetPos.y - self.y, ctx.targetPos.x - self.x)
        : self.turretAngle;

    if (aimAct < 24) {
        outAimAngle = NormalizeAng((kTwoPi * static_cast<float>(aimAct)) / 24.0f);
    } else if (aimAct == 24) {
        outAimAngle = directAngle;
    } else if (aimAct == 25 || aimAct == 26) {
        if (ctx.hasTarget) {
            const float leadT = (aimAct == 25) ? 0.18f : 0.36f;
            const float lx = ClampF(ctx.targetPos.x + ctx.targetVel.x * leadT, 40.0f, 760.0f);
            const float ly = ClampF(ctx.targetPos.y + ctx.targetVel.y * leadT, 40.0f, 560.0f);
            outAimAngle = std::atan2(ly - self.y, lx - self.x);
        } else {
            outAimAngle = self.turretAngle;
        }
    } else if (aimAct == 27) {
        outAimAngle = NormalizeAng(directAngle - 0.08727f); // -5°
    } else if (aimAct == 28) {
        outAimAngle = NormalizeAng(directAngle + 0.08727f); // +5°
    } else if (aimAct == 29) {
        outAimAngle = ctx.hasRicochet ? ctx.ricochetAngle : directAngle;
    } else if (aimAct == 30) {
        outAimAngle = ctx.hasSnipeMine ? ctx.snipeMineAngle : directAngle;
    } else {
        // aimAct == 31: 飛来する敵弾を空中で撃ち落として相殺（無ければ維持）
        outAimAngle = ctx.hasInterceptBullet ? ctx.interceptAngle : self.turretAngle;
    }

    outFire = (fireAct == 1);
    outMine = (mineAct == 1);
}

bool RlPolicyNet::LoadFromFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const std::streamsize sz = ifs.tellg();
    if (sz <= 0) return false;
    ifs.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf(static_cast<std::size_t>(sz));
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    return LoadFromMemory(buf.data(), buf.size());
}

bool RlPolicyNet::LoadFromMemory(const void* data, std::size_t size) {
    Clear();
    constexpr std::size_t kHeaderSize = 7 * sizeof(std::uint32_t);
    if (!data || size < kHeaderSize) return false;

    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    std::uint32_t header[7]{};
    std::memcpy(header, bytes, kHeaderSize);
    if (header[0] != kRlMagicV2 || header[1] != kRlVersionV2) return false;
    if (header[2] != static_cast<std::uint32_t>(kRlObsDim) ||
        header[3] != static_cast<std::uint32_t>(kRlHidden1) ||
        header[4] != static_cast<std::uint32_t>(kRlHidden2) ||
        header[5] != static_cast<std::uint32_t>(kRlHidden3) ||
        header[6] != static_cast<std::uint32_t>(kRlMaskDim)) {
        return false;
    }

    const std::size_t nW1 = static_cast<std::size_t>(kRlHidden1 * kRlObsDim);
    const std::size_t nB1 = static_cast<std::size_t>(kRlHidden1);
    const std::size_t nW2 = static_cast<std::size_t>(kRlHidden2 * kRlHidden1);
    const std::size_t nB2 = static_cast<std::size_t>(kRlHidden2);
    const std::size_t nW3 = static_cast<std::size_t>(kRlHidden3 * kRlHidden2);
    const std::size_t nB3 = static_cast<std::size_t>(kRlHidden3);
    const std::size_t nWo = static_cast<std::size_t>(kRlMaskDim * kRlHidden3);
    const std::size_t nBo = static_cast<std::size_t>(kRlMaskDim);
    const std::size_t expectedFloats =
        nW1 + nB1 * 3 +
        nW2 + nB2 * 3 +
        nW3 + nB3 * 3 +
        nWo + nBo;
    if (size < kHeaderSize + expectedFloats * sizeof(float)) return false;

    std::size_t offset = kHeaderSize;
    auto readVec = [&](std::vector<float>& dst, std::size_t count) {
        dst.resize(count);
        const std::size_t nBytes = count * sizeof(float);
        std::memcpy(dst.data(), bytes + offset, nBytes);
        offset += nBytes;
    };

    readVec(w1_, nW1);
    readVec(b1_, nB1);
    readVec(ln1W_, nB1);
    readVec(ln1B_, nB1);
    readVec(w2_, nW2);
    readVec(b2_, nB2);
    readVec(ln2W_, nB2);
    readVec(ln2B_, nB2);
    readVec(w3_, nW3);
    readVec(b3_, nB3);
    readVec(ln3W_, nB3);
    readVec(ln3B_, nB3);
    readVec(wOut_, nWo);
    readVec(bOut_, nBo);

    loaded_ = true;
    return true;
}

void RlPolicyNet::Clear() {
    loaded_ = false;
    w1_.clear(); b1_.clear(); ln1W_.clear(); ln1B_.clear();
    w2_.clear(); b2_.clear(); ln2W_.clear(); ln2B_.clear();
    w3_.clear(); b3_.clear(); ln3W_.clear(); ln3B_.clear();
    wOut_.clear(); bOut_.clear();
}

void RlPolicyNet::ForwardLogits(const float* obs, float* outLogits) const {
    if (!loaded_) {
        std::fill(outLogits, outLogits + kRlMaskDim, 0.0f);
        return;
    }

    float h1[kRlHidden1];
    for (int i = 0; i < kRlHidden1; ++i) {
        const float* row = w1_.data() + static_cast<std::size_t>(i * kRlObsDim);
        float sum = b1_[static_cast<std::size_t>(i)];
        for (int j = 0; j < kRlObsDim; ++j) sum += row[j] * obs[j];
        h1[i] = sum;
    }
    ApplyLayerNorm(h1, kRlHidden1, ln1W_.data(), ln1B_.data());
    for (int i = 0; i < kRlHidden1; ++i) h1[i] = std::tanh(h1[i]);

    float h2[kRlHidden2];
    for (int i = 0; i < kRlHidden2; ++i) {
        const float* row = w2_.data() + static_cast<std::size_t>(i * kRlHidden1);
        float sum = b2_[static_cast<std::size_t>(i)];
        for (int j = 0; j < kRlHidden1; ++j) sum += row[j] * h1[j];
        h2[i] = sum;
    }
    ApplyLayerNorm(h2, kRlHidden2, ln2W_.data(), ln2B_.data());
    for (int i = 0; i < kRlHidden2; ++i) h2[i] = std::tanh(h2[i]);

    float h3[kRlHidden3];
    for (int i = 0; i < kRlHidden3; ++i) {
        const float* row = w3_.data() + static_cast<std::size_t>(i * kRlHidden2);
        float sum = b3_[static_cast<std::size_t>(i)];
        for (int j = 0; j < kRlHidden2; ++j) sum += row[j] * h2[j];
        h3[i] = sum;
    }
    ApplyLayerNorm(h3, kRlHidden3, ln3W_.data(), ln3B_.data());
    for (int i = 0; i < kRlHidden3; ++i) h3[i] = std::tanh(h3[i]);

    for (int i = 0; i < kRlMaskDim; ++i) {
        const float* row = wOut_.data() + static_cast<std::size_t>(i * kRlHidden3);
        float sum = bOut_[static_cast<std::size_t>(i)];
        for (int j = 0; j < kRlHidden3; ++j) sum += row[j] * h3[j];
        outLogits[i] = sum;
    }
}

void RlPolicyNet::SelectAction(
    const float* obs,
    const float* mask,
    bool deterministic,
    float temperature,
    std::mt19937& rng,
    int outActions[4]
) const {
    float logits[kRlMaskDim]{};
    ForwardLogits(obs, logits);
    int off = 0;
    outActions[0] = SampleCategorical(logits + off, mask ? mask + off : nullptr, kRlActMove, deterministic, temperature, rng);
    off += kRlActMove;
    outActions[1] = SampleCategorical(logits + off, mask ? mask + off : nullptr, kRlActAim, deterministic, temperature, rng);
    off += kRlActAim;
    outActions[2] = SampleCategorical(logits + off, mask ? mask + off : nullptr, kRlActFire, deterministic, temperature, rng);
    off += kRlActFire;
    outActions[3] = SampleCategorical(logits + off, mask ? mask + off : nullptr, kRlActMine, deterministic, temperature, rng);
}
