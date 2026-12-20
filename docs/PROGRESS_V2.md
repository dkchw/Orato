# Orato V2 Implementation Progress

> **V4 update:** Subsequent reliability, protocol, UI, settings, privacy, and window-test updates are tracked in [PROGRESS_V4.md](PROGRESS_V4.md).

Release version: **`v3.0.0`** (because `v2.0.0` was already tagged and released at `66e3205`; internal `OratoV2`/`orato_v2_core` names remain unchanged for continuity).
Branch: `feat/orato-v2` (branched from `66e3205813705289542a4abbd9e5e4882f037ee3`).
Handoff reference directory `Orato-v2-Handoff/` remains untouched, untracked, and excluded from `flake.nix`.

## Completed Milestones

1. **Build & Core Types**: split V2 core into static library `orato_v2_core` shared by `orato` and `test_orato_v2`; added `ORATO_ENABLE_CLOUD` (`ORATO_HAS_CLOUD=1/0`) and `ORATO_BUILD_TESTS` in `CMakeLists.txt` and updated `flake.nix` to enable cloud + `doCheck` + exclude `Orato-v2-Handoff`.
2. **Models, Security & Storage**: optional V2 fields on `src/models/SessionData.h` (omitted when unset for legacy compatibility), `ConversationTypes`, `SecurityUtils` (`0700`/`0600` atomic `fsync` writes, secret redaction/scanning, safe archive path validation, CRC-32, runtime-only `SecretStore`), `TrackWriter` (bounded worker, WAV rotation, crash recovery, disk-floor guard), `AudioFanout` (`ContinuousResampler` + bounded queues), `TimelineIndex` (`rev 0` provisional draft, `rev 1` first final, `rev 2+` edits, feedback validator, `ThreadJournal`), and `PlayoutTracker` (archives all received audio including cancelled/late tails; commits only confirmed sink frames).
3. **Budget, Monitor, Player & Export/Import**: `BudgetController` (durable app-wide micro-USD ledger defaulting to `$0.00`, `$5.00/mo` example preset, atomic reservation/idempotent reconciliation, cross-midnight allocation, stale-pricing check, CSV/JSON export), `ResourceMonitor` (`/proc/self/stat`, `/proc/self/status`, `QStorageInfo`, load-shedding flag), `ConversationPlayer` (windowed dual-track mixer), and `SessionExporter` / `SessionImporter` (Listen/Study/FullArchive/ThreadOnly, pure-C++ ZIP64 `STORE` writer/safe extractor, SHA-256 verification, ID remapping without touching ledger).
4. **Controller & Cloud Adapters**: `AudioRecorder::setConversationMode(bool)` streaming raw pre-gain blocks without growing whole-take buffers, `SessionManager` V2 helpers, `ConversationController` (run-generation fencing, all 7 stop/resume controls, watchdogs, lock/suspend handler, synthetic overlap fixture loader), `SophonClient` (Realtime v2 WebSocket), `SonioxClient` (`stt-rt-v6` WebSocket with RAM-only reconnect tokens and bounded resend window), and `OpenRouterClient` (HTTPS SSE + strict JSON-schema feedback with ZDR + `data_collection: "deny"` fail-closed defaults).
5. **UI Integration**: `SessionControlBar`, `DualWaveformWidget`, `ChatView` (with IME-safe `ComposerEdit`), `ConversationDialogs` (`ResumeDialog`, `ResourcesDialog`, `AskAiPreviewDialog`, `ReviewDrawerDialog`, `ExportDialog`), `ConversationWorkspaceWidget`, `ConfigDialog` **Conversation & Cloud** tab (no plaintext keys persisted), and `MainWindow` integration preserving legacy workflows.
6. **Bug Fixed During Nix Check**: Nix `checkPhase` (where `ORATO_HANDOFF_DIR` is unset) uncovered a 32-bit signed `int` overflow in `generateSyntheticFixture` (`47000 * 48000` > `INT32_MAX`, causing `SIGSEGV`), and the same overflow existed in `MainWindow::onLoadOfflineDemo()`. Fixed both in `tests/test_orato_v2.cpp` and `src/MainWindow.cpp` using `qint64`, and grepped `src/` + `tests/` to confirm no similar `* rate / 1000` overflow remains.
7. **Documentation**: `docs/ORATO_V2_GUIDE.md` and this progress note.

## Verification Results

### 1. Cloud-OFF Build & CTest (Verified)
- Configure & build:
  - `cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DORATO_ENABLE_CLOUD=OFF -DORATO_BUILD_TESTS=ON`
  - `cmake --build build -j16` → succeeded (`build/orato`, `build/test_orato_v2`).
- Test run (`QT_QPA_PLATFORM=offscreen`, isolated temp `HOME`/`XDG_*`, `ORATO_HANDOFF_DIR` unset):
  - `ctest --test-dir build --output-on-failure -V` → **13 passed, 0 failed, 0 skipped** in 6.89s (Qt 6.10.2, GCC 15.2.0; includes `initTestCase`/`cleanupTestCase` + 11 test functions).
- Simulated 3-hour endurance (`testSimulatedThreeHourEndurance`, `48 kHz → 44.1 kHz → 48 kHz`):
  - Measured drift: **`62 us (0.062 ms)`** (threshold `< 50 ms`), final queue size `0`.

### 2. Nix Flake Cloud-ON Build & CTest (Verified)
- Command: `nix build .#orato --no-link -L` (`-DORATO_ENABLE_CLOUD=ON -DORATO_BUILD_TESTS=ON`, Qt 6.11.2, `Qt6WebSockets`, GCC 15.3.0)
  - Build completed cleanly in 2m22s; output `/nix/store/1gxfckjhzb605lwvrhr14sbxi5jm2clf-orato-2.0.0`.
  - `checkPhase`: `orato_v2_suite` **Passed in 7.79s** (100% tests passed, including the local loopback `QWebSocketServer` test for `SophonClient`).
  - Note: `docs/PROGRESS_V2.md` was updated after this passing run without touching any source, test, or build files.

### 3. Reference Fixture Check (`replay_fixture.py`, Verified)
Verified against production `SessionExporter` output from `testDeterministicOverlapAndInterruption` with `ORATO_HANDOFF_DIR` set:
- `PASS me.wav duration, silence, expected tones and overlaps`
- `PASS assistant-played.wav duration, silence, expected tones and overlaps`
- `PASS conversation.wav duration, silence, expected tones and overlaps`
- `PASS received reply matches all 49,920 original frames including the 4,320-frame tail`

## Known Limitations & Unverified Items

- **Live cloud APIs NOT tested**: under the `$0` development budget, no live paid connections were made to Sophon, Soniox, or OpenRouter. Protocol parsing is unit-tested offline; Sophon also has a local loopback `QWebSocketServer` test when `ORATO_ENABLE_CLOUD=ON`.
- **Soniox loopback WebSocket test**: `SonioxClient` protocol state transitions (interim replacement, single final commit, `seq`, RAM-only reconnect token) are unit-tested offline via `handleServerMessageJson`, without a live loopback `QWebSocketServer` test yet.
- **Real hardware 3-hour endurance & live mic/AEC NOT tested**: the 3-hour test simulates `ContinuousResampler` + `BoundedAudioQueue` throughput and drift, not wall-clock microphone/speaker hardware drift or acoustic echo cancellation.
- **Desktop keyring**: `secret-tool` is not installed on this development host; keyring lookup/store paths fall back cleanly to env vars / runtime session overrides.
- **ZIP64 compression**: pure-C++ ZIP64 writer uses uncompressed `STORE` mode (fast and lossless for PCM audio, larger for text-heavy archives).

## Key Files

- Build: `CMakeLists.txt`, `flake.nix`
- Modified legacy files: `src/MainWindow.{h,cpp}`, `src/audio/AudioRecorder.{h,cpp}`, `src/models/SessionData.h`, `src/session/SessionManager.{h,cpp}`, `src/widgets/ConfigDialog.{h,cpp}`
- New V2 core (`src/conversation/`): `ConversationTypes`, `SecurityUtils`, `TrackWriter`, `AudioFanout`, `TimelineIndex`, `PlayoutTracker`, `BudgetController`, `ResourceMonitor`, `ConversationPlayer`, `SessionExporter`, `ConversationController`, `SophonClient`, `SonioxClient`, `OpenRouterClient`
- New V2 widgets (`src/widgets/`): `SessionControlBar`, `DualWaveformWidget`, `ChatView`, `ConversationDialogs`, `ConversationWorkspaceWidget`
- Tests: `tests/test_orato_v2.cpp`
- Docs: `docs/ORATO_V2_GUIDE.md`, `docs/PROGRESS_V2.md`
