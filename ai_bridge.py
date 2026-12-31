#!/usr/bin/env python3
"""ai_bridge.py: Gemini / OpenAI / Claude / ローカルLLM / 内蔵Bot を tank.exe の HTTP API に接続するブリッジ。
リアルタイム階層型戦術モード（tactical）と、思考待機中一時停止＋60FPS録画（step-sync）の両対応。

Real-time & Step-Sync bridge connecting Gemini / OpenAI / Claude / Local LLM / Bot to Tank Arena.

Standard-library only (no pip installs required).

Mode 1 (Hierarchical 60FPS Tactical — smooth real-time, recommended for LLMs):
    python ai_bridge.py --p0 local --local-model google/gemma-4-e4b --control-mode tactical --auto-reset

Mode 2 (Step-Sync pause-while-thinking + auto-saved 60FPS replay):
    python ai_bridge.py --p0 local --local-model google/gemma-4-26b-a4b-qat --step-sync --step-seconds 0.4 --auto-reset
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import math
import os
import random
import re
import sys
import threading
import time
import urllib.error
import urllib.request

# Always bypass system/VPN proxies for localhost traffic to tank.exe and LM Studio/Ollama.
LOCAL_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))

STRATEGIES = (
    "flank_attack",
    "aggressive_rush",
    "keep_distance",
    "ricochet_snipe",
    "mine_trap",
    "evasive_kite",
    "detonate_mine",
)

DIRECT_SYSTEM_PROMPT = (
    "You pilot a tank in a real-time 2D arena (800x600 px, origin top-left, +x right, +y down). "
    "Rules: 1 hit kills. Bullets bounce ONCE off '#'/'B' walls and CAN hit yourself (self-kill). "
    "ammo_ready=0 means your shots are currently flying (my_bullets_in_flight) — NOT a typo; wait for them to vanish. "
    "Pits 'O' block tanks but bullets fly over them. Mines explode in 4.5s, when shot, or on proximity "
    "(blast radius 82px, destroys 'B' walls). Check bullets (by=self|enemy, bounces_left) and mines "
    "(by, armed_for_me, enemy_in_blast). "
    "1) If urgent_dodge_xy is present, move there immediately. "
    "2) Otherwise pick move_x/move_y from safe_moves. "
    "3) Aim at the closest enemy (or a safe mine with enemy_in_blast=true). "
    "4) Set fire=true ONLY when ammo_ready>0 and (clear_los=true OR wall_dist>55). "
    "Respond IMMEDIATELY with ONLY one JSON object (no thinking text, no markdown): "
    '{"move_x":number,"move_y":number,"aim_x":number,"aim_y":number,"fire":boolean,"place_mine":boolean,"duration":number}'
)

TACTICAL_SYSTEM_PROMPT = (
    "You command a tank in a 2D arena (1-hit kill, 1-bounce walls, self-hit enabled, mines break 'B' walls, "
    "pits block tanks not bullets). Note: ammo_ready=0 simply means all 5 of your bullets are currently flying "
    "(see my_bullets_in_flight) — NOT an error. Inspect bullets (by=self|enemy, bounces_left) and mines "
    "(by, armed_for_me, enemy_in_blast) and choose the BEST strategy now:\n"
    "- flank_attack: circle and shoot at medium range\n"
    "- aggressive_rush: close in fast and pressure the enemy\n"
    "- keep_distance: maintain safe range and strafe\n"
    "- ricochet_snipe: stay in cover and look for wall bank shots\n"
    "- mine_trap: approach brick walls/enemies to drop mines\n"
    "- evasive_kite: prioritize dodging incoming bullets/mines and retreat firing\n"
    "- detonate_mine: shoot a mine when enemy_in_blast=true and you are safely outside (dist>105)\n"
    "Set place_mine=true only if mines_ready>0 and you want to drop a mine now. "
    "Respond IMMEDIATELY with ONLY one JSON object (no thinking text, no markdown): "
    '{"strategy":"flank_attack","target_id":1,"dodge_bullets":true,"place_mine":false,"comment":"short 2-4 word callout"}'
)

DIRECT_JSON_SCHEMA = {
    "type": "json_schema",
    "json_schema": {
        "name": "tank_direct_action",
        "strict": True,
        "schema": {
            "type": "object",
            "properties": {
                "move_x": {"type": "number"},
                "move_y": {"type": "number"},
                "aim_x": {"type": "number"},
                "aim_y": {"type": "number"},
                "fire": {"type": "boolean"},
                "place_mine": {"type": "boolean"},
                "duration": {"type": "number"},
            },
            "required": ["move_x", "move_y", "aim_x", "aim_y", "fire", "place_mine", "duration"],
            "additionalProperties": False,
        },
    },
}

TACTICAL_JSON_SCHEMA = {
    "type": "json_schema",
    "json_schema": {
        "name": "tank_tactical_order",
        "strict": True,
        "schema": {
            "type": "object",
            "properties": {
                "strategy": {"type": "string", "enum": list(STRATEGIES)},
                "target_id": {"type": "integer"},
                "dodge_bullets": {"type": "boolean"},
                "place_mine": {"type": "boolean"},
                "comment": {"type": "string"},
            },
            "required": ["strategy", "target_id", "dodge_bullets", "place_mine", "comment"],
            "additionalProperties": False,
        },
    },
}

_SCHEMA_DISABLED_URLS: set[str] = set()
_REASONING_DISABLED_UNSUPPORTED_URLS: set[str] = set()
_SCHEMA_LOCK = threading.Lock()


# ローカル API（tank.exe / LM Studio）向け: 環境プロキシを回避して GET 送信。
def local_get_json(url: str, timeout: float = 2.0) -> dict:
    with LOCAL_OPENER.open(url, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


# ローカル API 向け: JSON ボディを POST 送信。
def local_post_json(url: str, payload: dict, timeout: float = 2.5) -> dict:
    data = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        url, data=data, headers={"Content-Type": "application/json"}, method="POST"
    )
    with LOCAL_OPENER.open(req, timeout=timeout) as resp:
        raw = resp.read().decode("utf-8")
        return json.loads(raw) if raw.strip() else {}


def remote_post_json(
    url: str,
    payload: dict,
    headers: dict | None = None,
    timeout: float = 15.0,
    use_local_opener: bool = False,
) -> dict:
    data = json.dumps(payload).encode("utf-8")
    req_headers = {"Content-Type": "application/json"}
    if headers:
        req_headers.update(headers)
    req = urllib.request.Request(url, data=data, headers=req_headers, method="POST")
    opener = LOCAL_OPENER.open if use_local_opener else urllib.request.urlopen
    with opener(req, timeout=timeout) as resp:
        raw = resp.read().decode("utf-8")
        return json.loads(raw) if raw.strip() else {}


# LLM 出力テキスト（思考タグ等を含む場合あり）から JSON オブジェクトを抽出。
def extract_json_object(text: str) -> dict | None:
    if not text:
        return None
    cleaned = re.sub(r"<(?:think|thought)>.*?</(?:think|thought)>", "", text, flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r"<\|thought\|>.*?<\|thought\|>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r"<\|channel>thought.*?<channel\|>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r"```(?:json)?", "", cleaned, flags=re.IGNORECASE).replace("```", "").strip()
    try:
        obj = json.loads(cleaned)
        if isinstance(obj, dict):
            return obj
    except json.JSONDecodeError:
        pass
    last_obj: dict | None = None
    for match in re.finditer(r"\{[^{}]*\}", cleaned, flags=re.DOTALL):
        try:
            obj = json.loads(match.group(0))
            if isinstance(obj, dict):
                last_obj = obj
        except json.JSONDecodeError:
            continue
    return last_obj


def sanitize_direct_action(raw: dict | None, state: dict, tank_id: int) -> dict | None:
    if not isinstance(raw, dict):
        return None
    tanks = state.get("tanks", [])
    me = next((t for t in tanks if t.get("id") == tank_id), None)
    mx = float(me["x"]) if me else 400.0
    my = float(me["y"]) if me else 300.0

    def as_float(key: str, default: float, lo: float, hi: float) -> float:
        val = raw.get(key, default)
        try:
            f = float(val)
        except (TypeError, ValueError):
            f = default
        if not math.isfinite(f):
            f = default
        return max(lo, min(hi, f))

    def as_bool(key: str, default: bool = False) -> bool:
        val = raw.get(key, default)
        if isinstance(val, bool):
            return val
        if isinstance(val, str):
            return val.strip().lower() in ("true", "1", "yes")
        return bool(val)

    return {
        "move_x": round(as_float("move_x", mx, 40.0, 760.0), 1),
        "move_y": round(as_float("move_y", my, 40.0, 560.0), 1),
        "aim_x": round(as_float("aim_x", mx + 100.0, 0.0, 800.0), 1),
        "aim_y": round(as_float("aim_y", my, 0.0, 600.0), 1),
        "fire": as_bool("fire", False),
        "place_mine": as_bool("place_mine", False),
        "duration": round(as_float("duration", 1.0, 0.1, 4.8), 2),
    }


def sanitize_tactical_action(raw: dict | None, state: dict, tank_id: int) -> dict | None:
    if not isinstance(raw, dict):
        return None
    strategy = str(raw.get("strategy", "flank_attack")).strip().lower()
    if strategy not in STRATEGIES:
        strategy = "flank_attack"
    target_val = raw.get("target_id", -1)
    try:
        target_id = int(target_val)
    except (TypeError, ValueError):
        target_id = -1
    if target_id == tank_id:
        target_id = -1
    dodge_raw = raw.get("dodge_bullets", True)
    dodge = dodge_raw if isinstance(dodge_raw, bool) else str(dodge_raw).strip().lower() not in ("false", "0", "no")
    mine_raw = raw.get("place_mine", False)
    place_mine = mine_raw if isinstance(mine_raw, bool) else str(mine_raw).strip().lower() in ("true", "1", "yes")
    comment = str(raw.get("comment", "")).strip().replace("\n", " ")[:36]
    return {
        "strategy": strategy,
        "target_id": target_id,
        "dodge_bullets": dodge,
        "place_mine": place_mine,
        "comment": comment,
        "duration": 3.0,
    }


# /v1/models から利用可能なローカル LLM モデル名を自動検出。
def detect_local_model(chat_url: str) -> str:
    models_url = re.sub(r"/v1/chat/completions/?$", "/v1/models", chat_url.strip())
    if models_url == chat_url.strip():
        return "google/gemma-4-e4b"
    try:
        data = local_get_json(models_url, timeout=4.0)
        items = data.get("data", [])
        if isinstance(items, list) and items:
            model_id = items[0].get("id")
            if isinstance(model_id, str) and model_id.strip():
                return model_id.strip()
    except Exception as exc:
        print(f"[LocalLLM] Could not auto-detect model from {models_url}: {exc}", flush=True)
    return "google/gemma-4-e4b"


def tile_at(grid: list[str], x: float, y: float, tile_size: float = 40.0) -> str:
    if not grid:
        return "."
    c = int(x // tile_size)
    r = int(y // tile_size)
    if r < 0 or r >= len(grid):
        return "#"
    row = grid[r]
    if c < 0 or c >= len(row):
        return "#"
    return row[c]


def is_tank_pos_clear(grid: list[str], x: float, y: float, tile_size: float = 40.0, pad: float = 15.0) -> bool:
    for ox in (-pad, pad):
        for oy in (-pad, pad):
            if tile_at(grid, x + ox, y + oy, tile_size) in ("#", "B", "O"):
                return False
    return True


def has_clear_shot(grid: list[str], x0: float, y0: float, x1: float, y1: float, tile_size: float = 40.0) -> bool:
    dist = math.hypot(x1 - x0, y1 - y0)
    if dist < 24.0:
        return True
    steps = max(2, int(dist // 14.0))
    for i in range(1, steps):
        u = i / steps
        px = x0 + (x1 - x0) * u
        py = y0 + (y1 - y0) * u
        if tile_at(grid, px, py, tile_size) in ("#", "B"):
            return False
    return True


def wall_distance_ahead(grid: list[str], x: float, y: float, angle: float, max_dist: float = 90.0) -> float:
    dx, dy = math.cos(angle), math.sin(angle)
    d = 14.0
    while d <= max_dist:
        if tile_at(grid, x + dx * d, y + dy * d) in ("#", "B"):
            return d
        d += 10.0
    return max_dist


def choose_open_waypoint(grid: list[str], mx: float, my: float, desired_ang: float, mines: list[dict], tank_id: int) -> tuple[float, float]:
    best_pt = (mx, my)
    best_score = -1e9
    for offset_deg in (0, 28, -28, 56, -56, 85, -85, 115, -115, 145, -145, 180):
        ang = desired_ang + math.radians(offset_deg)
        tx = mx + math.cos(ang) * 76.0
        ty = my + math.sin(ang) * 76.0
        mid_x = mx + math.cos(ang) * 38.0
        mid_y = my + math.sin(ang) * 38.0
        if not is_tank_pos_clear(grid, mid_x, mid_y) or not is_tank_pos_clear(grid, tx, ty):
            continue
        score = math.cos(math.radians(offset_deg)) * 100.0
        for mine in mines:
            if mine.get("owner_id") == tank_id and not mine.get("owner_cleared", False):
                continue
            md = math.hypot(tx - float(mine["x"]), ty - float(mine["y"]))
            if md < 110.0:
                score -= (110.0 - md) * 4.0
        if score > best_score:
            best_score = score
            best_pt = (tx, ty)
    return best_pt


def compute_safe_moves(grid: list[str], mx: float, my: float, mines: list[dict], tank_id: int) -> dict[str, list[int]]:
    dirs = {
        "E": 0.0,
        "SE": math.pi * 0.25,
        "S": math.pi * 0.5,
        "SW": math.pi * 0.75,
        "W": math.pi,
        "NW": -math.pi * 0.75,
        "N": -math.pi * 0.5,
        "NE": -math.pi * 0.25,
    }
    safe: dict[str, list[int]] = {}
    for label, ang in dirs.items():
        mid_x = mx + math.cos(ang) * 36.0
        mid_y = my + math.sin(ang) * 36.0
        tx = mx + math.cos(ang) * 72.0
        ty = my + math.sin(ang) * 72.0
        if not is_tank_pos_clear(grid, mid_x, mid_y) or not is_tank_pos_clear(grid, tx, ty):
            continue
        too_close = any(
            not (mine.get("owner_id") == tank_id and not mine.get("owner_cleared", False))
            and math.hypot(tx - float(mine["x"]), ty - float(mine["y"])) < 95.0
            for mine in mines
        )
        if not too_close:
            safe[label] = [round(tx), round(ty)]
    return safe


def find_urgent_dodge(
    bullets: list[dict], grid: list[str], mx: float, my: float, mines: list[dict], tank_id: int
) -> list[int] | None:
    best_proj = 210.0
    dodge_pt: list[int] | None = None
    for b in bullets:
        bx, by = float(b["x"]), float(b["y"])
        vx, vy = float(b["vx"]), float(b["vy"])
        spd = math.hypot(vx, vy)
        if spd < 1.0:
            continue
        dx, dy = mx - bx, my - by
        proj = (dx * vx + dy * vy) / spd
        if 0.0 < proj < best_proj:
            perp_x, perp_y = -vy / spd, vx / spd
            signed_miss = dx * perp_x + dy * perp_y
            if abs(signed_miss) < 42.0:
                sign = 1.0 if signed_miss >= 0.0 else -1.0
                ang = math.atan2(perp_y * sign, perp_x * sign)
                wx, wy = choose_open_waypoint(grid, mx, my, ang, mines, tank_id)
                dodge_pt = [round(wx), round(wy)]
                best_proj = proj
    return dodge_pt


# 盤面状態を LLM が判断しやすいコンパクトな戦術サマリーJSONへ変換（弾・地雷の自他区別付き）。
def make_compact_state_prompt(state: dict, tank_id: int, control_mode: str = "tactical") -> str:
    tanks = state.get("tanks", [])
    grid = state.get("grid", [])
    mines = state.get("mines", [])
    bullets = state.get("bullets", [])

    me = next((t for t in tanks if t.get("id") == tank_id), None)
    if me is None:
        return "State: waiting"
    mx, my = float(me["x"]), float(me["y"])

    enemies_info = []
    for t in tanks:
        if t.get("id") == tank_id or not t.get("alive"):
            continue
        tx, ty = float(t["x"]), float(t["y"])
        dist = math.hypot(tx - mx, ty - my)
        ang = math.atan2(ty - my, tx - mx)
        enemies_info.append({
            "id": t.get("id"),
            "name": t.get("name", "Enemy"),
            "dist": round(dist),
            "clear_los": has_clear_shot(grid, mx, my, tx, ty),
            "wall_dist": round(wall_distance_ahead(grid, mx, my, ang, 90.0)),
            "x": round(tx),
            "y": round(ty),
        })
    enemies_info.sort(key=lambda e: e["dist"])

    my_bullets_flying = sum(1 for b in bullets if b.get("owner_id") == tank_id)
    closest_bullets = sorted(bullets, key=lambda b: math.hypot(float(b["x"]) - mx, float(b["y"]) - my))[:6]
    bullets_view = [
        {
            "by": "self" if b.get("owner_id") == tank_id else "enemy",
            "x": round(float(b["x"])),
            "y": round(float(b["y"])),
            "vx": round(float(b["vx"])),
            "vy": round(float(b["vy"])),
            "dist": round(math.hypot(float(b["x"]) - mx, float(b["y"]) - my)),
            "bounces_left": int(b.get("bounces_left", 0)),
        }
        for b in closest_bullets
    ]
    mines_view = [
        {
            "by": "self" if m.get("owner_id") == tank_id else "enemy",
            "x": round(float(m["x"])),
            "y": round(float(m["y"])),
            "dist": round(math.hypot(float(m["x"]) - mx, float(m["y"]) - my)),
            "fuse": round(float(m.get("fuse_left", 0.0)), 1),
            "armed_for_me": (m.get("owner_id") != tank_id) or bool(m.get("owner_cleared", False)),
            "enemy_in_blast": any(
                math.hypot(float(e["x"]) - float(m["x"]), float(e["y"]) - float(m["y"]))
                <= float(m.get("blast_radius", 82.0)) + 15.0
                for e in enemies_info
            ),
        }
        for m in mines
    ]

    if control_mode == "tactical":
        summary: dict = {
            "stage": f"{int(state.get('stage_index', 0)) + 1}/{state.get('stage_count', 30)}",
            "lives": state.get("lives", 3),
            "ammo_ready": me.get("ammo_left", 0),
            "my_bullets_in_flight": my_bullets_flying,
            "mines_ready": me.get("mines_left", 0),
            "enemies": [
                {"id": e["id"], "name": e["name"], "dist": e["dist"], "clear_los": e["clear_los"]}
                for e in enemies_info
            ],
            "bullets": bullets_view,
            "mines": mines_view,
        }
        if not enemies_info:
            summary["stealth_enemy_detected"] = bool(state.get("recent_smoke") or state.get("recent_treads"))
        return "State:\n" + json.dumps(summary, separators=(",", ":"))

    direct_summary: dict = {
        "stage": f"{int(state.get('stage_index', 0)) + 1}/{state.get('stage_count', 30)}",
        "lives": state.get("lives", 3),
        "you": {
            "x": round(mx),
            "y": round(my),
            "ammo_ready": me.get("ammo_left", 0),
            "my_bullets_in_flight": my_bullets_flying,
            "mines_ready": me.get("mines_left", 0),
        },
        "enemies": enemies_info,
        "bullets": bullets_view,
        "mines": mines_view,
        "safe_moves": compute_safe_moves(grid, mx, my, mines, tank_id),
    }
    urgent = find_urgent_dodge(bullets, grid, mx, my, mines, tank_id)
    if urgent is not None:
        direct_summary["urgent_dodge_xy"] = urgent
    if not enemies_info:
        clues = (state.get("recent_smoke") or state.get("recent_treads") or [])[-3:]
        direct_summary["stealth_clues"] = [{"x": round(float(c["x"])), "y": round(float(c["y"]))} for c in clues]
    return "Tactical state:\n" + json.dumps(direct_summary, separators=(",", ":"))


# Gemini API を呼び出して次の行動JSONを取得。
def call_gemini(state: dict, tank_id: int, model: str, control_mode: str) -> tuple[dict | None, str]:
    api_key = os.environ.get("GEMINI_API_KEY", "")
    if not api_key:
        raise RuntimeError("GEMINI_API_KEY is not set.")
    sys_prompt = TACTICAL_SYSTEM_PROMPT if control_mode == "tactical" else DIRECT_SYSTEM_PROMPT
    url = f"https://generativelanguage.googleapis.com/v1beta/models/{model}:generateContent?key={api_key}"
    payload = {
        "systemInstruction": {"parts": [{"text": sys_prompt}]},
        "contents": [{"parts": [{"text": make_compact_state_prompt(state, tank_id, control_mode)}]}],
        "generationConfig": {"temperature": 0.25, "responseMimeType": "application/json"},
    }
    resp = remote_post_json(url, payload, timeout=20.0)
    text = resp["candidates"][0]["content"]["parts"][0]["text"]
    parsed = extract_json_object(text)
    action = sanitize_tactical_action(parsed, state, tank_id) if control_mode == "tactical" else sanitize_direct_action(parsed, state, tank_id)
    return action, ("" if action else f"unparseable Gemini output: {text[:160]!r}")


# OpenAI 互換 API（ChatGPT / LM Studio / Ollama）を呼び出して行動JSONを取得。
def call_openai(
    state: dict,
    tank_id: int,
    model: str,
    url: str,
    api_key: str,
    control_mode: str = "tactical",
    timeout: float = 20.0,
    use_local_opener: bool = False,
    max_tokens: int | None = None,
    use_json_schema: bool = False,
    disable_thinking: bool = False,
) -> tuple[dict | None, str]:
    sys_prompt = TACTICAL_SYSTEM_PROMPT if control_mode == "tactical" else DIRECT_SYSTEM_PROMPT
    schema = TACTICAL_JSON_SCHEMA if control_mode == "tactical" else DIRECT_JSON_SCHEMA
    headers = {"Authorization": f"Bearer {api_key}"} if api_key else {}
    base_payload: dict = {
        "model": model,
        "temperature": 0.25,
        "messages": [
            {"role": "system", "content": sys_prompt},
            {"role": "user", "content": make_compact_state_prompt(state, tank_id, control_mode)},
        ],
    }
    if max_tokens is not None:
        base_payload["max_tokens"] = max_tokens

    with _SCHEMA_LOCK:
        schema_allowed = use_json_schema and (url not in _SCHEMA_DISABLED_URLS)
        no_think_allowed = disable_thinking and (url not in _REASONING_DISABLED_UNSUPPORTED_URLS)

    payload = dict(base_payload)
    if schema_allowed:
        payload["response_format"] = schema
    if no_think_allowed:
        payload["reasoning_effort"] = "none"

    try:
        resp = remote_post_json(url, payload, headers=headers, timeout=timeout, use_local_opener=use_local_opener)
    except urllib.error.HTTPError as exc:
        if (schema_allowed or no_think_allowed) and exc.code in (400, 422):
            with _SCHEMA_LOCK:
                if schema_allowed:
                    _SCHEMA_DISABLED_URLS.add(url)
                if no_think_allowed:
                    _REASONING_DISABLED_UNSUPPORTED_URLS.add(url)
            print(f"[LLM] Server rejected json_schema/reasoning_effort (HTTP {exc.code}); falling back.", flush=True)
            resp = remote_post_json(url, base_payload, headers=headers, timeout=timeout, use_local_opener=use_local_opener)
        else:
            raise

    choice = resp["choices"][0]
    finish_reason = choice.get("finish_reason", "")
    msg = choice.get("message", {})
    content = msg.get("content") or ""
    reasoning = msg.get("reasoning_content") or ""

    parsed = extract_json_object(content)
    if parsed is None and reasoning:
        parsed = extract_json_object(reasoning)
    action = sanitize_tactical_action(parsed, state, tank_id) if control_mode == "tactical" else sanitize_direct_action(parsed, state, tank_id)

    if action is not None:
        return action, ""

    hint = " (hint: disable Thinking in LM Studio or raise --local-max-tokens)" if finish_reason == "length" else ""
    snippet = content[:140] if content else reasoning[:140]
    return None, f"no JSON parsed (finish_reason={finish_reason!r}, text={snippet!r}){hint}"


# Claude (Anthropic) API を呼び出して次の行動JSONを取得。
def call_claude(state: dict, tank_id: int, model: str, control_mode: str) -> tuple[dict | None, str]:
    api_key = os.environ.get("ANTHROPIC_API_KEY", "")
    if not api_key:
        raise RuntimeError("ANTHROPIC_API_KEY is not set.")
    sys_prompt = TACTICAL_SYSTEM_PROMPT if control_mode == "tactical" else DIRECT_SYSTEM_PROMPT
    payload = {
        "model": model,
        "max_tokens": 256,
        "system": sys_prompt,
        "messages": [{"role": "user", "content": make_compact_state_prompt(state, tank_id, control_mode)}],
    }
    headers = {"x-api-key": api_key, "anthropic-version": "2023-06-01"}
    resp = remote_post_json("https://api.anthropic.com/v1/messages", payload, headers=headers, timeout=20.0)
    text = resp["content"][0]["text"]
    parsed = extract_json_object(text)
    action = sanitize_tactical_action(parsed, state, tank_id) if control_mode == "tactical" else sanitize_direct_action(parsed, state, tank_id)
    return action, ("" if action else f"unparseable Claude output: {text[:160]!r}")


# API 不要のローカル高速 Bot（緊急回避・地雷爆破・視線射撃・巡回）の行動決定。
def decide_bot(state: dict, tank_id: int) -> dict | None:
    tanks = state.get("tanks", [])
    me = next((t for t in tanks if t.get("id") == tank_id and t.get("alive")), None)
    if me is None:
        return None
    mx, my = float(me["x"]), float(me["y"])
    grid = state.get("grid", [])
    mines = state.get("mines", [])
    enemies = [t for t in tanks if t.get("id") != tank_id and t.get("alive")]
    if not enemies:
        clues = state.get("recent_smoke") or state.get("recent_treads") or []
        if not clues:
            return None
        latest = clues[-1]
        tx, ty = float(latest["x"]), float(latest["y"])
        ang = math.atan2(ty - my, tx - mx)
        wx, wy = choose_open_waypoint(grid, mx, my, ang, mines, tank_id)
        return {
            "move_x": round(wx, 1),
            "move_y": round(wy, 1),
            "aim_x": round(tx, 1),
            "aim_y": round(ty, 1),
            "fire": me.get("ammo_left", 0) > 0 and wall_distance_ahead(grid, mx, my, ang, 85.0) > 50.0,
            "place_mine": False,
            "duration": 0.4,
        }

    target = min(enemies, key=lambda e: math.hypot(e["x"] - mx, e["y"] - my))
    tx, ty = float(target["x"]), float(target["y"])
    dist = math.hypot(tx - mx, ty - my)
    ang_to_enemy = math.atan2(ty - my, tx - mx)
    safe_fire = me.get("ammo_left", 0) > 0 and has_clear_shot(grid, mx, my, tx, ty) and wall_distance_ahead(grid, mx, my, ang_to_enemy, 85.0) > 55.0

    urgent = find_urgent_dodge(state.get("bullets", []), grid, mx, my, mines, tank_id)
    if urgent is not None:
        return {"move_x": float(urgent[0]), "move_y": float(urgent[1]), "aim_x": round(tx, 1), "aim_y": round(ty, 1),
                "fire": safe_fire, "place_mine": False, "duration": 0.35}

    for mine in mines:
        if mine.get("owner_id") == tank_id and not mine.get("owner_cleared", False):
            continue
        dx, dy = mx - float(mine["x"]), my - float(mine["y"])
        d = math.hypot(dx, dy)
        if 1.0 < d < 110.0:
            wx, wy = choose_open_waypoint(grid, mx, my, math.atan2(dy, dx), mines, tank_id)
            return {"move_x": round(wx, 1), "move_y": round(wy, 1), "aim_x": round(tx, 1), "aim_y": round(ty, 1),
                    "fire": safe_fire, "place_mine": False, "duration": 0.4}

    phase = int(float(state.get("time", 0.0)) * 0.5) + tank_id
    strafe_sign = 1.0 if (phase % 2 == 0) else -1.0
    if not has_clear_shot(grid, mx, my, tx, ty):
        desired_ang = ang_to_enemy + strafe_sign * 0.55
    elif dist > 230.0:
        desired_ang = ang_to_enemy + strafe_sign * 0.35
    elif dist < 130.0:
        desired_ang = ang_to_enemy + math.pi - strafe_sign * 0.4
    else:
        desired_ang = ang_to_enemy + strafe_sign * (math.pi * 0.48)

    wx, wy = choose_open_waypoint(grid, mx, my, desired_ang, mines, tank_id)
    near_brick = any(tile_at(grid, mx + math.cos(a) * 44.0, my + math.sin(a) * 44.0) == "B" for a in (0.0, math.pi * 0.5, math.pi, -math.pi * 0.5))
    return {
        "move_x": round(wx, 1),
        "move_y": round(wy, 1),
        "aim_x": round(tx, 1),
        "aim_y": round(ty, 1),
        "fire": safe_fire,
        "place_mine": me.get("mines_left", 0) > 0 and (near_brick or (dist < 150.0 and random.random() < 0.12)),
        "duration": 0.42,
    }


def provider_label(provider: str, tank_id: int) -> str:
    labels = {"gemini": "Gemini", "openai": "ChatGPT", "claude": "Claude", "local": "LocalLLM", "bot": f"Bot-{tank_id + 1}"}
    return labels.get(provider, provider)


def query_provider(state: dict, tank_id: int, provider: str, args: argparse.Namespace) -> tuple[dict | None, str, float]:
    t0 = time.monotonic()
    mode = args.control_mode
    if provider == "bot":
        action = decide_bot(state, tank_id)
        return action, "", time.monotonic() - t0
    if provider == "gemini":
        action, diag = call_gemini(state, tank_id, args.gemini_model, mode)
    elif provider == "openai":
        key = os.environ.get("OPENAI_API_KEY", "")
        if not key:
            raise RuntimeError("OPENAI_API_KEY is not set.")
        action, diag = call_openai(state, tank_id, args.openai_model, "https://api.openai.com/v1/chat/completions", key, control_mode=mode, use_json_schema=True)
    elif provider == "claude":
        action, diag = call_claude(state, tank_id, args.claude_model, mode)
    elif provider == "local":
        action, diag = call_openai(
            state, tank_id, args.local_model, args.local_url, os.environ.get("LOCAL_API_KEY", "local"),
            control_mode=mode, timeout=60.0, use_local_opener=True,
            max_tokens=args.local_max_tokens, use_json_schema=not args.no_json_schema,
            disable_thinking=not args.allow_thinking,
        )
    else:
        raise ValueError(f"Unknown provider: {provider}")
    return action, diag, time.monotonic() - t0


def log_action(label: str, tank_id: int, action: dict, elapsed: float) -> None:
    if "strategy" in action:
        print(
            f"[{label} id={tank_id}] ({elapsed:.2f}s) strategy={action['strategy']} "
            f"target={action['target_id']} \"{action.get('comment', '')}\"",
            flush=True,
        )
    else:
        print(
            f"[{label} id={tank_id}] ({elapsed:.2f}s) "
            f"move=({action['move_x']:.0f},{action['move_y']:.0f}) "
            f"aim=({action['aim_x']:.0f},{action['aim_y']:.0f}) "
            f"fire={action['fire']} mine={action['place_mine']}",
            flush=True,
        )


# リアルタイム対戦用の各戦車エージェントループ（非同期スレッド実行）。
def agent_loop(tank_id: int, provider: str, base_url: str, args: argparse.Namespace, stop_event: threading.Event) -> None:
    label = provider_label(provider, tank_id)
    interval = 0.20 if provider == "bot" else args.interval
    announced = False

    while not stop_event.is_set():
        try:
            state = local_get_json(f"{base_url}/state", timeout=2.0)
            if state.get("state") != "playing":
                time.sleep(0.35)
                continue
            me = next((t for t in state.get("tanks", []) if t.get("id") == tank_id), None)
            if me is None or not me.get("alive"):
                time.sleep(0.35)
                continue

            action, diag, elapsed = query_provider(state, tank_id, provider, args)
            if action is None:
                if provider != "bot" and diag:
                    print(f"[{label} id={tank_id}] ({elapsed:.2f}s) WARN: {diag}", file=sys.stderr, flush=True)
                time.sleep(0.35)
                continue

            action["tank_id"] = tank_id
            action["name"] = label
            if provider != "bot" and "strategy" not in action:
                raw_dur = float(action.get("duration", 0.8))
                action["duration"] = min(4.8, max(raw_dur, elapsed + args.interval + 0.35))
            local_post_json(f"{base_url}/action", action, timeout=2.0)
            if not announced:
                print(f"[{label} id={tank_id}] Connected and controlling tank {tank_id}.", flush=True)
                announced = True
            if provider != "bot":
                log_action(label, tank_id, action, elapsed)
        except urllib.error.HTTPError as exc:
            if exc.code == 429:
                wait_s = max(5.0, args.interval * 2.0)
                print(f"[{label} id={tank_id}] Rate limited (429); backing off {wait_s:.1f}s.", file=sys.stderr, flush=True)
                time.sleep(wait_s)
            else:
                print(f"[{label} id={tank_id}] HTTP {exc.code}: {exc.reason}", file=sys.stderr, flush=True)
                time.sleep(1.5)
            continue
        except Exception as exc:
            print(f"[{label} id={tank_id}] {exc}", file=sys.stderr, flush=True)
            time.sleep(1.0)
            continue

        time.sleep(interval)


# Step-Sync 対戦ループ: 全AIの思考完了を待ってから一定時間だけシミュレーションを進行。
def run_step_sync_loop(active: list[tuple[int, str]], base_url: str, target_mode: str, needed_fighters: int, args: argparse.Namespace) -> None:
    print(f"[STEP-SYNC] Running lockstep mode (step={args.step_seconds:.2f}s, control={args.control_mode}).", flush=True)
    with ThreadPoolExecutor(max_workers=max(1, len(active))) as pool:
        while True:
            state = local_get_json(f"{base_url}/state", timeout=2.0)
            st = state.get("state")
            if st in ("victory", "stage_failed", "game_over"):
                replay_path = state.get("last_replay") or "replays/latest.trp"
                print(
                    f"[STEP-SYNC] Match ended ({st}, winner={state.get('winner')}). "
                    f"Saved replay: {replay_path} — press P in tank.exe to play at 60FPS!",
                    flush=True,
                )
                if not args.auto_reset:
                    time.sleep(1.0)
                    continue
                time.sleep(1.5)
                stage_idx = int(state.get("stage_index", 0))
                stage_count = int(state.get("stage_count", 30))
                payload: dict = {"step_sync": True}
                if target_mode in ("ai_battle", "human_vs_ai", "ai_vs_omega"):
                    payload["mode"] = target_mode
                    payload["fighters"] = needed_fighters
                    payload["stage"] = args.stage if args.stage >= 0 else (stage_idx + 1) % stage_count
                elif st == "victory":
                    payload["stage"] = 0 if (stage_idx + 1 >= stage_count) else (stage_idx + 1)
                    if stage_idx + 1 >= stage_count:
                        payload["new_run"] = True
                elif st == "stage_failed":
                    payload["stage"] = stage_idx
                else:
                    payload["stage"] = 0
                    payload["new_run"] = True
                local_post_json(f"{base_url}/reset", payload, timeout=2.0)
                time.sleep(0.3)
                continue

            if not state.get("step_waiting", False):
                time.sleep(0.05)
                continue

            futures = []
            for tank_id, provider in active:
                me = next((t for t in state.get("tanks", []) if t.get("id") == tank_id and t.get("alive")), None)
                if me is not None:
                    futures.append((tank_id, provider, pool.submit(query_provider, state, tank_id, provider, args)))

            for tank_id, provider, fut in futures:
                label = provider_label(provider, tank_id)
                try:
                    action, diag, elapsed = fut.result(timeout=70.0)
                    if action is None:
                        if diag:
                            print(f"[{label} id={tank_id}] WARN: {diag}", file=sys.stderr, flush=True)
                        continue
                    action["tank_id"] = tank_id
                    action["name"] = label
                    local_post_json(f"{base_url}/action", action, timeout=2.0)
                    if provider != "bot":
                        log_action(label, tank_id, action, elapsed)
                except Exception as exc:
                    print(f"[{label} id={tank_id}] {exc}", file=sys.stderr, flush=True)

            local_post_json(f"{base_url}/step", {"seconds": args.step_seconds}, timeout=2.0)


def wait_for_server(base_url: str, retries: int = 8) -> dict | None:
    for attempt in range(1, retries + 1):
        try:
            local_get_json(f"{base_url}/health", timeout=1.5)
            return local_get_json(f"{base_url}/state", timeout=1.5)
        except Exception as exc:
            print(f"Waiting for {base_url} ({attempt}/{retries}): {exc}", flush=True)
            time.sleep(0.6)
    return None


# コマンドライン引数解析、サーバー初期設定、エージェントループ起動を行うメイン関数。
def main() -> int:
    providers = ["none", "bot", "gemini", "openai", "claude", "local"]
    parser = argparse.ArgumentParser(description="Real-time & Step-Sync AI bridge for Tank Arena")
    parser.add_argument("--url", default="http://127.0.0.1:8765", help="Tank Arena API base URL")
    parser.add_argument("--p0", choices=providers, default="none", help="Controller for tank_id 0")
    parser.add_argument("--p1", choices=providers, default="none", help="Controller for tank_id 1")
    parser.add_argument("--p2", choices=providers, default="none", help="Controller for tank_id 2")
    parser.add_argument("--p3", choices=providers, default="none", help="Controller for tank_id 3")
    parser.add_argument("--control-mode", choices=["tactical", "direct"], default="tactical",
                        help="tactical=smooth 60FPS hierarchical AI (default), direct=exact coordinates")
    parser.add_argument("--step-sync", action="store_true",
                        help="Pause game while LLMs think and auto-save 60FPS replay")
    parser.add_argument("--step-seconds", type=float, default=0.40,
                        help="Simulation seconds to advance per step-sync turn")
    parser.add_argument("--interval", type=float, default=1.0, help="Min seconds between LLM requests (real-time)")
    parser.add_argument("--auto-reset", action="store_true", help="Auto-advance / retry after finish")
    parser.add_argument("--mode", choices=["auto", "normal", "human_vs_ai", "ai_vs_cpu", "ai_battle", "ai_vs_omega", "secret_boss"], default="auto")
    parser.add_argument("--stage", type=int, default=-1, help="Stage index (0-29) for initial/auto reset")
    parser.add_argument("--gemini-model", default="gemini-2.5-flash")
    parser.add_argument("--openai-model", default="gpt-4o-mini")
    parser.add_argument("--claude-model", default="claude-3-5-sonnet-latest")
    parser.add_argument("--local-url", default="http://127.0.0.1:1234/v1/chat/completions")
    parser.add_argument("--local-model", default="auto")
    parser.add_argument("--local-max-tokens", type=int, default=None,
                        help="Defaults to 2048 when --allow-thinking is set, else 1024")
    parser.add_argument("--no-json-schema", action="store_true")
    parser.add_argument("--allow-thinking", action="store_true")
    args = parser.parse_args()
    if args.local_max_tokens is None:
        args.local_max_tokens = 2048 if args.allow_thinking else 1024

    slots = [(i, getattr(args, f"p{i}")) for i in range(4)]
    active = [(i, p) for i, p in slots if p != "none"]
    if not active:
        print("No controllers selected. Example: python ai_bridge.py --p0 bot --p1 bot", file=sys.stderr, flush=True)
        return 1

    base_url = args.url.rstrip("/")
    print(f"Connecting to {base_url} with: {active} (control={args.control_mode}, step_sync={args.step_sync})", flush=True)

    state = wait_for_server(base_url)
    if state is None:
        print(f"Could not reach {base_url}. Make sure tank.exe is running.", file=sys.stderr, flush=True)
        return 1

    target_mode = args.mode
    if target_mode == "auto":
        if state.get("mode") == "ai_vs_omega" and any(i == 0 for i, _ in active):
            target_mode = "ai_vs_omega"
        elif all(i >= 1 for i, _ in active) or (state.get("mode") == "human_vs_ai" and not any(i == 0 for i, _ in active)):
            target_mode = "human_vs_ai"
        elif len(active) >= 2:
            target_mode = "ai_battle"
        else:
            target_mode = "ai_vs_cpu"

    if target_mode == "ai_vs_omega" and any(i >= 1 for i, _ in active):
        print(
            "[WARN] In ai_vs_omega mode, tank_id 1 is OMEGA [RL]. Use --p0 (e.g. --p0 local or --p0 bot) for the challenger AI.",
            file=sys.stderr,
            flush=True,
        )

    if target_mode == "human_vs_ai" and any(i == 0 for i, _ in active):
        print(
            "[WARN] In human_vs_ai mode, tank_id 0 is the human player. Use --p1 (e.g. --p1 local or --p1 bot) to control the AI.",
            file=sys.stderr,
            flush=True,
        )

    needed_fighters = max(2, max(i for i, _ in active) + 1) if target_mode in ("ai_battle", "human_vs_ai") else 2
    need_reset = (
        state.get("mode") != target_mode
        or bool(state.get("step_sync", False)) != bool(args.step_sync)
        or (target_mode in ("ai_battle", "human_vs_ai") and len(state.get("tanks", [])) < needed_fighters)
    )
    if need_reset:
        payload: dict = {"mode": target_mode, "fighters": needed_fighters, "step_sync": bool(args.step_sync)}
        if args.stage >= 0:
            payload["stage"] = args.stage
        print(f"Configuring server: mode={target_mode}, step_sync={args.step_sync}...", flush=True)
        local_post_json(f"{base_url}/reset", payload, timeout=2.0)
        time.sleep(0.35)

    if any(p == "local" for _, p in active) and args.local_model.lower() == "auto":
        args.local_model = detect_local_model(args.local_url)
        print(f"[LocalLLM] Using detected model: {args.local_model}", flush=True)

    try:
        if args.step_sync:
            run_step_sync_loop(active, base_url, target_mode, needed_fighters, args)
            return 0

        stop_event = threading.Event()
        threads = []
        for tank_id, provider in active:
            th = threading.Thread(target=agent_loop, args=(tank_id, provider, base_url, args, stop_event), daemon=True)
            th.start()
            threads.append(th)

        while True:
            time.sleep(1.0)
            if args.auto_reset:
                try:
                    cur = local_get_json(f"{base_url}/state", timeout=1.5)
                    st = cur.get("state")
                    if st in ("victory", "stage_failed", "game_over"):
                        stage_idx = int(cur.get("stage_index", 0))
                        stage_count = int(cur.get("stage_count", 30))
                        print(f"State={st} stage={stage_idx + 1}/{stage_count} lives={cur.get('lives')} winner={cur.get('winner')} replay={cur.get('last_replay')}", flush=True)
                        time.sleep(2.0)
                        payload = {}
                        if target_mode in ("ai_battle", "human_vs_ai", "ai_vs_omega"):
                            payload["mode"] = target_mode
                            payload["fighters"] = needed_fighters
                            payload["stage"] = args.stage if args.stage >= 0 else (stage_idx + 1) % stage_count
                        elif st == "victory":
                            payload["stage"] = 0 if (stage_idx + 1 >= stage_count) else (stage_idx + 1)
                            if stage_idx + 1 >= stage_count:
                                payload["new_run"] = True
                        elif st == "stage_failed":
                            payload["stage"] = stage_idx
                        else:
                            payload["stage"] = 0
                            payload["new_run"] = True
                        local_post_json(f"{base_url}/reset", payload, timeout=2.0)
                except (urllib.error.URLError, TimeoutError, json.JSONDecodeError):
                    pass
    except KeyboardInterrupt:
        print("\nStopping bridge...", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
