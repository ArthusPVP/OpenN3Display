# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
"""Keep every test away from real goggles.

A test that forgets a stand-in must fail here. It must never reach adb or the USB
helper: with goggles plugged in, it could install something on them.
"""

from __future__ import annotations

import pytest

from openn3display import device


@pytest.fixture(autouse=True)
def no_real_goggles(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(device, "find_adb", lambda preferred="": preferred or "adb-is-blocked-in-tests")
    monkeypatch.setattr(device, "find_opendji_root", lambda preferred="": preferred)
    monkeypatch.setattr(device, "run_as_admin", lambda *_a, **_k: (False, "blocked in tests"))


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
