# SPDX-License-Identifier: LicenseRef-PolyForm-Strict-1.0.0
"""The three licences stay apart (THIRD_PARTY_NOTICES.md section 1)."""

from __future__ import annotations

from pathlib import Path
import re

REPO = Path(__file__).resolve().parents[1]
STRICT, MIT, GPL = "LicenseRef-PolyForm-Strict-1.0.0", "MIT", "GPL-3.0-or-later"
SOURCES = {".py", ".c", ".h", ".cpp", ".inc", ".ld", ".sh", ".ps1"}
OTHERS = {"nvEncodeAPI.h", "n3_ui_font.h"}  # NVIDIA and the Roboto font


def _files() -> dict[Path, str]:
    """Every source file of the project with the licence in its header."""
    found = {}
    for top in ("src", "host", "device", "tests", "tools"):
        for p in (REPO / top).rglob("*"):
            if p.suffix in SOURCES and p.name not in OTHERS and not p.name.startswith("OMX_"):
                head = p.read_text(encoding="utf-8", errors="replace")[:400]
                m = re.search(r"SPDX-License-Identifier: ([\w.-]+?)\.?(?=\s|$)", head)
                found[p] = m[1] if m else ""
    return found


def test_every_source_file_names_its_licence() -> None:
    assert [str(p) for p, lic in _files().items() if lic not in (STRICT, MIT, GPL)] == []


def test_gpl_and_polyform_files_never_include_each_other() -> None:
    files = _files()
    by_name = {p.name: lic for p, lic in files.items()}
    for p, lic in files.items():
        if lic not in (STRICT, GPL) or p.suffix not in (".c", ".h", ".inc", ".cpp"):
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for name in re.findall(r'^\s*#\s*include\s*"([^"]+)"', text, re.M):
            assert {lic, by_name.get(Path(name).name, "")} != {STRICT, GPL}, f"{p.name} includes {name}"


def test_files_that_must_stay_mit() -> None:
    """Code from OpenDJI and djAI, and the scripts that belong to the GPL programs' source."""
    analog = REPO / "device/analog-sdr"
    keep = [*analog.glob("*.sh"), analog / "build_userspace.ps1", analog / "build_hooks.ps1", analog / "n3_lk_load.c",
            analog / "n3_lk_load.h", analog / "n3_mjdec.h", REPO / "device/api.h", REPO / "device/pc-display/pc_omx.c",
            REPO / "src/openn3display/elf_validate.py"]
    files = _files()
    assert {p.name: files[p] for p in keep if files[p] != MIT} == {}


def test_packages_carry_every_licence_text() -> None:
    assert "PolyForm Strict License 1.0.0" in (REPO / "LICENSE").read_text(encoding="utf-8")
    assert (REPO / "LICENSE-MIT").read_text(encoding="utf-8").startswith("MIT License")
    build = (REPO / "build_exe.ps1").read_text(encoding="utf-8")
    ci = (REPO / ".github/workflows/ci.yml").read_text(encoding="utf-8")
    for name in ("LICENSE", "LICENSE-MIT", "THIRD_PARTY_NOTICES.md"):
        assert f'"{name}"' in build and re.search(rf"^\s+{re.escape(name)}$", ci, re.M), name
    assert '"build_hooks.ps1"' in build and "device/analog-sdr/sdr/LICENSE" in ci
