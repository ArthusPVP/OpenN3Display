# SPDX-License-Identifier: GPL-3.0-or-later
"""30.72 MSPS preparation (non-shipped hook builds): the CP lag-2 kernel, the AP
rate handling, and the daemon's startup-only bandwidth rule.

The kernel tests run the Thumb-2 text of s2_cp_hook_n3.c in a small interpreter,
so the checked instructions are the ones that get assembled. They prove the
arithmetic, not the timing: cycle cost and the rate the N3 really delivers at
bw=5 need the bench. sdr/test_n3_lag2.c runs the same arithmetic on FM video."""
from __future__ import annotations

import random
import re
import shutil
import struct
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"
M32 = 0xFFFFFFFF


def _read(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8").replace("\r\n", "\n")


Kernel = tuple[list[tuple[str, list[str]]], dict[str, list[int]]]


def _kernel(if_filter: bool = True) -> Kernel:
    """(instructions, label -> positions) of cp_demod_asm; if_filter=False is CP_NO_IF_LPF defined."""
    src = _read("s2_cp_hook_n3.c")
    step = re.search(r"#define CP_STEP64\(TMP\) \\\n((?:.*\\\n)*.*)\n", src).group(1)
    step_r = re.search(r"#define CP_STEP64R\(OUT, HOLD\) \\\n((?:.*\\\n)*.*)\n", src).group(1)
    body = src[src.index('"push    {r4-r11, lr}'):src.index('"pop     {r4-r11, pc}')] + '"pop     {r4-r11, pc}\\n\\t"'
    assert "#else" not in body
    if not if_filter:
        body = re.sub(r"^#ifndef CP_NO_IF_LPF\n.*?^#endif\n", "", body, flags=re.M | re.S)
    body = re.sub(r"^#.*$", "", body, flags=re.M)
    body = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
    body = re.sub(r'CP_STEP64\("(r\d+)"\)', lambda m: step.replace("\\\n", "\n").replace('" TMP "', m.group(1)), body)
    body = re.sub(r'CP_STEP64R\("(r\d+)", "(r\d+)"\)', lambda m: step_r.replace("\\\n", "\n")
                  .replace('" OUT "', m.group(1)).replace('" HOLD "', m.group(2)), body)
    text = "".join(re.findall(r'"([^"]*)"', body)).replace("\\t", " ").replace("\\n", "\n")
    code: list[tuple[str, list[str]]] = []
    labels: dict[str, list[int]] = {}
    for line in text.split("\n"):
        line = line.strip()
        if not line:
            continue
        if re.fullmatch(r"\d+:", line):
            labels.setdefault(line[:-1], []).append(len(code))
            continue
        op, _, rest = line.partition(" ")
        code.append((op, [a.strip() for a in re.findall(r"\{[^}]*\}|\[[^\]]*\]|[^,\s][^,]*", rest)]))
    return code, labels


KERNEL = _kernel()
NO_FILTER = _kernel(if_filter=False)
LUT = [int(v) for v in re.findall(
    r"-?\d+", _read("s2_cp_hook_n3.c").split("g_lut64[4096] = {")[1].split("};")[0])]
REGS = {**{f"r{i}": i for i in range(13)}, "sp": 13, "lr": 14, "r14": 14, "pc": 15}


def s32(v: int) -> int:
    v &= M32
    return v - (1 << 32) if v >> 31 else v


def s16(v: int) -> int:
    v &= 0xFFFF
    return v - 0x10000 if v >> 15 else v


def lanes(v: int) -> tuple[int, int]:
    return s16(v), s16(v >> 16)


def pack(i: int, q: int) -> int:
    return (i & 0xFFFF) | ((q & 0xFFFF) << 16)


SRC, DST, STATE, LUTA, STACK = 0x1000, 0x400000, 0x800000, 0x900000, 0xA00000


def run_kernel(words: list[int], groups: int, state: list[int], mode: int,
               kernel: Kernel = KERNEL) -> tuple[bytes, list[int], int]:
    """Runs cp_demod_asm; returns (output bytes, state words, executed instructions)."""
    code, labels = kernel
    r = [0] * 16
    mem: dict[int, int] = {}
    out: dict[int, int] = {}

    def ld(a: int) -> int:
        if SRC <= a < SRC + 4 * len(words):
            return words[(a - SRC) >> 2]
        return mem[a]

    def st(a: int, v: int) -> None:
        mem[a] = v & M32

    for k, v in enumerate(state):
        st(STATE + 4 * k, v)
    r[0], r[1], r[2], r[3], r[13] = SRC, DST, groups, STATE, STACK
    st(STACK, LUTA)
    st(STACK + 4, mode)
    for k in range(4, 12):
        r[k] = 0xDEAD0000 + k
    lt = eq = False   # unsigned lower, equal
    it: list[bool] = []
    pc = steps = 0

    def val(args: list[str]) -> int:
        """Register or immediate with an optional shift."""
        a = args[0]
        v = int(a[1:], 0) if a[0] == "#" else r[REGS[a]]
        if len(args) > 1:
            kind, amt = args[1].split()
            n = int(amt[1:])
            v = (s32(v) >> n if kind == "asr" else v << n) & M32
        return v

    while True:
        op, a = code[pc]
        steps += 1
        assert steps < 20_000_000
        base = op[:-2] if op.endswith((".w", ".n")) else op
        here, pc = pc, pc + 1
        if base in ("it", "ite"):
            assert a == ["lo"]
            it = [lt] + ([not lt] if base == "ite" else [])
            continue
        run = it.pop(0) if it else True
        if base in ("addlo", "addhs", "ldrlo", "movlo"):
            base = base[:3]
        if not run:
            continue
        if base == "pld":
            assert re.fullmatch(r"\[r0, #\d+\]", a[0]), a   # a hint, and only ahead in the ring
        elif base == "push":
            r[13] -= 36
            for k, reg in enumerate([*range(4, 12), 14]):
                st(r[13] + 4 * k, r[reg])
        elif base == "pop":
            for k in range(4, 12):
                r[k] = ld(r[13] + 4 * (k - 4))
                assert r[k] == 0xDEAD0000 + k, f"r{k} not preserved"
            assert r[13] + 36 == STACK
            n = max(out) - DST + 1 if out else 0
            return bytes(out[DST + k] for k in range(n)), [ld(STATE + 4 * k) for k in range(len(state))], steps
        elif base == "bl":
            r[14] = pc
            pos = labels[a[0][:-1]]
            pc = min(p for p in pos if p > here) if a[0][-1] == "f" else max(p for p in pos if p <= here)
        elif base in ("b", "beq", "bne", "bhi", "bls"):
            taken = {"b": True, "beq": eq, "bne": not eq, "bhi": not lt and not eq,
                     "bls": lt or eq}[base]
            if taken:
                pos = labels[a[0][:-1]]
                pc = min(p for p in pos if p > here) if a[0][-1] == "f" else max(p for p in pos if p <= here)
        elif base == "cmp":
            x, y = r[REGS[a[0]]], val(a[1:])
            lt, eq = x < y, x == y
        elif base in ("ldr", "str", "strh", "strb", "ldrb"):
            m = re.fullmatch(r"\[(\w+)(?:,\s*(#?\w+))?\]", a[1])
            off = 0 if not m[2] else int(m[2][1:]) if m[2][0] == "#" else r[REGS[m[2]]]
            addr = r[REGS[m[1]]] + off
            t = REGS[a[0]]
            if base == "ldr":
                v = ld(addr)
                if t == 15:
                    pc = v
                else:
                    r[t] = v
            elif base == "ldrb":
                r[t] = LUT[addr - LUTA] & 0xFF
            elif addr >= DST and addr < STATE:
                for k in range({"str": 4, "strh": 2, "strb": 1}[base]):
                    out[addr + k] = r[t] >> (8 * k) & 0xFF
            else:
                assert base == "str"
                st(addr, r[t])
            if len(a) > 2:
                r[REGS[m[1]]] += int(a[2][1:])
        elif base in ("ldmia", "stmia"):
            regs = [REGS[x.strip()] for x in a[1].strip("{}").split(",")]
            p = REGS[a[0].rstrip("!")]
            assert regs == sorted(regs) and p not in regs
            for k, reg in enumerate(regs):
                if base == "ldmia":
                    r[reg] = ld(r[p] + 4 * k)
                else:
                    st(r[p] + 4 * k, r[reg])
            if a[0].endswith("!"):
                r[p] += 4 * len(regs)
        elif base in ("shadd16", "shsub16"):
            x, y = lanes(r[REGS[a[1]]]), lanes(r[REGS[a[2]]])
            g = 1 if base == "shadd16" else -1
            r[REGS[a[0]]] = pack((x[0] + g * y[0]) >> 1, (x[1] + g * y[1]) >> 1)
        elif base == "shsub8":
            x, y = r[REGS[a[1]]], r[REGS[a[2]]]
            outw = 0
            for sh in (0, 8, 16, 24):
                bx = ((x >> sh) & 0xFF) - (256 if (x >> sh) & 0x80 else 0)
                by = ((y >> sh) & 0xFF) - (256 if (y >> sh) & 0x80 else 0)
                outw |= (((bx - by) >> 1) & 0xFF) << sh
            r[REGS[a[0]]] = outw
        elif base == "sxtb16":
            v = r[REGS[a[1]]]
            if len(a) > 2:
                _, amt = a[2].split()
                n = int(amt[1:])
                v = ((v >> n) | (v << (32 - n))) & M32
            b0 = (v & 0xFF) - (256 if v & 0x80 else 0)
            b2 = ((v >> 16) & 0xFF) - (256 if (v >> 16) & 0x80 else 0)
            r[REGS[a[0]]] = pack(b0, b2)
        elif base in ("smuad", "smusdx", "smlad", "smlsdx", "smusd", "smlsd"):
            x, y = lanes(r[REGS[a[1]]]), lanes(r[REGS[a[2]]])
            if base in ("smuad", "smlad"):
                v = x[0] * y[0] + x[1] * y[1]
            elif base in ("smusd", "smlsd"):
                v = x[0] * y[0] - x[1] * y[1]
            else:
                v = x[0] * y[1] - x[1] * y[0]
            r[REGS[a[0]]] = (v + (r[REGS[a[3]]] if len(a) > 3 else 0)) & M32
        elif base == "bfi":
            lsb, w = int(a[2][1:]), int(a[3][1:])
            mask = ((1 << w) - 1) << lsb
            r[REGS[a[0]]] = r[REGS[a[0]]] & ~mask | (r[REGS[a[1]]] << lsb) & mask
        elif base == "clz":
            r[REGS[a[0]]] = 32 - r[REGS[a[1]]].bit_length()
        elif base == "mov":
            r[REGS[a[0]]] = val(a[1:])
        elif base == "asr" and a[2][0] != "#":
            n = r[REGS[a[2]]] & 0xFF
            r[REGS[a[0]]] = (s32(r[REGS[a[1]]]) >> min(n, 31)) & M32
        else:
            x, y = r[REGS[a[1]]], val(a[2:])
            r[REGS[a[0]]] = {"add": x + y, "sub": x - y, "rsb": y - x, "lsl": x << (y & 31),
                             "eor": x ^ y, "orr": x | y, "and": x & y}[base] & M32


def avg(a: int, b: int) -> int:
    (ai, aq), (bi, bq) = lanes(a), lanes(b)
    return pack((ai + bi) >> 1, (aq + bq) >> 1)


def ring(samples: list[int]) -> list[int]:
    """One-antenna DMA layout: [IQ, 0] per 8 B beat."""
    return [w for s in samples for w in (s, 0)]


# prev_za, prev_zb, prev_ang, dc_a, dc_b, click_thr, raw_prev_a, raw_prev_b
RESET = [1, 1, 0, 0, 0, 0, 0, 0]


def fm_signal(n: int, amp: int, seed: int) -> list[int]:
    import math
    rng, ph, res = random.Random(seed), 0.0, []
    for k in range(n):
        ph += 0.25 * math.sin(k / 37) + 0.1 * math.sin(k / 5)
        res.append(pack(int(amp * math.cos(ph)) + rng.randint(-9, 9) + 40,
                        int(amp * math.sin(ph)) + rng.randint(-9, 9) - 25))
    return res


def lag2_reference(raw: list[int], state: list[int]) -> tuple[bytes, list[int]]:
    """What lag-2 means: every second 30.72 MSPS sample through the 15.36 MSPS discriminator
    (mode 0) without the [1,1]/2 I/Q filter."""
    even = raw[::2]
    out, st, _ = run_kernel(ring(even), len(even) // 4, state, 0, NO_FILTER)
    return out, st


@pytest.mark.parametrize("amp,thr", [(1500, 0), (300, 2000), (30000, 131072), (6, 100)])
def test_mode6_is_the_discriminator_on_every_second_sample(amp: int, thr: int) -> None:
    raw = fm_signal(2048, amp, amp)
    state = list(RESET)
    state[3], state[5] = pack(40, -25), thr
    ref, ref_state = lag2_reference(raw, state)
    got, got_state, _ = run_kernel(ring(raw), 1024 // 2, state, 6)
    assert len(got) == 1024 and got == ref
    # prev_za and prev_ang carry over exactly; the B lane and the filter memory are unused.
    assert [got_state[i] for i in (0, 2)] == [ref_state[i] for i in (0, 2)]
    if thr == 100:
        assert len(set(got)) < 64   # the click hold was active, so it was compared too


def test_mode6_on_extreme_and_random_words() -> None:
    rng = random.Random(7)
    raw = [rng.choice([0x7FFF7FFF, 0x80008000, 0x7FFF8000, 0, rng.getrandbits(32)]) for _ in range(512)]
    state = list(RESET)
    state[3] = pack(-300, 211)
    assert run_kernel(ring(raw), 128, state, 6)[0] == lag2_reference(raw, state)[0]


def test_mode6_ignores_the_samples_between() -> None:
    raw = fm_signal(256, 900, 5)
    other = [w if k % 2 == 0 else 0x7FFF8000 for k, w in enumerate(raw)]
    assert run_kernel(ring(raw), 64, RESET, 6)[0] == run_kernel(ring(other), 64, RESET, 6)[0]


def test_mode6_state_is_continuous_across_jobs() -> None:
    raw = fm_signal(1024, 900, 3)
    whole, st_whole, _ = run_kernel(ring(raw), 256, RESET, 6)
    a, mid, _ = run_kernel(ring(raw[:392]), 98, RESET, 6)
    b, st_split, _ = run_kernel(ring(raw[392:]), 158, mid, 6)
    assert a + b == whole and st_split == st_whole


def test_mode6_demodulates_a_constant_offset() -> None:
    """A steady tone must come out as its phase step, independent of mode 0."""
    import math
    for step in (0.2, -0.35, 0.8):   # radians per 30.72 MSPS sample
        raw = [pack(round(4000 * math.cos(step * k)), round(4000 * math.sin(step * k))) for k in range(256)]
        out = run_kernel(ring(raw), 64, RESET, 6)[0]
        want = 2 * step * 128 / math.pi        # one 15.36 MSPS output spans two input steps
        vals = [v - 256 if v > 127 else v for v in out[4:]]
        assert all(abs(v - want) <= 2.5 for v in vals), (step, want, vals[:8])


def test_mode6_is_the_lightest_kernel_and_preloads_both_lines() -> None:
    """Instruction count only; stalls need the bench. The line fetches decide here: without the
    preloads the measured ~44 cycles per 32 B line would take half of the budget (AR section 34)."""
    n = 256
    words = ring(fm_signal(2 * n, 900, 1))
    per = {m: run_kernel(words, n // g, RESET, m)[2] / n for m, g in ((6, 2), (2, 4), (0, 4))}
    assert per[6] < 23.0 and per[6] < per[0] < per[2]
    code, labels = KERNEL
    start = labels["61"][0]
    loop = code[start:next(k for k in range(start, len(code)) if code[k][0] == "bne.w")]
    assert [a[0] for op, a in loop if op == "pld"] == ["[r0, #256]", "[r0, #288]"]   # 64 B per turn
    assert sum(op.startswith("ldr") and a[1].startswith("[r0") for op, a in loop) == 4
    assert sum(op.startswith("str") for op, a in loop) == 1


def _loop(label: str) -> list[tuple[str, list[str]]]:
    code, labels = KERNEL
    start = labels[label][0]
    return code[start:next(k for k in range(start, len(code)) if code[k][0] in ("bne.w", "bne.n", "bne")) + 1]


def test_10mhz_loop_preloads_one_line_per_turn_four_turns_ahead() -> None:
    """Mode 0 and 1 share this loop: 32 B of the cached ring per turn, so one preload per turn."""
    loop = _loop("20")
    preloads = [(k, a[0]) for k, (op, a) in enumerate(loop) if op == "pld"]
    assert preloads == [(0, "[r0, #128]")]           # before the burst moves r0 on
    assert loop[1][0] == "ldmia" and loop[1][1][0] == "r0!" and loop[1][1][1].count(",") == 7
    # The loops nobody measured stay without one, and mode 6 keeps its two.
    assert not [op for label in ("30", "40", "50") for op, _ in _loop(label) if op == "pld"]
    assert sum(op == "pld" for op, _ in _loop("61")) == 2


def test_preload_changes_no_result() -> None:
    """A preload is a hint: without it every mode must give the same bytes and the same state."""
    code, labels = KERNEL
    keep = [k for k, (op, _) in enumerate(code) if op != "pld"]
    plain = ([code[k] for k in keep], {name: [sum(k < p for k in keep) for p in pos] for name, pos in labels.items()})
    raw = fm_signal(512, 1200, 11)
    two = [w for k, s in enumerate(raw) for w in (s, raw[k - 3])]        # two antennas, 8 B per sample
    state = list(RESET)
    state[3], state[4], state[5] = pack(40, -25), pack(38, -20), 2000
    for mode, groups in ((0, 64), (1, 64), (6, 128)):
        words = two if mode == 1 else ring(raw)
        got, want = run_kernel(words, groups, state, mode), run_kernel(words, groups, state, mode, plain)
        assert got[:2] == want[:2] and len(got[0]) == 256


def test_lag2_on_synthetic_fm_video(tmp_path: Path) -> None:
    """sdr/test_n3_lag2.c: the C model is the kernel bit for bit, and on a 30.72 MSPS FM-CVBS
    signal it equals the sum of the two 30.72 MSPS phase steps (the FM-domain [1,1] decimation)."""
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("no host C compiler")
    exe, lut = tmp_path / "lag2.exe", tmp_path / "lut.bin"
    lut.write_bytes(bytes(v & 0xFF for v in LUT))
    subprocess.run([compiler, "-O2", "-Wall", "-Wextra", "-Werror", str(ROOT / "sdr" / "test_n3_lag2.c"), "-lm",
                    "-o", str(exe)], check=True, timeout=90)
    # 1. C model == interpreted assembly, click hold included.
    for amp, thr in ((900, 0), (40, 300), (30000, 131072)):
        raw = fm_signal(1024, amp, amp + 1)
        state = list(RESET)
        state[3], state[5] = pack(40, -25), thr
        words = tmp_path / "words.bin"
        words.write_bytes(struct.pack(f"<{len(raw)}I", *raw))
        out = subprocess.run([str(exe), str(lut), str(words), str(state[3]), str(thr)], check=True, timeout=60,
                             capture_output=True).stdout
        assert out == run_kernel(ring(raw), 256, state, 6)[0]
    # 2. The signal tests.
    res = subprocess.run([str(exe), str(lut)], capture_output=True, text=True, timeout=120)
    assert res.returncode == 0, res.stdout + res.stderr


def test_kernel_modes_below_6_still_dispatch() -> None:
    words = ring(fm_signal(64, 900, 2))
    for mode, groups, nbytes in ((0, 16, 64), (1, 16, 64), (2, 8, 32), (3, 16, 32), (4, 16, 32), (5, 8, 16)):
        assert len(run_kernel(words, groups, RESET, mode)[0]) == nbytes, mode


def _c_func(src: str, sig: str) -> str:
    body = src[src.index(sig):]
    return body[:body.index("\n}\n")]


def test_cp_hook_advertises_30m_before_ready() -> None:
    hook = _read("s2_cp_hook_n3.c")
    idle = hook[hook.index("void cp_hook_idle(void)"):]
    assert (idle.index("c->bench[i] = 0u") < idle.index("c->bench[CP_CAPS_WORD] = CP_CAPS_30M")
            < idle.index("c->cp_ready        = CP_READY_MAGIC"))
    assert "#ifdef CP_WITH_BENCH" in hook
    assert "CP_WITH_BENCH" not in _read("build_hooks.ps1")


def test_ap_hook_uses_the_bandwidth_ring_everywhere() -> None:
    hook = _read("s2_ap_hook.c")
    assert "#define IQ_BW5_DST         0x73280000u" in hook and "#define IQ_BW5_MAX         0x0008a000u" in hook
    # Only the G3 paths, the selectors and READ_MEM's length cap may name the fixed 10 MHz ring.
    for m in re.finditer(r"\bIQ_DUMP_(DST|MAX)\b", hook):
        line = hook[hook.rindex("\n", 0, m.start()) + 1:hook.index("\n", m.start())]
        guard = [g for g in re.findall(r"^#(?:ifdef TARGET_G3_1400|ifndef TARGET_G3_1400|else|endif).*$",
                                       hook[:m.start()], flags=re.M)]
        ok = ("#define" in line or "iq_bw5() ?" in line or "if (len > IQ_DUMP_MAX) len = IQ_DUMP_MAX;" in line
              or guard[-1] == "#ifdef TARGET_G3_1400")
        assert ok, line


def test_ap_hook_classifies_the_rate_before_streaming() -> None:
    hook = _read("s2_ap_hook.c")
    fn = hook[hook.rindex("void run_iq_field_fm("):]
    fn = fn[:fn.index("\n}\n")]
    arm, probe = fn.index("rxdfe_arm_dma_wait("), fn.index("iq_probe_rate(")
    refuse = fn.index("0xe0000006u")
    assert arm < probe < refuse < fn.index("CP_OP_RESET_STATE") < fn.index("CMD_IQ_FIELD_FM;")
    gate = fn[probe:refuse]
    assert "dual_mrc || decim2_bw || !(hook_caps() & ODJI_CAP_BW5)" in gate
    assert "rxdfe_stop_dma(base);" in gate and "n3_set_seize_suppress(0);" in gate
    # The meter publishes the unfiltered reading and can no longer clamp on 2x nominal.
    assert "g_diag[7] = meas;" in fn and "rate_nom_q20 << 1" not in fn
    assert "!rate_changed" in fn


def test_daemon_bandwidth_is_startup_only() -> None:
    d = _read("s2_sdr_daemon_n3.c")
    setbw = d[d.index('starts_with(line, "set-bw ")'):]
    setbw = setbw[:setbw.index("} else if (starts_with")]
    assert "n3_tune_and_clock" not in setbw and "CMD_SET_BW" not in setbw and "g_rf_bw =" not in setbw
    pick = _c_func(d, "static void pick_startup_bw(void)")
    assert "bw5_allowed(request)" in pick and "g_hook_caps & ODJI_CAP_BW5" in pick and "g_bw5_refused" in pick
    # set-bw only records the choice for the next start
    assert "g_bw_next = (parse_dec(line + 7) == 5) ? 5u : 4u;" in setbw
    # Chosen on a fresh Analog entry only, before the first bandwidth write.
    entry = d[d.index('starts_with(line, "set-mode analog")'):]
    assert (entry.index("ensure_analog_rf(&fd)") < entry.index("if (!was_analog) {\n                                pick_startup_bw();")
            < entry.index("CMD_SET_BW, g_rf_bw"))
    # The scan no longer forces another bandwidth under a running session.
    scan = _c_func(d, "static u32 run_live_scan(")
    assert "CMD_SET_BW, g_rf_bw" in scan and "CMD_SET_BW, 4u" not in scan
    # A hook that cannot decode the delivered rate: back to 10 MHz through a full reset.
    err = d[d.index("0xe0000006u"):][:1200]
    assert "g_bw5_refused = 1" in err and "recov_fast_tries = 2u" in err and "n3_tune_and_clock" not in err


def test_capability_bit_matches_in_hook_and_daemon() -> None:
    bits = []
    for cap in ("ODJI_CAP_BW5", "ODJI_CAP_DCFIT", "ODJI_CAP_GAIN_V2", "ODJI_CAP_QUAD"):
        pat = rf"#define {cap}\s+\((1u << \d+)\)"
        bits.append(re.search(pat, _read("sdr/s2_cp_offload.h"))[1])
        assert bits[-1] == re.search(pat, _read("s2_sdr_daemon_n3.c"))[1]
    assert len(set(bits)) == 4
    hook = _read("s2_ap_hook.c")
    # Each bit means one thing: "not 0" no longer says that 20 MHz works.
    assert "hook_caps() == 0u" not in hook and "hook_caps() != 0u" not in hook
    assert "send_rsp(opened, CMD_PING, hook_caps(), info" in hook


def test_quad_i8x4_modes_7_and_8_match_reference() -> None:
    """Bit-exact check of Mode 7 (10 MHz 4-antenna 16-bit QuadFusion) in cp_demod_asm."""
    rng = random.Random(4242)
    n_out = 64
    dc = [pack(-40, 35), pack(25, -1100), pack(18, 50), pack(-12, -45)]
    words: list[int] = []
    for _ in range(n_out):
        for m in range(4):
            di, dq = lanes(dc[m])
            words.append(pack(rng.randint(-1500, 1500) + di, rng.randint(-1500, 1500) + dq))

    pz = [(0, 0)] * 4
    out_b = bytearray()
    for k in range(n_out):
        re_v = im_v = 0
        for m in range(4):
            ci, cq = lanes(words[4 * k + m])
            di, dq = lanes(dc[m])
            si, sq = (ci - di) >> 1, (cq - dq) >> 1
            pi, pq = pz[m]
            re_v += si * pi + sq * pq
            im_v += pi * sq - pq * si
            pz[m] = (si, sq)
        ar = re_v ^ (re_v >> 31)
        ai = im_v ^ (im_v >> 31)
        mag = (ar | ai) & M32
        sh = 27 - (32 - (mag | 16).bit_length())
        idx = ((re_v >> sh) & 63) | (((im_v >> sh) & 63) << 6)
        out_b.append(LUT[idx] & 0xFF)

    k_if = _kernel(True)
    st = [0, 0, 0, 0, dc[0], dc[1], dc[2], dc[3]]
    got, _, _ = run_kernel(words, n_out // 2, st, 7, k_if)
    assert got == bytes(out_b)
