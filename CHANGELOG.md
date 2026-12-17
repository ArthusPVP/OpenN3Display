# Changelog

All notable changes to **OpenN3Display** are documented in this file.

## [0.4.2] — (2026-12-17)

- **New license:** OpenN3Display is now free software under GPL-3.0-or-later ([LICENSE](LICENSE)). You may use, share, change and sell it, as long as you pass on the source and the same rights. Our own programs come with a permission to link DJI's and NVIDIA's closed libraries. Files from OpenDJI and djAI stay MIT, and earlier versions keep their license. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- Nothing else changed: the app, the PC sender and the programs on the goggles work as in 0.4.1.
- The portable ZIP now contains the complete source code in `source/`, not only the part for the analog receiver.
- The three Analog scripts for the goggles changed in their license line only, so the app offers an update of the goggles files once.

## [0.4.1] — (2026-12-17)

- Fixed Analog staying on `Starting the receiver` for good when the first radio setup failed. The receiver now tries again. If three setups bring no picture, it stops, says so on the screen and goes back to the DJI screen. Once a picture has been there, it keeps trying for as long as the session runs. Offline tests only, not yet seen on the goggles.
- The screen before the first picture now shows what the radio setup is doing and when it tries again. It also says when the menu's files are older than the app's (`Menu files out of date - run Update in PC app`). If the receiver has stopped, it shows that for 2 s and goes back to the DJI screen instead of waiting. Offline tests only, not yet seen on the goggles.
- Fixed the app not opening at a Windows display scaling from 125 % to 149 %. Its icons were cut from one pixel outside their picture sheet, which stopped the window from being created. Pictures at 125–149 % are now cut to exact edge sizes with fixed spinner bounds. Tested on a PC by opening the window at nine scalings from 100 % to 300 %.
- Fixed the Ctrl+Alt+S shortcut, which almost never worked: the window's own message loop took the key press first. It now runs on its own thread, checks its own hotkey ID, uses a private `user32` handle, and stops cleanly before re-registering. The log says when another program uses the shortcut.
- Fixed **Uninstall everything** refusing with "Safety abort" when the Analog files were already gone or never installed. It mistook its own command for a running session. Offline tests only.
- The sender now ends with the app, also when the app crashes or is ended in Task Manager. Before, it kept the PC picture on the goggles and could fight the next stream. Tested on a PC with a stand-in for the sender.
- A complete `/vendor` backup is never replaced by a new one, and a backup that fails halfway leaves the earlier files alone. Offline tests only.
- `analog-install` and Persistent Root now refuse goggles whose firmware is unknown or not supported, `analog-scan` refuses a firmware known to be unsupported, and `analog-install` refuses while Analog is running. Offline tests only.
- Starting a stream no longer fails silently when the settings file can't be written.
- A phone or an emulator on USB no longer gets in the way. With several devices on adb, every command now goes to the goggles only, a phone alone is no longer taken for them, and two pairs of goggles are refused with a clear message. Offline tests only, with a stand-in for adb.
- Closing the window while something is still running no longer freezes it. It stays responsive, its title names what it is waiting for, and it closes when that is done, after 45 s at the latest. An install is still never cut off.
- Fixed all buttons staying off until a restart of the app when an operation started while the goggles were being read. Offline tests only.
- When the app can't read goggles that already have ADB on, for example because they are still starting, it now says so and tries again about every 15 s. Before, it blamed developer access and stopped. Offline tests only.
- Connecting now says why it failed, for example a missing driver or `adb.exe`, instead of "Timed out after 20s". When the goggles don't answer in time, the app says that instead of showing the start of a script.
- The check before a stream tests only the chosen encoder, or stops at the first one that works, and Cancel ends it between two tests.
- One bad value in the settings file resets only that setting, and the old file is kept as `settings.json.bad`.
- The support report now collects the logs the goggles really write (Analog start, radio, menu, PC stream), lists the missing ones, and replaces the Windows user folder with `%USERPROFILE%`.
- Smaller fixes: adb from WinGet is found without PATH, errors in background tasks reach the log, and hidden pages no longer keep the app busy. On the command line, `stream` reports a DJI screen that didn't come back, and the backup commands use the folder from the settings.
- The test picture in Settings > Analog no longer blocks **Start Analog** for 14 s after it has ended, and its row keeps its name instead of saying `Starting the test picture...` from then on. On the goggles a start right after the test picture worked 2 of 2 times, with a picture after 13.3 and 16.1 s. Those were started by command; pressing the buttons themselves was not tested ([§34.10](docs/ANALOG_RESEARCH.md#3410-version-041-on-the-goggles-2026-12-17-0045-to-0110)).
- Analog: new radio hooks (`s2_ap_hook.bin` + `s2_cp_hook_n3.bin`). The gain now goes to the radio with every picture request instead of as a separate command, in even steps; the old jump of 15-17 dB between two steps is gone, and `dcf_ratio()` shifts in 64 bits. On the goggles it ran for 329 s in one go at 59.91 fps on average, with no new lost blocks, no freezes, no `site=5` and no change of gain. That was with a strong signal; a medium or weak one is still to be tested ([§34.7](docs/ANALOG_RESEARCH.md#347-on-the-goggles-second-session-2026-12-16-1844-to-2121), [§34.10](docs/ANALOG_RESEARCH.md#3410-version-041-on-the-goggles-2026-12-17-0045-to-0110)).
- Analog: both antennas are combined by default (**DUAL**). If the radio can't do that, it goes back to the better single antenna by itself. AUTO, ANT2 and ANT3 can still be chosen in the menu. On the goggles 8 of 8 starts came up in DUAL at 60 fps and none fell back. In 6 of them the radio first delivered the slower two-antenna format; one retune fixed that each time, after 72 to 98 lost blocks in the first moments ([§34.10](docs/ANALOG_RESEARCH.md#3410-version-041-on-the-goggles-2026-12-17-0045-to-0110)).
- Analog: colour stays on with a weaker signal, down to about 8 dB signal to noise instead of about 12-14 dB. Noise and black-and-white cameras stay without colour in the tests. With noise added on the PC to a recording from the goggles, 98 % of fields had colour at 8 dB, against 12 % with the old rule (these 8 dB are about 3 dB easier than the ones above, because the noise was added before the radio's filter). On the goggles colour was on throughout with a strong signal and ended when the signal went away. A weak transmitter at range was not tested ([§34.8](docs/ANALOG_RESEARCH.md#348-shipped-for-the-next-goggles-run-pld-at-10-mhz-weak-colour-dual-by-default-2026-12-17-pc-only), [§34.10](docs/ANALOG_RESEARCH.md#3410-version-041-on-the-goggles-2026-12-17-0045-to-0110)).
- Analog: the radio core fetches its data early (`pld`) at 10 MHz. Measured on the goggles, its load is 69.8 % for a full-size job (about 28.4 cycles per sample) and 71 % over all jobs, down from about 90 % ([§34.10](docs/ANALOG_RESEARCH.md#3410-version-041-on-the-goggles-2026-12-17-0045-to-0110)).
- Not tested on the goggles in this version: PAL, a start after a power-on, pressing the buttons in Settings > Analog, recording, a weak transmitter at range, and an O4 link to an aircraft afterwards.
- Analog, 20 MHz: still a bench option behind `bw5_experimental`, now supported by the included radio hooks. It runs at the full 30.72 MSPS on every start (20 of 20, was 4 of 7) at 55 % load (was 111 %), but still loses 4 to 10 blocks per second, and changing the antenna reset the radio in 6 of 12 tries ([§34.9](docs/ANALOG_RESEARCH.md#349-20-mhz-3072-msps-all-findings-in-one-place)).
- Packaging & CI: the portable build now includes the licences, versions and source commit of FFmpeg and the adb notice (with version-verified fallback to an earlier package's `licenses` folder), and stops if one is missing. `build_exe.ps1 -RebuildSender` no longer ends up in the wrong folder. `SHA256SUMS.txt` always uses LF line endings, CI runs on `dev` as well as `main`, and `docs/AGENT_KT.md` matches `THIRD_PARTY_NOTICES.md`.

## [0.4.0] — New Analog Menu and HUD, Channel Search, MP4 Recording, Guided Setup (2026-12-16)

- **New license:** our own code is now under the PolyForm Strict License 1.0.0 instead of MIT. You may use it for noncommercial purposes; sharing, changing or commercial use needs permission. The analog radio and decoder code stays GPL-3.0-or-later, and files from OpenDJI and djAI stay MIT. Versions published before this change keep their license. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- New Analog menus and HUD on the goggles. One goggles test: 59.9 fps with the menu open, at most 9.0 ms of work per frame ([§29.4](docs/ANALOG_RESEARCH.md#294-first-goggles-test-2026-12-15)):
  - The in-flight menu is a panel on the left side, so the middle of the picture stays free. OK opens it, the joystick moves, and Back only goes back. A joystick push in flight opens a channel grid instead of tuning at once. A double tap on Back no longer leaves Analog; holding Back for 1.2 s still does.
  - Until the joystick is ready the menu shows `Loading menu`. If it doesn't come within 60 s, OK can still start and stop a recording.
  - The HUD sits in the corners: signal bars, channel, recording time and the goggles' battery voltage. Weak signal, no signal and recording problems are shown in plain words.
  - The last channel is remembered for the next start, also after a scan or a change from the PC. A scan that finds nothing goes back to the channel you had. After a scan the goggles now measure how far the drone's signal is from the channel tuned and move to the channel it is on. The first two versions ended on B8, F7 or an empty channel instead of A1. On the goggles the new one found A1 in three of three searches, and reported no channel with the drone off.
  - Menu, HUD and the text line in recordings are drawn at the full 1920x1080 of the display. Before, each pixel of the text was a block of 3x3. [Details](docs/ANALOG_RESEARCH.md#295-fixes-after-the-first-test-2026-12-15)
  - Settings > Analog has a Start button that names the channel, plus picture shape, recording format, status line and test picture.
- Fixes after the first goggles session with all of this together. Tested on the goggles in a second session, except the channel change from the PC after a restart ([§31](docs/ANALOG_RESEARCH.md#31-goggles-session-with-everything-merged-2026-12-16), [§32.4](docs/ANALOG_RESEARCH.md#324-the-new-version-on-the-goggles)):
  - The channel search no longer ends on B8 when the transmitter on A1 is slightly off frequency. It now measures the transmitter from 3 MHz below, where the reading is reliable; 10 of 10 searches on the goggles ended on the right channel ([§32.3](docs/ANALOG_RESEARCH.md#323-search-readings-that-mean-nothing)). It also looks at the channel you had, in case the transmitter was switched on during the search.
  - Pressing Start Analog while the PC's Stop is still finishing no longer resets the radio twice at once. Starts and stops now wait for each other.
  - Recording after an update fails until the goggles are restarted. The goggles and the app now say so.
  - The PC can change the channel of an Analog session that was started on the goggles after a power-on.
  - Stopping Analog could crash the goggles, which then restarted on their own. All four crashes on record came right after our launcher had started DJI's performance logger again. Analog now leaves that logger alone ([§32.2](docs/ANALOG_RESEARCH.md#322-crashes-after-a-stop-sys_perf_log)).
- No more short freezes when the goggles' storage is busy. The picture used to go through a file there and now stays in memory. With the storage kept busy for two minutes: no freezes, against 28 of up to 0.3 s through the file ([§33.1](docs/ANALOG_RESEARCH.md#331-freezes-the-picture-is-now-shared-through-memory)). A start after a power-on and a recording with it are still to be checked.
- Start Analog on the goggles now says `Starting Analog...` as soon as it is pressed, and a second press no longer starts Analog again after you leave it. Not yet seen on the goggles ([§33.2](docs/ANALOG_RESEARCH.md#332-start-analog-answers-the-press)).
- New window with guided steps. The pages are now Analog, Stream, Device and Logs. The app finds the goggles on USB before a driver or ADB is there, reads them once ADB is on, and shows one next step at a time. Checked on a PC without goggles; a full setup on hardware is still open.
- The app compares the goggles with its own files and offers **Install**, **Update**, **Repair** or nothing, instead of always **Install**. An update needs no uninstall and keeps the channel, picture settings and recordings. New files are copied and checked next to the old ones, then switched together with the menu. A failed switch puts the old version back, and an interrupted one is finished or undone at the next install. Persistent Root is updated last. Goggles with a newer version get no button.
  - On hardware (2026-12-15): refreshing Persistent Root left by an older version (17 s), a full reinstall (36 s, settings and `/vendor` contents unchanged), noticing a power cycle, and starting and stopping Analog from the window. Updating from older Analog files, a failed or interrupted switch and a first install are covered by offline tests only.
- Added `analog-status` (compare versions) and `analog-update` (install, update or repair) to the command line.
- Starting a stream now checks USB, ADB, firmware, Analog, the encoder and the network before the DJI screen goes off, and names the one that failed. While Analog is running it asks to stop Analog first instead of starting on top of it. A start that passes every check ran on hardware; the failures are covered by offline tests only.
- The fast network can be set up without starting the app as administrator. Windows asks for permission instead.
- Reinstalling brings back a Settings > Analog page that the goggles had switched off after three quick restarts. The flag for it was never cleared before.
- Settings > Analog is still there after a PC stream. The DJI screen used to come back without it until the goggles were restarted, both when the app stopped the stream and when the receiver brought the screen back because the PC was gone. Both now ask the menu supervisor first and start the plain screen only if it does not answer. On hardware (2026-12-15): two streams stopped from the window, a second one started 3 s after the screen came back, and a dropped PC connection. The screen was back 5-6 s later each time, with one `0x1c00` socket. The fallback is covered by offline tests only.
- Restoring the DJI screen no longer starts a second UI when the one with the Analog menu is already running, and the app no longer calls that UI "not running". The detection was checked on hardware; Restore itself by offline tests only.
- Analog sessions started from Settings > Analog after a power-on now show as running in the app, so they can be stopped and recorded from there. Offline tests only.
- If an update is cut off before the new menu was seen working, the next one rolls `/vendor` and `/data/dji/analog` back together before it starts. Offline tests only.
- Uninstall removes nothing and says why when the goggles can't be asked about Persistent Root. It used to report success and leave Persistent Root installed.
- Persistent Root and the menu are no longer installed or removed on their own in the window. `install-persist`, `uninstall-persist`, `analog-install-menu` and `analog-remove-menu` still do that.
- Added a firmware-gated Analog UI guard to the N3 menu library. The launcher requires a matching acknowledgement before keeping DJI's UI alive. It retains the two-button path for existing installs. On battery the guard also blocks DJI's idle and "goggles not moving" suspend, which otherwise blanks the display. This was verified untethered: the same motion event suspended the stock menu and was dropped during Analog. [Log evidence](docs/ANALOG_RESEARCH.md#217-untethered-guard-test-2026-12-14-battery-started-from-settings--analog)
- Added a separate VC8000E AVC worker, front-indexed MP4 output and an Analog quick-menu clip player. Automatic mode uses MP4 and falls back to MJPEG AVI. Both writers check the 256 MiB reserve.
- Added mixed AVI, MP4 and MOV listing and pulling, recording format in the desktop status, and CLI format and clip selection. Uninstall preserves internal recordings.
- Added transaction backups, SHA-256 verification and rollback tests for the menu bundle. Serialized Analog cleanup and added an RF check after observing an Analog ping after a reported stop. See [the N3 test record](docs/ANALOG_RESEARCH.md#216-bench-results-vtx-on-a1-2026-12-14) for hardware scope and open checks.
- Replaced the HYBRID scaler with a clean-room MIT 4-tap NEON version. Live HYBRID holds 59.9–60.0 FPS at 7.4–7.5 ms (16:9) or 9.2 ms (4:3) of scaling work per frame, and at most 9.7 ms with the quick menu open (16.0 ms before its rows stopped being scaled twice). Timing figures under 0.3.5 and 0.3.6 below belong to the previous scaler. [Measurements](docs/ANALOG_RESEARCH.md#216-bench-results-vtx-on-a1-2026-12-14)
- Cached the quick-menu overlay and moved the scaling helpers out of the real-time class, which stops RT throttling with the menu open.
- Made MP4 and AVI recording crash-safe. A killed MP4 worker leaves a playable clip that loses at most about 3 s, a dead or frozen worker falls back to AVI, channel hops no longer end a clip, and AVI clips keep real-time duration. MP4 records at about 50–55 fps.
- MP4 replay on the goggles no longer runs in the real-time class. It is still slow motion (about 20 fps, software decode).
- Fixed `OpenN3Display.exe analog-dvr` and `analog-uninstall-all`, which opened the GUI instead of running the command.
- Fixed the startup `site=5` loop. About half of all Analog starts needed 1–4 Sparrow2 resets (up to ~3 min), and in guarded mode the same failure ended a session. The daemon re-applied the L1C2 slot hold after a no-op re-tune, which could land mid slot switch and freeze L1C's message consumer. It now re-holds only straight after a real channel switch. Live 20 MHz switches can still stall; see [the N3 notes](docs/ANALOG_RESEARCH.md#203-startup-site5-root-cause-slot-hold-re-applied-mid-slot-switch-2026-12-14).

- Shortened the cold-boot wait before the native Analog menu appears. The 15 s `dji_glasses` settle time now counts from the UI's real start (its input devices) instead of from when the supervisor first saw it. The fixed 4 s pause is gone, and the supervisor does nothing in charge-only mode. DJI sets the clock just after its UI starts, so on a cold boot that start time comes from init instead. Measured over three cold boots: 25.6–26.3 s, was 42.8 s.
- Shortened the Analog start. The launcher asks the radio for a ping only when the loaded hook is still the one on the bus, and it polls for DJI's agent instead of sleeping 3 s. Automatic gain steps down quickly while there is no picture: 12 → 3 takes 0.6–0.8 s in the replay test, was 8.4–8.6 s. Start steps are now timestamped in the log. On hardware the first field arrives ~21.6 s after the trigger. On hardware the quick steps ended as soon as a picture locked, usually at index 4–6, and a near VTX then took several more seconds to settle. They now continue until the overload has cleared once, and each further step needs one fresh reading instead of two. After that a locked picture keeps the slow, steady rule. On hardware the overload cleared in 0.95–1.76 s in 13 of 14 starts and 2.21 s in the other; a last single step sometimes follows a few seconds later.
- Added a native radio loader (`n3_lk_load`, MIT) that does the LK staging and RAM patches with the same checks as the shell path. It is the default on the Goggles N3. For menu starts after a cold boot the menu install puts a copy in `/vendor` (`odji_n3_lk_load`), because `/data` may not be executed there. On hardware that brought the first field after 10.2 s and 10.9 s. If it fails, the radio is reset once more and the same start continues with the shell path, which then stays in use until the next reboot or bundle install. Create `/data/local/tmp/odji/no_native_loader` to always use the shell path. On hardware the loader cut trigger to first field from 21.6 s to about 12 s and worked in 35 of 35 starts. Two forced failures (wrong hook hash, loader killed while staging) continued on the shell path in the same start.
- Fixed Persistent Root losing its trigger when the goggles are switched off or restart within 8 s of a power-on. The next boot then had no ADB and no Settings > Analog. The trigger is now written at once and checked for 20 s; after three short boots in a row the old 8 s wait returns, so a failing start still ends in a stock boot. Install Persistent Root again to get the new script. The new script ran on hardware; a power-on cut short has offline tests only.
- MP4 recordings have four times the data (12 Mbit/s), keep pictures that used to be skipped, and are no longer held up by slow storage. On the goggles: 59.9 pictures per second, was 54-55. Not tested with a real SD card yet ([§25](docs/ANALOG_RESEARCH.md#25-mp4-recording-quality-and-smoothness-2026-12-15)).
- Recording now needs an SD card, in every format. Without one the goggles show `NO SD CARD - NOT RECORDING` instead of filling internal storage ([§25.5](docs/ANALOG_RESEARCH.md#255-no-sd-card-no-recording-2026-12-15)).
- The decoder's helper threads sleep between jobs instead of spinning in the real-time class, and all three decoder threads have a real-time CPU limit. The same spin cost a sister project its picture after about 15 minutes. Runs at 60 fps on the goggles; a 30-minute run is still to do ([§24.1](docs/ANALOG_RESEARCH.md#241-decoder-threads-in-the-real-time-class)).
- Analog now also locks onto bright pictures, up to fully white. Before, an even picture above about 75 % white (a white wall, bright sky) gave no picture at the start or after a dropout. Tested on the PC only ([§24.4](docs/ANALOG_RESEARCH.md#244-bright-pictures-2026-12-16-pc-only)).
- Removed a faint brightness step across bright areas, a quarter of the way down the picture. The decoder now follows the transmitter's black level line by line. Confirmed on the goggles ([§33.3](docs/ANALOG_RESEARCH.md#333-the-combined-radio-hook-27-and-28)).
- A new DC tracker in the radio hook removes most of the dashed lines across the picture. It is on by default; to turn it off, create `/data/local/tmp/odji/no_dcfit` on the goggles ([§33.7](docs/ANALOG_RESEARCH.md#337-the-tracker-ships-and-is-on-by-default-2026-12-16), [§27](docs/ANALOG_RESEARCH.md#27-dashed-lines-across-the-picture-2026-12-15)). On the goggles, with one antenna and a strong signal, it cut them from 9.0 to 0.4 per field at 60 fps.
  - With two antennas the first version was too slow and lost data. It now reads both antennas with one memory access. In short runs at 60 fps no data was lost, 99-100 % of lines were in sync (66-69 % before), and the bands of dashes went from 2.3 per field with the tracker off to 0.01 ([§33.4](docs/ANALOG_RESEARCH.md#334-tracker-and-two-antennas-together-2026-12-16)).
  - A 10-minute run with two antennas had one short drop-out, against none in 10 minutes with the tracker off. Most likely the tracker had fallen behind, so it now uses half the probes whenever it is behind. With that, a 25-minute run with two antennas lost nothing at 60 fps.
  - With a weak signal (-63 dB) it still removes about three quarters of the dashes. Without a signal the tracker could get stuck and show a signal that was not there; it now starts over after 1 ms without video.
  - Not tested yet: PAL, a start after a power-on, and an O4 link afterwards.
- Fixed the picture staying broken or shifted after a short dropout. With about 1 in 16 lengths of a gap, the decoder kept its old line timing for good: either no line fitted, or all did and the picture was moved up or down. It now starts over within about 0.2 s. Tested on the PC with recordings from the goggles. On the goggles the new version ran through 120 interruptions, but the fault itself did not show up there with the old version, so that does not prove the repair ([§33.6](docs/ANALOG_RESEARCH.md#336-wrong-lock-after-a-gap-in-the-stream-2026-12-16)).
- Log lines from the video and USB threads now go through a background thread, so a slow disk can no longer hold up the picture to write one. The daemon counts visible freezes and logs what caused each (`[freeze]`, and `freezes=` in `analog.status`), and it keeps the memory the video uses from being paged out. On the goggles no log line was lost, and the counter traced all 7 freezes of one session to the picture file. Keeping the memory in place works only in sessions started after a power-on, not in those started from the PC ([§30](docs/ANALOG_RESEARCH.md#30-log-writes-and-freezes-2026-12-15), [§31](docs/ANALOG_RESEARCH.md#31-goggles-session-with-everything-merged-2026-12-16)).
- The decoder finds a picture again on a much weaker signal: down to about 5 dB in simulation, was about 11 dB. No false pictures on empty channels on the goggles; a weak VTX is still to be tested ([§24.2](docs/ANALOG_RESEARCH.md#242-weak-signal-lock)).
- Fixed the missing DJI controls when Analog starts within a minute of power-on. The launcher now pauses the GFSK agent from 20 s after power-on instead of after a full minute. Checked on hardware with a start 31 s after power-on ([§22.7](docs/ANALOG_RESEARCH.md#227-start-in-the-first-minute-and-pc-stop-of-a-menu-session-2026-12-15)).
- Fixed the PC's Stop for sessions started from Settings > Analog after a power-on. It could report an error, or report success before the radio was restored. It now asks that session to end, waits for it and checks the result. Three of three stops were correct on hardware.
- RF bandwidth is now fixed when Analog starts. `set-bw` picks the next start, and the quick-menu row only shows the value. 20 MHz needs the bench flag, an unguarded session and radio hooks that support it; the shipped hooks do not, so it stays off.
- Source only, not shipped: the radio hooks can handle a 30.72 MSPS ring at 20 MHz (own memory window, rate check, 2:1 averaging on the CP). Their rate meter no longer drops or misfiles a doubled rate. On hardware 20 MHz gave 30.72 MSPS in 4 of 7 starts, which needs 111 % of the CP and loses data, so this stays unshipped. See [the N3 notes](docs/ANALOG_RESEARCH.md#22-faster-start-native-loader-and-3072-msps-preparation-2026-12-15).
- When two-antenna mode starts in the slow 16-byte format, the radio hook now gives both antennas the same path mode at the daemon's retune instead of dropping to one antenna. On the goggles this fixed 7 of 7 such starts; without it 3 of 3 dropped to one antenna. On a weak signal two antennas kept more lines on time than one ([§28](docs/ANALOG_RESEARCH.md#28-two-antennas-in-one-format-2026-12-15)).
- PC streaming always shows the newest decoded frame instead of dropping it when the display queue is full. The native sender caps its encode rate (`--max-fps`, default: same as `--fps`), sends a keyframe on connect and when the receiver asks for one, and reconnects for up to 10 s after a link drop (`--reconnect-sec`). The receiver waits 3 s for the sender to come back, then exits and restores the stock UI. On hardware: 60 FPS with no drops, a 1.5 s drop resumed after 1.8 s, a closed link gave the stock UI back in 4.6 s and a silent one in 14.8 s. The drops were simulated in software; no cable was pulled. [Details](docs/RESEARCH.md#37-link-behaviour-newest-frame-keyframes-on-request-and-reconnect-2026-12-14)
- When the Analog stream stops for 150 ms, the renderer shows `NO SIGNAL | RECOVERING STREAM` instead of holding the last frame. The quick menu keeps working. If the daemon re-creates the shared-memory file, the renderer maps the new one. Checked by code tests; no live check is recorded.
- A native-menu install or removal that is interrupted no longer blocks later ones. The next menu change finishes it if the new files had been verified, and rolls it back if not. The goggles themselves now set `/vendor` back to read-only, after at most 180 s, even if the PC sleeps or the cable is pulled. Normal installs ran on hardware; the interrupted cases are covered by offline tests only.
- Only one Analog start can run at a time, whether it comes from the PC or from Settings > Analog. Lock files carry the boot ID, so one left over from before a reboot is ignored. The launcher waits for the daemon's ready file instead of a fixed 0.8 s.
- The launcher warns when the Analog binaries in `/vendor` and `/data` come from different builds (`analog.stamp`). It does not block the start.
- After a `site=5` error the daemon reads the L1C message counters. A frozen or unreadable queue goes straight to a radio reset; a healthy one gets one in-place re-arm first. The RF gain is applied again after a recovery. Offline tests only: the error has not come back on hardware since the startup fix.
- Fixed `Failed creating /data/local/tmp/odji: ... Permission denied` when starting a stream or installing. On some goggles that folder has a security label that blocks even root. The app now changes the label through DJI's own service and tries again. Tested on the N3 with a test folder that was given the blocking label; no goggles that came with the problem have tried it yet.
- Fixed crashes on Windows in Chinese, such as `unsupported operand type(s) for +: 'NoneType' and 'str'`. The app now reads the goggles' text as UTF-8 on every PC. Tested with a simulated Chinese code page only.
- Docs: new README with pictures, a shorter feature list and a support link. Corrected what streaming leaves on the goggles, what writes to `/vendor`, the licence lists and several notes that were out of date.
- Docs: corrected the N3 radio image sizes and added the [DSP and analog-n3 findings](docs/ANALOG_RESEARCH.md#23-sibling-findings-dsp-toolkit-and-analog-n3-2026-12-15).

## [0.3.6] — Phase 4: ARM64 NEON MJPEG-in-AVI Analog DVR, Quick-Menu Controls & Live Monochrome Verification

- **ARM64 NEON MJPEG-in-AVI DVR (`sdr/dvr_mjpeg.h`, `s2_sdr_daemon_n3.c`):** Added `DVR_NEON` SIMD FDCT/quantization + 16-pixel `rgb2ycc` (`bit-identical` `7,817`-byte `test_dvr_mjpeg` match on N3 Cortex-A55 vs scalar `-DDVR_NO_NEON`), `1 MiB` JPEG cap (`DVR_JPEG_CAP`), `SYS_statfs` storage reserve guard (`>= 256 MiB` SD/DCIM, `>= 150 MiB` `/data/local/tmp/odji/dvr`), and strict RIFF `LIST 192 hdrl` / `LIST 116 strl` container alignment.
- **Zero-Stall Async DVR Offload (`s2_sdr_daemon_n3.c`):** Moved aspect-aware integer fixed-point canvas scaling (`dvr_compose_canvas`) and OSD compositing off `demod_worker` onto `dvr_worker_main()` (`Core 1–3` CFS `nice +10`), keeping live `A1 5865 MHz` OLED output locked at **`59.9–60.0 FPS`** (`QUALITY` `blit_us = 2.06–2.12 ms`; `HYBRID` `scale_us = 2.89–2.99 ms`, `0` late, `0%` conc) during active `44–47 FPS` AVI recording.
- **On-Goggles Quick Menu & Graceful Exit Flush (`n3_analog_disp.c`, `n3_analog_launcher.sh`):** Expanded quick menu to 16 rows adding `RECORD DVR`, `DECODER <QUALITY/HYBRID>`, `RF BW <10/20 MHZ>`, `AUTO LEVEL <OFF/ON>` (persisted in `analog.conf`), and blinking top-right `REC MM:SS` pill; `stop_daemons()` flushes active recordings before `SIGTERM` and `start)` pauses `dji_gfsk_agent`/`sys_perf_log`/`dji_media_server` before launching `s2_sdr_daemon`.
- **Host UI & CLI DVR Integration (`analog.py`, `app.py`, `cli.py`):** Added `Record DVR` / `Stop DVR` + `Pull Last AVI` controls, live `REC · Nf` state badge, and `analog-dvr {start,stop,toggle,list,pull}` CLI subcommands (`cli.py` `__main__` entrypoint).

## [0.3.5] — Phase 3: Service CPU Reclamation, 20 MHz `bw=5` Toggle, `auto-level` & M7 Silicon Validation

- **Service CPU Reclamation (`n3_analog_launcher.sh`):** Added boot-ID-guarded `bg_services_pause()` / `bg_services_restore()` pausing `sys_perf_log` and `dji.media_server` alongside `dji.gfsk_agent_service` during Analog sessions (`N3_KEEP_PERF=1` / `N3_KEEP_MEDIA=1` opt-outs) and cleanly restoring all three on exit. On live `A1 5865 MHz`, `HYBRID` scaler post-commit blit dropped from `2.43–2.82 ms` to **`0.86–0.87 ms`** (`59.9–60.0 FPS`, `0` late, `0%` concealment).
- **20 MHz (`bw=5`) Live Runtime Switch (`s2_sdr_daemon_n3.c`):** Added `set-bw 4|5` via `analog.cmd` (`4` = 10 MHz default) routing cleanly through `n3_tune_and_clock()` (`4 ↔ 5`) with L1C2 slot-hold unlock and gain restore (`59.9–60.5 FPS`, `0` late, `0` slips on live `A1`).
- **`OpenGoggles` `2e4def9` 32-Bin p2/p98 `auto-level` (`sdr/cvbs/*`, `s2_sdr_daemon_n3.c`):** Added runtime `set-auto-level 0|1` / `auto_level=` (`0` default) with slice-local active luma histogramming, `< 24/255` noise hold, `>= 240/255` passthrough, and strict-aliasing-safe initialization (`~50–100 µs` live overhead).
- **M7 Firmware Silicon Audit (`s2_cp_hook_n3.c`, `s2_cp_hook_n3.ld`, `s2_ap_hook.c`):** Added `s2_cp_hook_n3.ld` and `#ifndef CP_NO_IF_LPF` A/B flag; live N3 benching proved keeping `shadd16` `[1,1]/2` IF filtering is required for `bw=5` lock stability and keeping `N3_FAST_GAIN_BENCH` disabled avoids in-frame SPI stalls (`holes=8 → 93`, `conc=5–8%`, `m7lag_us` up to `6.75 ms`). Prebuilt `s2_ap_hook.bin` and `s2_cp_hook_n3.bin` stay unchanged (`SHA256SUMS.txt` verified).

## [0.3.4] — N3 Analog UX, Checklist Sync, Tuning & Safe Uninstall

- Start now survives brief ADB disconnects. It launches once, checks a session-specific marker and polls the log and renderer for up to 60 seconds. The status card reads live daemon telemetry when the radio is busy.
- Antenna selection starts in AUTO. Manual overrides end with the session, including on devices with an old `ant=2` setting.
- Restored the GPL N3 daemon and CVBS source tree. Added phase-pair repair, channel filtering, a gated black reference, H/V prediction and up to two frames of lost-line concealment. False vertical corrections in the synthetic burst test fell from 4 to 0 for NTSC and 10 to 0 for PAL.
- Changed Analog VIDEO0 to NV12. Active bytes per frame fell from 8,294,400 to 3,110,400. The median logged blit fell from 2.462 to 1.253 ms. A five-minute A1 run averaged 59.84 FPS with median decode of 6.933 ms, zero reported late fields and 0% reported concealment. [Measurements and limits](docs/ANALOG_RESEARCH.md#12-analog-userspace-update)
- In a second five-minute A1 run on the packaged build, signal readings varied from −67 to −35 dB. The renderer averaged 59.31 FPS with a median blit of 1.260 ms. Median decode was 6.602 ms. One sync slip coincided with 10.713 ms decode and a dip to 34.2 FPS. The final interval returned to 60 FPS.
- On supported N3 firmware the launcher pauses a running GFSK agent after the first minute of uptime and restores it during recovery. Set `N3_KEEP_GFSK=1` in the launcher environment to opt out.
- Fast gain is experimental and disabled. The AP and CP binaries are unchanged. Calibrated testing at −20 and −80 dBm is still required.

## [0.3.3] — Crystal-Clear N3 Analog FPV (`0` Steady-State Seizes, `0%` Concealed, `0` Stripes, Instant Retune, 44 dB HW RFIC AGC, 24 KiB USB TX, `640×480` Weave)

### Hardware & Firmware Breakthroughs (DJI Goggles N3 `e3t_zv300`, fw `01.00.0900`)
- **Zero-Seize + SHARERAM Ring-Isolation Stub & Instant Live Retuning (`device/analog-sdr/s2_rf_switch.sh` + `device/analog-sdr/s2_ap_hook.c` + `s2_ap_hook.ld` → `device/prebuilt/analog/s2_ap_hook.bin` `23,728 B`):**
  - Disassembled N3 L1C2's `0x730528ba` IPC builder (`0x712866fc`) and proved stock `0xc44b` (`to DSP RSCH`) messages carry byte `[r0+0x17]=2` (triggering 32–60 Eagle DSP 6–7 ms RXDMA seizes/sec at `-35 dBm`) and four RXDFE DMA pointers (`0x7320f000..0x73269000`), while Eagle DSP enforces a strict monotonic SFN sequence on `0xc44b`.
  - Installed a 48-byte (12-word) volatile SHARERAM stub at `0x73068000` (`0x73052e1e → 0x73068000`, `250 ms` retry-guarded `dw` pre-checks) gated by uncached L1C DTCM `0x7124fff0` (`0x2004fff0`): always forwards every `0xc44b` IPC to `0x7305bbf8` while zeroing **`[r0+0x17]`** (eliminating all steady-state Eagle DSP seizes!) and redirecting `[r0+0x1c..+0x28]` to `0x73200000` during Analog RX.
  - Pinned `g_diag` at exact `0x61180000` (`KEEP(*(.bss.odji_diag))` in `s2_ap_hook.ld`) for accurate `stalllog` diagnostics, enabled `cp_idle_hint()` in `stop_warm_dma_if_active()` for N3 `ENABLE_CP_OFFLOAD`, added `VTASK_DELAY(2)` in N3 `set_bw_code()`, and updated `s2_sdr_daemon` (stripped via `llvm-strip` to `322,248 B`) to run `pipe_drain()` + `set_bw4_clean()` on live channel retunes.
  - Verified live on N3 `01.00.0900` at `-35 dBm` with **`ZERO_USB_ERRORS`** across 5 channel retunes (`R5 → A1 → A2 → A1 → R5 → A1`) and `ANT2 → ANT3` switching: **`events=1`** across 47 s (`0` steady-state stalls), **`conc%=0%`**, **`late=0`**, **`err=640,0,0,0,0,0,0,0`**, **`60 FPS`**, **`ovr=0`**, **`dup=0`**, **`clk=0`**, `0x712866fc` verified (`byte[0x17]=0x00`, `73200000 × 5`), and `0x7124fff0..0x7124ffff` DTCM untouched.
- **Eliminated Periodic Horizontal Stripes via Zero-Collision SHARERAM DMA Ring (`0x73240000..0x7330bfff`):**
  - Forensics (`readmem 0x731d8000 0x1e8000`) proved N3's stock RXDFE buffer at `0x73202000..0x7323bfff` was overwriting our old `0x731d8000..0x7330cfff` ring once every `10.30 ms` wrap.
  - Relocated N3's DMA ring to **`0x73240000..0x7330bfff`** (`0x000cc000` = `835,584 B`), 100% clear of both `0x73202000..0x7323bfff` below and `0x7330d000+` above while staying 100% inside CP MPU R10 L1 D-cache.
- **Live-Verified 44 dB N3 Hardware RFIC AGC (`s2_ap_hook.bin` + `s2_sdr_daemon`):**
  - Mapped N3's 17-word SHARERAM 5.8 GHz RX gain LUT (`0x73002e34`), L1C DTCM LUT pointer (`0x71273d84`), and 26 DTCM SPI sequencer templates (`0x71266000..0x71273fc0`), with anti-hunting hysteresis (`up_thr=70, dn_thr=850`) + `2.5 s` cooldown — eliminating close-range ADC saturation (`CVBS_E_WEAK: 458 → 1`) and FM clicks (`clk: 84 → 0`).
- **CP L1 D-Cache (`MPU R10 + R11`) & 24 KiB USB TX Request Pool (`s2_cp_hook_n3.bin` `6,827 B` + `s2_ap_hook.bin`):**
  - Added dual MPU `R10 + R11` L1 D-cache regions in `s2_cp_hook_n3.c` and ported N3's 24 KiB USB TX pool upgrade (`USB_POOL_GET=0x000279df`, `USB_POOL_PUT=0x00027aaf`, `12×` fewer USB interrupts).
- **640×480 Weave Deinterlace Default, Widened Color-Killer, Long-Run V-Sync Lock Fix (`g_dcfit = 0`) & RT Scheduling (`s2_sdr_daemon`, stripped `322,696 B`):**
  - Defaulted `g_dcfit = 0` on N3 (eliminating `s2_dcf.h`'s ±6% radius-gate misfire on 27 us broad V-sync pulses at Sparrow2's 10 MHz filter skirt, which collapsed 92–100% of V-sync pulses into `0 ± 20` oscillation and caused `CVBS_E_NOVSYNC` snow lockups during long sessions; CP's mean DC tracker preserves 23–26/24 clean 417-sample broad V-sync pulses, raises `burst%` to `56–71%`, and halves `m7lag_us` to `500–750 us`).
  - Added a `bb_wait_for_wr()` 250 ms safety deadline + bogus future-`need` watchdog reset, bounded USB ZLP retries (`>16`), and fixed `conc_seen` unsigned underflow (`conc%=13981011`) on channel retunes.
  - Defaulted `g_deinterlace = 2` (`640×480 @ 60 FPS` weave, fixing 240p vertical bob jitter), widened CVBS color-killer hysteresis (`norm < 0.08f || coh < 0.22f`, fixing Color ↔ B/W flashing), and fixed 3-thread `SCHED_FIFO` decode core mask (`6u → 7u`, Cores 0–2, restoring `dec_us = 7.2–7.7 ms`).
- **Hardened Boot & Launcher Scripts (`s2_rf_switch.sh`, `n3_analog_launcher.sh`):**
  - Added retry + `350 ms` timeout on LK `dw` pre-checks so brief UART hiccups never skip Mute-Lock/CP staging, and guarded `cpufreq` sysfs writes with `[ -w ... ]` to suppress harmless SELinux stderr noise.

---

## [0.3.2] — N3 Analog Flyability Overhaul (1-Pass NEON Scaler, RT Core Pinning, DVFS Floor, Persistent Settings & LK Probe Scaffolding)

### Performance & Stutter Reduction
- **1-Pass AArch64 NEON Direct Scaler (`device/analog-sdr/n3_analog_disp.c`):** Added `expand_640_to_1920_neon()` (`vld1q_u32` + `vorrq_u32` + `vst3q_u32`) and `upscale_shm3_direct_1pass_neon()` to scale `SHM3 → ION` directly in one pass with an L1-cached 24-row bottom-left OSD strip, eliminating the intermediate `work_canvas` pass during live flight.
- **CPU Core Pinning + `SCHED_FIFO` Priority Ladder (`s2_sdr_daemon` & `n3_analog_disp`):**
  - USB3 bulk reaper pinned to **Core 0** (`SCHED_FIFO` prio 45).
  - CVBS demodulator + worker threads pinned to **Cores 1–2** (`SCHED_FIFO` prio 30).
  - `n3_analog_disp` pinned to **Core 3** (`SCHED_FIFO` prio 20).
- **CPU DVFS Floor & Clean Restore (`device/analog-sdr/n3_analog_launcher.sh`):** Saves original `scaling_governor` and `scaling_min_freq` per CPU policy, locks `scaling_min_freq` to `scaling_max_freq` (`performance` governor) during live analog flight to prevent frequency-dip frame drops, and restores stock DVFS settings on exit.

### Usability & Diversity
- **Persistent On-Goggles Analog Settings (`/data/dji/analog/analog.conf`):** `n3_analog_disp` now atomically persists and auto-restores `band`, `ch`, `std`, `fast_bw`, `ant`, `vsign`, `aspect169`, and `osd` across launches.
- **Instant Post-Scan Antenna Lock (`s2_sdr_daemon`):** Automatically triggers a single 4 ms antenna probe immediately after `SCAN DONE` to lock onto the stronger antenna without interrupting 60 FPS video.

### N3 624 MHz CP `15.36 MSPS` DSP Offload (#6 — Live-Verified on N3 `01.00.0900`!)
- **First 624 MHz CP `15.36 MSPS` Offload on DJI Goggles N3 (`device/prebuilt/analog/s2_ap_hook.bin`, `s2_cp_hook_n3.bin`, `n3_cp_offsets.conf`):**
  - Mapped N3's unique CP idle loop (`0x70003bc6`, `wfi; b.n .-2`) and verified `16 KiB` free CP ITCM tail (`0x7006c000..0x7006ffff`) via LK fastboot dump.
  - Built CP-offload-enabled N3 `s2_ap_hook.bin` (`22,116 B`), bundled `s2_cp_hook_n3.bin` (`6,829 B` → `0x7006e500`) + `n3_cp_offsets.conf` (`0x70003bc4`/`0x70003bc8` verified 2-word `b.w` patch), and updated `s2_rf_switch.sh` + `analog.py` (`Install Bundle` now installs all 11 assets automatically).
  - Live-verified on N3 (`A1 5865 MHz`): `cp=1`, `L=976207` (full `15.36 MSPS`, up from `10.24 MSPS`), `fps=76`, `dec_us=8.9 ms`, `clr=1`, `slips=0`, `ovr=0`.
- **Offline N3 LK Dump Analyzer (`device/analog-sdr/n3_lk_probe.py` + `tests/test_n3_lk_probe.py`):** Parses raw `.bin` or LK `dw` text dumps of N3's decrypted `CP` ITCM and `l1c_bllk` to generate verified `.conf` files.

---

## [0.3.1] — N3 Analog Stability, L1C2 Mute-Lock, OpenGoggles Guards & 11-Row Menu

### Fixed
- **Matching v10 Sparrow2 Hook (`device/prebuilt/analog/s2_ap_hook.bin`, `16,125 B`):** Updated from v9.1 (`16,940 B`) so the N3 AP hook matches `s2_sdr_daemon` v10's `10.24 MSPS` 3:2 polyphase & `7.68 MSPS` flags.
- **Restored N3 `01.00.0900` 2-Word L1C2 Mute-Lock in `s2_rf_switch.sh`:** Applies `0x73029d94 → 0x22022217` and `0x73029db0 → 0x7320e040` on `e3t_zv300` (eliminating 320 ms/480 ms mute windows), plus widened hooked-AP enumeration window (`8s → 20s`, `OpenGoggles 938a80d`) and post-bringup ping retries (`10 → 20`).
- **Fixed Cold-Boot Zombie Daemon (`n3_analog_launcher.sh`):** Tracks `sdr_daemon.pid` and uses `pkill -f` so `/vendor/odji_s2_sdr_daemon` and `/vendor/odji_n3_analog_disp` always terminate cleanly on exit (preventing `post-bringup ping failed` & USB contention on subsequent launches).
- **Fixed Cold-Boot Exit-to-Stock Black Screen (`n3_menu_supervisor.sh`):** Clears stale `glasses_stop`/`glasses_start` flags after `n3_analog_launcher.sh` returns so `dji_glasses` is never killed right after restoration.
- **Fixed SHM3 Frame-Drop Bug (`n3_analog_disp.c`):** Removed overly strict `gen1 != gen0` frame rejection that dropped locked 60–89 FPS fields down to 1.5 FPS, and switched OSD FPS readout to a rolling 2-second window.

### Added
- **`OpenGoggles` (`e9cc748`, `14e545b`, MIT) N3 SDR Hardening (`s2_sdr_daemon`):**
  - Frozen-scan guard (`2s` cooldown on identical `CMD_SCAN_CH` diversity buffers) + RFIC gain write suppression (`if (idx == g_rf_gain_idx) return;`) + 30s locked diversity backoff (prevents periodic 4 ms blitz stalls during locked 60 FPS video).
  - SMPTE-calibrated NTSC chroma V-sign default (`-1`), live-toggleable from the on-screen menu.
- **Expanded 11-Row 2-Button On-Screen Analog Settings Menu (`n3_analog_disp.c`):** Added **`ANTENNA`** (`AUTO / ANT2 / ANT3 / DUAL`) and **`NTSC V-SIGN`** (`-1 (SMPTE) / +1`) toggles.

---

## [0.3.0] — AnalG3N v10 Color CVBS Comb-Filter Upgrade, Expanded On-Screen Menu & Support Bundle Export

### Added & Upgraded
- **AnalG3N v10 (`a6c8616`, MIT) CVBS Decoder (`device/prebuilt/analog/s2_sdr_daemon`):**
  - Rebuilt `s2_sdr_daemon` with the new `sdr/cvbs/` pipeline: **3-line adaptive comb filter with burst-referenced chroma** (eliminating diagonal chroma-carrier scanlines on live NTSC/PAL Betaflight VTX feeds), least-squares H-sync line-lock, windowed-sinc 640-px resampling, temporal noise reduction, scene-cut-aware concealment, and FP16 NEON acceleration.
  - Expanded NTSC 15.36 MSPS decode window (`FM_FIELD_NTSC_B = 278528 B`) to recover the bottom ~11.7 picture lines.
  - Upgraded IPC to **SHM v3 (`sdr_shm3_t`, magic `"3MHS"`, 3 rotating slots)** in `device/analog-sdr/n3_analog_disp.c` with native `640×480` NTSC / `640×576` PAL / `4:3` vs `16:9` resampling and bottom-left OSD placement (no overlap with top Betaflight OSD).
- **Expanded 9-Row 2-Button On-Screen Analog Settings Menu (`n3_analog_disp.c`):**
  - Added live toggles for **`STANDARD`** (`AUTO / NTSC / PAL`), **`VIDEO MODE`** (`QUALITY COLOR / FAST B/W`), and **`ASPECT`** (`4:3 / 16:9`) alongside `BAND`, `CHANNEL`, `AUTO SCAN`, `OSD BANNER`, `EXIT TO O4`, and `CLOSE MENU`.
- **Auto-Saved Rotating PC Logs & 1-Click `Export Support Bundle (.zip)` (`src/openn3display/diagnostics.py`):**
  - Every GUI session log line is automatically appended to `~/.openn3display/openn3display.log` (size-rotated at 2 MiB to `.1`).
  - Added **`Export Support Bundle (.zip)`** and **`Open Log Folder`** buttons on the **Logs** tab — bundles PC logs, `settings.json`, system snapshot, and (if goggles are connected) all on-goggles `/data/local/tmp/odji/*.log` & `/data/dji/glasses_menu.log` into one ZIP for easy issue reporting.

### Fixed
- Fixed SELinux `Permission denied` on `/vendor/odji_die_probe` when launching Analog from the PC app (`u:r:su:s0` now runs `/data/dji/analog/*` while cold-boot `start_dji_system` / `dji_services` runs `/vendor/odji_*`).

---

## [0.2.1] — Cold-Boot PC Streaming & Analog Menu Coexistence Fix

### Fixed
- Fixed `Timed out after 15s waiting for init.svc.dji_glasses==stopped` when starting PC Streaming after a cold boot with the persistent `Settings → Analog` menu active (`n3_menu_supervisor.sh` now handles `glasses_stop`/`glasses_start` directly in cold-boot mode, and `DeviceController.stop_stock_ui()` escalates cleanly via `dji_services` if a custom `dji_glasses` still holds `0x1c00`).

---

## [0.2.0] — Native 5.8 GHz Sparrow2 Analog FPV, DJI `Settings → Analog` Menu & Architecture Hardening

### Added
- **Native 5.8 GHz Sparrow2 Analog FPV (`44–46 FPS`):**
  - Discovered and live-verified **N3 `01.00.0900` 2-word L1C2 Mute-Lock** (`0x73029d94` / `0x73029db0`), achieving 10/10 dual-antenna captures with 0% mute windows and instant clean restore to Digital O4.
  - Direct 1080p `/dev/dji_display` renderer (`device/analog-sdr/n3_analog_disp.c`) with 7.5 KiB L1-cached row-buffer 3× upscale (`59.0 FPS` synthetic, `44.6–45.8 FPS` live SDR) and a built-in **2-Button On-Screen Analog Settings Menu** (`OK` = open/change/select, `Back` = next row, `Hold Back 1.2s` = exit to Digital O4) that works reliably on N3's hardware `gpio_keys` while `dji_glasses` is stopped.
  - Full **Analog** tab in the GUI with 4 live KPI status cards (`ANALOG STATUS`, `CHANNEL`, `SPARROW2 RF`, `NATIVE MENU` showing `Persistent ✓` vs `Session Only`), guided **Analog Setup Checklist**, smart Install/Remove button states, plus `analog-*` CLI subcommands.
- **Clean-Room MIT Native DJI `Settings → Analog` Menu (`device/analog-sdr/mod_n3_menu.c`):**
  - Injects a native DJI-styled **`Analog`** submenu below `About` in DJI Settings with **`Analog Mode`** (`Off (Digital O4)` / `Launch Analog` / `Test Color Bars (6s)`), **`Band`** (`R/F/E/B/A`), and **`Channel`** (`Ch 1–8` with live MHz).
  - Stages 4 flat helper binaries (`/vendor/odji_*`, ~395 KB, `vendor_file` SELinux label) alongside `/vendor/mod_n3_menu.so` (16 KB) so cold-boot untethered `u:r:start_dji_system:s0` launches Analog cleanly with zero PC connected, with 1-click full removal.
  - Graceful `setprop 0 → SIGTERM` lifecycle, stale-PID auto-fallback to stock UI, `no_menu` kill switch, and 3-restart crash guard.
- **Architecture & Reliability Hardening:**
  - Central **`AppState` Finite-State Machine** + unified **`DeviceTaskRunner`** (`src/openn3display/state.py`) replacing scattered GUI lifecycle booleans and ad-hoc threads.
  - Single-packet **`WSASend()` scatter-gather** + 5s non-blocking TCP `connect()` / `SO_SNDTIMEO` timeouts + strict numeric CLI bounds in `n3_dxgi_nvenc.cpp`.
  - Fail-closed VIDEO0 `SHA256SUMS.txt` verification, bounded non-blocking GUI queues, 64 KiB FFmpeg read buffer, and **57/57 unit tests passing**.

---

## [0.1.0] — Initial Public Release

### Highlights
- **25–30 ms Glass-to-Glass Latency** (`1920×1080 @ 60 fps`) on DJI Goggles N3 (`e3t_zv300`, fw `01.00.0900`) — comparable to DJI's native O4 radio link (~24–32 ms).
- **Zero `/vendor` Writes by Default:** Clean-room MIT `VIDEO0 Zero-Copy` receiver (`device/video0-rx/n3_video0_rx`) runs purely from `/data/local/tmp/odji/` via `/dev/vdec0 → /dev/dji_display` plane 4 (`ION` DMA-BUF zero-copy).
- **Native C++ Windows Sender (`host/dxgi-nvenc-sender/n3_dxgi_nvenc.exe`):**
  - Direct DXGI Desktop Duplication → D3D11 VideoProcessor (sRGB→BT.709 NV12) → NVENC ULL (`1.5–2.1 ms`) → Winsock2 TCP.
  - Works on both **Optimus dual-GPU laptops** and dedicated desktop GPUs.
  - Hardware mouse cursor compositing (`COLOR`, `MASKED_COLOR`, `MONOCHROME`).
  - Bounded-QP VBR (`minQP=12`, 2-frame VBV) eliminating dark-screen IDR flashing.
  - Automatic fullscreen `DXGI_ERROR_ACCESS_LOST` recovery.
- **Native On-Goggles `gfx0` Hardware OSD (`--hud`):** Draws Goggles Battery % and SoC Temperature directly on display plane 5 (`PIXFMT_ARGB8_I32`, 256-byte stride aligned) — invisible on your PC monitor, works in exclusive fullscreen sims, zero latency penalty.
- **1-Click Untethered Persistent Root (Zero `/vendor` Writes):** Self-rearming `/cache/upgrade_test/persist.sh` (`u:r:start_dji_system:s0`) auto-enables root ADB on every cold boot + `/data/dji/on_boot.sh` hook, with 1-click uninstall back to 100% stock.
- **Multi-GPU & Transport Support:** Auto-detects `dxgi-nvenc`, `d3d11-nvenc`, `qsv-zc` (Intel QSV), and `amf-d3d11` (AMD AMF); supports fastest `RNDIS USB` (`25–30 ms`) and driverless `USB Plug-and-Play` (`usb-adb`, no static IP).
- **Sleek Native Dark GUI (`OpenN3Display.exe`):**
  - Interactive **First-Time Setup Checklist** with inline 1-click actions (`Install Driver` / bundled Zadig 2.9 for `MI_04`, `Enable ADB`, `Setup RNDIS`, optional `Persistent Root`) that auto-collapses once ready.
  - Animated background activity loader bar + live spinner for all async commands.
  - Global `Ctrl+Alt+S` hotkey for toggling stream from inside fullscreen sims.
  - Safe automatic stock-UI restoration (`setprop dji.glasses_service 1`) on stop, cancel, close, or error.
- **Self-Contained Portable ZIP (`OpenN3Display-Portable-Windows-x64.zip`):** Bundles `OpenN3Display.exe`, `n3_dxgi_nvenc.exe`, `ffmpeg.exe`, `adb.exe` + DLLs, `zadig-2.9.exe`, and prebuilt AArch64 `n3_video0_rx`.
