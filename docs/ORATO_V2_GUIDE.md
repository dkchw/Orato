# Orato V2 User Guide

Orato V2 adds **Conversation Mode** alongside the existing recording studio workflow (Record, Append, Retake, Whisper.cpp local transcription, Pocket TTS, Markdown notes, and legacy sessions). All legacy sessions continue to open without migration.

## 1. Local-Only Use (Default, $0 Spend)

- Opening Orato starts with **microphone off, cloud off, and a `$0.00` monthly budget limit**.
- Switching to **Conversation** on a session without a conversation take shows a quiet setup screen without creating any take, folder, recording, or connection.
- No paid API call, microphone capture, or upload occurs unless you explicitly start a session (or confirm an **Ask AI** preview dialog showing actual ZDR/data-collection flags and full outgoing context) and configure a non-zero budget limit.
- In **Record** mode, **Transcription** lets you choose **Whisper · local after recording**, **Soniox · live cloud** (only new speech uploads on Append; **Stop cloud** keeps local WAV recording active), **OpenRouter · cloud after recording** (uses `/api/v1/audio/transcriptions` with `OPENROUTER_API_KEY`, presets like `openai/whisper-large-v3-turbo` and `qwen/qwen3-asr-1.7b`, editable model slug, `<=45s` WAV chunking, automatic `verbose_json` → `json` fallback on HTTP 400, and `usage.cost` budget reconciliation), or **Off**.
- In **Conversation** mode, the workspace hides Record/Whisper controls and offers three views without dropping drafts, scroll position, active connections, or running costs:
  - **Chat** (default): thread journal, local notes (`$0`), bookmarks, inline caption edit revisions, collapsible search/filters, compact action bar, and IME-safe composer (`Enter` does not submit during preedit composition).
  - **Audio**: synchronized dual-lane waveform (**Me** and **Assistant**) backed by windowed reads so long takes do not load full WAVs into RAM.
  - **Split**: side-by-side Chat and Audio view.
- Click **Tools → Try 60s Offline Demo (sample session)** to load a deterministic synthetic 60-second overlap and interruption scenario in an isolated sample session locally at `$0`.

## 2. Optional Cloud Providers & Runtime Credentials

Orato **never saves plaintext API keys** in `session.json`, conversation manifests, logs, or exports. Configure keys only via environment variables or the desktop keyring (`secret-tool` when installed):

| Provider | Role | Default Endpoint | Env Var | Keyring Lookup (`service=orato`) |
| --- | --- | --- | --- | --- |
| Sophon | Full-duplex Realtime v2 voice (`ORATO_ENABLE_CLOUD=ON`) | `wss://api.adventists.ai/sophon/v1/realtime?model=sophon-realtime-v2` | `SOPHON_API_KEY` | `account=sophon` |
| Soniox | Independent `stt-rt-v6` learner captions (`ORATO_ENABLE_CLOUD=ON`) | `wss://stt-rt.soniox.com/transcribe-websocket` | `SONIOX_API_KEY` | `account=soniox` |
| OpenRouter | HTTPS streaming typed Ask AI + JSON-schema feedback | `https://openrouter.ai/api/v1/chat/completions` | `OPENROUTER_API_KEY` | `account=openrouter` |

Check active key sources (without revealing values) or enter/clear keys directly under **Settings → Cloud & Privacy**. Entered keys are masked and stored only in the desktop keyring (when `secret-tool` is available and checked) or in runtime session memory until exit — never in plaintext session files. Key edits and clears are applied only when you confirm Settings (Cancel leaves the keyring untouched). The default OpenRouter model is `deepseek/deepseek-v4.1-flash-1214`.

- **OpenRouter privacy defaults**: Zero Data Retention (`zdr: true`), `data_collection: "deny"`, and `allow_fallbacks: false` are enabled by default and fail closed if the provider denies them.
- **Soniox reconnect tokens**: held strictly in runtime memory only and redacted/omitted from disk logs and exports.
- **Build flag**: WebSocket adapters (Sophon & Soniox) compile only when `ORATO_ENABLE_CLOUD=ON` (requires `Qt6::WebSockets`). Offline builds (`ORATO_ENABLE_CLOUD=OFF`) keep local Conversation Mode, playback, exports, recovery, and HTTPS OpenRouter support intact.

Example launching with env vars (only if you intentionally opt in to paid providers):

```bash
SOPHON_API_KEY="..." SONIOX_API_KEY="..." OPENROUTER_API_KEY="..." ./build/orato
```

Or storing a key in the desktop keyring when `secret-tool` is available:

```bash
secret-tool store --label "Orato OpenRouter API Key" service orato account openrouter
```

## 3. Budget Ledger & Limits (`$5.00/mo` Example Preset)

Orato stores an app-wide durable spending ledger outside individual take folders:

- Path: `<AppDataLocation>/budget_ledger.json` (typically `~/.local/share/orato/budget_ledger.json`)
- Default monthly cap: **`$0.00`** (blocks all paid live streams and text requests with an explanation)
- Ledger accounting: integer micro-USD, atomic reservations before sending, idempotent reconciliation (no double counting on duplicate receipts), cross-midnight period allocation, and stale-pricing protection in strict mode.

Click the **Budget: $X.XX** button or **Resources & Limits…** to inspect spending, CPU/RAM/disk metrics, export CSV/JSON usage snapshots, or apply the **illustrative `$5.00/mo` example preset**:

- Monthly limit: `$5.00` (with `$0.65` unallocated reserve)
- Daily limit: `$0.50` · Per-take limit: `$0.30` · Per-request limit: `$0.10`
- Daily live minutes limit: `25 min` · Monthly text ceiling: `$0.75`
- Per-service daily caps: Sophon `$0.30`, Soniox `$0.15`, OpenRouter `$0.15`
- Warning thresholds and strict pricing mode enabled by default

> **Note:** An imported session archive never modifies your app-wide spending ledger or grants extra credit.

## 4. Storage Layout & Crash Recovery

Under `<AppDataLocation>/sessions/<sessionId>/` (typically `~/.local/share/orato/sessions/<sessionId>/`):

- `session.json` — legacy-compatible metadata; V2 fields (`isConversation`, `takeUuid`, `parentTakeId`, `conversationRef`, `threadId`, `threadJournalPath`) are omitted when unset.
- `thread/messages.jsonl` — append-only conversation thread journal (local notes, typed Ask AI messages, linked events).
- `conversations/<takeUuid>/`
  - `manifest.json` — atomic take manifest (status, duration, tracks, provider epochs, recovery flag)
  - `audio/mic/chunk_NNNNN.wav` — lossless rotated PCM16/F32LE learner mic chunks (60s rotation)
  - `audio/assistant/received/...` — all received assistant reply audio, including cancelled or late tails
  - Rendered playback intervals — committed only from confirmed sink frames
  - Peak cache (10 ms resolution) and secret-sanitized provider logs
- Directories are created with `0700` permissions and atomic files with `0600` (`fsync` + rename).

If Orato exits uncleanly, `TrackWriter::recoverTakeDirectory()` repairs truncated WAV headers/trailing partial bytes, tolerates a truncated trailing JSONL line, and marks the take manifest `status: "recovered"` (`recovered: true`). A disk-floor guard stops writing safely before exhausting free space.

## 5. Verifying Every Persistent Stop & Resume Control

The control bar stays visible identically across **Chat**, **Audio**, and **Split** views and uses a wrapping layout so buttons do not compress in narrow windows:

1. **Stop reply** — immediately silences the active assistant reply and keeps a single partial text bubble (`state: interrupted`); live streams remain connected/billable if active.
2. **Mute mic** — stops real mic capture/upload; displays `Muted · still billable` if a live voice session stays open.
3. **Voice off** — disconnects Sophon only and cancels its renewals, leaving Soniox captions independent.
4. **Captions off** — disconnects Soniox only. (**Hide captions** is a separate display-only toggle with zero billing effect.)
5. **Stop cloud** — closes all remote streams and queued retries while keeping an active local recording running (`Recording locally`).
6. **Pause all** — immediately stops mic, recording, output, uploads, requests, and queued retries, advancing the run-generation fence so late packets are archived but never played.
7. **End & save** — stops all activity, finalizes chunk headers, and seals the take (`SEALED`).
8. **Resume…** — lets you opt into individual services, inspect prices/limits/timer before starting, and start a fresh run generation.
9. **Continue in new take** — creates a linked take in the same thread while leaving the sealed take untouched.

## 6. Exporting & Safe Offline Reimport

Click **Export…** in Conversation Mode to preview inventory and export:

- **Listen**: aligned `conversation.wav` mix only.
- **Study**: Listen + aligned `me.wav`, `assistant-played.wav`, speaker WebVTTs, `chat.md`, `feedback.json`, `bookmarks.json`, manifest, and optional `note.md` (excluded by default via `includeSessionMarkdown`).
- **FullArchive**: Study + all recorded tracks (including received replies), response history, timing events, secret-sanitized provider logs, usage snapshot, SHA-256 checksums, and README.
- **ThreadOnly**: Markdown + JSONL export for typed conversations.

Exports run off the GUI thread with a cancelable progress dialog, stream WAV mixes in fixed 2s windows, and support both directory output and a pure-C++ **ZIP64** writer (staged in a temp directory, uncompressed `STORE` mode for fast, lossless audio archives >4 GB). Private local notes and session Markdown are excluded by default when sharing, and literal redaction applies across all exported text formats (leaving spoken audio audible).

Click **Import…** to reimport a directory or ZIP64 archive offline:

- Rejects traversal (`..`), absolute paths, backslashes, Windows drive prefixes, and escaping symlinks.
- Verifies SHA-256 checksums.
- Assigns new local session and take IDs and never modifies `budget_ledger.json`.

## 7. Build, Launch & Test Commands

### Offline / Cloud-OFF Build (System Qt6 without `Qt6WebSockets`)

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release -DORATO_ENABLE_CLOUD=OFF -DORATO_BUILD_TESTS=ON
cmake --build build -j"$(nproc)"
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -V
./build/orato
```

### Nix Flake Cloud-ON Build + Automated Checks (`Qt6WebSockets` enabled)

```bash
nix build .#orato --no-link -L
```

To build interactively inside the Nix dev shell (includes `qt6.qtwebsockets`, `zlib`, `libsecret`, `cmake`, `ninja`):

```bash
nix develop
cmake -B build-cloud -S . -DCMAKE_BUILD_TYPE=Release -DORATO_ENABLE_CLOUD=ON -DORATO_BUILD_TESTS=ON
cmake --build build-cloud -j"$(nproc)"
QT_QPA_PLATFORM=offscreen ctest --test-dir build-cloud --output-on-failure -V
./build-cloud/orato
```

## 8. Verified Tests vs. Unverified Live Integrations

- **Automated & simulated checks (verified)**: deterministic 60s overlap/interruption fixture & `replay_fixture.py` alignment check, offline `$0` defaults, view switching & IME preedit handling, run-generation stop/race fencing across all controls, micro-USD budget math/cutoff/idempotency/cross-midnight accounting, simulated 3-hour resampler/queue endurance (`48 kHz → 44.1 kHz → 48 kHz`), crash recovery & disk-full guard, ZIP64 secret stripping/traversal rejection/offline reimport, legacy v1 session compatibility, feedback quote/revision/confidence validation, resource-monitor load shedding, and local protocol parsing (plus local loopback `QWebSocketServer` test for Sophon when `ORATO_ENABLE_CLOUD=ON`).
- **NOT verified (no spend / no live hardware test performed under `$0` development budget)**: live paid API calls to Sophon, Soniox, or OpenRouter; live microphone/speaker hardware acoustics and AEC; real-time 3-hour wall-clock hardware endurance; desktop keyring integration via `secret-tool` (not installed on the dev host).
