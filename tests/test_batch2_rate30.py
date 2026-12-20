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
        if not line or line.startswith("."):      # assembler directives (.p2align) emit no executed work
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
        elif base in ("ldrd", "strd"):
            m = re.fullmatch(r"\[(\w+)(?:,\s*#(-?\d+))?\]", a[2])
            addr = r[REGS[m[1]]] + (int(m[2]) if m[2] else 0)
            t, t2 = REGS[a[0]], REGS[a[1]]
            assert t != t2 and REGS[m[1]] not in (t, t2) and addr % 4 == 0
            if base == "ldrd":
                r[t], r[t2] = ld(addr), ld(addr + 4)
            else:
                st(addr, r[t])
                st(addr + 4, r[t2])
            if len(a) > 3:                                   # post-index
                r[REGS[m[1]]] += int(a[3][1:])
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
        elif base == "sxtab16":
            # Rd = Rn + sign-extended bytes 0 and 2 of (Rm ror n), per 16-bit lane, modulo 2^16
            v = r[REGS[a[2]]]
            if len(a) > 3:
                kind, amt = a[3].split()
                assert kind == "ror" and amt in ("#8", "#16", "#24")
                n = int(amt[1:])
                v = ((v >> n) | (v << (32 - n))) & M32
            b0 = (v & 0xFF) - (256 if v & 0x80 else 0)
            b2 = ((v >> 16) & 0xFF) - (256 if (v >> 16) & 0x80 else 0)
            lo, hi = lanes(r[REGS[a[1]]])
            r[REGS[a[0]]] = pack(lo + b0, hi + b2)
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
        elif base == "subs":
            x, y = r[REGS[a[1]]], val(a[2:])
            r[REGS[a[0]]] = (x - y) & M32
            lt, eq = x < y, x == y
        else:
            x, y = r[REGS[a[1]]], val(a[2:])
            r[REGS[a[0]]] = {"add": x + y, "adds": x + y, "sub": x - y, "rsb": y - x, "lsl": x << (y & 31),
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
    quad = i8x4_words(quad_signal(256, *QUAD_CASES["bench_dc"], 4))
    for mode, groups in ((0, 64), (1, 64), (6, 128), (7, 128)):
        words = two if mode == 1 else quad if mode == 7 else ring(raw)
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
    assert "for (uint32_t i = 0u; i < 13u; i++) z[i] = 0u;" in idle         # done_seq .. bench[7]
    assert (idle.index("z[i] = 0u") < idle.index("c->bench[CP_CAPS_WORD] = CP_CAPS_30M")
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
        ok = ("#define" in line or "iq_ring_hi() ?" in line or "if (len > IQ_DUMP_MAX) len = IQ_DUMP_MAX;" in line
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


# ---- QUAD (mode 7): 4 chains of int8 I/Q in bytes 0..7 of a 16 B slot per sample (RXDFE_CFG_I8X4) ----

def s8(v: int) -> int:
    v &= 0xFF
    return v - 0x100 if v & 0x80 else v


QW = 4   # ring words per QUAD sample: 16 B, the lag-0 aligned 4 x int8 I/Q in bytes 8..15


def i8x4_words(samples: list[list[tuple[int, int]]], junk: int = 0x5A) -> list[int]:
    """samples[n][c] = (I, Q) of chain c (RX0, RX1, ANT2, ANT3) -> the ring, 16 B a sample: words 0 and 1 = bytes
    0..7 (junk that changes, never read), word 2 = [I0 Q0 I1 Q1], word 3 = [I2 Q2 I3 Q3] (bytes 8..15)."""
    out = []
    for n, chains in enumerate(samples):
        b = [x & 0xFF for i, q in chains for x in (i, q)]
        j = (junk * 0x01010101 ^ n * 0x9E3779B1) & M32
        out += [j, ~j & M32, b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24, b[4] | b[5] << 8 | b[6] << 16 | b[7] << 24]
    return out


def neg_dc_words(dc: list[tuple[int, int]]) -> list[int]:
    """quad_dc_probe's out_dc for per-chain DC (dcI, dcQ): -(I0, I1), -(Q0, Q1), -(I2, I3), -(Q2, Q3) as int16 lanes."""
    return [pack(-dc[0][0], -dc[1][0]), pack(-dc[0][1], -dc[1][1]), pack(-dc[2][0], -dc[3][0]), pack(-dc[2][1], -dc[3][1])]


def quad_reference(words: list[int], ndc: list[int], prev: list[int]) -> tuple[bytes, list[int]]:
    """What mode 7 means, written as complex arithmetic: y[n] = sum over the 4 chains of z_c[n] * conj(z_c[n-1]),
    z_c = (I - dcI) + j(Q - dcQ) exactly, then the shared CLZ normalization and g_lut64 (no click hold).
    prev / the returned state = the previous sample's DC-free lanes (pI01, pQ01, pI23, pQ23)."""
    dci = [-lanes(ndc[0])[0], -lanes(ndc[0])[1], -lanes(ndc[2])[0], -lanes(ndc[2])[1]]
    dcq = [-lanes(ndc[1])[0], -lanes(ndc[1])[1], -lanes(ndc[3])[0], -lanes(ndc[3])[1]]
    pi01, pq01, pi23, pq23 = (lanes(w) for w in prev)
    pz = [complex(pi01[0], pq01[0]), complex(pi01[1], pq01[1]), complex(pi23[0], pq23[0]), complex(pi23[1], pq23[1])]
    out = bytearray()
    for n in range(len(words) // QW):
        b = [s8(words[QW * n + 2 + (k >> 2)] >> (8 * (k & 3))) for k in range(8)]
        z = [complex(b[2 * c] - dci[c], b[2 * c + 1] - dcq[c]) for c in range(4)]
        y = sum((zc * pc.conjugate() for zc, pc in zip(z, pz)), 0j)
        re_v, im_v = int(y.real), int(y.imag)
        mag = (re_v ^ (re_v >> 31)) | (im_v ^ (im_v >> 31))
        sh = 27 - (32 - (mag | 16).bit_length())
        out.append(LUT[((re_v >> sh) & 63) | (((im_v >> sh) & 63) << 6)] & 0xFF)
        pz = z
    st = [pack(int(pz[0].real), int(pz[1].real)), pack(int(pz[0].imag), int(pz[1].imag)),
          pack(int(pz[2].real), int(pz[3].real)), pack(int(pz[2].imag), int(pz[3].imag))]
    return bytes(out), st


def quad_signal(n: int, amps: list[int], dc: list[tuple[int, int]], seed: int) -> list[list[tuple[int, int]]]:
    """One FM signal on four chains (own gain, carrier phase and DC each), noise, rounded and clipped to int8."""
    import math
    rng, ph, res = random.Random(seed), 0.0, []
    theta = [rng.uniform(-math.pi, math.pi) for _ in range(4)]

    def clip(v: float) -> int:
        return max(-128, min(127, int(round(v))))

    for k in range(n):
        ph += 0.25 * math.sin(k / 37) + 0.1 * math.sin(k / 5)
        res.append([(clip(a * math.cos(ph + t) + rng.gauss(0, 3) + d[0]), clip(a * math.sin(ph + t) + rng.gauss(0, 3) + d[1]))
                    if a else (clip(rng.gauss(0, 3) + d[0]) if d != (0, 0) else 0,
                               clip(rng.gauss(0, 3) + d[1]) if d != (0, 0) else 0)
                    for a, t, d in zip(amps, theta, dc)])
    return res


QUAD_CASES = {
    # the bench's chains (AR 37.5): RX1's Q sits at -73, so its samples clip at -128 and reach +127 - (-73) = 200
    "bench_dc": ([117, 90, 115, 121], [(-3, 3), (2, -73), (2, 4), (-1, -4)]),
    "dead_rx0_rx1": ([0, 0, 70, 56], [(0, 0), (0, 0), (2, 4), (-1, -4)]),   # stock 2R: lanes 0/1 all zero
    "full_scale": ([127, 127, 127, 127], [(0, 0), (-90, 90), (60, -60), (0, 0)]),
    "noise_only": ([0, 0, 0, 0], [(5, -5), (0, 0), (-9, 9), (1, 1)]),
}


@pytest.mark.parametrize("case", sorted(QUAD_CASES))
def test_quad_mode7_is_the_4_chain_differential_detector(case: str) -> None:
    """Bit-exact: the assembled mode 7 text against the complex-arithmetic reference, with the exact DC per chain."""
    amps, dc = QUAD_CASES[case]
    words = i8x4_words(quad_signal(256, amps, dc, len(case)))
    ndc = neg_dc_words(dc)
    st = [1, 1, 0, 0, *ndc]                       # RESET's prev words; [4..7] = the DC words the CP copies in
    want, want_prev = quad_reference(words, ndc, st[:4])
    got, got_st, steps = run_kernel(words, 256 // 2, st, 7)
    assert len(got) == 256 and got == want
    assert got_st[:4] == want_prev and got_st[4:] == ndc     # prev carried over, DC words untouched
    assert steps / 256 < 31.5                                 # 62 instructions per two samples, all four chains
    # bytes 8..15 of each slot are never used
    assert run_kernel(i8x4_words(quad_signal(256, amps, dc, len(case)), junk=0xC3), 256 // 2, st, 7)[0] == got


def test_quad_mode7_dc_subtraction_is_exact_where_int8_would_wrap() -> None:
    """Q = +127 with DC -73 is +200: ssub8 would wrap it to -56 and qsub8 would clip it to +127, both a wrong angle."""
    import math
    dc = [(0, 0), (0, -73), (0, 0), (0, 0)]
    samples = [[(0, 0), (round(100 * math.cos(0.4 * k)), max(-128, min(127, round(200 * math.sin(0.4 * k)) - 73))),
                (0, 0), (0, 0)] for k in range(32)]
    words = i8x4_words(samples)
    ndc = neg_dc_words(dc)
    got, _, _ = run_kernel(words, len(samples) // 2, [1, 1, 0, 0, *ndc], 7)
    assert got == quad_reference(words, ndc, [1, 1, 0, 0])[0]
    assert any(q + 73 > 127 for ch in samples for i, q in ch[1:2])                     # the case really occurs
    wrapped = [[(i, s8(q + 73)) for i, q in ch] for ch in samples]                    # what ssub8 would leave
    assert got != quad_reference(i8x4_words(wrapped), neg_dc_words([(0, 0)] * 4), [1, 1, 0, 0])[0]


@pytest.mark.parametrize("chain", range(4))
def test_quad_mode7_lane_pairing(chain: int) -> None:
    """A tone on one chain alone comes out as its phase step: sxtab16 order (I0, I1) / ror 8 (Q0, Q1) is right."""
    import math
    for step in (0.3, -0.5):
        samples = [[(0, 0)] * 4 for _ in range(64)]
        for k, ch in enumerate(samples):
            ch[chain] = (round(100 * math.cos(step * k)), round(100 * math.sin(step * k)))
        out = run_kernel(i8x4_words(samples), 32, [1, 1, 0, 0, 0, 0, 0, 0], 7)[0]
        vals = [v - 256 if v > 127 else v for v in out[2:]]
        assert all(abs(v - step * 128 / math.pi) <= 2.5 for v in vals), (chain, step, vals[:6])
        # I and Q swapped (the wrong pairing) turns the step around
        swapped = [[(q, i) for i, q in ch] for ch in samples]
        sv = [v - 256 if v > 127 else v for v in run_kernel(i8x4_words(swapped), 32, [1, 1, 0, 0, 0, 0, 0, 0], 7)[0][2:]]
        assert all(abs(v + step * 128 / math.pi) <= 2.5 for v in sv)


def test_quad_mode7_state_is_continuous_across_jobs() -> None:
    amps, dc = QUAD_CASES["bench_dc"]
    words = i8x4_words(quad_signal(384, amps, dc, 9))
    st = [1, 1, 0, 0, *neg_dc_words(dc)]
    whole, st_whole, _ = run_kernel(words, 192, st, 7)
    a, mid, _ = run_kernel(words[:QW * 136], 68, st, 7)
    b, st_split, _ = run_kernel(words[QW * 136:], 124, mid, 7)
    assert a + b == whole and st_split == st_whole
    # the shortest job (4 samples, two turns) and a job that ends exactly at the end of the ring words:
    # run_kernel's memory raises on any read past the job, so neither reads ahead
    four, st4, _ = run_kernel(words[:QW * 4], 2, st, 7)
    assert four == whole[:4] and len(run_kernel(words[:QW * 4], 2, st, 7)[0]) == 4
    assert run_kernel(words[QW * 4:QW * 8], 2, st4, 7)[0] == whole[4:8]


def test_quad_mode7_loop_reads_bytes_0_to_7_of_each_16() -> None:
    """Two samples a turn: one ldrd of bytes 0..7 per 16 B slot, one PLD per 32 B line, no register copies."""
    loop = _loop("71")
    ops = [op for op, _ in loop]
    assert [a for op, a in loop if op == "pld"] == [["[r0, #256]"]]             # 16 samples ahead
    raw = [a for op, a in loop if op == "ldrd" and a[2] == "[r0]"]
    assert len(raw) == 2 and all(a[3] == "#16" for a in raw)                    # bytes 0..7, then the next slot
    assert not any(op in ("ldr", "ldrb") and "[r0" in " ".join(a) for op, a in loop)   # the ring only via ldrd
    assert ops.count("sxtab16") == 8 and "sxtb16" not in ops and "shsub16" not in ops
    assert sum(op in ("smuad", "smlad") for op in ops) == 16 and ops.count("sub") == 2
    assert not any(op in ("ssub8", "qsub8", "smusdx", "smlsdx", "mov", "ldmia", "it") for op in ops)
    assert [op for op in ops if op.startswith("str")] == ["strb", "strb"]       # one byte per sample, nothing else
    assert ops[-1] == "bne.n" and ops.count("cmp") == 1


def test_cp_block_reads_quad_at_16_bytes_a_sample() -> None:
    blk = _c_func(_read("s2_cp_hook_n3.c"), "static __attribute__((noinline)) uint32_t cp_demod_block(")
    assert "const uint32_t word_stride = 2u << (dup2 | in30 | is_quad);" in blk   # 4 words for QUAD
    assert "const int dup2      = (dual_mrc && (flags & CP_FLG_DUP2)) ? 1 : 0;" in blk   # no MRC pairing for QUAD
    assert "const uint32_t grp_shift   = 2u - (uint32_t)(in30 | is_quad);" in blk      # one output byte per sample
    assert "const uint32_t mode        = is_quad ? 7u : (in30 ? 6u : (uint32_t)(dual_mrc + dup2 + 3 * bw_decim2));" in blk


QPROBE_MAIN = r"""
int main(int argc, char **argv)
{
    /* argv: n_samps, then cold (0/1) per call; (n_samps * 4) words per call on stdin */
    static uint32_t w[1 << 18];
    unsigned n = 0;
    while (n < (1u << 18) && scanf("%x", &w[n]) == 1) n++;
    const uint32_t ns = (uint32_t)strtoul(argv[1], 0, 0);
    for (int i = 2; i < argc; i++) {
        uint32_t dc[4], ma;
        quad_dc_probe(w + (uint32_t)(i - 2) * (ns * 4u), ns, atoi(argv[i]), dc, &ma);
        printf("%08x %08x %08x %08x %u\n", dc[0], dc[1], dc[2], dc[3], ma);
    }
    return 0;
}
"""


def _quad_probe_harness(tmp_path: Path) -> Path:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("no host C compiler")
    hook = _read("s2_ap_hook.c")
    a = hook.index("static struct {\n    int32_t  dc_q10[8];")
    fn = hook[a:hook.index("\n}\n", hook.index("void quad_dc_probe(", a)) + 3]
    src = tmp_path / "qprobe.c"
    src.write_text('#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include "s2_dcf.h"\n'
                   + fn + QPROBE_MAIN, encoding="utf-8")
    exe = tmp_path / "qprobe.exe"
    subprocess.run([compiler, "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-attributes",
                    "-Wno-unused-function", "-I", str(ROOT / "sdr"), str(src), "-o", str(exe)],
                   check=True, timeout=90)
    return exe


def quad_probe_reference(calls: list[tuple[list[int], int]], n_samps: int) -> list[tuple[list[int], int]]:
    q10, gma, res = [0] * 8, 0, []
    for words, cold in calls:
        step = (n_samps >> 4) * QW or QW
        buf = [words[(k >> 1) * step + 2 + (k & 1)] for k in range(32)]
        v = [s8(buf[k >> 2] >> (8 * (k & 3))) for k in range(128)]
        dc = []
        ma = 0
        for c in range(8):
            m = sum(v[c::8]) >> 4
            q10[c] = m << 10 if cold else q10[c] + (((m << 10) - q10[c]) >> 4)
            dc_c = q10[c] >> 10
            dc.append(dc_c)
            es = sum(abs(v[k] - dc_c) for k in range(c, 128, 8))
            if es > ma:
                ma = es
        out = [pack(-dc[4 * (w >> 1) + (w & 1)], -dc[4 * (w >> 1) + (w & 1) + 2]) for w in range(4)]
        gma = ma if cold or gma == 0 else (gma * 7 + ma) >> 3
        res.append((out, gma))
    return res


def _probe(exe: Path, calls: list[tuple[list[int], int]], n_samps: int) -> list[tuple[list[int], int]]:
    stdin = "\n".join(f"{w:08x}" for words, _ in calls for w in words)
    out = subprocess.run([str(exe), str(n_samps), *[str(c) for _, c in calls]], input=stdin, capture_output=True,
                         text=True, check=True, timeout=60).stdout.split("\n")
    return [([int(x, 16) for x in line.split()[:4]], int(line.split()[4])) for line in out if line]


def test_ap_quad_dc_probe_reads_i8x4_and_scales_the_level_by_16(tmp_path: Path) -> None:
    """quad_dc_probe (s2_ap_hook.c, compiled for the host with s2_dcf.h): reads lag-0 bytes 8..15, fits all 4
    chains' circle DC (including RX1 -73), packs negated DC in mode 7's lane order, and reports max-chain
    mean_abs on the 16x i16x2 scale."""
    exe = _quad_probe_harness(tmp_path)
    amps, dc = [60, 50, 70, 55], [(-3, 3), (2, -73), (2, 4), (-1, -4)]
    ns = 1024
    sig = quad_signal(ns * 4, amps, dc, 3)
    calls = [(i8x4_words(sig[ns * i:ns * (i + 1)]), cold) for i, cold in enumerate((1, 0, 0, 0))]
    got = _probe(exe, calls, ns)
    ndc, ma = got[-1]
    found = [(-lanes(ndc[0])[0], -lanes(ndc[1])[0]), (-lanes(ndc[0])[1], -lanes(ndc[1])[1]),
             (-lanes(ndc[2])[0], -lanes(ndc[3])[0]), (-lanes(ndc[2])[1], -lanes(ndc[3])[1])]
    assert all(abs(f[0] - d[0]) <= 3 and abs(f[1] - d[1]) <= 3 for f, d in zip(found, dc)), found
    assert 16 * 25 < ma < 16 * 80                        # max-chain int8 x 16 (i16x2 scale)
    # Dead RX0/RX1 (stock 2R) get DC 0 and do not poison ANT2/ANT3
    amps2, dc2 = QUAD_CASES["dead_rx0_rx1"]
    ndc2, ma2 = _probe(exe, [(i8x4_words(quad_signal(ns, amps2, dc2, 7)), 1)], ns)[0]
    assert ndc2[0] == 0 and ndc2[1] == 0 and 16 * 20 < ma2 < 16 * 90


def test_ap_quad_probe_into_mode7_end_to_end(tmp_path: Path) -> None:
    """The AP's DC words drive the CP kernel: same bytes as the reference fed with the probe's DC."""
    exe = _quad_probe_harness(tmp_path)
    amps, dc = QUAD_CASES["bench_dc"]
    words = i8x4_words(quad_signal(512, amps, dc, 21))
    ndc = _probe(exe, [(words, 1)], 512)[0][0]
    got = run_kernel(words, 256, [1, 1, 0, 0, *ndc], 7)[0]
    assert got == quad_reference(words, ndc, [1, 1, 0, 0])[0]


def test_ap_hook_streams_quad_as_i8x4_on_the_high_ring() -> None:
    hook = _read("s2_ap_hook.c")
    assert "#define RXDFE_CFG_I8X4     0x00103100u" in hook
    fn = hook[hook.rindex("void run_iq_field_fm("):]
    fn = fn[:fn.index("\n}\n")]
    assert "rxdfe_arm_dma_wait(base, ring_base, ring_len, quad_mrc ? RXDFE_CFG_I8X4 : 0x00103100u," in fn
    # 16 B a sample (bytes 0..7 used): dup2 = 1 sets the ring stride, the DC probe follows the quad branch
    quad = fn[fn.index("if (quad_mrc) {"):fn.index("} else if (dual_mrc) {")]
    assert quad.index("dup2 = 1;") < quad.index("quad_dc_probe(psrc, 256u, 1, qdc, &qma);")
    assert "quad_dc_probe(chunk_src, take, (int)g_cp_need_reseed, qdc, &qma);" in fn
    assert "if (quad_mrc && (bw5 || !use_cp || decim2_bw || !(hook_caps() & ODJI_CAP_QUAD))) {" in fn
    assert "CP_OP_DEMOD_30M_QUAD" not in fn
    # The ring follows L1C's buffer footprint: high at 20 MHz and while L1C may run 4 chains.
    assert "static __attribute__((noinline)) int iq_ring_hi(void) { return iq_bw5() || g_l1c_4r; }" in hook
    assert "const uint32_t ring_base = iq_ring_base();" in fn
    # 16 B ring bytes per QUAD sample through the same wide stride as DUAL dup2
    assert "const int      wide           = dup2 | x2;" in fn


def test_ap_hook_writes_the_4r_request_before_the_tune() -> None:
    hook = _read("s2_ap_hook.c")
    assert "#define N3_QUAD4R_FLAG_ADDR  0x7124fff4u" in hook
    tune = hook[hook.index("case CMD_TUNE_5G: {"):]
    tune = tune[:tune.index("case CMD_SET_BW: {")]
    order = ["const uint32_t q4 = ((req->a1 & ODJI_TUNE_QUAD4R) && !iq_bw5()) ? 1u : 0u;",
             "n3_request_4r(q4);", "tune_5g_sync(nf, &ms);", "if (cur == nf && ms > 0u) g_l1c_4r = (uint8_t)q4;"]
    pos = [tune.index(t) for t in order]
    assert pos == sorted(pos)
    req = _c_func(hook, "static inline void n3_request_4r(uint32_t q4)")
    assert req.index("REG32(N3_QUAD4R_FLAG_ADDR) = q4;") < req.index('"dsb sy') < req.index("g_l1c_4r |= (uint8_t)q4;")
    restore = _c_func(hook, "static void restore_digital_stock(void)")
    assert "n3_request_4r(0u);" in restore
    assert hook.count("REG32(N3_QUAD4R_FLAG_ADDR) =") == 1 and hook.count("n3_request_4r(") == 3
    assert "static uint8_t  g_l1c_4r;" in hook


def test_tune_flag_bit_matches_in_hook_header_and_daemon() -> None:
    pat = r"#define ODJI_TUNE_QUAD4R\s+\((1u << \d+)\)"
    assert re.search(pat, _read("sdr/s2_cp_offload.h"))[1] == re.search(pat, _read("s2_sdr_daemon_n3.c"))[1] == "1u << 1"
