// game.hpp: ゲーム本体の進行管理・物理判定・描画・API連携・リプレイ録画を統括する TankGame クラスの宣言。
#pragma once

#include "api_server.hpp"
#include "audio.hpp"
#include "replay.hpp"
#include "rl_policy.hpp"
#include "types.hpp"

#include <array>
#include <random>
#include <string>
#include <vector>

class TankGame {
public:
    TankGame();

    void InitAudio();
    bool StartApi(int port = 8765);
    void Shutdown();

    void SetGameMode(GameMode mode, int fighters = 2);
    void SetStepSync(bool enabled);
    bool StartReplayFromFile(const std::string& path);
    void SaveCurrentReplay(bool timestamped);
    void StartNewCampaign(int startStage = 0);
    void LoadStage(int index, bool preserveDefeatedEnemies = false);
    void Reset();
    void Update(float dt);
    void Draw() const;

private:
    // 音声・外部HTTP APIサーバー・リプレイ機能・強化学習裏ボスモデル
    SoundSystem audio_;
    ApiServer apiServer_;
    RlPolicyNet rlBossNet_;
    bool rlBossLoaded_ = false;

    // ステージ内エンティティ一覧（地形・戦車・弾・地雷・エフェクト）
    std::vector<Obstacle> obstacles_;
    std::vector<Tank> tanks_;
    std::vector<Bullet> bullets_;
    std::vector<Bomb> bombs_;
    std::vector<Explosion> explosions_;
    std::vector<TreadMark> treadMarks_;
    std::vector<SmokeParticle> smokeParticles_;

    std::mt19937 rng_;
    int nextTankId_ = 0;

    // キャンペーン進行・ゲームモード・状態フラグ
    GameMode gameMode_ = GameMode::Normal;
    int aiFighters_ = 2;
    GameState state_ = GameState::Playing;
    ControlMode controlMode_ = ControlMode::Tank;
    int currentStageIndex_ = 0;
    int lives_ = kInitialLives;
    // 同一ステージのリトライ時に撃破済みの CPU 敵スロットを保持するためのフラグ配列
    std::vector<bool> defeatedEnemySlots_;
    std::array<bool, 30> milestoneAwarded_{};
    bool lastClearGrantedLife_ = false;
    bool campaignCleared_ = false;
    float elapsedTime_ = 0.0f;
    std::string winnerName_;

    std::string statusToast_;
    float statusToastTimer_ = 0.0f;

    // Step-Sync 制御および 60FPS リプレイ録画・再生用状態
    bool stepSyncMode_ = false;
    float stepBudget_ = 0.0f;
    unsigned int frameSfxFlags_ = kSfxNone;
    ReplayData recorder_;
    ReplayPlayer replayPlayer_;
    bool inReplayMode_ = false;
    bool replaySavedForMatch_ = false;
    std::string lastReplayPath_;

    // タッチ操作（スマホ・タブレット向けバーチャルパッド）用状態
    struct TouchPointSnap {
        int id = -1;
        Vector2 pos = Vector2{0.0f, 0.0f};
    };
    bool touchControlsActive_ = false;
    std::vector<TouchPointSnap> prevTouches_;
    int moveTouchId_ = -1;
    Vector2 moveOrigin_ = Vector2{112.0f, 476.0f};
    Vector2 moveCurrent_ = Vector2{112.0f, 476.0f};
    Vector2 touchMoveVec_ = Vector2{0.0f, 0.0f};
    int aimTouchId_ = -1;
    Vector2 aimOrigin_ = Vector2{636.0f, 476.0f};
    Vector2 aimCurrent_ = Vector2{636.0f, 476.0f};
    bool touchAimActive_ = false;
    float touchAimAngle_ = 0.0f;
    bool touchFireQueued_ = false;
    int mineTouchId_ = -1;
    bool touchMineQueued_ = false;
    float touchMineFlash_ = 0.0f;

    bool IsCampaignMode() const;
    void CycleGameMode();
    void TriggerRetryAction();
    void TriggerContinueAction();
    void UpdateTouchControls(float dt);
    void DrawTouchControls() const;
    const Tank* FindPlayerTank() const;
    Tank* FindTankById(int id);
    int CountAliveTanks() const;
    int CountAliveEnemies() const;
    int CountAliveExternalAIs() const;
    int CountActiveBullets(int ownerId) const;
    int CountActiveBombs(int ownerId) const;
    void UpdateInteractiveBgm();

    Tank CreateEnemyFromSpec(int specIndex, Vector2 pos);
    Tank CreateExternalFighter(int slot, Vector2 pos);
    Vector2 FindNearestOpenPos(Vector2 preferred) const;
    bool IsValidSpawnPos(Vector2 pos) const;
    bool DebugSpawnEnemy(int specIndex);

    // 外部API・各戦車の更新および1フレームシミュレーション処理
    void ApplyApiCommands();
    void UpdatePlayerTank(Tank& tank, float dt);
    void UpdateExternalAITank(Tank& tank, float dt);
    void UpdateExternalTacticalAI(Tank& tank, float dt);
    void UpdateRlBossTank(Tank& tank, float dt);
    void UpdateEnemyAI(Tank& tank, float dt);
    bool ReloadRlBossModel();
    void StepSimulation(float dt);
    void PlaySfx(SoundId id);
    ReplayFrame CaptureReplayFrame() const;
    std::string BuildStateJson() const;

    bool TryFireBullet(Tank& tank);
    bool TryPlaceBomb(Tank& tank);

    // 地形・地雷・戦車間の衝突判定と位置押し戻し
    bool OverlapsTankBlockingObstacle(Vector2 center, float radius) const;
    bool OverlapsBulletBlockingObstacle(const Vector2& center, float radius) const;
    bool IsNearActiveMine(Vector2 pos, float minDist, int ignoreOwnerId) const;
    void PushCircleOutOfRect(Vector2& center, float radius, const Rectangle& rect) const;
    void ResolveTankCollisions();

    // 敵AI・戦術AI向けのレイキャスト予測・回避・狙撃補助（実装は ai.cpp）
    Vector2 ComputeSteeredDirection(const Tank& tank, Vector2 desiredDir) const;
    bool ComputeBulletDodgeDir(const Tank& tank, Vector2& outDir) const;
    bool ComputeMineEscapeDir(const Tank& tank, Vector2& outDir) const;
    bool FindDetonatableMineAngle(const Tank& tank, Vector2 targetPos, float& outAngle) const;
    bool WouldHitDangerousMine(Vector2 origin, float angle, const Tank& shooter) const;
    bool HasDirectLineOfSight(Vector2 from, Vector2 to, float bulletRadius) const;
    int SimulateShotRay(Vector2 origin, float angle, int maxBounces, int shooterId, int targetId, float bulletRadius) const;
    bool FindRicochetAimAngle(const Tank& tank, const Tank& target, int maxBounces, float& outAngle) const;
    float RandFloat(float lo, float hi);

    void EmitTreadMark(Tank& tank);
    void SpawnMuzzleSmoke(const Tank& tank);
    void SpawnDeathSmoke(Vector2 pos);
    void KillTank(Tank& tank, bool playSfx);
    void EnterVictory(const std::string& winner);

    // 弾の反射・同期サブステップ更新（相殺含む）・地雷爆発・演出更新
    void ReflectBulletOffRect(Bullet& bullet, const Rectangle& rect) const;
    void UpdateBullets(float dt, std::vector<std::size_t>& detonations);
    void UpdateBombs(float dt, std::vector<std::size_t>& detonations);
    void ProcessDetonations(std::vector<std::size_t>& detonations);
    void UpdateExplosions(float dt);
    void UpdateTreadMarks(float dt);
    void UpdateSmokeParticles(float dt);

    void DrawCrosshair() const;
    void DrawHud() const;
    void DrawEndOverlay() const;
};
