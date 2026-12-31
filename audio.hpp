// audio.hpp: プロシージャル効果音（多重同時再生）と 6トラックリアルタイム合成 BGM システムの宣言。
#pragma once

#include "raylib.h"

#include <array>
#include <atomic>
#include <cstddef>

// 効果音の種別（発射・跳弾・爆発・地雷設置・ステージクリア）。
enum class SoundId {
    Shoot = 0,
    Bounce,
    Explosion,
    PlaceMine,
    Clear,
    Count
};

// Lock-free main-thread -> audio-thread controls for the 6-track interactive BGM stream.
extern std::atomic<float> g_targetGains[6];
extern std::atomic<bool> g_isPausedThinking;

// 外部ファイルを使わずコード生成波形を再生する音響管理クラス。
class SoundSystem {
public:
    static constexpr int kSoundCount = static_cast<int>(SoundId::Count);
    static constexpr int kAliasCount = 5; // 1 master + 5 aliases = 6 concurrent voices per sound
    static constexpr int kBgmTrackCount = 6;

    SoundSystem() = default;
    ~SoundSystem();

    SoundSystem(const SoundSystem&) = delete;
    SoundSystem& operator=(const SoundSystem&) = delete;

    void Init();
    void EnsureUnlocked();
    void Shutdown();

    void Play(SoundId id);
    void SetBgmMix(const std::array<float, kBgmTrackCount>& targetGains, bool pausedThinking, bool active);
    std::array<float, kBgmTrackCount> GetCurrentBgmGains() const;

    void ToggleMute();
    bool IsMuted() const { return muted_; }
    bool IsReady() const { return initialized_; }

private:
    struct SoundBank {
        Sound master{};
        std::array<Sound, kAliasCount> aliases{};
        int nextVoice = 0;
        bool loaded = false;
    };

    std::array<SoundBank, kSoundCount> banks_{};
    AudioStream bgmStream_{};
    bool bgmStreamLoaded_ = false;

    bool initialized_ = false;
    bool muted_ = false;

    void LoadBank(SoundId id, const short* samples, std::size_t sampleCount, float volume);
};
