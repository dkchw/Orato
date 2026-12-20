# Orato v4 implementation handoff

**Status** — Proposed work for the implementing agent. No v4 fixes have been applied. The inspected baseline is `main` at `5c4dc76`, version 3.0.0. The current code still uses `OratoV2`, `orato_v2_core` and `test_orato_v2`. Keep those names during the refactor to avoid unrelated changes.

## Read this first

The user wants an easier recording and conversation app. They report that Soniox captions work well, Sophon voice appears broken, and switching to Conversation is confusing. Preserve the working Soniox path. Make it selectable in Record. Repair both sides of the voice call and make starting, stopping, reviewing and switching obvious.

**Work through phases 0–8 in order.** Each phase names the files to inspect, the change to make and the test that proves it. Finish one phase and run its checks before moving on. Treat the current source as authoritative if line numbers have shifted. The findings below distinguish reproduced defects from risks. Do not treat an untested provider hypothesis as the cause of the failure.

### Work queue

Use this list to resume work after a break. Mark a phase complete only after its pass checks succeed. If a check requires hardware or a paid call that is unavailable, label that check pending and continue the independent work.

- [ ] 0. Build both configurations and reproduce the seven defects.
- [ ] 1. Prevent take overwrites and preserve finished recordings.
- [ ] 2. Separate capture, voice, captions and text lifecycles.
- [ ] 3. Route Sophon audio to the speaker and save complete timed replies.
- [ ] 4. Add live Soniox to Record without uploading earlier audio.
- [ ] 5. Build the two workspaces and one review flow.
- [ ] 6. Consolidate preferences, billing and privacy controls.
- [ ] 7. Bound memory use and keep long sessions responsive.
- [ ] 8. Verify the packaged app, compatibility and user journeys.

### Constraints

- Keep the Linux desktop app in C++17 and Qt 6 Widgets. Keep CMake, Nix, Whisper.cpp and Pocket TTS. Reuse the working journal, timeline, audio fanout, writer, replay mixer, provider clients and budget ledger. No wholesale rewrite or new frontend framework.
- Opening Orato, browsing sessions, changing a view and reopening a take always start with zero new provider requests. A fresh install has a $0 paid allowance. A remembered key or preference never grants permission to spend.
- Do not use real credentials, capture microphone audio, upload user recordings or make paid calls during automated development. Use temporary data directories, generated PCM, fake devices and localhost servers. The real-device and paid checks in phase 8 need separate user authorization. If unavailable, complete the offline work and identify untested paths honestly.
- Do not delete or rewrite existing recordings, session directories, keys, user changes or the untracked `Orato-v2-Handoff/` folder. Never run cleanup scripts against the user's existing build. Do not alter vendored engines to work around app bugs.
- Keep the app buildable after each phase. Add a regression test before fixing each reproduced defect. If a test currently asserts an incorrect state, replace that assertion with a stronger observable check. Keep existing coverage.
- Do not tag, publish or bump the version just to start this work. Keep unrelated enhancements outside the v4 milestone.

### Terms used below

| Term | Meaning |
| --- | --- |
| Session | A project containing notes, a list of takes and an optional conversation thread. |
| Take | One saved recording or conversation. Its ID is permanent. Its display number can change. |
| Run | One continuous period from Start or Resume to Pause or End. A take may contain several runs. |
| Connection or epoch | One provider connection during a run. Voice and captions have separate IDs. |
| Turn or cue | One speaker's timed utterance. The same cue appears in chat, transcript and waveform. |
| Received audio | Everything sent by the voice provider, including sound that arrived too late. |
| Played audio | The portion consumed by the output device, measured or conservatively estimated. This is the assistant track for normal replay. |

### Where to start reading

All source paths in this table are relative to `src/`.

| Area | Files or entry points |
| --- | --- |
| Startup and mode changes | `main.cpp`, `MainWindow.cpp` — `setupUi`, `setupTopBar`, `setWorkspaceLayout`, `onOpenConversationMode`, `setupConversationSubsystem`, `closeEvent` |
| Record | `audio/AudioRecorder.cpp`, `audio/AudioPlayer.cpp`, `audio/AudioUtils.cpp`, `widgets/WaveformWidget.cpp`, `widgets/SentenceListView.cpp`, `widgets/MarkdownNoteEditor.cpp` |
| Local engines | `whisper/WhisperEngine.cpp`, `whisper/ModelManager.cpp`, `tts/PocketTTSEngine.cpp`, `widgets/ModelManagerDialog.cpp` |
| Session storage | `models/SessionData.h`, `session/SessionManager.cpp`, `conversation/ConversationTypes.h`, `conversation/TrackWriter.cpp`, `conversation/TimelineIndex.cpp` |
| Conversation controls | `widgets/ConversationWorkspaceWidget.cpp`, `widgets/SessionControlBar.cpp`, `widgets/ChatView.cpp`, `widgets/DualWaveformWidget.cpp`, `widgets/ConversationDialogs.cpp`, `widgets/ConfigDialog.cpp` |
| Speech and playback | `conversation/ConversationController.cpp`, `AudioFanout.cpp`, `SophonClient.cpp`, `SonioxClient.cpp`, `PlayoutTracker.cpp`, `ConversationPlayer.cpp` in the same directory |
| Text, spending and sharing | `conversation/OpenRouterClient.cpp`, `BudgetController.cpp`, `ResourceMonitor.cpp`, `SecurityUtils.cpp`, `SessionExporter.cpp` in the same directory |

Also inspect `CMakeLists.txt`, `flake.nix`, `tests/test_orato_v2.cpp`, `README.md`, `INSTALL.md`, `docs/ORATO_V2_GUIDE.md` and `docs/PROGRESS_V2.md`. The guides describe intended behavior. Some paths below contradict those guides.

## Phase 0 — Establish a reproducible baseline

Use a Qt 6 development environment with Qt Test, Multimedia, SVG and WebSockets. The Nix dev shell is one option. Run from the repository root in Bash. Keep the temporary directory path for subsequent rebuilds.

```bash
set -eu
audit_dir="$(mktemp -d)"
printf 'Build root %s\n' "$audit_dir"
for cloud in OFF ON; do
  build_dir="$audit_dir/build-$cloud"
  cmake -S . -B "$build_dir" -DCMAKE_BUILD_TYPE=Release \
    -DORATO_BUILD_TESTS=ON -DORATO_ENABLE_CLOUD="$cloud"
  cmake --build "$build_dir" --parallel 4
  (
    export HOME="$audit_dir/home-$cloud"
    export XDG_DATA_HOME="$HOME/data" XDG_CONFIG_HOME="$HOME/config"
    export XDG_CACHE_HOME="$HOME/cache" QT_QPA_PLATFORM=offscreen
    mkdir -p "$XDG_DATA_HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME"
    unset SOPHON_API_KEY SONIOX_API_KEY OPENROUTER_API_KEY ORATO_HANDOFF_DIR
    ctest --test-dir "$build_dir" --no-tests=error --output-on-failure -V
  )
done
```

Use a fake credential store and a fake microphone in new window tests. Changing HOME alone does not isolate the desktop keyring or physical microphone. Verify that the test executable actually ran. CMake can skip it when Qt Test is absent. WebSockets OFF disables Sophon and Soniox live streaming. OpenRouter over HTTPS remains compiled.

**Baseline from this review.** Fresh ON and OFF builds of the test target each reported 13 passes, including Qt setup and cleanup, with Qt 6.10.2. The ON test uses a local WebSocket server. `testProtocolAdapters` checks outbound event names and parser signals. The synthetic overlap test supplies playback progress. Neither proves live reply playback.

### Reproduced defects to turn into tests

The review used a temporary offscreen window harness, a localhost WebSocket, synthesized PCM, simulated unavailable microphone and disabled TTS warm-up. The timer and service-isolation probes used a controller and fake clock. The harness is not part of the repo. Recreate the cases below in the permanent tests. No paid account, physical speaker output or actual mic recording was tested.

| ID | How to reproduce on v3 | Observed result | Required v4 result |
| --- | --- | --- | --- |
| R1 | Create ordinary takes 1, 2 and 3. Delete take 2. Add a take. | Two entries refer to `take_3.wav`. | Distinct IDs and paths. The original third file is byte-for-byte unchanged. |
| R2 | End & save a conversation. Close the real window. Read its manifest again. | `sealed` changes to `paused`. | It stays sealed across close, reopen and repeated stop commands. |
| R3 | Make microphone startup fail. Request voice with a dummy key and a localhost server. | Controller reports mic and voice active before socket connection, while recorder is stopped. | Explain the device failure. No cloud dispatch and no unused reservation. |
| R4 | Start voice and captions. Turn voice off. Deliver a valid final cue from the existing captions connection. | Captions still appear active, but the cue is rejected. | The cue appears exactly once. Test the reverse direction with voice audio too. |
| R5 | Start local-only recording with a 60-second timer. Advance fake time by 65 seconds and tick. | Still live with 60 seconds left. | Paused once at the deadline. Paid usage stays zero. |
| R6 | Send the Sophon sequence in phase 3 through the window's actual connections. | 2,400 frames received, zero played, no playback start. Only “Tag!” remains as a draft with zero start and end. | 2,400 frames consumed by the fake sink, one final timed “Guten Tag!” turn. |
| R7 | Open Conversation at 900 × 600 and 1320 × 880 with an empty session. | About 70 px of chat at the smaller size. The Conversation label is clipped even at the larger size. | Mode labels fit. At least 300 px of chat at 900 × 600 with sidebar collapsed in idle Chat. |

**Phase 0 passes** when both existing configurations run and R1–R7 have reproducible test cases or explicit UI checks. Add a window integration test target as needed. The current test target omits `MainWindow.cpp` and `AudioRecorder.cpp`. Share production wiring with the test through injected devices and clients. Avoid a second implementation of the behavior inside tests.

## Phase 1 — Protect the recordings first

1. Fix `SessionData::addNewTake`. It uses the number of takes plus one for the ID and filename. Use a UUID for new storage IDs, generate a separate display name and refuse path collisions. Replace the seconds-only session ID in `SessionManager::createNewSession` too. Keep existing names and paths readable.
2. Fix `MainWindow::closeEvent` and `ConversationController::pauseAll`. The window unconditionally pauses and the controller writes a paused manifest. Pausing an idle, already paused or sealed take must not change its status or create gaps. Handle pending text work independently. Make End & save safe to repeat. Only show Saved after a successful durable write.
3. Split completion events in `AudioRecorder::stopRecording`. Conversation currently emits `recordingFinished` with an empty path. `MainWindow::onRecordingFinished` then runs the ordinary WAV/segment save path. Route each completion by capture type and original take ID. Keep the final duration from the conversation manifest. Never write old sentence cards into a conversation take.
4. Resolve a session by ID stored on the selected row. Stop re-listing sessions and using an old row number. Save dirty notes, title and captions before leaving. Guard New, Delete, session/take selectors, mode changes, import and exit in one coordinator. On save failure, stay on the original item and offer Retry or Save a copy. Never remove an active writer's directory.
5. Open a new blank ordinary take without silently loading an unrelated root `audio.wav`. Only use that fallback for a known legacy single-take project. Prefer atomic saves for JSON and Markdown. Detect duplicate old file references, warn and preserve both records. Do not guess which audio was overwritten.
6. Load v1 single WAV, ordinary multi-take and v3 conversation data without destructive conversion. Keep `session.json`, `note.md`, `takes/`, thread JSONL, manifests, chunks, edits and the separate app-wide ledger. Make new fields optional. Back up before any necessary conversion, support rollback, and test running conversion twice.

**Pass** — R1 and R2 pass. Closing, switching, deleting and recovering from disk failure preserve the correct audio and metadata. Starting a second operation within the same second cannot collide with the first. Opening older data does not modify source WAV checksums.

## Phase 2 — Make service state and stop actions reliable

**Starting point.** `MainWindow.cpp:2285–2412` uses a general `stateChanged` signal to start devices and WebSockets. `ConversationController::tickWatchdog` emits it every second. A slow or failed connection can be restarted by a status refresh. The controller currently marks services active before success and ignores several start failures. A separate stop increments the global generation, invalidating the healthy service.

1. Keep `MainWindow` responsible for rendering and forwarding commands. Put start/stop decisions in the controller or an extracted coordinator. One explicit start command may create one connection per selected service. Status refreshes must never open sockets or start microphones.
2. Model the take separately from its services. Use existing take states where useful. Track each service as off, starting, ready, stopping or failed. Show Connecting until transport and provider readiness are established. Use actual device callbacks for mic state. A session with one failed provider can remain live locally.
3. Use one take ID, one run ID, a separate epoch ID per provider and a response ID for each assistant turn. Pass the same IDs through adapters, queues, logs and callbacks. The window currently generates new epoch IDs unrelated to the controller's. Invalidate only the affected service on individual stop. Invalidate all on global stop. Check ownership **before** mutating the active take. A late packet can only be archived in its original open take.
4. Verify build capability, available disk, device, key source and budget. Confirm mic start before paid dispatch. Release reservations for work known never to have been sent. Wire both clients' errors, start failures, disconnects, server close codes and timeouts to visible state. Add a bounded close timeout, including the case where the socket never opened.
5. Separate stop-remote from stop-capture. `stopCloud()` currently emits `stopAllAdaptersRequested`, which also stops the recorder. Keep local capture uninterrupted. Track OpenRouter feedback as well as chat. `OpenRouterClient::abortActive` currently handles an active chat reply, while feedback uses a separate local reply pointer.
6. Separate the take clock, run timer and provider billing clocks. Count local time even when no provider is connected. Preserve alignment across pause, mute, new connections, device changes and append. Do not reset the take origin on resume. Idle detection should use speech or user activity. A silent audio block currently refreshes the activity time. Wire the existing lock/suspend handler to actual desktop events. Never auto-resume on unlock.
7. Keep retries and renewals off by default. The Resume dialog collects continuity and renewal choices that the window does not pass to Sophon. Implement the actual operation, budget recheck, expiry countdown and bounded retries before enabling each choice. Cancel scheduled work on stop. Mark context resets. Never send history without a preview and explicit selection.
8. Use a single playback permission check for message play, keyboard replay, waveform range, context replay, received tails, notes and TTS. When the mic is active offer **Pause all and replay** or **Cancel**. Refresh the saved player from the writer's completed checkpoint before replay. Do not restart on playback completion.

### Stop behavior to implement and test

| Action | Immediate effect | What stays active |
| --- | --- | --- |
| Stop reply | Flush that response's output queue, cancel generation when supported, keep partial text and fence late output. | Recording and connected services may remain billable. |
| Mute | Suspend real capture and discard queued real mic data. If a stream needs silence, generate it independently. Mark the gap. | Existing connections can remain billable. Unmute never uploads the gap. |
| Voice off | Stop only Sophon, its output, pending connection and renewal. | Soniox, local recording and unrelated text jobs. |
| Captions off | Stop only Soniox and its reconnect work. | Voice and recording. |
| Hide captions | Change display only. | All audio and service activity is unchanged. |
| Stop cloud | Immediately stop all uploads, cloud output, text requests, feedback and retries. | Local recording continues without a stop/start cycle. |
| Pause all | Stop capture, recording, playback, network and pending retries. Checkpoint the open take. | Local review and notes are available. Resume is explicit. |
| End & save | Stop, flush, finalize and seal once. | Review, export and continuation in a new linked take. |

**Pass** — R3, R4 and R5 pass. Delay the mock handshake for three watchdog ticks and count exactly one connection. Stop before handshake and ensure no later input is sent. Check actual recorded frames before and after Stop cloud. Check that a late cancellation cannot edit a different take. Exercise all rows with voice only, captions only, both, local only and text only where applicable.

## Phase 3 — Fix Sophon voice end to end

### Why the assistant is silent

**The local server sent 2,400 PCM frames at 24 kHz. Orato counted 2,400 received, zero rendered and no playback start.** Two transcript fragments, “Guten ” and “Tag!”, followed by audio completion and response completion, left only “Tag!” in an unfinished cue with both timestamps at zero.

- `MainWindow.cpp:2333–2346` passes audio into `ConversationController::onAssistantAudioChunk` and discards its playback decision. The controller records received audio and sets an active ID. The only output sink belongs to saved playback in `ConversationPlayer.cpp`. The synthetic demo supplies playback timing that the live path lacks.
- `SophonClient.cpp:245–290` emits incremental text, while `TimelineIndex::updateDraftCue` replaces the current draft. The window supplies zero times. The regular response completion signal has no window handler. A transcript-specific completion event can repair the wording, but the [Sophon event reference](https://api.adventists.ai/console/docs) also documents a sequence ending with audio and response completion.
- The bearer header and continuous 100 ms mono input broadly match the [Sophon protocol](https://api.adventists.ai/console/docs). The default voice literal `default` is outside the listed built-ins, audio append omits the example’s sample rate, and the model field can disagree with the URL query. These are compatibility risks. The loopback did not establish a server rejection.

The reviewed `build/CMakeCache.txt` has WebSockets OFF. `flake.nix` enables them. A disabled build would affect both voice and captions, so it cannot explain working Soniox and silent Sophon in the same binary. Show build capabilities in Diagnostics. Real authentication, quota, endpoint access, acoustics and device-specific playback remain unverified.

### Implementation steps

1. **Validate the path in order.** Check build, selected device, available disk, key source and budget. Confirm the mic really opened before starting a paid call. Construct the URL from the selected model, use a documented voice, send explicit sample rate and follow the documented turn settings. Track socket open, session acknowledgement, first mic packet, first reply, first output frame and final status. Surface the failed step, a sanitized reason and a recovery action. Offer a local speaker test separately from an explicitly priced online test.
2. **Play live audio.** Feed accepted PCM into a bounded per-response queue and a dedicated Qt audio sink. Negotiate device rate, channels and format, resample continuously and handle partial writes. Keep the microphone streaming while the assistant talks. Start with headphones guidance and test speaker echo separately. On device loss, stop the voice route visibly and preserve healthy services.
3. **Measure playback.** Use one take clock and local sink progress to map native source frames to the timeline. Distinguish received, queued and played audio. Mark uncertain timing where necessary. On normal completion drain the queue before finalizing. On interruption flush immediately, keep late audio in the original take’s received archive only, and finalize once. Release completed PCM buffers. Normal playback and exports use only the played region.
4. **Build one turn per response.** Accumulate text by response ID, update a single bubble and finalize once from the complete transcript or accumulated deltas on response completion. Anchor it to playback time. Keep an audio-only turn when text is missing. Mark interrupted text and distinguish any unplayed tail. Let the server decide interruptions during ordinary speech and allow an immediate manual stop.

Put `LiveVoiceOutput` and an injectable output interface under `src/audio/`. Keep `ConversationPlayer` for saved playback. Feed the output only when the controller accepts a current response. Route start, progress, drain, cancellation and device error back to `PlayoutTracker` and `TimelineIndex`. Avoid calling the existing finalizer on every chunk because it marks a response finished. A network completion means no more data is expected. Queued audio can still be playing.

Do not claim frames were heard merely because Qt accepted a write. Where exact device progress is unavailable, use a conservative estimate and store the uncertainty flag. A server cannot tell how much the local speaker consumed. Do not depend on the synthetic `sink_frames_consumed_at_native_rate` field in the existing test.

### R6 test recipe

Use a local `QWebSocketServer`, fake key and fake device. Start a real controller run through production wiring. Supply 16 kHz mono PCM16 input, including silence. Assert one session update and consecutive microphone packets. Send these events in order. Replace the placeholder with `QString::fromLatin1(QByteArray(4800, 12).toBase64())` in test code.

```json
[
  {"type":"session.updated"},
  {"type":"response.created","response":{"id":"abc"}},
  {"type":"response.output_audio_transcript.delta","response_id":"abc","delta":"Guten "},
  {"type":"response.output_audio_transcript.delta","response_id":"abc","delta":"Tag!"},
  {"type":"response.output_audio.delta","response_id":"abc","sample_rate_hz":24000,"delta":"<BASE64_PCM16>"},
  {"type":"response.output_audio.done","response_id":"abc"},
  {"type":"response.done","response":{"id":"abc"}}
]
```

**Pass** — At 24 kHz mono PCM16, 4,800 bytes equal 2,400 frames or 100 ms. Verify the fake sink actually receives and consumes them once. One final turn reads “Guten Tag!” and spans 100 ms at the simulated playhead. Reopen and replay the take. Repeat with an explicit transcript completion, duplicate completion, text-only and audio-only turns. Interrupt after 960 frames (40 ms). Normal replay and export contain 960 played frames at source rate, while the received archive retains all 2,400. Check equivalent duration at other export rates. A late tail never reaches the speaker.

## Phase 4 — Add Soniox to Record

**Offer the same Soniox service in both modes.** In Record, use a single Transcription menu with **Whisper · local after recording**, **Soniox · live cloud** and **Off**. Preserve manual Whisper transcription for existing users. Starting a recording must work without a Whisper model or any API key. If a paid choice is unavailable, explain why beside it and offer Record locally. Remember the preference separately from permission to send this run.

### While recording

Today `MainWindow::onTranscribeClicked` requires a local Whisper model and a complete PCM buffer. `AudioRecorder::onReadyRead` emits blocks only in Conversation. Every 50 ms the ordinary recording path processes and copies the accumulated audio for display. Extending that loop to upload audio would resend earlier speech.

Capture once and branch into a durable local recording, incremental waveform peaks and an optional bounded Soniox queue. Reuse the existing authenticated client, language hints, vocabulary, endpoint detection and word timings. Preserve the provider’s [final and provisional token semantics](https://docs.soniox.com/stt/rt/real-time-transcription). Replace the provisional suffix, commit a final sentence once, and let users replay, loop, annotate and compare it with Pocket TTS just like a Whisper sentence.

- **Append** sends only new samples. Map the first new frame to the existing audio duration. Test a 30-second take plus a 10-second append. Only 10 seconds may leave the device and the new cues must start at or after 00:30.
- **Pause and resume** start a new stream when needed. Reset its time origin, keep the same take clock and account for gaps. Mute must discard pending real audio. A dropped stream leaves an explicit missing-caption interval while local audio continues.
- **Finish** flushes the last partial audio packet, requests a graceful end and waits a bounded time for final tokens. Save the WAV independently. Immediate Stop cloud, budget cutoff and Pause all revoke uploads immediately. Never promote an uncertain draft to a confirmed sentence.
- **Retry** offers local Whisper for the missing range or a separately approved cloud job. Store provider, model, language, timing quality, confidence, revision and audio version. Preserve edits and let users compare results before replacing a transcript.

### Optional follow-up for existing recordings

Add **Transcribe saved audio with Soniox** as a second delivery step using the [asynchronous file API](https://docs.soniox.com/stt/async/async-transcription). Preview the take or range, duration, destination, retention and estimated charge. Upload only the approved audio, track one job ID, support cancellation and recover the result after interruption. Clean up remote files and transcripts after retrieval and report cleanup failures. Keep this feature disabled until its own pricing, retention and deletion behavior have been verified.

### Specific implementation checks

1. Extract a shared live transcription session used by both modes. The Record screen must never create a conversation take or start Sophon or OpenRouter to get Soniox. Keep `SonioxClient` as the single protocol implementation. Preserve working authentication and audio format.
2. In `AudioRecorder`, publish each new input block once in both modes. Keep the existing normal take WAV and sentence UI working while moving conversion and disk writes off the GUI thread. Connect `AudioFanout::micPeaksAppended` to incremental waveform updates. Do not feed the growing `liveAudioUpdated` buffer to Soniox.
3. Make one shared timed cue representation. Use `TimelineIndex::toLegacySegments` or an equivalent adapter for Record cards. Convert microseconds to milliseconds at the legacy boundary only. Bind all Whisper, TTS and cloud results to a take ID and audio revision. Discard stale UI updates after switch, replace or delete.
4. Reset `SonioxClient::m_epochStartTakeUs` on a fresh stream. Preserve the mapping on a true reconnect. Account for gaps from mute, disconnect and dropped packets. Ensure a repeated provider sequence cannot duplicate final text. Handle multiple endpoints in one message. Use `AudioFanout::flushPendingChunk` and `SonioxClient::finishGracefully` on ordinary finish. Check that pending packets actually reach the socket before ending input. Never flush queued speech after a privacy stop.
5. Keep Whisper local, including when WebSockets are unavailable. In `WhisperWorker::processAudio`, hold the language UTF-8 bytes in a local variable through `whisper_full`. The current conversion uses a temporary pointer. Pass settings to the worker safely and keep model changes from racing an active job.

**Pass** — A local mock Soniox server receives each packet once. Test Record with Whisper, Soniox and Off, including no model installed, no key, $0 allowance, delayed connection, pause/resume, append, a short final block and a failed service. Keep the WAV playable after every failure. Verify timestamps, edited text, sentence replay, loops, notes and TTS after reopening. Exercise Conversation with the same tests to prevent regression. Saved-file upload can ship later and must never silently substitute for live transcription.

## Phase 5 — Replace the crowded workspace

The main design decision is two top-level workspaces with one shared library. Review is a state of the selected take. Chat, Audio and Split are views inside Conversation. Stacked, side-by-side and tabs are layouts inside Record. Keep these three concepts separate in code.

1. Split `MainWindow::setupTopBar` into a shared session header and a Record-only toolbar. Keep the header outside the workspace stack. Move the Record toolbar and its waveform inside the Record page. Render only the current workspace's controls.
2. Replace the Conversation button's direct call to `onNewConversationTake`. Store the last selected Record take and Conversation take separately for each session. On an idle switch, restore the matching take or show setup without creating anything. Clicking the active mode again must be a no-op.
3. If capture or a paid operation is active, show **Pause and switch** and **Stay here**. On confirmation, finish the pause and checkpoint the original take before changing selection. Stay here changes nothing. Never reconnect from a navigation event.
4. Keep the existing persistent Chat and Audio widgets. Change their visibility for Chat, Audio and Split. Do not call `openTake` to change the view. Resolve messages in the shared thread by their own take ID before replay, even when a later linked take is selected.
5. Replace the always-visible Resume dialog options with a short first-use setup and expandable Run options. At $0 or with a missing key, show exactly which service is unavailable. Keep **Record locally** and **Save private note** usable. A setup link should return to the same screen with the draft intact.

### Target layouts

```text
RECORD · BEFORE CAPTURE
[Sessions]   German practice / Take 1       [Record | Conversation]   [Settings]
             USB microphone  [level meter]    Transcription [Whisper local v]
             [Record]                          [More recording options]
             Waveform or short empty-state help
             [Transcript] [Notes]              [Layout]

CONVERSATION · BEFORE FIRST START
[Sessions]   German practice                [Record | Conversation]   [Settings]
             Practice [Voice · Sophon v]    Language [German v]
             [ ] Caption my speech with Soniox
             Microphone [USB v]   Output [Headphones v]   [Test speaker]
             What is saved locally · What leaves this device · Estimated cost
             [Start conversation]     [Run options]     [Try offline demo]
             [Private note …]                            [Save note] [Ask AI…]

CONVERSATION · LIVE
[Sessions]   German practice / Take 2          [Chat | Audio | Split] [Search]
             Mic on · Saving locally · Voice on · Captions on · Time · Cost
             [Mute] [Stop reply] [Stop cloud] [Pause all] [End & save]
             --------------------------------------------------------------
             Conversation thread or synchronized two-lane waveform
             --------------------------------------------------------------
             [Private note …]                            [Save note] [Ask AI…]

CONVERSATION · FINISHED
[Sessions]   German practice / Take 2 · Saved        Mic off · Cloud off
             [Chat | Audio | Split]                  [Search] [Export]
             Selected turn with playback and review actions
             [Play exchange] [Review] [Continue in new take]
```

These sketches describe priority. At small widths collapse the sidebar, hide secondary actions in labeled menus and reflow rows. Do not shrink controls until labels disappear.

### Main user journey

1. **Record.** The header shows the session title once, the current take, and Record or Conversation. The work area shows the selected mic, level, transcription choice and one primary Record button. After recording, the waveform and timed sentences take center stage. Append is available when audio exists. Record again creates a new take by default. Keep replacement behind a clearly named action with recovery.
2. **Conversation.** Return to the last thread for this session, or show a quiet start screen. Show the target language, practice topic, microphone and output device. Offer **Voice practice** with Sophon, **Captions only** with Soniox and **Local recording**. In voice practice, “Caption my speech” is an independent option. Typing a private note or asking a text question works without starting a call.
3. **Start.** State exactly what will happen, for example “Save audio on this device. Send microphone audio to Sophon and Soniox.” Show estimated cost for the selected duration, time left under the budget and any missing setup. Use **Start conversation** for a first run and **Resume** only after a pause. Create a take on the first committed action that needs one. A cancelled setup leaves the library untouched.
4. **Review.** After End & save, open the finished take at its last exchange. Offer Play, Review and Continue in new take. Returning to Record restores its selected take, layout and cursor. Continuing a conversation preserves the thread and leaves the finished audio intact.

### What stays visible while speaking

Keep a compact status row for microphone, local save, voice, captions, elapsed time and estimated spend. Show the current state in words such as Connecting, Listening, Speaking or Reconnecting. Keep **Mute**, **Pause all** and **End & save** in stable positions. Show **Stop reply** during a response and **Stop cloud** whenever a remote service is active. Make each connected service directly switchable from its status control.

- **Mute** suppresses real input immediately. Clear queued speech and show when a connection can still cost money. **Stop reply** clears the speaker queue and preserves the partial turn. Neither action ends the session.
- **Voice off** leaves learner captions and the recording running. **Captions off** ends transcription only. Put **Hide captions** under View and explain that it only changes the display.
- **Stop cloud** cuts all uploads, remote requests and retries while local capture continues without a gap. **Pause all** also stops capture and playback. **End & save** commits audio and marks the take complete. A pending provider receipt must never hold the controls hostage.
- If voice fails, say “Voice disconnected. Recording and captions are still running.” Show **Retry voice** and **Details** only when those statements are true. Recheck the budget before retrying. Never resend the missed stretch of audio automatically.

### Let the conversation occupy the window

At 900 × 600 in the offscreen Qt build, the empty chat list had about 70 pixels of height. The recording controls, Whisper selector, service buttons, filters and eight inactive message actions all competed with the thread. At 1320 × 880 the Conversation label was still clipped. The top bar survives the layout change in `MainWindow.cpp:1473–1516`. The extra rows come from `ConversationWorkspaceWidget.cpp`, `SessionControlBar.cpp` and `ChatView.cpp`.

Use one mode-specific toolbar. Collapse the session sidebar before truncating primary controls. Move filters behind Search, show Jump to live only when scrolled away, and put play and bookmark on the selected message. Place Loop, Hear exchange, Edit, Inspect interruption and Review in its action menu. Replace the tag letters with readable names. Keep drafts, scroll position, selection and zoom through view changes.

Use the system font and palette, light and dark themes, consistent icons, a single accent for the primary action and clear focus rings. Reserve warning colors for recording and problems. Label the two speakers in text. At narrow widths, Audio stacks below Chat in Split. Keep the live controls reachable while settings or review are open. Target at least half of a 900 × 600 window for messages in idle Chat with the sidebar collapsed.

### Feature placement checklist

- **Library** keeps New, rename, manual Save, Open folder, import, deletion and left/right docking. Add search, filters by type and a take list with duration, date, state and parent links. Select by stable ID. A new take is always explicitly Record or Conversation. Offer undo or recoverable deletion. Keep the offline demo in Help and the first-use empty state. Open it in an isolated sample session.
- **Playback** shares play/pause, stop, ±5 seconds, seek, volume, output mute, 0.5–2× speed, zoom and fit. A selection reveals replay, loop, clear and context padding. The View menu holds waveform, pitch, energy, combined analysis, click-to-play, seek only and 1.5/2.5/5-second previews. Conversation adds Both, Me, Assistant, raw or sent mic and synchronized highlighting. Label the sent track accurately. Resampling alone does not remove echo.
- **Study** combines timed sentences, original speech, exchange replay, bookmarked turns, Markdown notes, formatting, preview and timestamp links. Make links take-aware while preserving old links. Save edits automatically and show failure and retry. Keep stacked, side-by-side and tab layouts as view preferences. Offer free-form TTS Studio under Tools and synthetic examples beside sentences.
- **Conversation review** opens the selected turn with original audio, caption revision, corrections and a linked retry. Keep search by language, bookmark and feedback category. Use written feedback for grammar, naturalness, precision and register. Flag low-confidence text for listening. Keep synthetic speech distinct from recorded audio and avoid pronunciation grades from text alone.
- **Composer** defaults to private notes. Enter saves a note, Shift+Enter inserts a line, and input-method composition never submits. Ask AI opens a one-request preview of actual context, model, token cap, price and policy. Apply the same preview to cloud feedback. Keep local notes unselected. Failed sends retain the draft and a retry action. Show typed, spoken and private turns distinctly.
- **Share** offers Listen, Study, Full archive and Thread only with an exact file inventory. Separate private thread notes, session Markdown, raw audio, unplayed replies, provider logs and usage. Today Study writes session Markdown even with private chat notes excluded. Literal redactions also miss some formats. Default sensitive material off for sharing, explain that text redaction leaves speech audible, and test VTT, JSON, JSONL and Markdown. Support folder or ZIP selection directly and verify archives offline with new IDs and an untouched ledger.

**Pass** — R7 passes. A mode switch while idle creates no files, takes, device starts, provider requests or charges. Cancelling setup returns to the same selection. Switching Chat, Audio and Split mid-call retains the same socket IDs, draft, scroll position, zoom, selection, timer and spending state. Leaving an active task requires pausing or staying. Returning to either workspace restores its own take and layout. No Record, Append, Retake or Whisper model controls remain in the Conversation toolbar.

## Phase 6 — Consolidate settings and privacy controls

Give each provider a short setup section with readiness, credential source, test action and last sanitized failure. Put endpoint overrides, model IDs and protocol details under Advanced. A failed preflight links directly to the setting and returns to the unfinished setup.

- **Audio** holds microphone, refresh, level and gain, output device, volume, local device tests and headphones guidance. Distinguish capture gain from monitor volume. Preserve the original mic signal for review.
- **Transcription** holds the Record default, language or auto-detect, Whisper model, CPU threads, translation to English, Soniox model, hints and vocabulary. Consolidate both model managers here with download, progress, cancel, import, delete, open folder and conversion. A missing model opens this exact panel.
- **Voice and speech** separates the Sophon model, supported voice, practice instructions and target language from Pocket TTS installation, preferred voices by language and sample playback. Use the selected language for studio, tests and fallback. Cache by text, take, revision, voice and language. Remove development-machine paths and start heavy engines on demand.
- **Cloud and privacy** holds masked keys, show and clear, memory or desktop keyring, environment source, OpenRouter model, output limit, retention and collection rules. Defer credential removal until Apply. Reflect actual policy in previews. Never persist keys or reconnect tokens in preferences, logs or archives.
- **Usage and limits** shows spendable, reserved, pending and reported amounts with estimates clearly labeled. Keep $0 as the default paid allowance. Group monthly, daily, service, take, request, text, reserve, minute and data caps, timezone, warnings, pricing freshness and cutoff policy. Put CPU, memory, network, storage and ledger CSV/JSON under Details. Show exactly what the optional example preset changes.
- **Workspace** holds appearance, density, font scaling, sidebar, layouts, shortcut reference and lock/suspend behavior. Preserve Space, R, Ctrl+B, Escape and zoom gestures with editor-safe focus handling. A lock pauses capture and paid work by default. Unlock never restarts it.
- **This run only** holds duration, stop time, idle timeout, keep-local override, bounded reconnect, renewal and the exact optional continuity summary. Default automatic reconnect, renewal and summary sharing off. Hide unfinished options until an end-to-end test proves each works.

Use a versioned settings store for non-secret defaults and window state. Apply a clear precedence of app defaults, session choices and explicit run overrides. In v3, Apply mainly updates live objects, refreshing the model list can replace the chosen model, and the preferred TTS voice is never applied. Test Cancel, restart and unavailable saved devices or models.

### Implementation rules

- Use one shared settings model, for example a typed wrapper around `QSettings`. Bind the toolbar, setup panel and settings dialog to the same values. Preserve the user's actual model and language when the list refreshes. Keep app preferences outside exported session data.
- Persist keys only through the existing user-selected desktop keyring. Keep runtime-only keys in memory. Show which source is effective when an environment key exists. Cancel must leave the original settings and keyring untouched. Replace the always-successful startup message with actual device, model and engine readiness.
- Remove hard-coded German from TTS test, studio and error fallback. Keep the preferred voice per language, including the existing German, English, French, Spanish, Italian and Portuguese voices. Remove the developer-specific absolute path from `PocketTTSEngine::detectEnvironment`. A directory alone cannot prove the executable works.
- Use a single rate source for preview, reservation and cutoff. `ConversationDialogs.cpp` currently embeds example prices. `BudgetController::pricingFor` may select an unrelated model's price. Strict mode must reject unknown or stale prices. Keep the actual quote date. Do not reset it to today on each launch. Provide a way to refresh or enter rates.
- Reserve before paid dispatch, fail closed on ledger write failure, track actual bytes per service, and recheck limits before each additional billing interval. Count one minute of simultaneous streams as one minute of practice and separate billable durations per provider. Finalize each reservation once. Keep uncertain costs pending, and replace estimates with matched receipts. Never transfer a spending allowance through an archive.
- In `AskAiPreviewDialog`, render the actual OpenRouter privacy flags and complete selected message text. The current label is fixed even when the settings change. Confirm the exact outgoing content and rate for each request. A text request never starts voice or captions. Include feedback in Stop cloud.
- Change `SessionExporter` to apply the chosen redaction policy to each text format, including captions, metadata, notes, feedback, bookmarks and thread files. Check that the actual output matches the inventory. Keep full archive warnings explicit. Treat literal redaction as text-only. Preserve checksum validation and safe offline reimport.

**Pass** — Test Apply, Cancel, clear key then Cancel, restart with unavailable devices, switching models during transcription, failed keyring, stale pricing, budget cutoff, dropped requests and duplicate receipts. Use synthetic markers for secrets and private notes. Scan every exported file, including extracted ZIP contents. Verify source recordings and the spending ledger remain unchanged by import.

## Phase 7 — Make long sessions practical

- Keep disk writes, model loading, inference, large exports, import checks and keyring processes off the GUI thread. Use bounded queues and incremental 10 ms peaks. When overloaded, reduce redraw rate before sacrificing local capture. Make dropped intervals visible.
- Release per-response PCM once safely archived and finalized. Load an old received reply on demand. Avoid full-take allocation in `SessionExporter::exportTake`, which currently renders full mixes and stems into memory. Stream fixed-size windows with cancellation, progress and safe staging. Do not remove a pre-existing user folder as a staging shortcut.
- Avoid recreating the transcript on every token. Update only changed rows. Keep stable IDs for bookmarks, revisions and linked retries. Avoid logging audio, credentials, reconnect tokens or private content in diagnostics. Capture timestamps and error categories instead.
- Consolidate widget-local styles into shared palette, spacing, type and control rules. Keep native keyboard navigation, accessible names and visible focus. Never let playback shortcuts consume normal text input.

**Pass** — Repeat the 60-second overlap and interrupted-tail fixture and the three-hour simulated resampler test. Add a long capture, playback and export test with repeated voice turns, mic rate changes and provider drops. Record peak memory, queue high-water marks, dropped blocks and drift. Target under 50 ms of relative track drift on known reference impulses. Verify memory remains bounded by configured buffers and indexes. Separate simulated results from wall-clock hardware tests.

## Phase 8 — Final acceptance and delivery

Run both build configurations from phase 0 again. Run the packaged Nix checks with `nix build .#orato --no-link -L` when the environment supports them. Check that new files are included in the packaged source. Do not report a skipped test as a pass.

### Manual acceptance script

1. Start with an empty temporary profile, no models, no keys and $0. Record locally, pause, resume, save, reopen and play. Cancel a new Conversation setup. Check that no extra take or connection exists.
2. Use a mock Soniox connection in Record. Watch draft text change and finalize. Append 10 seconds to a 30-second take, replay the new sentence, add a timestamped note, edit it and reopen. Check the transmitted audio length and exact note target.
3. Use mock Sophon and Soniox together. Switch all three views mid-sentence. Interrupt the assistant. Turn voice off, speak again and verify the next learner caption. Repeat with captions off, then verify the next assistant reply is audible through the test sink.
4. Stop cloud while recording. Confirm uninterrupted local samples, no later network dispatch, and clear on-screen state. Pause all, replay, resume explicitly, end and reopen. Continue in a new linked take and verify the original stayed sealed.
5. Force missing key, invalid endpoint, slow handshake, expired session, output unplug, low disk and budget exhaustion. Each problem should identify the affected service and offer a working action. Check that unrelated healthy services stay usable where safe.
6. Type a local note during input-method composition. Test Ask AI preview, Cancel, failed send, retry and cloud feedback. Verify context and privacy choices. Export all four formats and import a full archive into a clean profile.
7. Check 780 × 520, 900 × 600, 1320 × 880, high DPI, long translated labels, keyboard-only navigation, both themes and sidebar placement. Ensure Pause all stays visible during any live work.
8. With separate authorization, check real input/output devices, headphones, speakers, echo, interruption, suspend, hot-unplug and long wall-clock drift. For a capped live test, verify actual Sophon setup, first reply, interruption and replay, then combine Sophon and Soniox. Use non-sensitive test speech. Stop after the agreed time or cost limit. If untested, label live voice unverified.

### Completion report expected from the implementing agent

- List the phases completed, files changed, test commands and pass/fail counts for ON and OFF. Include R1–R7 results and any remaining limitations. Distinguish mock, hardware and live-provider evidence.
- Update README, installation instructions, troubleshooting and the outdated V2 guide to match the shipped UI. Document the cloud build flag, keys, settings, storage compatibility, prices as estimates, privacy and stop behavior.
- For a usability check, ask five first-time users to record locally, choose Soniox, start a conversation, stop paid services while keeping the recording, and replay an exchange. Target at least four completing each task without help and all five correctly identifying mic and cloud activity. Record any unperformed checks.
- Treat saved-file Soniox as a follow-up if upload safety and cleanup are incomplete. Defer new providers, voice cloning, automatic summaries and a framework rewrite. The release priority is dependable recording, audible conversations, truthful controls and safe replay.
