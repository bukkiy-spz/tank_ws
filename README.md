# Tank Arena (C++17 / raylib)

https://github.com/user-attachments/assets/6d363e9c-3642-4a90-80c3-c5a638a11a3d

> A 2D top-down ricochet tank battle game in C++ & raylib featuring 9 AI archetypes, procedural audio synthesis, and LLM-powered tank battles. Inspired by Wii Play: Tanks!

外部画像・音声ファイルを一切使わず、図形描画とプロシージャル波形合成だけで構成された見下ろし型2Dタンク対戦ゲームです。
30ステージのキャンペーン（9種類の個性別CPU戦車）、リアルタイム6トラック BGM、ローカル HTTP/JSON API 経由の LLM / AI 対戦（`AI vs CPU` / `AI vs AI`）、および Step-Sync 録画・60FPS リプレイ機能を備えています。
※「はじめてのWii」のタンク！にインスパイアされた自作ゲームです。

---

## 主な特徴
- **画面・描画**: 800×600 / 60FPS。すべて raylib の図形描画のみ（キャタピラ痕・煙・火花・立体的な穴タイルなど）。
- **戦闘ルール**:
  - 弾・爆風とも **1回命中で撃破**（自爆・味方誤射あり）。
  - 通常弾は同時 5 発まで、壁に **1回反射**（緑・黒の高速弾は 2 回反射）。
  - **弾同士の相殺消滅**（高速弾も含め同期サブステップで判定）。
  - **設置型ボム / 地雷**（通常同時 1 個）。時限 4.5 秒・砲弾通過・戦車接近で起爆し、破壊可能な壁（`B`）を壊して連鎖爆発。
  - **穴（`O`）**: 戦車は通れないが砲弾は上を通過。
- **30ステージ / ライフ制**: 5ステージごと（全6ワールド）に難易度が上昇。初期ライフ 3 機、5ステージクリアごとに +1 UP。vs CPU モードではやられてリトライしても、すでに撃破した CPU 戦車はいない状態から再開します。
- **プロシージャル音響**:
  - 効果音 5 種（発射・跳弾・爆発・地雷設置・クリアファンファーレ）を多重同時再生（各 6 ボイス）。
  - `LoadAudioStream` + `SetAudioStreamCallback` による **BPM 136 / 6トラックのリアルタイム波形合成 BGM**（生存敵の種類や LLM 思考ポーズに応じてロックフリーでパートが滑らかに増減）。
- **外部 AI / LLM 対戦**:
  - `127.0.0.1:8765` の HTTP/JSON API 経由で Gemini / OpenAI / Claude / ローカル LLM（LM Studio・Ollama）/ 内蔵 Bot が参戦可能。
  - 60FPS で滑らかに動く **階層型戦術モード（`tactical`）** と、思考中だけ一時停止して 60FPS リプレイを残す **Step-Sync モード** の両対応。

---

## ファイル構成

| ファイル | 役割 |
|---|---|
| [main.cpp](main.cpp) | エントリーポイント。コマンドライン引数の解析、ウィンドウ初期化、メインループ実行 |
| [types.hpp](types.hpp) | ゲーム定数、列挙型、全9種の敵戦車定義（`kEnemySpecs`）、地形・戦車・弾・地雷・演出構造体と描画処理 |
| [stages.hpp](stages.hpp) | 全30ステージ（6ワールド×5ステージ）の 20×15 マップ定義 |
| [game.hpp](game.hpp) | ゲーム本体クラス `TankGame` の宣言・状態管理メンバ |
| [game.cpp](game.cpp) | 進行管理、プレイヤー・外部AI制御、物理衝突、弾の同期サブステップ更新（相殺判定）、地雷爆発、HUD描画、JSON出力 |
| [ai.cpp](ai.cpp) | 全9種の CPU 戦車 AI（レイキャスト跳弾予測・弾避け・地雷回避・地雷狙撃・ステルス立ち回り・階層型戦術AI） |
| [audio.hpp](audio.hpp) | プロシージャル効果音・6トラックBGMシステム `SoundSystem` とロックフリー制御変数の宣言 |
| [audio.cpp](audio.cpp) | 5種の効果音波形生成（ラウンドロビン多重再生）と BPM 136 の6トラックリアルタイム波形合成コールバック |
| [api_server.hpp](api_server.hpp) | ローカル HTTP/JSON API サーバー `ApiServer` と通信コマンド構造体の宣言（raylib / winsock2 非依存） |
| [api_server.cpp](api_server.cpp) | Winsock2 による軽量 HTTP サーバー実装（`/health`, `/state`, `/action`, `/reset`, `/step`） |
| [replay.hpp](replay.hpp) | 60FPS バイナリリプレイ（`.trp`）の記録データ構造と再生クラス `ReplayPlayer` の宣言 |
| [replay.cpp](replay.cpp) | `.trp` 形式の保存/読み込み、効果音フラグ付きリプレイ再生・早送り・シーク・HUD描画 |
| [ai_bridge.py](ai_bridge.py) | Gemini / OpenAI / Claude / Local LLM / Bot を `tank.exe` に接続する Python ブリッジ（標準ライブラリのみ） |
| [AI_MANUAL.md](AI_MANUAL.md) | LLM / 外部エージェント向けのルール・座標系・HTTP API 詳細マニュアル |
| [build.bat](build.bat) | Windows コマンドプロンプト / PowerShell 向けビルドスクリプト（推奨） |
| [build.ps1](build.ps1) | PowerShell 用ビルドスクリプト（実行ポリシー許可時） |
| [.gitignore](.gitignore) | ビルド成果物（`tank.exe`）や自動生成リプレイ（`replays/*.trp`）などの Git 除外設定 |
| [LICENSE](LICENSE) | ライセンス表記 |

---

## ビルド方法（Windows / MinGW64 + raylib）

前提: `C:\raylib\raylib\src` に raylib が配置されており、`g++` が PATH に通っていること。

### 推奨: バッチファイルでビルド
```powershell
.\build.bat
```

### PowerShell スクリプトでビルド（ExecutionPolicy 制限がある場合）
```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

### g++ を直接実行（厳格な警告チェック付き）
```powershell
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror main.cpp game.cpp ai.cpp audio.cpp api_server.cpp replay.cpp -o tank.exe -isystem C:\raylib\raylib\src -LC:\raylib\raylib\src -lraylib -lopengl32 -lgdi32 -lwinmm -lws2_32
```

---

## ゲーム起動・AI接続コマンド一覧

### 1. `tank.exe` 起動オプション
| オプション | 説明 |
|---|---|
| `--human-vs-ai` | 人 vs AI モード（同一車体性能の戦車で人間と AI が対戦）で起動 |
| `--ai-vs-cpu` | AI vs CPU モード（ステージ1〜30を外部AIが攻略）で起動 |
| `--ai-battle` | AI vs AI バトルモードで起動 |
| `--fighters N` | AI vs AI / 人 vs AI の合計対戦数（`2`〜`4`） |
| `--stage N` | 開始ステージ番号を指定（`1`〜`30`） |
| `--port PORT` | HTTP API の待ち受けポート（デフォルト: `8765`） |
| `--step-sync` | 思考待機中にゲームを一時停止し、60FPS リプレイを自動保存するモードで起動 |
| `--replay PATH` | 指定した `.trp` リプレイファイルを起動直後に再生 |

### 2. 通常プレイ（人間 vs CPU）
```powershell
.\tank.exe
```
ステージ指定で起動する例:
```powershell
.\tank.exe --stage 10
```

### 3. 人 vs AI モード（同一車体性能）
**内蔵戦術AIと単体で対戦（ブリッジ不要）:**
```powershell
.\tank.exe --human-vs-ai
```
**ローカル LLM / Bot を相手（`--p1`）にして対戦:**
```powershell
# Bot と対戦
Start-Process .\tank.exe -ArgumentList "--human-vs-ai"; python ai_bridge.py --p1 bot

# LM Studio のローカル LLM と対戦
Start-Process .\tank.exe -ArgumentList "--human-vs-ai"; python ai_bridge.py --p1 local --local-url http://127.0.0.1:1234/v1/chat/completions --local-model auto --control-mode tactical
```
※人 vs AI モードでは `tank_id=0` が人間操作機、`tank_id=1` 以降が AI 機です。移動速度・弾速・反射回数（1回）・同時弾数（5発）・地雷数（1個）・連射間隔はすべて同じ性能になります。

### 4. Bot 同士の AI vs AI バトル（動作確認用）
**PowerShell 1行で起動:**
```powershell
Start-Process .\tank.exe -ArgumentList "--ai-battle --fighters 2"; python ai_bridge.py --p0 bot --p1 bot --auto-reset
```

**2つのターミナルで起動:**
```powershell
# ターミナル 1
.\tank.exe --ai-battle --fighters 2

# ターミナル 2
python ai_bridge.py --p0 bot --p1 bot --auto-reset
```

### 5. ローカル LLM（LM Studio / Ollama）で AI vs CPU
LM Studio 等で OpenAI 互換サーバーを起動（デフォルト: `http://127.0.0.1:1234`）した状態で実行します。

**滑らかなリアルタイム戦術モード（推奨）:**
```powershell
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu"; python ai_bridge.py --p0 local --local-url http://127.0.0.1:1234/v1/chat/completions --local-model auto --control-mode tactical --interval 1.0 --auto-reset
```

**Step-Sync モード（思考中一時停止＋60FPSリプレイ自動保存）:**
```powershell
Start-Process .\tank.exe -ArgumentList "--ai-vs-cpu --step-sync"; python ai_bridge.py --p0 local --local-url http://127.0.0.1:1234/v1/chat/completions --local-model auto --step-sync --step-seconds 0.4 --auto-reset
```

### 6. クラウド LLM（Gemini / OpenAI / Claude）で対戦
環境変数に各 API キーを設定してから実行します。
```powershell
# 例: Gemini vs Bot
$env:GEMINI_API_KEY="YOUR_KEY"
Start-Process .\tank.exe -ArgumentList "--ai-battle --fighters 2"; python ai_bridge.py --p0 gemini --p1 bot --auto-reset

# 例: OpenAI vs Claude
$env:OPENAI_API_KEY="YOUR_KEY"
$env:ANTHROPIC_API_KEY="YOUR_KEY"
Start-Process .\tank.exe -ArgumentList "--ai-battle --fighters 2"; python ai_bridge.py --p0 openai --p1 claude --step-sync --auto-reset
```

### 7. リプレイ再生
```powershell
.\tank.exe --replay replays\latest.trp
```
※ゲーム中に `P` キーを押すことでも直近のリプレイ（または `replays/latest.trp`）を再生できます。

### 8. `ai_bridge.py` 主なオプション
| オプション | デフォルト | 説明 |
|---|---|---|
| `--p0`〜`--p3` | `none` | 各戦車スロットの制御（`none` / `bot` / `gemini` / `openai` / `claude` / `local`） |
| `--control-mode` | `tactical` | `tactical`（60FPS階層型AI・推奨） / `direct`（座標直接指示） |
| `--step-sync` | OFF | 思考待機中にゲームを停止し、終了時にリプレイを自動保存 |
| `--step-seconds` | `0.40` | Step-Sync 時に1ターンあたり進める秒数 |
| `--interval` | `1.0` | リアルタイム時の LLM リクエスト最小間隔（秒） |
| `--auto-reset` | OFF | 勝敗確定後に自動で次ステージ / リトライ |
| `--stage` | `-1` | 開始・リセット先のステージ index（`0`〜`29`、`-1` で進行順） |
| `--local-url` | `http://127.0.0.1:1234/v1/chat/completions` | ローカル LLM の OpenAI 互換エンドポイント |
| `--local-model` | `auto` | 使用モデル名（`auto` で `/v1/models` から自動検出） |
| `--allow-thinking` | OFF | Thinking モデルで思考トークン出力を許可（未指定時は抑制） |
| `--local-max-tokens` | 自動 (`1024`/`2048`) | ローカル LLM の最大生成トークン数 |

---

## 操作方法一覧

### 通常プレイ
| キー / 操作 | 機能 |
|---|---|
| `WASD` | 車体の移動・旋回（`C` で操作方式を切替） |
| マウス移動 | 砲塔の照準 |
| 左クリック | 砲弾発射 |
| `Space` / 右クリック | ボム（地雷）設置 |
| `C` | 操縦モード切替（`TANK` 戦車操縦 / `8-DIR` 画面方向移動） |
| `Tab` | ゲームモード切替（`Normal` → `Human vs AI` → `AI vs CPU` → `AI vs AI`） |
| `M` | 効果音・BGM ミュート切替 |
| `R` | リトライ（ゲームオーバー時はステージ1からやり直し） |
| `Enter` | 勝利時の次ステージ遷移 / 失敗時のリトライ |

### ステージ・デバッグ・録画操作
| キー | 機能 |
|---|---|
| `←` / `→`・`,` / `.`・画面左上 `<` `>` | 前 / 次のステージ（`[` / `]` も可） |
| `↓` / `↑`・`PgUp` / `PgDn` | 5ステージ前 / 後 |
| `F1`〜`F6` / `Shift+1`〜`6` | 各ワールド先頭（ステージ 1, 6, 11, 16, 21, 26）へジャンプ |
| `1`〜`9`（修飾キーなし） | カーソル付近に各色の敵タンクをデバッグスポーン |
| `F8` | `Step-Sync` モード切替 |
| `F10` | 現在の試合リプレイを手動保存（`replays/`） |
| `P` | リプレイ再生 / 終了 |

### リプレイ再生中
| キー | 機能 |
|---|---|
| `Space` | 一時停止 / 再開 |
| `←` / `→` | 1秒巻き戻し / 早送り |
| `↑` / `↓` | 再生速度変更（`0.5x` / `1x` / `2x`） |
| `P` / `Esc` | リプレイ終了 |

---

## 敵戦車バリエーション（全9種）

| # | 色 | 特徴 |
|---|---|---|
| 1 | 茶 (`BROWN`) | 固定砲台・低速弾・1回反射・同時1発 |
| 2 | 灰 (`GRAY`) | 壁沿い巡回・視線通過で直接射撃 |
| 3 | 水色 (`SKYBLUE`) | 距離維持しながら横移動・1回跳弾予測AI |
| 4 | 黄 (`YELLOW`) | 高速ランダム移動・地雷設置（最大2個） |
| 5 | 赤 (`RED`) | じわじわ接近・最大8連射の弾幕攻撃 |
| 6 | 緑 (`DARKGREEN`) | 固定砲台・2.2倍超高速弾・2回反射・2回跳弾予測AI |
| 7 | 紫 (`PURPLE`) | 執拗な追跡・やや高速弾・弾避け / 地雷回避AI |
| 8 | 白 (`WHITE`) | 完全ステルス（車体非表示・キャタピラ痕と発射煙のみ）・1回跳弾予測・回避AI |
| 9 | 黒 (`BLACK`) | ボス個体。高速移動・弾避け・超高速弾・2回跳弾予測・地雷設置（最大2個） |

---

## インタラクティブBGM（BPM 136 / 6トラック）
生存している敵タンクや思考ポーズ状態に応じて、各トラックの音量がリアルタイムにフェードイン・アウトします。
- **Track 0**: 三角波ウォーキングベース（常時ON）
- **Track 1**: マーチングスネア（思考ポーズ中は自動ダッキング）
- **Track 2**: 16分音符アルペジオ（水色・赤・紫の生存時ON）
- **Track 3**: スナイパー警報リード（緑の生存時ON）
- **Track 4**: ステルス不気味音 / テルミン（白の生存時・思考ポーズ中ON）
- **Track 5**: ボス重厚コード＆キック（黒の生存時ON）

API 仕様の詳細は [AI_MANUAL.md](AI_MANUAL.md) を参照してください。
