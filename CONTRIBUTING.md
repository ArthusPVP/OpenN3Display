# Contributing to OpenN3Display

Bug reports, test results and ideas are always welcome. Most of the code is under a licence that does not allow changes without permission, so **please open an issue and ask before you change code**. Because this project interacts with consumer hardware (DJI Goggles N3), please follow our safety and licensing guidelines strictly.

## Safety Rules for Device Changes
1. **Never modify stock partitions or stock files** (`/system`, `/boot`, `/recovery`, `/vendor/mod_pc_display.so`, `/vendor/mod_display_hook.so`, `fstab`).
2. **Never enable persistence at boot for `/vendor` `.so` mods.** Experimental `.so` files must only be launched on demand and must cleanly restore stock UI (`setprop dji.glasses_service 1`). Optional boot persistence must stay confined to `/cache/upgrade_test` (zero `/vendor` writes, 1-click removable).
3. **Always keep `/vendor` read-only** outside atomic `temp -> sync -> rename -> chmod -> md5 -> ro` writes.
4. **Never bypass SELinux policy** (`setenforce 0`) or relabel system directories.
5. **Measure before optimizing**: latency claims must be backed by glass-to-glass camera measurements (120/240 fps phone footage of a millisecond clock).

## Licensing & Clean-Room Policy
- OpenN3Display's own code is **source-available** under the PolyForm Strict License 1.0.0 ([LICENSE](LICENSE)). With permission you can send a pull request; how your part is licensed is agreed in the issue first.
- Files taken from OpenDJI and djAI, and the scripts that build and start the GPL programs, are MIT ([LICENSE-MIT](LICENSE-MIT)).
- New files need the matching `SPDX-License-Identifier` line. Never include a PolyForm file from a GPL file or the other way round.
- The Analog SDR components (`device/analog-sdr/s2_sdr_daemon_n3.c`, `s2_ap_hook.c`, `s2_cp_hook_n3.c`, `sdr/*`) are under `GPL-3.0-or-later` — see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Do **not** copy AGPL-3.0 code from external projects (`E420Z` reference mod, `tinkerglass`, `OpenG3`, `toolya`). Citing public documentation or independent hardware findings is encouraged with attribution in [docs/REFERENCES.md](docs/REFERENCES.md).

## Knowledge Transfer & Architecture Docs
- **New developers / AI agents:** Start with [docs/AGENT_KT.md](docs/AGENT_KT.md) (§0–§6) and [docs/ANALOG_RESEARCH.md](docs/ANALOG_RESEARCH.md) for authorized receive-only project scope, N3 (`e3t_zv300`, `01.00.0900`) memory/IPC reference tables, forensic methodology, negative-result traps, and non-blocking PowerShell/ADB workflows.

## Development Setup
```powershell
python -m pip install -r requirements.txt
python -m pip install -e .
pytest -v
python -m openn3display
```
