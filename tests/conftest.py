# SPDX-License-Identifier: MIT
"""Keep every test away from real goggles.

A test that forgets a stand-in must fail here. It must never reach adb: with
goggles plugged in, it could change something on them.
"""

from __future__ import annotations

import pytest

from openn3display import device


@pytest.fixture(autouse=True)
def no_real_goggles(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(device, "find_adb", lambda preferred="": preferred or "adb-is-blocked-in-tests")
    monkeypatch.setattr(device, "find_opendji_root", lambda preferred="": preferred)
