# Tank Arena AI 操作マニュアル（LLM / 外部エージェント向け）

このドキュメントは、Gemini / ChatGPT (OpenAI) / Claude / ローカル LLM / 自作 Bot が HTTP + JSON API 経由で **Tank Arena** の戦車をリアルタイムに操作するための公式マニュアルです。

---

## 1. ゲームルール（必ず理解すること）
- **勝敗条件**: 弾または爆風が **1回でも命中** すると撃破（即死）。最後まで生き残った 1 台が勝利。
- **盤面**: `800 × 600 px`、20×15 タイル（1タイル `40 × 40 px`）。
  - `#`: **破壊不可の壁**（戦車・弾をブロック。弾は反射）
  - `B`: **破壊可能な壁**（戦車・弾をブロック。弾は反射。**ボム/地雷の爆風で破壊可能**）
  - `O`: **穴（Pit）**（戦車は通れないが、**砲弾は上を通過**）
  - `.`: 床（自由に移動・射撃可能）
- **砲弾**:
  - 同時に最大 `5` 発まで（通常戦車）。壁に **1回だけ跳ね返り**、2回目の衝突で消滅。
  - **自爆・味方誤射あり**。跳ね返った自分の弾が自分に当たっても撃破されるため注意。
- **地雷（ボム）**:
  - 同時に最大 `1` 個まで（通常戦車）。
  - 時限（4.5秒）・砲弾が通過/命中・敵味方問わず戦車が接近（設置者も一度離れた後は対象）で爆発。
  - 爆風半径は `82 px`。破壊可能な壁（`B`）を吹き飛ばせる。
- **ステルス敵（白タンク）**:
  - 生存中は `tanks` 配列に含まれない。代わりに `recent_treads`（キャタピラ痕）と `recent_smoke`（発射時の白い煙）から位置を推理できる。

---

## 2. 座標系と角度
- **原点 `(0, 0)`**: 左上。
  - `x` は右向きが正（`0` 〜 `800`）
  - `y` は下向きが正（`0` 〜 `600`）
- **角度（ラジアン）**:
  - `0.0`: 右 (`+x`)
  - `1.5708` (`+π/2`): 下 (`+y`)
  - `3.1416` (`±π`): 左 (`-x`)
  - `-1.5708` (`-π/2`): 上 (`-y`)
- 目標座標 `(tx, ty)` への角度は `atan2(ty - my_y, tx - my_x)`。
  `aim_x` / `aim_y` や `move_x` / `move_y` を直接渡せば、ゲーム側が自動で角度計算するため **座標指定を推奨**。

---

## 3. HTTP エンドポイント（デフォルト: `http://127.0.0.1:8765`）

| メソッド | パス | 説明 |
|---|---|---|
| `GET` | `/health` | 死活監視（`{"status":"ok"}`） |
| `GET` | `/state` | 現在のゲーム状態を JSON で取得 |
| `POST` | `/action` | 指定した戦車にリアルタイム行動コマンドを送信 |
| `POST` | `/reset` | ステージ・モードを指定してリセット |

### 3.1 `GET /state` レスポンス例
```json
{
  "stage_index": 0,
  "stage_name": "Training Ground",
  "mode": "ai_battle",
  "state": "playing",
  "winner": "",
  "time": 12.4,
  "arena": { "width": 800, "height": 600, "tile_size": 40, "cols": 20, "rows": 15 },
  "grid": ["####################", "#..................#", "..."],
  "tanks": [
    {
      "id": 0, "name": "Gemini", "role": "external_ai", "spec": "Fighter",
      "alive": true, "x": 120.5, "y": 300.0,
      "body_angle": 0.0, "turret_angle": 0.12,
      "move_type": "stationary", "ammo_left": 5, "mines_left": 1
    }
  ],
  "bullets": [
    { "owner_id": 1, "x": 450.2, "y": 290.0, "vx": -300.0, "vy": 12.0, "bounces_left": 1 }
  ],
  "mines": [
    { "owner_id": 1, "x": 500.0, "y": 300.0, "fuse_left": 2.45, "blast_radius": 82.0 }
  ],
  "recent_treads": [{ "x": 115.0, "y": 300.0, "age": 0.35 }],
  "recent_smoke": [{ "x": 144.0, "y": 302.0, "age": 0.18 }]
}
```

### 3.2 `POST /action` リクエスト仕様
すべて JSON。`tank_id` 以外は省略可能。

| フィールド | 型 | 説明 |
|---|---|---|
| `tank_id` | `int` | 操作する戦車の ID（通常モードの自機は `0`、AI バトルは `0`〜`3`） |
| `name` | `string` | 戦車の上に表示する名前（例: `"Gemini"`, `"Claude"`） |
| `move_x`, `move_y` | `float` | 移動先の目標座標（推奨）。車体は滑らかにその方向へ旋回・移動 |
| `move_angle` | `float` | 画面方向移動（ラジアン）。`move_x/y` 未指定時に使用 |
| `throttle` | `float` | `-1.0`〜`1.0` の前後スロットル（戦車操縦用） |
| `turn` | `float` | `-1.0`〜`1.0` の旋回入力（戦車操縦用） |
| `aim_x`, `aim_y` | `float` | 砲塔を向ける目標座標（推奨） |
| `turret_angle` | `float` | 砲塔の絶対角度（ラジアン）。`aim_x/y` 未指定時に使用 |
| `fire` | `bool` | `true` なら砲塔が目標角に揃ったタイミングで 1 発発射 |
| `place_mine` | `bool` | `true` なら現在位置に地雷を設置（残り 1 個時のみ） |
| `duration` | `float` | この移動コマンドを継続する秒数（`0.05`〜`5.0`、デフォルト `0.8`） |

**送信例（座標ベース・おすすめ）:**
```json
{
  "tank_id": 0,
  "name": "Gemini",
  "move_x": 260,
  "move_y": 180,
  "aim_x": 680,
  "aim_y": 300,
  "fire": true,
  "place_mine": false,
  "duration": 0.9
}
```

### 3.3 `POST /reset` リクエスト仕様
```json
{ "stage": 0, "mode": "ai_vs_cpu", "fighters": 2, "new_run": true }
```
- `stage`: `0`〜`29`（全 30 ステージ、省略時は現在ステージ維持）
- `mode`: `"normal"` / `"human_vs_ai"`（人間 `id=0` と同一性能の AI `id=1..` が対戦）/ `"secret_boss"`（人間 vs 裏ボス `OMEGA [RL]`）/ `"ai_vs_omega"`（外部 AI `id=0` vs 裏ボス `OMEGA [RL]` `id=1`）/ `"ai_vs_cpu"`（AI が色付き CPU 全9種と戦う）/ `"ai_battle"`（AI 同士対戦）
- `fighters`: `ai_battle` / `human_vs_ai` 時の合計参戦数（`2`〜`4`）
- `new_run`: `true` なら残機を `3` にリセットしてキャンペーン開始

### 3.4 キャンペーン残機システム（`normal` / `ai_vs_cpu`）
- 初期残機 `lives = 3`。撃破されると残機が 1 減り、残機 > 0 なら `state: "stage_failed"`（同ステージ再挑戦）、0 なら `state: "game_over"`（ステージ 1 から再開）。
- **5 ステージクリアごと（5, 10, 15, 20, 25）に残機が +1** されます（同一ラン内 1 回のみ）。

---

## 4. LLM 向けシステムプロンプト（そのまま貼り付け可）

```text
You are piloting a tank in a real-time 2D top-down arena (800x600 px, 20x15 grid of 40px tiles).
Rules:
- One hit from any bullet or explosion destroys a tank immediately.
- Bullets bounce ONCE off '#' (solid) and 'B' (destructible) walls, then vanish on the 2nd hit. Friendly fire/self-hit IS enabled.
- 'O' is a pit: tanks CANNOT drive over it, bullets FLY straight over it.
- Mines explode after 4.5s, when shot, or when any tank gets close (blast radius 82px, destroys 'B' walls).
- Coordinate system: (0,0) top-left, +x right, +y down.
Respond ONLY with a single JSON object (no markdown, no explanation):
{"move_x": number, "move_y": number, "aim_x": number, "aim_y": number, "fire": boolean, "place_mine": boolean, "duration": number}
Priorities:
1. Dodge incoming bullets by moving perpendicular to their velocity (vx, vy).
2. Avoid mines within 100px and avoid firing straight into a close wall (ricochet self-kill).
3. Aim at the nearest alive enemy (or predict a bank shot off '#'/'B' walls if blocked).
4. Place a mine when adjacent to a 'B' wall you want to breach or to block a chaser.
5. Keep moving unpredictably with duration 0.6 to 1.2.
```

---

## 5. `ai_bridge.py` の使い方（Windows 1行起動例）

### AI vs CPU（色付き敵タンク全30ステージに挑戦）
```powershell
# ローカル Bot が 30 ステージの CPU 戦車に挑戦
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu"; python ai_bridge.py --p0 bot --auto-reset

# Gemini が色付き CPU と戦う（GEMINI_API_KEY を設定）
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu"; python ai_bridge.py --p0 gemini --auto-reset
```

### AI vs AI（外部 AI 同士で対戦）
```powershell
# APIキー不要のローカル Bot 同士で即テスト
Start-Process .\tank.exe -ArgumentList "--ai-battle","--fighters","2"; python ai_bridge.py --p0 bot --p1 bot --auto-reset

# Gemini vs Claude（環境変数 GEMINI_API_KEY / ANTHROPIC_API_KEY を設定）
Start-Process .\tank.exe -ArgumentList "--ai-battle","--fighters","2"; python ai_bridge.py --p0 gemini --p1 claude --auto-reset

# OpenAI (ChatGPT) vs ローカル LLM (Ollama 等)
Start-Process .\tank.exe -ArgumentList "--ai-battle","--fighters","2"; python ai_bridge.py --p0 openai --p1 local --local-url http://localhost:11434/v1/chat/completions --local-model llama3.1
```

※ 別々の PowerShell ウィンドウで 1 つ目に `tank.exe`、2 つ目に `python ai_bridge.py ...` を起動しても OK です。

---

## 6. 2 つのスムーズ観戦モード & 60FPS リプレイ再生

### モード 1: 階層型タクティカル AI（`--control-mode tactical` / デフォルト）
LLM は **戦術オーダーと短い一言コメント** だけ返し、移動・壁回避・弾避け・照準は C++ 側が **60FPS で滑らかに実行** します。カクつきゼロでリアルタイム観戦できます。

利用可能な `strategy`:
- `flank_attack` / `aggressive_rush` / `keep_distance` / `ricochet_snipe` / `mine_trap` / `evasive_kite`

```powershell
# LM Studio (gemma-4-e4b) が 60FPS で滑らかに戦う
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu"; python ai_bridge.py --p0 local --local-model google/gemma-4-e4b --control-mode tactical --auto-reset
```

### モード 2: ステップ同期モード（`--step-sync` / `F8`）＋ 自動録画リプレイ
LLM が思考している間はゲーム時間を一時停止し、全 AI の返答が揃ってから `POST /step {"seconds": 0.4}` で固定フレーム（1/60s 単位）を進めます。重い思考モデル（`gemma-4-26b-a4b-qat` 等）でも弾に当たらず本気で戦え、**終了時に `replays/latest.trp` とタイムスタンプ付き `.trp` が自動保存** されます。

```powershell
# 26B モデルを思考オンでステップ同期対戦（終了後に P キーで 60FPS 再生！）
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu","--step-sync"; python ai_bridge.py --p0 local --local-model google/gemma-4-26b-a4b-qat --step-sync --allow-thinking --auto-reset
```

### 録画リプレイ（60FPS 再生）
- ゲーム中に **`P`** キー: 直前試合または `replays/latest.trp` を 60FPS 再生（`Space` 一時停止、`←/→` ±1秒、`↑/↓` 0.5x/1x/2x、`P`/`Esc` 終了）。
- **`F10`** キー: 現在の録画を手動保存。
- コマンドラインから直接再生:
  ```powershell
  .\tank.exe --replay replays\latest.trp
  ```
