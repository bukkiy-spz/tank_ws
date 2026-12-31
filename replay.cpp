// replay.cpp: 60FPS バイナリリプレイ（.trp）の保存・読込・倍速/シーク再生・効果音再現・描画処理。
#include "replay.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#ifndef __EMSCRIPTEN__
#include <filesystem>
#include <fstream>
#endif
#include <iomanip>
#include <sstream>

namespace {

#ifndef __EMSCRIPTEN__
constexpr std::uint32_t kReplayMagic = 0x50524B54u; // "TKRP" little-endian
constexpr std::uint32_t kReplayVersion = 1u;

template <typename T>
void WritePod(std::ostream& os, const T& val) {
    os.write(reinterpret_cast<const char*>(&val), static_cast<std::streamsize>(sizeof(T)));
}

template <typename T>
bool ReadPod(std::istream& is, T& val) {
    return static_cast<bool>(is.read(reinterpret_cast<char*>(&val), static_cast<std::streamsize>(sizeof(T))));
}

void WriteString(std::ostream& os, const std::string& s) {
    const std::uint32_t len = static_cast<std::uint32_t>(std::min<std::size_t>(s.size(), 1024));
    WritePod(os, len);
    if (len > 0) {
        os.write(s.data(), static_cast<std::streamsize>(len));
    }
}

bool ReadString(std::istream& is, std::string& s) {
    std::uint32_t len = 0;
    if (!ReadPod(is, len) || len > 1024) {
        return false;
    }
    s.assign(len, '\0');
    if (len > 0) {
        return static_cast<bool>(is.read(&s[0], static_cast<std::streamsize>(len)));
    }
    return true;
}
#endif // __EMSCRIPTEN__

std::string FormatTime(float seconds) {
    const int total = std::max(0, static_cast<int>(seconds));
    const int mins = total / 60;
    const int secs = total % 60;
    std::ostringstream oss;
    oss << mins << ':' << std::setw(2) << std::setfill('0') << secs;
    return oss.str();
}

void DrawReplayTank(const ReplayTankSnap& t) {
    if (!t.alive) {
        DrawCircleV(t.pos, t.radius * 0.85f, Color{48, 44, 40, 145});
        const float half = 7.0f;
        const Color xColor = Color{185, 58, 48, 225};
        DrawLineEx(Vector2{t.pos.x - half, t.pos.y - half}, Vector2{t.pos.x + half, t.pos.y + half}, 3.0f, xColor);
        DrawLineEx(Vector2{t.pos.x + half, t.pos.y - half}, Vector2{t.pos.x - half, t.pos.y + half}, 3.0f, xColor);
        return;
    }
    if (t.isStealth) {
        return;
    }

    const float bodyDeg = t.bodyAngle * kRad2Deg;
    const float turretDeg = t.turretAngle * kRad2Deg;
    const Vector2 forward = AngleToDir(t.bodyAngle);
    const Vector2 right = Vector2{-forward.y, forward.x};

    const float treadWidth = 6.0f;
    const float treadOffset = (t.bodyWidth * 0.5f) - (treadWidth * 0.5f) + 2.0f;
    const Rectangle leftTread = Rectangle{
        t.pos.x - right.x * treadOffset, t.pos.y - right.y * treadOffset, t.bodyLength + 4.0f, treadWidth
    };
    const Rectangle rightTread = Rectangle{
        t.pos.x + right.x * treadOffset, t.pos.y + right.y * treadOffset, t.bodyLength + 4.0f, treadWidth
    };
    const Vector2 treadOrigin = Vector2{(t.bodyLength + 4.0f) * 0.5f, treadWidth * 0.5f};
    DrawRectanglePro(leftTread, treadOrigin, bodyDeg, t.treadColor);
    DrawRectanglePro(rightTread, treadOrigin, bodyDeg, t.treadColor);

    const Rectangle hull = Rectangle{t.pos.x, t.pos.y, t.bodyLength, t.bodyWidth};
    const Vector2 hullOrigin = Vector2{t.bodyLength * 0.5f, t.bodyWidth * 0.5f};
    DrawRectanglePro(hull, hullOrigin, bodyDeg, t.bodyColor);

    const float stripeOffset = t.bodyLength * 0.34f;
    const Rectangle frontStripe = Rectangle{
        t.pos.x + forward.x * stripeOffset, t.pos.y + forward.y * stripeOffset, 4.5f, t.bodyWidth * 0.65f
    };
    const Vector2 stripeOrigin = Vector2{2.25f, (t.bodyWidth * 0.65f) * 0.5f};
    DrawRectanglePro(frontStripe, stripeOrigin, bodyDeg, Color{240, 240, 235, 220});

    const float barrelLength = 23.0f;
    const float barrelWidth = 6.0f;
    const Rectangle barrel = Rectangle{t.pos.x, t.pos.y, barrelLength, barrelWidth};
    const Vector2 barrelOrigin = Vector2{0.0f, barrelWidth * 0.5f};
    DrawRectanglePro(barrel, barrelOrigin, turretDeg, t.treadColor);

    const float turretRadius = 9.5f;
    DrawCircleV(t.pos, turretRadius, t.turretColor);
    const Color rimColor = (t.specIndex == 8) ? Color{120, 128, 146, 230} : Color{20, 20, 20, 200};
    DrawCircleLines(static_cast<int>(t.pos.x), static_cast<int>(t.pos.y), turretRadius, rimColor);

    if (!t.displayName.empty()) {
        const int fontSize = 12;
        const int textW = MeasureText(t.displayName.c_str(), fontSize);
        const int tx = static_cast<int>(t.pos.x) - textW / 2;
        const int ty = static_cast<int>(t.pos.y - t.radius) - 18;
        DrawRectangle(tx - 4, ty - 2, textW + 8, fontSize + 4, Color{20, 20, 22, 185});
        DrawText(t.displayName.c_str(), tx, ty, fontSize, RAYWHITE);
    }

    if (!t.comment.empty()) {
        const int cFont = 11;
        const int cW = MeasureText(t.comment.c_str(), cFont);
        const int cx = static_cast<int>(t.pos.x) - cW / 2;
        const int cy = static_cast<int>(t.pos.y - t.radius) - 36;
        DrawRectangle(cx - 4, cy - 2, cW + 8, cFont + 4, Color{24, 34, 48, 205});
        DrawText(t.comment.c_str(), cx, cy, cFont, Color{255, 232, 130, 255});
    }
}

} // namespace

void ReplayData::Clear() {
    frames_.clear();
}

void ReplayData::PushFrame(ReplayFrame frame) {
    if (frames_.size() >= kMaxFrames) {
        return;
    }
    frames_.push_back(std::move(frame));
}

// 蓄積された全フレームを独自バイナリ形式（TKRP）でファイル保存（Web環境ではスキップ）。
#ifdef __EMSCRIPTEN__
bool ReplayData::SaveToFile(const std::string&) const {
    return false;
}
#else
bool ReplayData::SaveToFile(const std::string& path) const {
    if (frames_.empty()) {
        return false;
    }
    std::error_code ec;
    const std::filesystem::path fsPath(path);
    if (fsPath.has_parent_path()) {
        std::filesystem::create_directories(fsPath.parent_path(), ec);
    }

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return false;
    }

    WritePod(ofs, kReplayMagic);
    WritePod(ofs, kReplayVersion);
    const std::uint32_t frameCount = static_cast<std::uint32_t>(frames_.size());
    WritePod(ofs, frameCount);

    for (const ReplayFrame& f : frames_) {
        const std::int32_t stageIdx = f.stageIndex;
        const std::int32_t lives = f.lives;
        const std::int32_t mode = f.gameMode;
        const std::int32_t state = f.gameState;
        WritePod(ofs, stageIdx);
        WritePod(ofs, lives);
        WritePod(ofs, mode);
        WritePod(ofs, state);
        WritePod(ofs, f.simTime);
        WritePod(ofs, f.sfxFlags);
        WriteString(ofs, f.stageName);
        WriteString(ofs, f.winnerName);
        ofs.write(f.grid.data(), static_cast<std::streamsize>(f.grid.size()));

        const std::uint32_t tCount = static_cast<std::uint32_t>(f.tanks.size());
        WritePod(ofs, tCount);
        for (const ReplayTankSnap& t : f.tanks) {
            WritePod(ofs, t.pos);
            WritePod(ofs, t.bodyAngle);
            WritePod(ofs, t.turretAngle);
            WritePod(ofs, t.radius);
            WritePod(ofs, t.bodyLength);
            WritePod(ofs, t.bodyWidth);
            WritePod(ofs, t.bodyColor);
            WritePod(ofs, t.turretColor);
            WritePod(ofs, t.treadColor);
            const std::int32_t spec = t.specIndex;
            const std::uint8_t alive = t.alive ? 1u : 0u;
            const std::uint8_t stealth = t.isStealth ? 1u : 0u;
            WritePod(ofs, spec);
            WritePod(ofs, alive);
            WritePod(ofs, stealth);
            WriteString(ofs, t.displayName);
            WriteString(ofs, t.comment);
        }

        const std::uint32_t bCount = static_cast<std::uint32_t>(f.bullets.size());
        WritePod(ofs, bCount);
        for (const Bullet& b : f.bullets) {
            WritePod(ofs, b.pos);
            WritePod(ofs, b.radius);
            const std::int32_t bounces = b.bouncesRemaining;
            const std::uint8_t hs = b.highSpeed ? 1u : 0u;
            WritePod(ofs, bounces);
            WritePod(ofs, hs);
        }

        const std::uint32_t mCount = static_cast<std::uint32_t>(f.bombs.size());
        WritePod(ofs, mCount);
        for (const Bomb& m : f.bombs) {
            WritePod(ofs, m.pos);
            WritePod(ofs, m.radius);
            WritePod(ofs, m.blastRadius);
            WritePod(ofs, m.fuseTimer);
        }

        const std::uint32_t eCount = static_cast<std::uint32_t>(f.explosions.size());
        WritePod(ofs, eCount);
        for (const Explosion& e : f.explosions) {
            WritePod(ofs, e.pos);
            WritePod(ofs, e.maxRadius);
            WritePod(ofs, e.timer);
            WritePod(ofs, e.duration);
        }

        const std::uint32_t trCount = static_cast<std::uint32_t>(f.treadMarks.size());
        WritePod(ofs, trCount);
        for (const TreadMark& tr : f.treadMarks) {
            WritePod(ofs, tr.pos);
            WritePod(ofs, tr.angle);
            WritePod(ofs, tr.age);
            WritePod(ofs, tr.lifetime);
        }

        const std::uint32_t sCount = static_cast<std::uint32_t>(f.smokeParticles.size());
        WritePod(ofs, sCount);
        for (const SmokeParticle& sp : f.smokeParticles) {
            WritePod(ofs, sp.pos);
            WritePod(ofs, sp.radius);
            WritePod(ofs, sp.growRate);
            WritePod(ofs, sp.age);
            WritePod(ofs, sp.lifetime);
            WritePod(ofs, sp.baseColor);
        }
    }

    return ofs.good();
}
#endif

// 保存済み .trp ファイルからフレーム列と効果音フラグを復元（Web環境ではスキップ）。
#ifdef __EMSCRIPTEN__
bool ReplayData::LoadFromFile(const std::string&) {
    return false;
}
#else
bool ReplayData::LoadFromFile(const std::string& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t frameCount = 0;
    if (!ReadPod(ifs, magic) || !ReadPod(ifs, version) || !ReadPod(ifs, frameCount)) {
        return false;
    }
    if (magic != kReplayMagic || version != kReplayVersion || frameCount == 0 || frameCount > kMaxFrames) {
        return false;
    }

    std::vector<ReplayFrame> loaded;
    loaded.reserve(frameCount);

    for (std::uint32_t fi = 0; fi < frameCount; ++fi) {
        ReplayFrame f;
        std::int32_t stageIdx = 0;
        std::int32_t lives = 0;
        std::int32_t mode = 0;
        std::int32_t state = 0;
        if (!ReadPod(ifs, stageIdx) || !ReadPod(ifs, lives) ||
            !ReadPod(ifs, mode) || !ReadPod(ifs, state) ||
            !ReadPod(ifs, f.simTime) || !ReadPod(ifs, f.sfxFlags) ||
            !ReadString(ifs, f.stageName) || !ReadString(ifs, f.winnerName) ||
            !ifs.read(f.grid.data(), static_cast<std::streamsize>(f.grid.size()))) {
            return false;
        }
        f.stageIndex = stageIdx;
        f.lives = lives;
        f.gameMode = mode;
        f.gameState = state;

        std::uint32_t tCount = 0;
        if (!ReadPod(ifs, tCount) || tCount > 64) {
            return false;
        }
        f.tanks.resize(tCount);
        for (ReplayTankSnap& t : f.tanks) {
            std::int32_t spec = -1;
            std::uint8_t alive = 0;
            std::uint8_t stealth = 0;
            if (!ReadPod(ifs, t.pos) || !ReadPod(ifs, t.bodyAngle) || !ReadPod(ifs, t.turretAngle) ||
                !ReadPod(ifs, t.radius) || !ReadPod(ifs, t.bodyLength) || !ReadPod(ifs, t.bodyWidth) ||
                !ReadPod(ifs, t.bodyColor) || !ReadPod(ifs, t.turretColor) || !ReadPod(ifs, t.treadColor) ||
                !ReadPod(ifs, spec) || !ReadPod(ifs, alive) || !ReadPod(ifs, stealth) ||
                !ReadString(ifs, t.displayName) || !ReadString(ifs, t.comment)) {
                return false;
            }
            t.specIndex = spec;
            t.alive = (alive != 0);
            t.isStealth = (stealth != 0);
        }

        std::uint32_t bCount = 0;
        if (!ReadPod(ifs, bCount) || bCount > 512) {
            return false;
        }
        f.bullets.resize(bCount);
        for (Bullet& b : f.bullets) {
            std::int32_t bounces = 0;
            std::uint8_t hs = 0;
            if (!ReadPod(ifs, b.pos) || !ReadPod(ifs, b.radius) || !ReadPod(ifs, bounces) || !ReadPod(ifs, hs)) {
                return false;
            }
            b.bouncesRemaining = bounces;
            b.highSpeed = (hs != 0);
            b.active = true;
        }

        std::uint32_t mCount = 0;
        if (!ReadPod(ifs, mCount) || mCount > 128) {
            return false;
        }
        f.bombs.resize(mCount);
        for (Bomb& m : f.bombs) {
            if (!ReadPod(ifs, m.pos) || !ReadPod(ifs, m.radius) ||
                !ReadPod(ifs, m.blastRadius) || !ReadPod(ifs, m.fuseTimer)) {
                return false;
            }
            m.active = true;
        }

        std::uint32_t eCount = 0;
        if (!ReadPod(ifs, eCount) || eCount > 128) {
            return false;
        }
        f.explosions.resize(eCount);
        for (Explosion& e : f.explosions) {
            if (!ReadPod(ifs, e.pos) || !ReadPod(ifs, e.maxRadius) ||
                !ReadPod(ifs, e.timer) || !ReadPod(ifs, e.duration)) {
                return false;
            }
        }

        std::uint32_t trCount = 0;
        if (!ReadPod(ifs, trCount) || trCount > 2048) {
            return false;
        }
        f.treadMarks.resize(trCount);
        for (TreadMark& tr : f.treadMarks) {
            if (!ReadPod(ifs, tr.pos) || !ReadPod(ifs, tr.angle) ||
                !ReadPod(ifs, tr.age) || !ReadPod(ifs, tr.lifetime)) {
                return false;
            }
        }

        std::uint32_t sCount = 0;
        if (!ReadPod(ifs, sCount) || sCount > 2048) {
            return false;
        }
        f.smokeParticles.resize(sCount);
        for (SmokeParticle& sp : f.smokeParticles) {
            if (!ReadPod(ifs, sp.pos) || !ReadPod(ifs, sp.radius) ||
                !ReadPod(ifs, sp.growRate) || !ReadPod(ifs, sp.age) ||
                !ReadPod(ifs, sp.lifetime) || !ReadPod(ifs, sp.baseColor)) {
                return false;
            }
        }

        loaded.push_back(std::move(f));
    }

    frames_ = std::move(loaded);
    return true;
}
#endif

void ReplayPlayer::Load(const ReplayData& data, const std::string& sourceLabel) {
    data_ = data;
    sourceLabel_ = sourceLabel;
    frameCursor_ = 0.0;
    lastPlayedFrame_ = -1;
    paused_ = false;
    speed_ = 1.0f;
}

bool ReplayPlayer::LoadFile(const std::string& path) {
    ReplayData loaded;
    if (!loaded.LoadFromFile(path)) {
        return false;
    }
    Load(loaded, path);
    return true;
}

void ReplayPlayer::TriggerFrameSfx(std::uint32_t flags, SoundSystem& audio) const {
    if ((flags & kSfxShoot) != 0u) {
        audio.Play(SoundId::Shoot);
    }
    if ((flags & kSfxBounce) != 0u) {
        audio.Play(SoundId::Bounce);
    }
    if ((flags & kSfxExplosion) != 0u) {
        audio.Play(SoundId::Explosion);
    }
    if ((flags & kSfxPlaceMine) != 0u) {
        audio.Play(SoundId::PlaceMine);
    }
    if ((flags & kSfxClear) != 0u) {
        audio.Play(SoundId::Clear);
    }
}

// キー入力（一時停止・1秒シーク・倍速切替）に応じてフレーム進行と効果音トリガーを制御。
void ReplayPlayer::Update(float dt, SoundSystem& audio) {
    if (data_.Empty()) {
        return;
    }

    if (IsKeyPressed(KEY_SPACE)) {
        paused_ = !paused_;
    }
    if (IsKeyPressed(KEY_RIGHT)) {
        frameCursor_ = std::min(static_cast<double>(data_.FrameCount() - 1), frameCursor_ + 60.0);
        lastPlayedFrame_ = static_cast<int>(frameCursor_);
    }
    if (IsKeyPressed(KEY_LEFT)) {
        frameCursor_ = std::max(0.0, frameCursor_ - 60.0);
        lastPlayedFrame_ = static_cast<int>(frameCursor_);
    }
    if (IsKeyPressed(KEY_UP)) {
        speed_ = (speed_ < 0.75f) ? 1.0f : 2.0f;
    }
    if (IsKeyPressed(KEY_DOWN)) {
        speed_ = (speed_ > 1.5f) ? 1.0f : 0.5f;
    }

    if (!paused_) {
        const double maxIdx = static_cast<double>(data_.FrameCount() - 1);
        frameCursor_ += static_cast<double>(dt) * 60.0 * static_cast<double>(speed_);
        if (frameCursor_ >= maxIdx) {
            frameCursor_ = maxIdx;
            paused_ = true;
        }
    }

    const int curFrame = static_cast<int>(frameCursor_);
    if (curFrame != lastPlayedFrame_) {
        if (curFrame > lastPlayedFrame_ && lastPlayedFrame_ >= 0 && (curFrame - lastPlayedFrame_) <= 8) {
            for (int f = lastPlayedFrame_ + 1; f <= curFrame; ++f) {
                TriggerFrameSfx(data_.Frames()[static_cast<std::size_t>(f)].sfxFlags, audio);
            }
        } else {
            TriggerFrameSfx(data_.Frames()[static_cast<std::size_t>(curFrame)].sfxFlags, audio);
        }
        lastPlayedFrame_ = curFrame;
    }
}

// 現在のリプレイフレーム（地形・戦車・弾・地雷・煙・リプレイ操作HUD）を描画。
void ReplayPlayer::Draw() const {
    ClearBackground(Color{230, 224, 210, 255});

    if (data_.Empty()) {
        const char* msg = "No replay data available.";
        const int w = MeasureText(msg, 22);
        DrawText(msg, (kScreenWidth - w) / 2, kScreenHeight / 2 - 12, 22, DARKGRAY);
        return;
    }

    const std::size_t idx = std::min(data_.FrameCount() - 1, static_cast<std::size_t>(std::max(0.0, frameCursor_)));
    const ReplayFrame& f = data_.Frames()[idx];

    const Color gridColor = Color{216, 209, 194, 255};
    for (int x = static_cast<int>(kTileSize); x < kScreenWidth; x += static_cast<int>(kTileSize)) {
        DrawLine(x, 0, x, kScreenHeight, gridColor);
    }
    for (int y = static_cast<int>(kTileSize); y < kScreenHeight; y += static_cast<int>(kTileSize)) {
        DrawLine(0, y, kScreenWidth, y, gridColor);
    }

    // Pits beneath treads.
    for (int r = 0; r < kGridRows; ++r) {
        for (int c = 0; c < kGridCols; ++c) {
            if (f.grid[static_cast<std::size_t>(r * kGridCols + c)] == 'O') {
                Obstacle obs{Rectangle{static_cast<float>(c) * kTileSize, static_cast<float>(r) * kTileSize,
                                       kTileSize, kTileSize}, TileType::Pit, false};
                obs.Draw();
            }
        }
    }

    for (const TreadMark& mark : f.treadMarks) {
        mark.Draw();
    }

    for (int r = 0; r < kGridRows; ++r) {
        for (int c = 0; c < kGridCols; ++c) {
            const char ch = f.grid[static_cast<std::size_t>(r * kGridCols + c)];
            if (ch == '#' || ch == 'B') {
                Obstacle obs{Rectangle{static_cast<float>(c) * kTileSize, static_cast<float>(r) * kTileSize,
                                       kTileSize, kTileSize},
                             (ch == '#') ? TileType::Solid : TileType::Destructible, false};
                obs.Draw();
            }
        }
    }

    for (const ReplayTankSnap& t : f.tanks) {
        if (!t.alive) {
            DrawReplayTank(t);
        }
    }
    for (const Bomb& m : f.bombs) {
        m.Draw();
    }
    for (const ReplayTankSnap& t : f.tanks) {
        if (t.alive) {
            DrawReplayTank(t);
        }
    }
    for (const Bullet& b : f.bullets) {
        b.Draw();
    }
    for (const SmokeParticle& sp : f.smokeParticles) {
        sp.Draw();
    }
    for (const Explosion& e : f.explosions) {
        e.Draw();
    }

    if (f.gameState != static_cast<int>(GameState::Playing)) {
        DrawRectangle(0, 0, kScreenWidth, kScreenHeight, Color{0, 0, 0, 95});
        std::string title = (f.gameState == static_cast<int>(GameState::Victory))
            ? (f.winnerName.empty() ? "STAGE CLEAR!" : (f.winnerName + " WINS!"))
            : ((f.gameState == static_cast<int>(GameState::StageFailed)) ? "TANK DESTROYED" : "GAME OVER");
        const int tw = MeasureText(title.c_str(), 44);
        DrawText(title.c_str(), (kScreenWidth - tw) / 2, kScreenHeight / 2 - 28, 44, GOLD);
    }

    // Sleek Replay HUD bars.
    DrawRectangle(0, 0, kScreenWidth, 34, Color{20, 26, 36, 210});
    DrawRectangle(0, kScreenHeight - 36, kScreenWidth, 36, Color{20, 26, 36, 215});

    std::ostringstream speedOss;
    speedOss << std::fixed << std::setprecision(1) << speed_ << "x";
    const std::string header = "REPLAY (60FPS)  [" + std::to_string(f.stageIndex + 1) + "] " + f.stageName;
    DrawText(header.c_str(), 12, 10, 14, Color{135, 225, 255, 255});
    const std::string status = (paused_ ? "PAUSED  " : "PLAY  ") + speedOss.str() + "  " +
                               FormatTime(f.simTime) + " / " +
                               FormatTime(static_cast<float>(data_.FrameCount()) / 60.0f);
    const int sw = MeasureText(status.c_str(), 14);
    DrawText(status.c_str(), kScreenWidth - sw - 12, 10, 14, RAYWHITE);

    // Timeline progress bar.
    const int barX = 14;
    const int barY = kScreenHeight - 30;
    const int barW = kScreenWidth - 28;
    const int barH = 6;
    const float progress = (data_.FrameCount() > 1)
        ? static_cast<float>(idx) / static_cast<float>(data_.FrameCount() - 1)
        : 1.0f;
    DrawRectangle(barX, barY, barW, barH, Color{70, 82, 98, 220});
    DrawRectangle(barX, barY, static_cast<int>(static_cast<float>(barW) * progress), barH, Color{120, 220, 255, 255});

    const char* hint = "Space:Pause/Play  Left/Right:+/-1s  Up/Down:Speed(0.5x/1x/2x)  P/Esc:Exit Replay";
    const int hw = MeasureText(hint, 13);
    DrawText(hint, (kScreenWidth - hw) / 2, kScreenHeight - 19, 13, Color{225, 232, 240, 255});
}
