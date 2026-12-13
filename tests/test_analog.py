"""Unit tests for the N3 5.8 GHz Sparrow2 Analog FPV module."""

from __future__ import annotations

import pytest

from openn3display.analog import FPV_BANDS, channel_freq_mhz, verify_analog_bundle


def test_channel_freq_mhz() -> None:
    assert channel_freq_mhz("R", 1) == 5658
    assert channel_freq_mhz("r", 5) == 5806
    assert channel_freq_mhz("F", 4) == 5800
    assert len(FPV_BANDS) == 5
    with pytest.raises(ValueError):
        channel_freq_mhz("Z", 1)
    with pytest.raises(ValueError):
        channel_freq_mhz("R", 9)


def test_verify_analog_bundle_sha256() -> None:
    ok, msg = verify_analog_bundle()
    assert ok, msg
    assert "verified" in msg


def test_uninstall_bundle_aborts_if_stop_fails(monkeypatch: pytest.MonkeyPatch) -> None:
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    ctrl = AnalogController(StreamConfig())
    monkeypatch.setattr(ctrl, "_ensure_adb", lambda: (True, "ok"))
    monkeypatch.setattr(ctrl, "stop_analog", lambda: (False, "restore timed out"))
    shell_called = False

    def fake_shell(*_a, **_kw):
        nonlocal shell_called
        shell_called = True
        raise AssertionError("rm -rf should not run when stop_analog fails")

    monkeypatch.setattr(ctrl.dev, "shell", fake_shell)
    ok, msg = ctrl.uninstall_bundle()
    assert not ok
    assert "restore timed out" in msg
    assert not shell_called


def test_cli_stream_preserves_saved_settings(monkeypatch: pytest.MonkeyPatch) -> None:
    from openn3display import cli
    from openn3display.config import StreamConfig

    saved = StreamConfig(fps=120, bitrate="20M", bufsize="600K", duration_sec=15.0)
    captured: dict[str, StreamConfig] = {}

    monkeypatch.setattr(cli, "load_settings", lambda: saved)

    class DummyWorker:
        def __init__(self, cfg: StreamConfig, **_kw) -> None:
            captured["cfg"] = cfg

        def run(self) -> None:
            return None

    monkeypatch.setattr(cli, "StreamWorker", DummyWorker)
    rc = cli.main(["stream", "--dry-run-enc", "--no-device-launch"])
    assert rc == 0
    assert captured["cfg"].fps == 120
    assert captured["cfg"].bitrate == "20M"
    assert captured["cfg"].bufsize == "600K"
    assert captured["cfg"].duration_sec == 15.0


def test_sync_video0_binary_fails_closed_without_manifest(tmp_path, monkeypatch: pytest.MonkeyPatch) -> None:
    import openn3display.device as dev_mod
    from openn3display.config import StreamConfig
    from openn3display.device import DeviceController

    fake_bin = tmp_path / "n3_video0_rx"
    fake_bin.write_bytes(b"fake")
    monkeypatch.setattr(dev_mod, "bundled_video0_rx", lambda: fake_bin)
    monkeypatch.setattr(dev_mod, "validate_executable", lambda _p: None)

    dc = DeviceController(StreamConfig())
    ok, msg = dc.sync_video0_binary()
    assert not ok
    assert "manifest missing" in msg.lower()


def test_analog_dvr_controls_and_clip_listing(tmp_path, monkeypatch: pytest.MonkeyPatch) -> None:
    from types import SimpleNamespace
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    ctrl = AnalogController(StreamConfig())
    monkeypatch.setattr(ctrl, "_has_adb", lambda: True)

    monkeypatch.setattr(ctrl.dev, "shell", lambda *_a, **_kw: SimpleNamespace(returncode=0, stdout="NO_DAEMON\n", stderr=""))
    ok, msg = ctrl.set_dvr("start")
    assert not ok
    assert "not running" in msg.lower()

    monkeypatch.setattr(
        ctrl.dev,
        "shell",
        lambda *_a, **_kw: SimpleNamespace(
            returncode=0,
            stdout="recording=1\ndvr_frames=120\ndvr_file=/data/local/tmp/odji/dvr/N3_0001.avi\n",
            stderr="",
        ),
    )
    ok, msg = ctrl.set_dvr("start")
    assert ok
    assert "N3_0001.avi" in msg and "120" in msg

    monkeypatch.setattr(
        ctrl.dev,
        "shell",
        lambda *_a, **_kw: SimpleNamespace(
            returncode=0,
            stdout="1048576 /data/local/tmp/odji/dvr/N3_0001.avi\n2048 /sdcard/DCIM/OpenN3Display/N3_0002.avi\n",
            stderr="",
        ),
    )
    ok, clips, _ = ctrl.list_dvr_clips()
    assert ok and len(clips) == 2
    assert clips[0]["name"] == "N3_0001.avi" and clips[0]["size_bytes"] == 1048576

    ok_bad, _, msg_bad = ctrl.pull_dvr_clip("../etc/passwd")
    assert not ok_bad and "invalid" in msg_bad.lower()

    def fake_adb(*args, **_kw):
        if args[0] == "pull":
            from pathlib import Path
            Path(args[2]).write_bytes(b"RIFF....AVI ")
            return SimpleNamespace(returncode=0, stdout="", stderr="")
        return SimpleNamespace(returncode=0, stdout="", stderr="")

    monkeypatch.setattr(ctrl.dev, "adb", fake_adb)
    ok_p, dest, _ = ctrl.pull_dvr_clip("/data/local/tmp/odji/dvr/N3_0001.avi", local_dir=tmp_path)
    assert ok_p and dest is not None and dest.exists()
