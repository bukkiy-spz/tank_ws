#!/usr/bin/env python3
"""train_rl.py: Tank Arena の裏ボス（OMEGA [RL]）V2（RLB2）を鍛える PyTorch ROCm Masked PPO 学習スクリプト。

V2 強化点:
- 観測 192 次元（24方向Lidar・8方向危機センサー・1回反射弾道予測・敵弾迎撃角・退路判定・角詰まり度）
- 30Hz 意思決定（反応遅延 33ms）＋ 機体性能はプレイヤーと完全同一（160px/s, 同時5発, 1回反射, 地雷1個）
- 3層 LayerNorm + Tanh MLP（192 -> 384 -> 384 -> 256 -> 45）＋ 独自バイナリ RLB2
- 追い込み特化 HumanHunter AI（偏差撃ち・扇状弾幕・弾迎撃・地雷封じ・1回跳弾）との徹底スパーリング
- 160戦評価のベストモデル保護（models/rl_boss.bin は最高記録更新時のみ上書き）
"""

from __future__ import annotations

import argparse
import ctypes
import math
import struct
import time
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
from torch.distributions import Categorical

OBS_DIM = 192
ACT_DIMS = (9, 32, 2, 2)  # move, aim, fire, mine
MASK_DIM = sum(ACT_DIMS)  # 45
H1_DIM = 384
H2_DIM = 384
H3_DIM = 256
RLB_MAGIC_V2 = 0x32424C52  # "RLB2"
RLB_VERSION_V2 = 2


class MaskedMultiDiscreteNet(nn.Module):
    """C++ 側 RlPolicyNet (RLB2) と完全一致する 3層 Actor + 学習専用 3層 Critic。"""

    def __init__(self) -> None:
        super().__init__()
        self.fc1 = nn.Linear(OBS_DIM, H1_DIM)
        self.ln1 = nn.LayerNorm(H1_DIM, eps=1e-5)
        self.fc2 = nn.Linear(H1_DIM, H2_DIM)
        self.ln2 = nn.LayerNorm(H2_DIM, eps=1e-5)
        self.fc3 = nn.Linear(H2_DIM, H3_DIM)
        self.ln3 = nn.LayerNorm(H3_DIM, eps=1e-5)
        self.policy_head = nn.Linear(H3_DIM, MASK_DIM)

        # Critic は学習時のみ使用（推論バイナリ RLB2 には含めない）
        self.v_fc1 = nn.Linear(OBS_DIM, H1_DIM)
        self.v_ln1 = nn.LayerNorm(H1_DIM, eps=1e-5)
        self.v_fc2 = nn.Linear(H1_DIM, H2_DIM)
        self.v_ln2 = nn.LayerNorm(H2_DIM, eps=1e-5)
        self.v_fc3 = nn.Linear(H2_DIM, H3_DIM)
        self.v_ln3 = nn.LayerNorm(H3_DIM, eps=1e-5)
        self.value_head = nn.Linear(H3_DIM, 1)

        self._init_weights()

    def _init_weights(self) -> None:
        for layer in (self.fc1, self.fc2, self.fc3, self.v_fc1, self.v_fc2, self.v_fc3):
            nn.init.orthogonal_(layer.weight, gain=math.sqrt(2.0))
            nn.init.constant_(layer.bias, 0.0)
        nn.init.orthogonal_(self.policy_head.weight, gain=0.01)
        nn.init.constant_(self.policy_head.bias, 0.0)
        nn.init.orthogonal_(self.value_head.weight, gain=1.0)
        nn.init.constant_(self.value_head.bias, 0.0)

    def forward_logits(self, obs: torch.Tensor) -> torch.Tensor:
        x = torch.tanh(self.ln1(self.fc1(obs)))
        x = torch.tanh(self.ln2(self.fc2(x)))
        x = torch.tanh(self.ln3(self.fc3(x)))
        return self.policy_head(x)

    def forward_value(self, obs: torch.Tensor) -> torch.Tensor:
        v = torch.tanh(self.v_ln1(self.v_fc1(obs)))
        v = torch.tanh(self.v_ln2(self.v_fc2(v)))
        v = torch.tanh(self.v_ln3(self.v_fc3(v)))
        return self.value_head(v).squeeze(-1)

    def get_action_and_value(
        self,
        obs: torch.Tensor,
        mask: torch.Tensor,
        action: torch.Tensor | None = None,
    ) -> tuple[torch.Tensor, torch.Tensor, torch.Tensor, torch.Tensor]:
        logits = self.forward_logits(obs)
        value = self.forward_value(obs)

        log_probs = []
        entropies = []
        sampled_acts = []
        off = 0
        for idx, dim in enumerate(ACT_DIMS):
            head_logits = logits[:, off : off + dim]
            head_mask = mask[:, off : off + dim] > 0.5
            masked_logits = head_logits.masked_fill(~head_mask, -1.0e8)
            dist = Categorical(logits=masked_logits)
            a = dist.sample() if action is None else action[:, idx]
            sampled_acts.append(a)
            log_probs.append(dist.log_prob(a))
            entropies.append(dist.entropy())
            off += dim

        out_act = torch.stack(sampled_acts, dim=-1) if action is None else action
        total_logprob = torch.stack(log_probs, dim=-1).sum(dim=-1)
        total_ent = torch.stack(entropies, dim=-1).sum(dim=-1)
        return out_act, total_logprob, total_ent, value


def export_rlb2_bytes(model: MaskedMultiDiscreteNet) -> bytes:
    """Actor の重みを C++ RlPolicyNet 互換の独自バイナリ RLB2 形式へ直列化。"""
    header = struct.pack(
        "<7I", RLB_MAGIC_V2, RLB_VERSION_V2, OBS_DIM, H1_DIM, H2_DIM, H3_DIM, MASK_DIM
    )
    tensors = [
        model.fc1.weight, model.fc1.bias, model.ln1.weight, model.ln1.bias,
        model.fc2.weight, model.fc2.bias, model.ln2.weight, model.ln2.bias,
        model.fc3.weight, model.fc3.bias, model.ln3.weight, model.ln3.bias,
        model.policy_head.weight, model.policy_head.bias,
    ]
    parts = [header]
    for t in tensors:
        arr = t.detach().cpu().to(torch.float32).contiguous().numpy()
        parts.append(arr.tobytes(order="C"))
    return b"".join(parts)


class SimDll:
    """rl_sim.dll の ctypes ラッパー。"""

    def __init__(self, dll_path: Path) -> None:
        self.lib = ctypes.CDLL(str(dll_path))
        self.lib.rl_env_create.argtypes = [ctypes.c_int, ctypes.c_int, ctypes.c_int]
        self.lib.rl_env_create.restype = ctypes.c_void_p

        self.lib.rl_env_destroy.argtypes = [ctypes.c_void_p]
        self.lib.rl_env_destroy.restype = None

        self.lib.rl_env_set_phase.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_float]
        self.lib.rl_env_set_phase.restype = None

        self.lib.rl_env_set_eval_mode.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.rl_env_set_eval_mode.restype = None

        self.lib.rl_env_push_opponent.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_int]
        self.lib.rl_env_push_opponent.restype = ctypes.c_int

        self.lib.rl_env_clear_opponents.argtypes = [ctypes.c_void_p]
        self.lib.rl_env_clear_opponents.restype = None

        self.lib.rl_env_reset_all.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
        ]
        self.lib.rl_env_reset_all.restype = None

        self.lib.rl_env_step.argtypes = [
            ctypes.c_void_p,
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_int),
            ctypes.POINTER(ctypes.c_int),
        ]
        self.lib.rl_env_step.restype = None

        self.lib.rl_test_forward.argtypes = [
            ctypes.c_void_p,
            ctypes.c_int,
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
        ]
        self.lib.rl_test_forward.restype = ctypes.c_int


def verify_parity(dll: SimDll) -> None:
    """PyTorch 側と C++ 側 RlPolicyNet (RLB2) の推論結果が完全一致することを検証。"""
    torch.manual_seed(42)
    model = MaskedMultiDiscreteNet().eval()
    blob = export_rlb2_bytes(model)
    obs = np.random.default_rng(42).standard_normal(OBS_DIM).astype(np.float32)

    with torch.no_grad():
        pt_logits = model.forward_logits(torch.from_numpy(obs).unsqueeze(0)).squeeze(0).numpy()

    cpp_logits = np.zeros(MASK_DIM, dtype=np.float32)
    ok = dll.lib.rl_test_forward(
        ctypes.c_char_p(blob),
        len(blob),
        obs.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
        cpp_logits.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
    )
    if ok != 1:
        raise RuntimeError("rl_test_forward failed to load exported RLB2 weights.")
    max_diff = float(np.max(np.abs(pt_logits - cpp_logits)))
    print(f"[PARITY] blob={len(blob)} bytes, max_abs_diff={max_diff:.3e}", flush=True)
    if max_diff >= 1e-4:
        raise AssertionError(f"Parity mismatch: {max_diff}")
    print("[PARITY] PASS (PyTorch == C++ RlPolicyNet RLB2)", flush=True)


@torch.no_grad()
def evaluate(
    dll: SimDll,
    model: MaskedMultiDiscreteNet,
    device: torch.device,
    eval_mode: int,
    label: str,
    episodes: int = 160,
    num_envs: int = 64,
    num_threads: int = 12,
    opp_blob: bytes | None = None,
) -> tuple[float, float, float]:
    """指定対戦モードで決定論評価を行い、(win_rate, self_kill_rate, timeout_rate) を返す。"""
    handle = dll.lib.rl_env_create(num_envs, num_threads, 99123 + eval_mode * 37)
    try:
        dll.lib.rl_env_set_phase(handle, 3, 0.0)
        dll.lib.rl_env_set_eval_mode(handle, eval_mode)
        if opp_blob is not None:
            dll.lib.rl_env_push_opponent(handle, ctypes.c_char_p(opp_blob), len(opp_blob))

        obs = np.zeros((num_envs, OBS_DIM), dtype=np.float32)
        masks = np.zeros((num_envs, MASK_DIM), dtype=np.float32)
        rewards = np.zeros(num_envs, dtype=np.float32)
        dones = np.zeros(num_envs, dtype=np.int32)
        info = np.zeros((num_envs, 4), dtype=np.int32)
        dll.lib.rl_env_reset_all(
            handle,
            obs.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
            masks.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
        )

        wins = losses = self_kills = timeouts = total_ep = 0
        model.eval()
        max_iters = 2400
        it = 0
        while total_ep < episodes and it < max_iters:
            obs_t = torch.from_numpy(obs).to(device)
            mask_t = torch.from_numpy(masks).to(device)
            logits = model.forward_logits(obs_t)
            acts = np.zeros((num_envs, 4), dtype=np.int32)
            off = 0
            for idx, dim in enumerate(ACT_DIMS):
                hl = logits[:, off : off + dim].masked_fill(mask_t[:, off : off + dim] <= 0.5, -1.0e8)
                acts[:, idx] = torch.argmax(hl, dim=-1).cpu().numpy().astype(np.int32)
                off += dim

            dll.lib.rl_env_step(
                handle,
                acts.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
                obs.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                masks.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                rewards.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                dones.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
                info.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
            )
            done_idx = np.nonzero(dones)[0]
            for di in done_idx:
                wins += int(info[di, 0])
                losses += int(info[di, 1])
                self_kills += int(info[di, 2])
                timeouts += int(info[di, 3])
                total_ep += 1
            it += 1

        denom = max(1, total_ep)
        wr = wins / denom
        lr = losses / denom
        sr = self_kills / denom
        tr = timeouts / denom
        print(
            f"  [EVAL {label:16s}] ep={total_ep:3d}  win={wr*100:5.1f}%  loss={lr*100:5.1f}%  "
            f"self={sr*100:4.1f}%  timeout={tr*100:4.1f}%",
            flush=True,
        )
        return wr, sr, tr
    finally:
        dll.lib.rl_env_destroy(handle)


def compute_boss_score(hunter_wr: float, tac_wr: float, hard_wr: float, hunter_self: float, hard_self: float) -> float:
    return 0.50 * hunter_wr + 0.25 * tac_wr + 0.25 * hard_wr - 0.45 * (hunter_self + hard_self)


def main() -> int:
    parser = argparse.ArgumentParser(description="Tank Arena V2 (RLB2) Masked PPO trainer (PyTorch ROCm)")
    parser.add_argument("--dll", default="rl_sim.dll", help="Path to rl_sim.dll")
    parser.add_argument("--steps", type=int, default=6_553_600, help="Total environment decision steps")
    parser.add_argument("--num-envs", type=int, default=128)
    parser.add_argument("--num-threads", type=int, default=12)
    parser.add_argument("--rollout-steps", type=int, default=256)
    parser.add_argument("--minibatch-size", type=int, default=1024)
    parser.add_argument("--update-epochs", type=int, default=4)
    parser.add_argument("--lr", type=float, default=None, help="Defaults: 3.0e-4 fresh, 1.2e-4 resumed")
    parser.add_argument("--ent-start", type=float, default=None, help="Defaults: 0.012 fresh, 0.0035 resumed")
    parser.add_argument("--ent-end", type=float, default=None, help="Defaults: 0.0015 fresh, 0.0006 resumed")
    parser.add_argument("--start-phase", type=int, default=0, choices=[0, 1, 2, 3, 4],
                        help="0=auto (1 fresh, 3 resumed), 1-4=force starting phase")
    parser.add_argument("--push-interval", type=int, default=300_000, help="Steps between self-play pool pushes")
    parser.add_argument("--eval-interval", type=int, default=80, help="Updates between best-model evals")
    parser.add_argument("--seed", type=int, default=2026)
    parser.add_argument("--out", default="models/rl_boss.bin")
    parser.add_argument("--ckpt-dir", default="rl_checkpoints_v2")
    parser.add_argument("--resume", default="", help="Resume from V2 .pt checkpoint")
    parser.add_argument("--verify-parity", action="store_true")
    parser.add_argument("--eval-only", action="store_true")
    args = parser.parse_args()

    is_resume = bool(args.resume)
    if args.lr is None:
        args.lr = 1.2e-4 if is_resume else 3.0e-4
    if args.ent_start is None:
        args.ent_start = 0.0035 if is_resume else 0.012
    if args.ent_end is None:
        args.ent_end = 0.0006 if is_resume else 0.0015
    start_phase = args.start_phase if args.start_phase > 0 else (3 if is_resume else 1)

    base_dir = Path(__file__).resolve().parent
    dll_path = Path(args.dll) if Path(args.dll).is_absolute() else (base_dir / args.dll)
    dll = SimDll(dll_path)

    if args.verify_parity:
        verify_parity(dll)
        if args.eval_only or args.steps <= 0:
            return 0

    np.random.seed(args.seed)
    torch.manual_seed(args.seed)
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    dev_name = torch.cuda.get_device_name(0) if device.type == "cuda" else "CPU"
    print(
        f"[TRAIN V2] Device={device} ({dev_name}), arch={OBS_DIM}->{H1_DIM}->{H2_DIM}->{H3_DIM}->{MASK_DIM}, "
        f"envs={args.num_envs}, threads={args.num_threads}, steps={args.steps:,}, "
        f"start_phase={start_phase}, lr={args.lr:.1e}, ent={args.ent_start:.4f}->{args.ent_end:.4f}",
        flush=True,
    )

    model = MaskedMultiDiscreteNet().to(device)
    optimizer = torch.optim.Adam(model.parameters(), lr=args.lr, eps=1e-5)

    out_path = Path(args.out) if Path(args.out).is_absolute() else (base_dir / args.out)
    ckpt_dir = Path(args.ckpt_dir) if Path(args.ckpt_dir).is_absolute() else (base_dir / args.ckpt_dir)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    ckpt_dir.mkdir(parents=True, exist_ok=True)

    start_step = 0
    best_score = -1.0e9
    if is_resume:
        ckpt = torch.load(args.resume, map_location=device, weights_only=True)
        model.load_state_dict(ckpt["model"])
        if "optimizer" in ckpt and args.start_phase == 0:
            optimizer.load_state_dict(ckpt["optimizer"])
        start_step = int(ckpt.get("global_step", 0))
        print(f"[TRAIN V2] Resumed from {args.resume} at step {start_step:,}", flush=True)

    if args.eval_only:
        evaluate(dll, model, device, 1, "Stage 1-30 CPU", episodes=160, num_threads=args.num_threads)
        evaluate(dll, model, device, 3, "Hard Worlds 4-6", episodes=160, num_threads=args.num_threads)
        evaluate(dll, model, device, 2, "Equal Tactical", episodes=160, num_threads=args.num_threads)
        evaluate(dll, model, device, 5, "Human Hunter", episodes=160, num_threads=args.num_threads)
        return 0

    if is_resume:
        print("[BEST] Baseline evaluation of resumed V2 model:", flush=True)
        hw, hs, _ = evaluate(dll, model, device, 3, "Hard Worlds 4-6", episodes=160, num_threads=args.num_threads)
        tw, _, _ = evaluate(dll, model, device, 2, "Equal Tactical", episodes=160, num_threads=args.num_threads)
        nw, ns, _ = evaluate(dll, model, device, 5, "Human Hunter", episodes=160, num_threads=args.num_threads)
        best_score = compute_boss_score(nw, tw, hw, ns, hs)
        print(f"  [BEST] Baseline score = {best_score:.4f}", flush=True)

    handle = dll.lib.rl_env_create(args.num_envs, args.num_threads, args.seed)
    obs_np = np.zeros((args.num_envs, OBS_DIM), dtype=np.float32)
    mask_np = np.zeros((args.num_envs, MASK_DIM), dtype=np.float32)
    rew_np = np.zeros(args.num_envs, dtype=np.float32)
    done_np = np.zeros(args.num_envs, dtype=np.int32)
    info_np = np.zeros((args.num_envs, 4), dtype=np.int32)

    init_sim_phase = start_phase - 1
    init_shaping = 0.0 if start_phase >= 4 else (0.15 if start_phase == 3 else 1.0)
    dll.lib.rl_env_set_phase(handle, init_sim_phase, float(init_shaping))
    dll.lib.rl_env_set_eval_mode(handle, 0)

    last_push_step = -1
    if start_phase >= 3:
        best_pt = ckpt_dir / "best.pt"
        if best_pt.exists():
            tmp = MaskedMultiDiscreteNet().to(device)
            bckpt = torch.load(best_pt, map_location=device, weights_only=True)
            tmp.load_state_dict(bckpt["model"])
            bblob = export_rlb2_bytes(tmp)
            dll.lib.rl_env_push_opponent(handle, ctypes.c_char_p(bblob), len(bblob))
        seed_blob = export_rlb2_bytes(model)
        slot = dll.lib.rl_env_push_opponent(handle, ctypes.c_char_p(seed_blob), len(seed_blob))
        last_push_step = start_step
        print(f"  [PFSP] Seeded V2 self-play pool (top slot={slot})", flush=True)

    dll.lib.rl_env_reset_all(
        handle,
        obs_np.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
        mask_np.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
    )

    T = args.rollout_steps
    N = args.num_envs
    batch_size = T * N
    num_updates = max(1, (args.steps + batch_size - 1) // batch_size)

    buf_obs = torch.zeros((T, N, OBS_DIM), dtype=torch.float32, device=device)
    buf_mask = torch.zeros((T, N, MASK_DIM), dtype=torch.float32, device=device)
    buf_act = torch.zeros((T, N, 4), dtype=torch.long, device=device)
    buf_logprob = torch.zeros((T, N), dtype=torch.float32, device=device)
    buf_rew = torch.zeros((T, N), dtype=torch.float32, device=device)
    buf_done = torch.zeros((T, N), dtype=torch.float32, device=device)
    buf_val = torch.zeros((T, N), dtype=torch.float32, device=device)

    global_step = start_step
    last_phase = -1
    t_start = time.perf_counter()

    win_cnt = self_cnt = to_cnt = ep_cnt = 0

    try:
        for update in range(1, num_updates + 1):
            frac = update / float(num_updates)

            if start_phase == 4:
                phase = 3
                shaping = 0.0
            elif start_phase == 3:
                if frac < 0.60:
                    phase = 2
                    shaping = max(0.0, 0.15 * (1.0 - frac / 0.60))
                else:
                    phase = 3
                    shaping = 0.0
            elif start_phase == 2:
                if frac < 0.40:
                    phase = 1
                    shaping = max(0.25, 0.85 * (1.0 - frac / 0.40))
                else:
                    phase = 2
                    shaping = max(0.0, 0.25 * (1.0 - (frac - 0.40) / 0.60))
            else:
                if frac < 0.18:
                    phase = 0
                    shaping = 1.0
                elif frac < 0.45:
                    phase = 1
                    shaping = max(0.30, 1.0 - 0.70 * ((frac - 0.18) / 0.27))
                elif frac < 0.78:
                    phase = 2
                    shaping = max(0.0, 0.30 * (1.0 - (frac - 0.45) / 0.33))
                else:
                    phase = 3
                    shaping = 0.0

            dll.lib.rl_env_set_phase(handle, phase, float(shaping))
            if phase != last_phase:
                print(f"\n=== Entering Phase {phase + 1} (step={global_step:,}, shaping={shaping:.2f}) ===", flush=True)
                last_phase = phase
                if phase >= 2 and last_push_step < 0:
                    blob = export_rlb2_bytes(model)
                    dll.lib.rl_env_push_opponent(handle, ctypes.c_char_p(blob), len(blob))
                    last_push_step = global_step

            if phase >= 2 and (global_step - last_push_step) >= args.push_interval:
                blob = export_rlb2_bytes(model)
                slot = dll.lib.rl_env_push_opponent(handle, ctypes.c_char_p(blob), len(blob))
                last_push_step = global_step
                print(f"  [PFSP] Pushed self-play checkpoint to pool slot={slot}", flush=True)

            lr_now = args.lr * max(0.12, 1.0 - 0.88 * frac)
            ent_coef = args.ent_start * (1.0 - frac) + args.ent_end * frac
            for pg in optimizer.param_groups:
                pg["lr"] = lr_now

            model.eval()
            for t in range(T):
                obs_t = torch.from_numpy(obs_np).to(device)
                mask_t = torch.from_numpy(mask_np).to(device)
                buf_obs[t] = obs_t
                buf_mask[t] = mask_t

                with torch.no_grad():
                    act_t, lp_t, _, val_t = model.get_action_and_value(obs_t, mask_t)
                buf_act[t] = act_t
                buf_logprob[t] = lp_t
                buf_val[t] = val_t

                acts_cpu = act_t.cpu().numpy().astype(np.int32)
                dll.lib.rl_env_step(
                    handle,
                    acts_cpu.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
                    obs_np.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                    mask_np.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                    rew_np.ctypes.data_as(ctypes.POINTER(ctypes.c_float)),
                    done_np.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
                    info_np.ctypes.data_as(ctypes.POINTER(ctypes.c_int)),
                )
                buf_rew[t] = torch.from_numpy(rew_np).to(device)
                buf_done[t] = torch.from_numpy(done_np.astype(np.float32)).to(device)

                done_indices = np.nonzero(done_np)[0]
                for di in done_indices:
                    win_cnt += int(info_np[di, 0])
                    self_cnt += int(info_np[di, 2])
                    to_cnt += int(info_np[di, 3])
                    ep_cnt += 1

            global_step += batch_size

            with torch.no_grad():
                next_val = model.forward_value(torch.from_numpy(obs_np).to(device))
                adv = torch.zeros_like(buf_rew)
                lastgaelam = 0.0
                for t in reversed(range(T)):
                    nextnonterminal = 1.0 - buf_done[t]
                    nextvalues = next_val if (t == T - 1) else buf_val[t + 1]
                    delta = buf_rew[t] + 0.995 * nextvalues * nextnonterminal - buf_val[t]
                    lastgaelam = delta + 0.995 * 0.95 * nextnonterminal * lastgaelam
                    adv[t] = lastgaelam
                returns = adv + buf_val

            b_obs = buf_obs.reshape(-1, OBS_DIM)
            b_mask = buf_mask.reshape(-1, MASK_DIM)
            b_act = buf_act.reshape(-1, 4)
            b_lp = buf_logprob.reshape(-1)
            b_adv = adv.reshape(-1)
            b_ret = returns.reshape(-1)
            b_val = buf_val.reshape(-1)

            model.train()
            b_inds = np.arange(batch_size)
            last_pl = last_vl = last_ent = 0.0
            for _ in range(args.update_epochs):
                np.random.shuffle(b_inds)
                for start in range(0, batch_size, args.minibatch_size):
                    mb_inds = b_inds[start : start + args.minibatch_size]
                    _, newlp, entropy, newval = model.get_action_and_value(
                        b_obs[mb_inds], b_mask[mb_inds], b_act[mb_inds]
                    )
                    logratio = newlp - b_lp[mb_inds]
                    ratio = logratio.exp()

                    mb_adv = b_adv[mb_inds]
                    mb_adv = (mb_adv - mb_adv.mean()) / (mb_adv.std() + 1e-8)

                    pg_loss1 = -mb_adv * ratio
                    pg_loss2 = -mb_adv * torch.clamp(ratio, 0.8, 1.2)
                    pg_loss = torch.max(pg_loss1, pg_loss2).mean()

                    v_loss_unclipped = (newval - b_ret[mb_inds]) ** 2
                    v_clipped = b_val[mb_inds] + torch.clamp(newval - b_val[mb_inds], -0.2, 0.2)
                    v_loss_clipped = (v_clipped - b_ret[mb_inds]) ** 2
                    v_loss = 0.5 * torch.max(v_loss_unclipped, v_loss_clipped).mean()

                    ent_loss = entropy.mean()
                    loss = pg_loss - ent_coef * ent_loss + 0.5 * v_loss

                    optimizer.zero_grad(set_to_none=True)
                    loss.backward()
                    nn.utils.clip_grad_norm_(model.parameters(), 0.5)
                    optimizer.step()

                    last_pl = float(pg_loss.item())
                    last_vl = float(v_loss.item())
                    last_ent = float(ent_loss.item())

            if update == 1 or update % 20 == 0 or update == num_updates:
                elapsed = max(1e-3, time.perf_counter() - t_start)
                sps = (global_step - start_step) / elapsed
                d = max(1, ep_cnt)
                print(
                    f"[P{phase+1} U{update:03d}/{num_updates}] step={global_step:9,d}  SPS={sps:7.0f}  "
                    f"ep={ep_cnt:4d}  win={100*win_cnt/d:5.1f}%  self={100*self_cnt/d:4.1f}%  "
                    f"to={100*to_cnt/d:4.1f}%  ent={last_ent:.2f}  lr={lr_now:.1e}  pg={last_pl:+.3f}  vl={last_vl:.3f}",
                    flush=True,
                )
                win_cnt = self_cnt = to_cnt = ep_cnt = 0

            if update % args.eval_interval == 0 or update == num_updates:
                torch.save(
                    {"model": model.state_dict(), "optimizer": optimizer.state_dict(), "global_step": global_step},
                    ckpt_dir / "latest.pt",
                )
                hw, hs, _ = evaluate(dll, model, device, 3, "Hard Worlds 4-6", episodes=160, num_threads=args.num_threads)
                tw, _, _ = evaluate(dll, model, device, 2, "Equal Tactical", episodes=160, num_threads=args.num_threads)
                nw, ns, _ = evaluate(dll, model, device, 5, "Human Hunter", episodes=160, num_threads=args.num_threads)
                score = compute_boss_score(nw, tw, hw, ns, hs)
                if score > best_score:
                    best_score = score
                    blob = export_rlb2_bytes(model)
                    out_path.write_bytes(blob)
                    torch.save(
                        {"model": model.state_dict(), "optimizer": optimizer.state_dict(), "global_step": global_step, "best_score": best_score},
                        ckpt_dir / "best.pt",
                    )
                    print(f"  [BEST] New record score={best_score:.4f}! Saved {out_path}", flush=True)
                else:
                    print(f"  [BEST] score={score:.4f} <= record {best_score:.4f} (kept previous best)", flush=True)
    finally:
        dll.lib.rl_env_destroy(handle)

    best_pt = ckpt_dir / "best.pt"
    if best_pt.exists():
        bckpt = torch.load(best_pt, map_location=device, weights_only=True)
        model.load_state_dict(bckpt["model"])
    print(f"\n[DONE] Best RLB2 model at {out_path} ({out_path.stat().st_size:,} bytes, best_score={best_score:.4f})", flush=True)
    print("[EVAL] Final benchmark (best V2 model):", flush=True)
    evaluate(dll, model, device, 1, "Stage 1-30 CPU", episodes=160, num_threads=args.num_threads)
    evaluate(dll, model, device, 3, "Hard Worlds 4-6", episodes=160, num_threads=args.num_threads)
    evaluate(dll, model, device, 2, "Equal Tactical", episodes=160, num_threads=args.num_threads)
    evaluate(dll, model, device, 5, "Human Hunter", episodes=160, num_threads=args.num_threads)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
