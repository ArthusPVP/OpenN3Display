# SPDX-License-Identifier: GPL-3.0-or-later
"""Phase 1B: the Phase 1A decoder options reach the receiver, the latency options (L2, L3) and the timing
fields exist, and every one of them is off / neutral until it is asked for. Offline checks only."""

from __future__ import annotations

import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1] / "device" / "analog-sdr"


def _source(name: str) -> str:
    return (ROOT / name).read_text(encoding="utf-8")


def _function(src: str, name: str) -> str:
    start = re.search(rf"^(?:static )?[\w ]+\**\b{name}\([^;{{]*\)\s*\{{", src, re.M)
    assert start, name
    return src[start.start():src.index("\n}", start.start()) + 2]


DAEMON = _source("s2_sdr_daemon_n3.c")
DISP = _source("n3_analog_disp.c")


# ---------------------------------------------------------------- receiver (s2_sdr_daemon_n3.c)

def test_decoder_config_carries_the_tuning_fields_with_the_magic() -> None:
    cfg = _function(DAEMON, "demod_ensure_config")
    assert "c.ext_magic  = CVBS_CFG_EXT_MAGIC;" in cfg
    for field, source in (("despike", "g_despike"), ("mono_comb", "g_mono_comb"), ("contrast", "g_contrast"),
                          ("brightness", "g_brightness"), ("gamma", "g_gamma"), ("sharpness", "g_sharpness"),
                          ("n_strips", "g_n_strips")):
        assert re.search(rf"c\.{field}\s*= .*{source}", cfg), field
    # The magic and the fields are set before either decoder call reads c.
    assert cfg.index("c.ext_magic") < cfg.index("cvbs_init(g_cv, &c)") < cfg.index("cvbs_config(g_cv, &c)")


def test_every_new_option_is_off_by_default() -> None:
    for name, value in (("g_despike", "0"), ("g_mono_comb", "0"), ("g_contrast", "0"), ("g_brightness", "0"),
                        ("g_gamma", "0"), ("g_sharpness", "0"), ("g_n_strips", "CVBS_STRIPS"),
                        ("g_pipe_epoch", "0"), ("g_read_8k", "0")):
        assert re.search(rf"^static int {name}\s*= {value};", DAEMON, re.M), name
    # set-strips accepts 4, 6 or 8 only; anything else is today's 4-strip grid
    assert "return (v == 6 || v == 8) ? v : CVBS_STRIPS;" in _function(DAEMON, "strips_arg")


COMMANDS = {
    "set-despike ": "g_despike", "set-mono-comb ": "g_mono_comb", "set-contrast ": "g_contrast",
    "set-brightness ": "g_brightness", "set-gamma ": "g_gamma", "set-sharpness ": "g_sharpness",
    "set-strips ": "g_n_strips", "set-pipe-epoch ": "g_pipe_epoch", "set-read-8k ": "g_read_8k",
}


@pytest.mark.parametrize("prefix", sorted(COMMANDS))
def test_analog_cmd_parses_each_new_command(prefix: str) -> None:
    """Each handler reads its number just after its own prefix, into its own variable."""
    m = re.search(rf'starts_with\(line, "{re.escape(prefix)}"\)\) \{{\s*{COMMANDS[prefix]} = (.*?);', DAEMON, re.S)
    assert m, prefix
    offset = re.search(r"parse_dec\(line \+ (\d+)\)", m[1])
    assert offset and int(offset[1]) == len(prefix), (prefix, m[1])
    assert DAEMON.count(f'"{prefix}"') == 1, prefix
    # next to the decoder commands that already existed
    assert DAEMON.index('"set-auto-level "') < DAEMON.index(f'"{prefix}"') < DAEMON.index('"set-bw "')


def test_tuning_commands_are_clamped_to_the_decoder_ranges() -> None:
    for prefix in ("set-contrast ", "set-brightness ", "set-gamma "):
        assert re.search(rf'"{prefix}"\)\) \{{\s*\w+ = clamp_int\(parse_dec\(line \+ \d+\), -CVBS_ADJ_MAX, CVBS_ADJ_MAX\);',
                         DAEMON), prefix
    assert re.search(r'"set-sharpness "\)\) \{\s*g_sharpness = clamp_int\(parse_dec\(line \+ 14\), 0, CVBS_SHARP_MAX\);',
                     DAEMON)


def test_bench_flag_files_are_read_at_start() -> None:
    assert '#define PATH_PIPE_EPOCH ODJI_DIR "/n3_pipe_epoch"' in DAEMON
    assert '#define PATH_READ_8K    ODJI_DIR "/n3_read_8k"' in DAEMON
    main = _function(DAEMON, "c_main")
    assert "g_pipe_epoch = path_exists(PATH_PIPE_EPOCH) ? 1 : 0;" in main
    assert "g_read_8k    = path_exists(PATH_READ_8K) ? 1 : 0;" in main
    # before the radio is opened, so the first stream read already has them
    assert main.index("path_exists(PATH_PIPE_EPOCH)") < main.index("probe_hook_live(&fd)")


def _sync_path() -> str:
    read = _function(DAEMON, "bulk_read_stream_to_ring")
    return read[read.index("Fallback for non-2048 B USB framing"):]


def test_l3_reads_8k_only_when_asked() -> None:
    sync = _sync_path()
    assert "static u8 s_fb_chunk[16384u]" in sync                 # the buffer keeps its size
    assert "const u32 fb_max = g_read_8k ? 8192u : (u32)sizeof(s_fb_chunk);" in sync
    assert "u32 chunk = rem > fb_max ? fb_max : rem;" in sync
    assert "bulk_xfer(fd, EP_IN, s_fb_chunk, chunk, timeout_ms)" in sync


def test_l2_pipelines_the_sync_path_only_when_asked_and_falls_back() -> None:
    sync = _sync_path()
    assert "const int pipe = g_pipe_epoch && next;" in sync
    # queued before the epoch's last read, through the existing machinery (one request at most: spec_submit)
    assert sync.index("if (pipe && rem <= fb_max) spec_submit(fd, next);") < sync.index("bulk_xfer(fd, EP_IN, s_fb_chunk")
    assert "if (!next || g_spec_disabled || g_spec_pending || g_spec_urb_live) return;" in _function(DAEMON, "spec_submit")
    # both failed-read exits turn pipelining off; a fresh link turns it back on
    assert sync.count("if (pipe) pipe_epoch_fallback(); return -1;") == 2
    fallback = _function(DAEMON, "pipe_epoch_fallback")
    assert "g_spec_disabled = 1;" in fallback
    assert "g_spec_disabled = 0; /* fresh link: pipelining may work again */" in DAEMON
    # the 2 KiB (Goggles 3) path is as before
    read = _function(DAEMON, "bulk_read_stream_to_ring")
    assert read.count("spec_submit(fd, next)") == 3


PERF_FIELDS = ["mode", "fp16", "std", "il", "clr", "di", "ant", "fps", "dec_us", "steps", "par", "ren_us", "di_us",
               "arr2buf_us", "q_us", "late", "conc%", "err", "clk", "burst%", "L", "reacq", "slips", "holes", "ovr",
               "dup", "txw", "m7lag_us", "pf", "cp", "dcfit", "usb_ms", "rtdrop", "freezes", "freeze_max_ms",
               "restarts", "poll_ms", "majflt", "l2", "l3", "strips"]


def test_perf_line_keeps_its_fields_and_adds_di_us() -> None:
    worker = _function(DAEMON, "demod_worker_main")
    line = worker[worker.index('buf_str(pp, "[perf] mode=V10 vm="'):worker.index("log_write(1, pb,")]
    keys = re.findall(r'buf_str\(pp, "(?:\[perf\] )?\s*([\w%]+)=', line)
    assert keys == PERF_FIELDS
    assert "g_di_us_acc / p_fields" in line
    assert "g_di_us_acc = 0ULL;" in worker[worker.index("log_write(1, pb,"):]


def test_di_us_times_every_native_render() -> None:
    timed = _function(DAEMON, "render_native_timed")
    assert "cvbs_render_native_rows(g_cv, dst, (int)SHM3_MAX_W, r0, r1);" in timed and "g_di_us_acc +=" in timed
    assert DAEMON.count("cvbs_render_native_rows(") == 1            # only there
    assert DAEMON.count("render_native_timed(") == 3                # its definition and the two callers
    assert "render_native_timed(" in _function(DAEMON, "video_stage_rows")
    assert "render_native_timed(" in _function(DAEMON, "render_live_video_band")


# ---------------------------------------------------------------- renderer (n3_analog_disp.c)

def test_renderer_never_includes_receiver_code() -> None:
    includes = re.findall(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', DISP, re.M)
    assert not [i for i in includes if "cvbs" in i or i.startswith(("sdr/", "s2_"))]
    assert "CVBS_CFG_EXT_MAGIC" not in DISP and "cvbs_cfg_t" not in DISP


def test_shm3_line_keeps_its_fields_and_adds_the_timing() -> None:
    fmt = DISP[DISP.index('"shm3: frames=%u'):]
    fmt = fmt[:fmt.index("\\n\"")]
    keys = re.findall(r"([\w]+)=", fmt)
    assert keys == ["frames", "fps", "freq", "rssi", "hsync", "mode", "blit_us", "fmt", "scale_us", "work_us",
                    "inflight", "recyc_us", "recyc_n"]


def test_push_and_recycle_are_counted() -> None:
    recycle = _function(DISP, "recycle_frame")
    assert "__atomic_exchange_n(&push_us[i], 0," in recycle and "__atomic_fetch_add(&recyc_n, 1u," in recycle
    push = _function(DISP, "disp_push_counted")
    assert push.index("__atomic_store_n(&push_us[i], now_us()") < push.index("real_disp_push(inst, plane, fb)")
    assert "return rc;" in push
    main = _function(DISP, "main")
    assert main.index("!disp_push)") < main.index("real_disp_push = disp_push;") < main.index("disp_push = disp_push_counted;")
    assert main.index("disp_push = disp_push_counted;") < main.index("reg_cb(disp_inst, plane, (void *)recycle_frame")


def test_new_settings_start_neutral_and_conf_version_stays() -> None:
    assert "#define ANALOG_CONF_VERSION 2" in DISP
    init = _function(DISP, "input_init")
    assert "ic->brightness = ic->contrast = ic->gamma = 0;" in init
    assert "ic->sharpness = 0;" in init and "ic->despike = ic->mono_comb = 0;" in init
    assert "send_picture_tuning(ic);" in _function(DISP, "load_and_apply_analog_conf")


# A host build of the renderer's own conf code (copied out of n3_analog_disp.c, unchanged), with doubles for
# what it calls. n3_analog_disp.c itself needs the goggles' libraries.
HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
static int test_rename(const char *from, const char *to) { remove(to); return (rename)(from, to); }
#define rename(a, b) test_rename(a, b)
#endif
#define ANALOG_CONF_PATH "analog.conf"
#define ANALOG_CONF_VERSION 2
@DEFINES@
enum { ANT_MODES = 4, ANT_DUAL = 3 };
static const char k_band_names[5] = { 'R', 'F', 'E', 'B', 'A' };
static const char *k_ant_names[ANT_MODES] = { "AUTO", "ANT2", "ANT3", "DUAL" };
static const char *k_ant_cmds[ANT_MODES] = { "set-antenna auto\n", "set-antenna ant2\n", "set-antenna ant3\n",
                                             "set-antenna dual\n" };
static int dvr_mode;
typedef struct {
    int band_idx, ch_idx, std_mode, fast_bw, preset, auto_level, ant_mode, vsign_pos, aspect_16_9, show_osd;
    int saturation, brightness, contrast, gamma, sharpness, despike, mono_comb;
    const char *cmd_path;
} input_ctl_t;
static char sent[4096];
static void send_analog_cmd(const char *path, const char *line)
{
    (void)path;
    strncat(sent, line, sizeof sent - strlen(sent) - 1);
}
@FUNCTIONS@
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("line %d: %s\n", __LINE__, #x); } } while (0)
static input_ctl_t fresh(void)
{
    input_ctl_t ic = { .ch_idx = 0, .preset = 1, .ant_mode = ANT_DUAL, .vsign_pos = 1, .aspect_16_9 = 1,
                       .saturation = 60, .cmd_path = "analog.cmd" };
    sent[0] = 0;
    return ic;
}
static void put(const char *text)
{
    remove(ANALOG_CONF_PATH);
    if (!text) return;
    FILE *f = fopen(ANALOG_CONF_PATH, "w");
    fputs(text, f);
    fclose(f);
}
static int neutral(const input_ctl_t *ic)
{
    return !ic->brightness && !ic->contrast && !ic->gamma && !ic->sharpness && !ic->despike && !ic->mono_comb;
}
static int sent_tuning(void)
{
    static const char *const cmds[] = { "set-brightness", "set-contrast", "set-gamma", "set-sharpness",
                                        "set-despike", "set-mono-comb" };
    for (unsigned i = 0; i < sizeof cmds / sizeof cmds[0]; i++) if (strstr(sent, cmds[i])) return 1;
    return 0;
}
int main(void)
{
    /* A conf saved before Phase 1B: everything new stays neutral and nothing new is sent. */
    input_ctl_t ic = fresh();
    put("conf_v=2\nband=F\nch=4\nstd=1\nfast_bw=0\npreset=1\nauto_level=1\nvsign=1\naspect169=0\nosd=1\n"
        "saturation=90\ndvr_mode=2\n");
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(ic.band_idx == 1 && ic.ch_idx == 3 && ic.std_mode == 1 && ic.auto_level == 1 && ic.saturation == 90);
    CHECK(neutral(&ic) && !sent_tuning());
    CHECK(strstr(sent, "set-sat 90\n") && strstr(sent, "set-auto-level 1\n") && strstr(sent, "renderer-yuv 1\n"));
    /* conf_v=1 and no conf at all: the same */
    ic = fresh();
    put("conf_v=1\npreset=0\n");
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(neutral(&ic) && !sent_tuning() && ic.preset == 1);
    ic = fresh();
    put(NULL);
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(neutral(&ic) && !sent_tuning() && strstr(sent, "set-sat 60\n"));
    /* Saved choices are loaded and sent. */
    ic = fresh();
    put("conf_v=2\nbrightness=5\ncontrast=-10\ngamma=20\nsharpness=2\ndespike=1\nmono_comb=1\n");
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(ic.brightness == 5 && ic.contrast == -10 && ic.gamma == 20 && ic.sharpness == 2);
    CHECK(ic.despike == 1 && ic.mono_comb == 1);
    CHECK(strstr(sent, "set-brightness 5\nset-contrast -10\nset-gamma 20\nset-sharpness 2\nset-despike 1\n"
                       "set-mono-comb 1\n") != NULL);
    /* Neutral ones are not sent, others are. */
    ic = fresh();
    put("conf_v=2\nbrightness=0\ncontrast=15\ngamma=0\nsharpness=0\ndespike=0\nmono_comb=0\n");
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(strstr(sent, "set-contrast 15\n") && !strstr(sent, "set-brightness") && !strstr(sent, "set-despike"));
    /* Values off the menu's grid or out of range are ignored. */
    ic = fresh();
    put("conf_v=2\nbrightness=25\ncontrast=3\ngamma=-25\nsharpness=7\n");
    load_and_apply_analog_conf(&ic, 0, 0);
    CHECK(neutral(&ic) && !sent_tuning());
    /* Saved and read back. */
    ic = fresh();
    ic.brightness = -20; ic.contrast = 20; ic.gamma = -5; ic.sharpness = 3; ic.despike = 1; ic.mono_comb = 0;
    save_analog_conf(&ic);
    input_ctl_t back = fresh();
    load_and_apply_analog_conf(&back, 0, 0);
    CHECK(back.brightness == -20 && back.contrast == 20 && back.gamma == -5 && back.sharpness == 3);
    CHECK(back.despike == 1 && back.mono_comb == 0);
    FILE *f = fopen(ANALOG_CONF_PATH, "r");
    char text[1024] = { 0 };
    CHECK(f && fread(text, 1, sizeof text - 1, f) > 0);
    if (f) fclose(f);
    CHECK(strncmp(text, "conf_v=2\n", 9) == 0);
    /* One menu step, round at the ends; the text the menu shows */
    CHECK(picture_adj_step(0, 1) == 5 && picture_adj_step(0, -1) == -5);
    CHECK(picture_adj_step(20, 1) == -20 && picture_adj_step(-20, -1) == 20);
    char t[8];
    picture_adj_text(t, sizeof t, 0);   CHECK(!strcmp(t, "0"));
    picture_adj_text(t, sizeof t, 5);   CHECK(!strcmp(t, "+5"));
    picture_adj_text(t, sizeof t, -20); CHECK(!strcmp(t, "-20"));
    remove(ANALOG_CONF_PATH);
    printf("%d failures\n", failures);
    return failures != 0;
}
"""


@pytest.fixture(scope="module")
def conf_harness(tmp_path_factory: pytest.TempPathFactory) -> Path:
    compiler = shutil.which("gcc") or shutil.which("cc")
    if not compiler:
        pytest.skip("Host C compiler unavailable")
    names = ("PICTURE_ADJ_MAX", "PICTURE_ADJ_STEP", "SHARPNESS_MAX", "SATURATION_MIN", "SATURATION_MAX",
             "SATURATION_STEP")
    defines = "\n".join(re.search(rf"^#define {n} .*$", DISP, re.M)[0] for n in names)
    functions = "\n\n".join(_function(DISP, n) for n in (
        "picture_adj_load", "picture_adj_step", "picture_adj_text", "send_picture_tuning", "save_analog_conf",
        "load_and_apply_analog_conf"))
    work = tmp_path_factory.mktemp("conf")
    src = work / "conf_harness.c"
    src.write_text(HARNESS.replace("@DEFINES@", defines).replace("@FUNCTIONS@", functions), encoding="utf-8")
    exe = work / "conf_harness.exe"
    extra = os.environ.get("N3_TEST_CFLAGS", "").split()
    subprocess.run([compiler, "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", *extra, src, "-o", exe],
                   check=True, timeout=90)
    return exe


def test_analog_conf_is_backward_compatible(conf_harness: Path, tmp_path: Path) -> None:
    out = subprocess.run([conf_harness], cwd=tmp_path, capture_output=True, text=True, timeout=60)
    assert out.returncode == 0, out.stdout + out.stderr
