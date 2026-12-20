# Orato V4 Implementation Progress

Implemented against `docs/ORATO_V4_IMPLEMENTATION_PLAN.md` on branch `main` (base commit `5c4dc76`, release version remains `3.0.0` — no version bump, tag, or push performed).
`Orato-v2-Handoff/` remains untouched and untracked. Internal `OratoV2`, `orato_v2_core`, and `test_orato_v2` names are preserved.

## Completed Phases (0–8)

- **Phase 0 — Baseline & Regression Harness**: Established isolated `ORATO_ENABLE_CLOUD=OFF` and `ON` Ninja builds via `nix develop` (Qt 6.11.2, GCC 15.3.0) and added `test_orato_v4_window` linking the real `MainWindow.cpp`, `AudioRecorder.cpp`, `ConfigDialog.cpp`, and `ConversationDialogs.cpp` with fake mic/sink/clock/localhost WebSocket servers.
- **Phase 1 — Take Integrity & Atomic Saves (R1, R2)**:
  - UUID-based session IDs and `SessionData::addNewTake()` / `indexOfTakeId()` / `findTakeById()` / `duplicateAudioFileWarnings()` plus optional `audioRevision`, `lastRecordTakeId`, `lastConversationTakeId`.
  - Atomic JSON/Markdown/WAV writes in `SessionManager`, no root `audio.wav` fallback on blank new takes, duplicate filename overwrite refusal, and safe canonical delete path checks.
  - Fixed `SessionManager::sessionsRootDirectory()` so `QStandardPaths::isTestModeEnabled()` never falls back to `~/.local/share/orato`.
  - `ConversationController::openTake` and `SessionManager::createConversationTake` initialize unopened takes to `status: "idle"` instead of `"paused"`.
  - `AudioRecorder` routes completions via `CaptureMode`, `captureTakeId`, and `captureAudioRevision`, emitting `legacyRecordingFinished` and `conversationRecordingFinished` cleanly.
  - `MainWindow::closeEvent` saves dirty metadata/notes and calls `pauseAll()` only when active work exists; `~MainWindow()` disconnects cloud/recorder callbacks cleanly before child widget destruction.
- **Phase 2 — Independent Service Lifecycles (R3, R4, R5)**:
  - Replaced `stateChanged`-driven startup with explicit controller hooks (`setCaptureHooks`, `setVoiceStartHook`, `setCaptionsStartHook`). Microphone start is confirmed before any paid socket connects.
  - Per-service `ServiceState` (`Off`/`Starting`/`Ready`/`Stopping`/`Failed`) and independent `m_voiceGen`/`m_captionsGen`/`m_textGen` fences.
  - `stopCloud` closes cloud adapters while keeping local capture running; `OpenRouterClient::abortActive()` cancels both chat streams and feedback requests.
  - Local-only timer expiry (`remainingTimerSeconds`) and silence-safe idle detection (`hasSignal` parameter on `onRawMicBlock`) work across local and cloud runs.
  - Bounded 2s closing timeout, ownership check (`targetTakeId`), and `onSystemLockOrSuspend()` hook.
- **Phase 3 — Live Assistant Voice Output (R6)**:
  - Added `src/audio/LiveVoiceOutput.{h,cpp}` with injectable `IAudioOutputSink` (`QtAudioOutputSink` and `FakeAudioOutputSink`), bounded queue, continuous resampling, native frame progress tracking, drain vs immediate cancel/reset, and `$0` local test tone.
  - Updated `SophonClient` (`?model=` URL query sync, omit undocumented `"voice": "default"`, include `sample_rate_hz`, `sessionUpdated` signal, per-response transcript accumulation, `assistantAudioCompleted`, `response.done` dedupe, text-only and audio-only turns, and full `Received` archiving vs confirmed `Rendered` frames on interruption).
- **Phase 4 — Shared Live Soniox in Record Mode & Whisper/TTS Hygiene**:
  - Added `Transcription` selector in Record (`Whisper · local after recording`, `Soniox · live cloud`, `Off`) reusing `SonioxClient` + `AudioFanout` without creating a conversation take or uploading pre-existing audio on Append.
  - Fixed `SonioxClient` explicit epoch origin preservation across `connectSession()`, duplicate `seq` suppression on `<end>`/`<fin>` commits, multi-endpoint parsing inside one message, and `finishGracefully()` queue drain.
  - Fixed dangling UTF-8 pointer in `WhisperWorker`, added snapshotted `processAudioJob()`, and guarded stale Whisper/TTS callbacks by `(takeId, audioRevision)`.
- **Phase 5 — Two-Workspace UI (`Record` vs `Conversation`) (R7)**:
  - Shared header with unclipped `Record` / `Conversation` toggle, `Settings`, and `Tools` menu.
  - `m_topModeStack` isolates Record toolbar/waveform strictly to Record mode.
  - Quiet Before-First-Start setup panel opens with zero takes/files/sockets created until first committed action.
  - `Pause and switch` / `Stay here` confirmation guard when leaving active work; auto-collapse sessions sidebar when width `< 960 px`.
  - Compact `SessionControlBar`, collapsible `ChatView` search/filter bar, readable tag labels, compact selected-message actions, and isolated sample session for offline demo.
- **Phase 6 — Settings, Privacy, Pricing & Export Fixes**:
  - Added versioned non-secret `src/settings/AppSettings.{h,cpp}` (`QSettings`, optional INI override path).
  - Consolidated `ConfigDialog` tabs: **Audio**, **Transcription**, **Voice & Speech**, **Cloud & Privacy** (deferred Apply/Cancel keyring writes/clears), **Usage & Limits**, **Workspace** (dark/light theme, font scale).
  - Removed eager server startup, hardcoded developer path, and hardcoded German voice fallback from `PocketTTSEngine`.
  - Fixed `BudgetController`: fixed catalog quote date (`2026-12-20T00:00:00Z`), added `deepseek/deepseek-v4.1-flash-1214` rate, fail-closed ledger writes, and counted concurrent streams in the same take once toward `dailyLiveMinutesLimit`.
  - `AskAiPreviewDialog` displays actual `openRouterRequireZdr` / `openRouterDenyDataCollection` flags and immediately populates full context preview on open.
  - `SessionExporter` adds `includeSessionMarkdown` (default `false`, synced with `previewExport()`) and applies literal redaction across all text outputs (`captions-*.vtt`, `chat.md`, `note.md`, `feedback.json`, `bookmarks.json`, `export-manifest.json`, `thread/messages.jsonl`, `archive/**`, `README.txt`).
- **Phase 7 — Streamed Export, Memory Release & Off-GUI-Thread I/O**:
  - Streamed 2s fixed-window WAV mixing in `SessionExporter`, `QTemporaryDir` staging for ZIP64, and `PlayoutTracker::releaseResponseBuffers()`.
  - Off-GUI-thread export and import in `MainWindow` with cancelable progress dialogs and `QPointer` lifetime guards.
- **Phase 8 — Verification & Docs**: Verified both `OFF` and `ON` Ninja builds + `ctest` + Nix flake package check (`nix build path:.#orato --no-link -L`), and updated docs.

## Regression Verification (R1–R7)

| Defect | Test Slot | Evidence Type | Result |
| --- | --- | --- | --- |
| R1 (take overwrites / ID collisions) | `testR1TakeCollisionAndUuidSessions` | Production `SessionManager` + `SessionData` | **PASS** (OFF & ON) |
| R2 (close overwrites sealed/idle/paused) | `testR2ClosePreservesSealedIdlePaused` | Real `MainWindow` + `TrackWriter` manifest | **PASS** (OFF & ON) |
| R3 (mic failure opens paid socket) | `testR3CaptureFailurePreventsPaidSocket` | Real `MainWindow` + fake failing mic + localhost WS (ON) | **PASS** (OFF & ON) |
| R4 (independent voice/captions lifecycle) | `testR4IndependentVoiceAndCaptions` | Controller hooks + `FakeAudioOutputSink` | **PASS** (OFF & ON) |
| R5 (local-only timer & silence idle) | `testR5LocalOnlyTimerAndSilenceIdle` | `FakeClock` + silent `onRawMicBlock` | **PASS** (OFF & ON) |
| R6 (Sophon live audio & transcript) | `testR6SophonLiveAudioAndTranscript` | Real `MainWindow` + localhost `QWebSocketServer` + `FakeAudioOutputSink` | **PASS** (ON); skipped in OFF |
| R7 (layout, clipping, quiet switch) | `testR7WindowLayoutAndQuietSwitch` | Real `MainWindow` at `900×600` & `1320×880` | **PASS** (OFF & ON) |
| Phase 4 (Record Soniox Append & endpoints) | `testPhase4RecordSonioxAndMultiEndpoint` | Real `MainWindow` + localhost mock Soniox WS (ON) | **PASS** (OFF & ON) |
| Phase 6 (settings, privacy, budget, redaction) | `testPhase6SettingsPrivacyAndBudgetFixes` | `ConfigDialog`, `AskAiPreviewDialog`, `BudgetController`, `SessionExporter` | **PASS** (OFF & ON) |
| Phase 7 (streamed export & buffer release) | `testPhase7StreamedExportAndMemoryRelease` | `PlayoutTracker` + 120s streamed `SessionExporter` | **PASS** (OFF & ON) |

## Test Commands & Results

- **`ORATO_ENABLE_CLOUD=OFF`** (Qt 6.11.2, GCC 15.3.0, isolated temp `HOME`/`XDG_*`, `QT_QPA_PLATFORM=offscreen`, API keys unset):
  - `orato_v2_suite`: **13 passed, 0 failed, 0 skipped** (`5.37s`); simulated 3h endurance drift: **`62 us (0.062 ms)`**, queue size `0`.
  - `orato_v4_window_suite`: **11 passed, 0 failed, 1 skipped** (`2.66s`, `testR6SophonLiveAudioAndTranscript` skipped because WebSockets disabled).
- **`ORATO_ENABLE_CLOUD=ON`** (same isolated environment):
  - `orato_v2_suite`: **13 passed, 0 failed, 0 skipped** (`5.21s`); simulated 3h endurance drift: **`62 us (0.062 ms)`**, queue size `0`.
  - `orato_v4_window_suite`: **12 passed, 0 failed, 0 skipped** (`6.20s`).
- **`nix build path:.#orato --no-link -L`** (sandboxed Release build with `ORATO_ENABLE_CLOUD=ON`, `ORATO_BUILD_TESTS=ON`, `doCheck = true`, Qt 6.11.2, GCC 15.3.0):
  - `buildPhase`: completed in `2m12s`
  - `checkPhase`: **100% tests passed (`2/2`)** — `orato_v2_suite` (`6.39s`) and `orato_v4_window_suite` (`6.15s`)
  - Output store path: `/nix/store/45mfzlx3n84wlimnpqiw5fsrp8dd8j2p-orato-3.0.0` (note: used `path:.` so untracked v4 files were included while keeping `Orato-v2-Handoff/` excluded and git index untouched).

## Bugs Caught & Fixed by `test_orato_v4_window`

1. `ConversationController::openTake` and `SessionManager::createConversationTake` wrote `status: "paused"` for brand-new idle takes → changed to `"idle"`.
2. `ConversationController::tickWatchdog` gated `idleTimeoutSeconds` on cloud flags only → extended to local-only capture too.
3. `SessionManager::sessionsRootDirectory` fell back to `~/.local/share/orato` even under `QStandardPaths::isTestModeEnabled()` → fixed to honor test mode strictly.
4. `SonioxClient::handleServerMessageJson` only updated `m_highestFinalizedSeq` when `finished: true` → updated on `<end>`/`<fin>` final commits too.
5. `SonioxClient::connectSession` reset `m_epochStartTakeUs` even after `setEpochStartTakeUs(...)` → preserved explicit origin once per fresh connect.
6. `AskAiPreviewDialog` left `m_ctxPreview` blank until a click → auto-selects row 0 on open.
7. `MainWindow` lacked explicit destructor disconnect/stop ordering before child widgets tore down → added `~MainWindow()`.

## Unverified Items (Honest Boundary)

- **Live cloud providers NOT called**: zero real calls were made to Sophon, Soniox, or OpenRouter (all WebSocket/HTTP tests used localhost mocks or offline payload parsing under `$0` policy).
- **Real audio hardware NOT tested**: automated runs used `AudioRecorder` capture overrides and `FakeAudioOutputSink`, not physical microphones, speakers, or acoustic echo cancellation.
- **Desktop keyring & system D-Bus lock/suspend NOT tested live**: `secret-tool` is not installed in this environment, and desktop `PrepareForSleep` / `ScreenSaver` D-Bus wiring is not yet connected (controller method `onSystemLockOrSuspend()` exists and is ready).
- **Multi-user usability testing NOT performed**: the 5-user usability test noted in the plan remains to be run with real users.
- **Real 3-hour wall-clock session NOT run**: endurance test simulates 3 hours of `ContinuousResampler` + `BoundedAudioQueue` (`62 us` drift) and 120s streamed WAV export.
