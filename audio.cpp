// audio.cpp: プロシージャル効果音5種（44100Hz/16bit/モノラル）と BPM 136 6トラックリアルタイムBGM合成の実装。
#include "audio.hpp"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

std::atomic<float> g_targetGains[6] = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f
};
std::atomic<bool> g_isPausedThinking{false};

namespace {

constexpr int kSampleRate = 44100;
constexpr float kTwoPi = 6.28318530718f;
constexpr float kBgmBpm = 136.0f;
constexpr int kBgmSteps = 64; // 4 bars x 16 sixteenth-notes
constexpr float kBgmStepSeconds = 60.0f / (kBgmBpm * 4.0f);
constexpr float kBgmGainSmooth = 0.0005f;
constexpr float kBgmDrive = 1.15f;
constexpr float kBgmMasterOut = 0.34f;

std::atomic<float> g_currentGains[6] = {
    0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f
};
std::atomic<bool> g_bgmActive{false};

// Audio-thread-only POD state (zero heap allocation, zero mutexes).
struct BgmSynthState {
    double clockSeconds = 0.0;
    float currentGains[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float phaseBass = 0.0f;
    float phaseArp = 0.0f;
    float phaseSniper = 0.0f;
    float phaseTheremin = 0.0f;
    float phaseLfo = 0.0f;
    float thereminFreq = 440.0f;
    float phaseBossA = 0.0f;
    float phaseBossB = 0.0f;
    float phaseBossC = 0.0f;
    float phaseKick = 0.0f;
    float snareHpPrev = 0.0f;
    std::uint32_t rngState = 0x13579BDFu;
};

BgmSynthState g_synth{};

// Lock-free fast PRNG returning [-1.0, 1.0].
inline float FastNoise(std::uint32_t& state) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(static_cast<std::int32_t>(state)) * (1.0f / 2147483648.0f);
}

inline float ClampSample(float x) {
    return std::max(-1.0f, std::min(x, 1.0f));
}

inline short ToInt16(float x) {
    return static_cast<short>(ClampSample(x) * 32767.0f);
}

inline float MidiToFreq(int midi) {
    return 440.0f * std::pow(2.0f, static_cast<float>(midi - 69) / 12.0f);
}

inline float TriangleWave(float phase01) {
    const float p = phase01 - std::floor(phase01);
    return 4.0f * std::fabs(p - 0.5f) - 1.0f;
}

inline float PulseWave(float phase01, float duty) {
    const float p = phase01 - std::floor(phase01);
    return (p < duty) ? 1.0f : -1.0f;
}

inline float SawWave(float phase01) {
    const float p = phase01 - std::floor(phase01);
    return 2.0f * p - 1.0f;
}

// Musical patterns in D minor so all 6 vertical tracks harmonize seamlessly.
constexpr int kTrack0Bass[32] = {
    38, 41, 45, 43,  38, 41, 45, 48,
    36, 40, 43, 40,  36, 40, 45, 43,
    34, 38, 41, 38,  34, 38, 43, 41,
    33, 37, 40, 43,  45, 43, 40, 37
};

constexpr float kTrack1Snare[64] = {
    0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.0f, 0.22f, 0.18f, 0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.0f, 0.30f, 0.24f,
    0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.0f, 0.22f, 0.18f, 0.58f, 0.25f, 0.42f, 0.22f, 0.95f, 0.30f, 0.48f, 0.28f,
    0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.0f, 0.22f, 0.18f, 0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.0f, 0.30f, 0.24f,
    0.50f, 0.0f, 0.22f, 0.0f, 0.90f, 0.22f, 0.40f, 0.22f, 0.65f, 0.32f, 0.52f, 0.32f, 1.00f, 0.45f, 0.60f, 0.35f
};

constexpr int kTrack2Arp[64] = {
    62, 65, 69, 74, 62, 65, 69, 72,  62, 65, 69, 74, 72, 69, 65, 64,
    60, 64, 67, 72, 60, 64, 67, 70,  60, 64, 67, 72, 70, 67, 64, 62,
    58, 62, 65, 70, 58, 62, 65, 69,  58, 62, 65, 70, 69, 65, 62, 60,
    57, 61, 64, 69, 57, 61, 64, 67,  61, 64, 67, 69, 73, 69, 64, 61
};

// Track 3 (Green sniper alert): sharp square-wave octave stabs (-1 = rest).
constexpr int kTrack3Sniper[64] = {
    74, -1, 62, -1, 74, 74, -1, -1,  77, -1, 65, -1, 76, -1, 64, -1,
    72, -1, 60, -1, 72, 72, -1, -1,  74, -1, 62, -1, 72, -1, 60, -1,
    70, -1, 58, -1, 70, 70, -1, -1,  74, -1, 62, -1, 72, -1, 60, -1,
    73, -1, 61, -1, 76, -1, 64, -1,  81, -1, 69, -1, -1, -1, -1, -1
};

// Track 4 (White stealth / LLM thinking): eerie chromatic theremin targets.
constexpr int kTrack4Theremin[8] = {
    69, 70, 68, 75, 74, 69, 70, 63
};

// Track 5 (Black boss): chromatic dissonant chord roots & lead.
constexpr int kTrack5BossRoot[8] = {
    38, 39, 38, 44, 34, 35, 33, 39
};

// オーディオコールバック: 動的確保・mutex なしで6トラックをリアルタイム合成し tanh でソフトクリップ。
void BgmAudioCallback(void* bufferData, unsigned int frames) {
    short* out = static_cast<short*>(bufferData);
    if (!g_bgmActive.load(std::memory_order_acquire)) {
        std::memset(out, 0, static_cast<std::size_t>(frames) * sizeof(short));
        return;
    }

    float targets[6];
    for (int t = 0; t < 6; ++t) {
        targets[t] = g_targetGains[t].load(std::memory_order_relaxed);
    }
    const bool pausedThinking = g_isPausedThinking.load(std::memory_order_relaxed);
    // Duck Track 1 (snare) automatically to 0.15 during LLM thinking pause.
    if (pausedThinking && targets[1] > 0.15f) {
        targets[1] = 0.15f;
    }

    constexpr float invSampleRate = 1.0f / static_cast<float>(kSampleRate);
    constexpr double loopSeconds = static_cast<double>(kBgmSteps) * static_cast<double>(kBgmStepSeconds);

    BgmSynthState& s = g_synth;
    for (unsigned int i = 0; i < frames; ++i) {
        // Click-free per-sample exponential gain smoothing.
        for (int t = 0; t < 6; ++t) {
            s.currentGains[t] += (targets[t] - s.currentGains[t]) * kBgmGainSmooth;
        }

        const float tSec = static_cast<float>(s.clockSeconds);
        int step = static_cast<int>(tSec / kBgmStepSeconds);
        if (step >= kBgmSteps) {
            step = kBgmSteps - 1;
        }
        const float stepLocal = tSec - static_cast<float>(step) * kBgmStepSeconds;

        // Track 0: Minor walking triangle-wave bassline (always ON during combat).
        const int bassIdx = step / 2;
        const float bassLocal = tSec - static_cast<float>(bassIdx * 2) * kBgmStepSeconds;
        s.phaseBass += MidiToFreq(kTrack0Bass[bassIdx]) * invSampleRate;
        if (s.phaseBass >= 1.0f) s.phaseBass -= std::floor(s.phaseBass);
        const float bassEnv = std::min(1.0f, bassLocal / 0.006f) * std::exp(-bassLocal * 6.5f);
        const float track0 = TriangleWave(s.phaseBass) * 0.56f * bassEnv;

        // Track 1: Marching snare (white noise burst + subtle tonal snap).
        float track1 = 0.0f;
        const float snareAmp = kTrack1Snare[step];
        if (snareAmp > 0.0f) {
            const float white = FastNoise(s.rngState);
            const float hp = white - s.snareHpPrev * 0.70f;
            s.snareHpPrev = white;
            const float snap = std::sin(kTwoPi * 215.0f * stepLocal) * std::exp(-stepLocal * 44.0f);
            track1 = (hp * 0.36f + snap * 0.18f) * snareAmp * std::exp(-stepLocal * 28.0f);
        }

        // Track 2: Tense 16th-note arpeggio (25% duty pulse wave).
        s.phaseArp += MidiToFreq(kTrack2Arp[step]) * invSampleRate;
        if (s.phaseArp >= 1.0f) s.phaseArp -= std::floor(s.phaseArp);
        const float arpEnv = std::min(1.0f, stepLocal / 0.003f) * std::exp(-stepLocal * 15.0f);
        const float track2 = PulseWave(s.phaseArp, 0.25f) * 0.22f * arpEnv;

        // Track 3: Sniper alert lead (sharp square-wave octave phrases).
        float track3 = 0.0f;
        const int snNote = kTrack3Sniper[step];
        if (snNote > 0) {
            s.phaseSniper += MidiToFreq(snNote) * invSampleRate;
            if (s.phaseSniper >= 1.0f) s.phaseSniper -= std::floor(s.phaseSniper);
            const float snEnv = std::min(1.0f, stepLocal / 0.003f) * std::exp(-stepLocal * 11.5f);
            track3 = PulseWave(s.phaseSniper, 0.50f) * 0.23f * snEnv;
        }

        // Track 4: Stealth / thinking theremin (sine + slow LFO vibrato + smooth glide).
        const float targetThereminFreq = MidiToFreq(kTrack4Theremin[step / 8]);
        s.thereminFreq += (targetThereminFreq - s.thereminFreq) * 0.00045f;
        s.phaseLfo += 4.8f * invSampleRate;
        if (s.phaseLfo >= 1.0f) s.phaseLfo -= std::floor(s.phaseLfo);
        const float vibrato = 1.0f + 0.022f * std::sin(kTwoPi * s.phaseLfo);
        s.phaseTheremin += (s.thereminFreq * vibrato) * invSampleRate;
        if (s.phaseTheremin >= 1.0f) s.phaseTheremin -= std::floor(s.phaseTheremin);
        const float lfoTremolo = 0.78f + 0.22f * std::sin(kTwoPi * (s.phaseLfo * 0.5f));
        const float track4 = std::sin(kTwoPi * s.phaseTheremin) * 0.26f * lfoTremolo;

        // Track 5: Boss chromatic dissonant chord + heavy sub-bass sine kick.
        const int bRoot = kTrack5BossRoot[step / 8];
        s.phaseBossA += MidiToFreq(bRoot + 12) * invSampleRate;
        s.phaseBossB += MidiToFreq(bRoot + 18) * invSampleRate; // tritone
        s.phaseBossC += MidiToFreq(bRoot + 19 + (step % 2)) * invSampleRate; // chromatic bite
        if (s.phaseBossA >= 1.0f) s.phaseBossA -= std::floor(s.phaseBossA);
        if (s.phaseBossB >= 1.0f) s.phaseBossB -= std::floor(s.phaseBossB);
        if (s.phaseBossC >= 1.0f) s.phaseBossC -= std::floor(s.phaseBossC);
        const float chordGate = (step % 4 == 0 || step % 8 == 6) ? 1.0f : 0.35f;
        const float chordEnv = std::exp(-stepLocal * 9.0f) * chordGate;
        const float bossChord = (SawWave(s.phaseBossA) * 0.38f +
                                 SawWave(s.phaseBossB) * 0.34f +
                                 PulseWave(s.phaseBossC, 0.5f) * 0.28f) * 0.26f * chordEnv;

        float bossKick = 0.0f;
        if (step % 4 == 0 || step % 16 == 14) {
            const float kf = 36.0f + 108.0f * std::exp(-stepLocal * 30.0f);
            s.phaseKick += kf * invSampleRate;
            if (s.phaseKick >= 1.0f) s.phaseKick -= std::floor(s.phaseKick);
            bossKick = std::tanh(std::sin(kTwoPi * s.phaseKick) * 1.6f) * 0.54f * std::exp(-stepLocal * 13.0f);
        } else {
            s.phaseKick = 0.0f;
        }
        const float track5 = bossChord + bossKick;

        const float mix =
            track0 * s.currentGains[0] +
            track1 * s.currentGains[1] +
            track2 * s.currentGains[2] +
            track3 * s.currentGains[3] +
            track4 * s.currentGains[4] +
            track5 * s.currentGains[5];

        out[i] = ToInt16(std::tanh(mix * kBgmDrive) * kBgmMasterOut);

        s.clockSeconds += static_cast<double>(invSampleRate);
        if (s.clockSeconds >= loopSeconds) {
            s.clockSeconds -= loopSeconds;
        }
    }

    for (int t = 0; t < 6; ++t) {
        g_currentGains[t].store(s.currentGains[t], std::memory_order_relaxed);
    }
}

// 発射音（矩形波ピッチ急降下＋ノイズ）を生成。
std::vector<short> GenerateShootWave() {
    constexpr float kDuration = 0.16f;
    const std::size_t count = static_cast<std::size_t>(kSampleRate * kDuration);
    std::vector<short> samples(count, 0);

    std::mt19937 rng(1001);
    std::uniform_real_distribution<float> noiseDist(-1.0f, 1.0f);

    float phase = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        const float norm = t / kDuration;
        const float freq = 75.0f + 345.0f * std::exp(-norm * 6.5f);
        phase += freq / static_cast<float>(kSampleRate);
        if (phase >= 1.0f) phase -= std::floor(phase);
        const float square = (phase < 0.5f) ? 1.0f : -1.0f;
        const float noise = noiseDist(rng);
        const float attack = std::min(1.0f, t / 0.002f);
        samples[i] = ToInt16(square * 0.42f * attack * std::exp(-norm * 6.0f) +
                             noise * 0.52f * attack * std::exp(-norm * 13.0f));
    }
    return samples;
}

// 跳弾音（高音サイン波ピッチ上昇）を生成。
std::vector<short> GenerateBounceWave() {
    constexpr float kDuration = 0.11f;
    const std::size_t count = static_cast<std::size_t>(kSampleRate * kDuration);
    std::vector<short> samples(count, 0);

    float phase = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        const float norm = t / kDuration;
        const float freq = 950.0f + 1000.0f * std::pow(norm, 0.7f);
        phase += kTwoPi * freq / static_cast<float>(kSampleRate);
        const float env = std::min(1.0f, t / 0.002f) * std::exp(-norm * 9.0f);
        samples[i] = ToInt16((std::sin(phase) + 0.22f * std::sin(phase * 2.0f)) * 0.55f * env);
    }
    return samples;
}

// 爆発音（低音強調＋減衰ホワイトノイズ）を生成。
std::vector<short> GenerateExplosionWave() {
    constexpr float kDuration = 0.65f;
    const std::size_t count = static_cast<std::size_t>(kSampleRate * kDuration);
    std::vector<short> samples(count, 0);

    std::mt19937 rng(2002);
    std::uniform_real_distribution<float> noiseDist(-1.0f, 1.0f);

    float lpState = 0.0f;
    float subPhase = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        const float norm = t / kDuration;
        const float cutoffHz = 85.0f + 215.0f * std::exp(-norm * 3.5f);
        const float alpha = ClampSample(1.0f - std::exp(-kTwoPi * cutoffHz / static_cast<float>(kSampleRate)));
        const float white = noiseDist(rng);
        lpState += alpha * (white - lpState);
        const float subFreq = 32.0f + 78.0f * std::exp(-norm * 5.0f);
        subPhase += kTwoPi * subFreq / static_cast<float>(kSampleRate);
        const float attack = std::min(1.0f, t / 0.004f);
        const float raw = lpState * 2.1f * attack * std::exp(-norm * 4.2f) +
                          std::sin(subPhase) * 0.62f * attack * std::exp(-norm * 5.5f) +
                          white * 0.28f * attack * std::exp(-norm * 24.0f);
        samples[i] = ToInt16(std::tanh(raw * 1.15f) * 0.85f);
    }
    return samples;
}

// 地雷設置音（短い2音電子ビープ）を生成。
std::vector<short> GeneratePlaceMineWave() {
    constexpr float kDuration = 0.18f;
    const std::size_t count = static_cast<std::size_t>(kSampleRate * kDuration);
    std::vector<short> samples(count, 0);

    float phase = 0.0f;
    for (std::size_t i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        float freq = 0.0f;
        float env = 0.0f;
        if (t < 0.058f) {
            freq = 1320.0f;
            env = std::min(1.0f, t / 0.003f) * std::min(1.0f, (1.0f - t / 0.058f) / 0.15f);
        } else if (t >= 0.088f && t < 0.165f) {
            freq = 1760.0f;
            const float lt = t - 0.088f;
            env = std::min(1.0f, lt / 0.003f) * std::min(1.0f, (1.0f - lt / 0.077f) / 0.18f);
        }
        if (freq > 0.0f) {
            phase += kTwoPi * freq / static_cast<float>(kSampleRate);
            const float tone = std::sin(phase) + 0.18f * ((std::sin(phase) >= 0.0f) ? 1.0f : -1.0f);
            samples[i] = ToInt16(tone * 0.42f * env);
        }
    }
    return samples;
}

// ステージクリア音（ド・ミ・ソ・ドのアルペジオ）を生成。
std::vector<short> GenerateClearWave() {
    constexpr float kDuration = 0.85f;
    const std::size_t count = static_cast<std::size_t>(kSampleRate * kDuration);
    std::vector<short> samples(count, 0);

    struct Note {
        float freq;
        float start;
        float length;
    };
    constexpr Note kNotes[4] = {
        {523.25f, 0.00f, 0.65f},
        {659.25f, 0.12f, 0.60f},
        {783.99f, 0.24f, 0.56f},
        {1046.50f, 0.36f, 0.49f}
    };

    for (std::size_t i = 0; i < count; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(kSampleRate);
        float mix = 0.0f;
        for (const Note& note : kNotes) {
            if (t >= note.start && t < note.start + note.length) {
                const float lt = t - note.start;
                const float norm = lt / note.length;
                const float attack = std::min(1.0f, lt / 0.012f);
                const float decay = std::exp(-norm * 2.8f);
                const float phase = kTwoPi * note.freq * lt;
                const float tri = TriangleWave(note.freq * lt);
                mix += (0.72f * std::sin(phase) + 0.28f * tri) * 0.30f * attack * decay;
            }
        }
        samples[i] = ToInt16(std::tanh(mix));
    }
    return samples;
}

} // namespace

SoundSystem::~SoundSystem() {
    Shutdown();
}

// 波形からマスター Sound と5個のエイリアスを作成（最大6音同時再生）し、元 Wave を解放。
void SoundSystem::LoadBank(SoundId id, const short* samples, std::size_t sampleCount, float volume) {
    if (samples == nullptr || sampleCount == 0) {
        return;
    }

    SoundBank& bank = banks_[static_cast<std::size_t>(id)];
    const std::size_t byteSize = sampleCount * sizeof(short);

    Wave wave{};
    wave.frameCount = static_cast<unsigned int>(sampleCount);
    wave.sampleRate = static_cast<unsigned int>(kSampleRate);
    wave.sampleSize = 16;
    wave.channels = 1;
    wave.data = MemAlloc(static_cast<unsigned int>(byteSize));
    if (wave.data == nullptr) {
        return;
    }
    std::memcpy(wave.data, samples, byteSize);

    bank.master = LoadSoundFromWave(wave);
    UnloadWave(wave);

    SetSoundVolume(bank.master, volume);
    for (Sound& alias : bank.aliases) {
        alias = LoadSoundAlias(bank.master);
        SetSoundVolume(alias, volume);
    }
    bank.nextVoice = 0;
    bank.loaded = true;
}

// オーディオデバイス初期化、5種の効果音生成、および BGM ストリーム再生開始。
void SoundSystem::Init() {
    if (initialized_) {
        return;
    }

    InitAudioDevice();
    if (!IsAudioDeviceReady()) {
        return;
    }

    const std::vector<short> shoot = GenerateShootWave();
    const std::vector<short> bounce = GenerateBounceWave();
    const std::vector<short> explosion = GenerateExplosionWave();
    const std::vector<short> placeMine = GeneratePlaceMineWave();
    const std::vector<short> clear = GenerateClearWave();

    LoadBank(SoundId::Shoot, shoot.data(), shoot.size(), 0.45f);
    LoadBank(SoundId::Bounce, bounce.data(), bounce.size(), 0.40f);
    LoadBank(SoundId::Explosion, explosion.data(), explosion.size(), 0.65f);
    LoadBank(SoundId::PlaceMine, placeMine.data(), placeMine.size(), 0.50f);
    LoadBank(SoundId::Clear, clear.data(), clear.size(), 0.55f);

    // Initialize real-time 6-track interactive BGM AudioStream.
    g_synth = BgmSynthState{};
    for (int t = 0; t < kBgmTrackCount; ++t) {
        g_targetGains[t].store(0.0f, std::memory_order_relaxed);
        g_currentGains[t].store(0.0f, std::memory_order_relaxed);
    }
    g_isPausedThinking.store(false, std::memory_order_relaxed);
    g_bgmActive.store(true, std::memory_order_release);

    SetAudioStreamBufferSizeDefault(2048);
    bgmStream_ = LoadAudioStream(static_cast<unsigned int>(kSampleRate), 16, 1);
    SetAudioStreamCallback(bgmStream_, BgmAudioCallback);
    PlayAudioStream(bgmStream_);
    bgmStreamLoaded_ = true;

    initialized_ = true;
}

// 最初のユーザー操作時にオーディオデバイス・WebAudio AudioContext・BGMストリームを有効化。
void SoundSystem::EnsureUnlocked() {
#ifdef __EMSCRIPTEN__
    EM_ASM({
        if (window.__tankResumeAudio) {
            window.__tankResumeAudio();
        }
    });
    if (!initialized_) {
        Init();
    }
    if (bgmStreamLoaded_ && !IsAudioStreamPlaying(bgmStream_)) {
        PlayAudioStream(bgmStream_);
    }
#else
    if (!initialized_) {
        Init();
    }
#endif
}

// BGM ストリーム停止・解放 → エイリアス解放 → マスター解放 → デバイス終了の順で安全に破棄。
void SoundSystem::Shutdown() {
    if (!initialized_) {
        return;
    }

    g_bgmActive.store(false, std::memory_order_release);
    if (bgmStreamLoaded_) {
        StopAudioStream(bgmStream_);
        UnloadAudioStream(bgmStream_);
        bgmStreamLoaded_ = false;
    }

    for (SoundBank& bank : banks_) {
        if (!bank.loaded) {
            continue;
        }
        for (Sound& alias : bank.aliases) {
            UnloadSoundAlias(alias);
        }
        UnloadSound(bank.master);
        bank.loaded = false;
    }

    CloseAudioDevice();
    initialized_ = false;
}

void SoundSystem::Play(SoundId id) {
    if (!initialized_ || muted_) {
        return;
    }
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kSoundCount) {
        return;
    }
    SoundBank& bank = banks_[static_cast<std::size_t>(idx)];
    if (!bank.loaded) {
        return;
    }

    constexpr int kTotalVoices = 1 + kAliasCount;
    const int voice = bank.nextVoice;
    bank.nextVoice = (bank.nextVoice + 1) % kTotalVoices;

    if (voice == 0) {
        PlaySound(bank.master);
    } else {
        PlaySound(bank.aliases[static_cast<std::size_t>(voice - 1)]);
    }
}

void SoundSystem::SetBgmMix(const std::array<float, kBgmTrackCount>& targetGains, bool pausedThinking, bool active) {
    g_isPausedThinking.store(pausedThinking, std::memory_order_relaxed);
    const bool enable = active && !muted_ && initialized_;
    for (int t = 0; t < kBgmTrackCount; ++t) {
        const float g = enable ? ClampSample(targetGains[static_cast<std::size_t>(t)]) : 0.0f;
        g_targetGains[t].store(g, std::memory_order_relaxed);
    }
}

std::array<float, SoundSystem::kBgmTrackCount> SoundSystem::GetCurrentBgmGains() const {
    std::array<float, kBgmTrackCount> out{};
    for (int t = 0; t < kBgmTrackCount; ++t) {
        out[static_cast<std::size_t>(t)] = g_currentGains[t].load(std::memory_order_relaxed);
    }
    return out;
}

void SoundSystem::ToggleMute() {
    muted_ = !muted_;
}
