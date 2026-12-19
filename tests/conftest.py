# SPDX-License-Identifier: GPL-3.0-or-later
"""Keep every test away from real goggles.

A test that forgets a stand-in must fail here. It must never reach adb or the USB
helper: with goggles plugged in, it could install something on them.
"""

from __future__ import annotations

import pytest

from openn3display import device, update


@pytest.fixture(autouse=True)
def no_real_goggles(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(device, "find_adb", lambda preferred="": preferred or "adb-is-blocked-in-tests")
    monkeypatch.setattr(device, "find_opendji_root", lambda preferred="": preferred)
    monkeypatch.setattr(device, "run_as_admin", lambda *_a, **_k: (False, "blocked in tests"))


@pytest.fixture(autouse=True)
def no_real_app_update(monkeypatch: pytest.MonkeyPatch, tmp_path_factory: pytest.TempPathFactory) -> None:
    """No test asks GitHub, starts the swap helper, or touches ~/.openn3display/update."""

    def blocked(*_a: object, **_k: object) -> None:
        raise OSError("the network is blocked in tests")

    monkeypatch.setattr(update, "_urlopen", blocked)
    monkeypatch.setattr(update, "_launch", blocked)
    folder = tmp_path_factory.mktemp("update_state")
    monkeypatch.setattr(update, "state_dir", lambda: folder)


@pytest.fixture
def goggles(tmp_path):
    from fake_goggles import FakeGoggles

    return FakeGoggles(tmp_path / "goggles")


@pytest.fixture
def ctl(goggles, monkeypatch: pytest.MonkeyPatch):
    """An AnalogController connected to the fake goggles."""
    from openn3display.analog import AnalogController
    from openn3display.config import StreamConfig

    c = AnalogController(StreamConfig())
    monkeypatch.setattr(c.dev, "shell", goggles.shell)
    monkeypatch.setattr(c.dev, "adb", goggles.adb)
    return c
