# CLAUDE.md

This file is the single source of truth for Claude Code when working in this repository.
Update it at the end of every phase before running `/compact`.

---

## Project Overview

**AudioStream** by **1032 Studios** — a Windows DAW audio insert plugin that streams live audio from any DAW track to a browser tab over LAN or the internet (similar to Waves Stream / Audiomovers Listento). Built with CMake, JUCE, libopus, and ixwebsocket on the Pamplejuce template.

**Phases 1–7 are complete and working.**

---

## Build System

| Setting | Value |
|---|---|
| Build folder | `D:\Program Files\Plugin Dev\AudioStream\build\` |
| JUCE location | `D:\Program Files\Plugin Dev\JUCE\` (sibling folder) |
| Formats built | Standalone + VST3 only |
| Build command | `cmake --build "D:\Program Files\Plugin Dev\AudioStream\build" --config Debug` |

### VS Code integration
- **`.vscode/tasks.json`** — `cmake-build` task uses `cmd.exe /d /c` (NOT PowerShell — see gotcha §6)
- **`.vscode/launch.json`** — Debug Standalone config has `"preLaunchTask": "cmake-build"` so F5 rebuilds first

---

## Project Identity (CMakeLists.txt)

| Key | Value |
|---|---|
| `PROJECT_NAME` / `PRODUCT_NAME` | `AudioStream` |
| `COMPANY_NAME` | `1032 Studios` |
| `BUNDLE_ID` | `com.1032studios.audiostream` |
| `PLUGIN_MANUFACTURER_CODE` | `TosS` |
| `PLUGIN_CODE` | `AuSt` |
| `FORMATS` | `Standalone VST3` |

### CPM dependencies
| Library | Version | CMake options |
|---|---|---|
| libopus | v1.5.2 | `OPUS_BUILD_SHARED_LIBRARY OFF`, testing/programs/install OFF |
| ixwebsocket | v11.4.5 | `USE_TLS OFF`, `USE_ZLIB OFF`, `IXWEBSOCKET_INSTALL OFF`, `BUILD_SHARED_LIBS OFF` |

> **TLS is OFF** — the plugin's ixwebsocket client can only make `ws://` connections, not `wss://`. Cloudflare/VPS TLS is handled server-side. Phase 6c (VPS) will need TLS enabled if the plugin ever connects remotely.

---

## Source Files

All files in `source/` are glob-picked by CMakeLists.txt (`GLOB_RECURSE`) — new files are included automatically.

| File | Role |
|---|---|
| `PluginProcessor.h/.cpp` | JUCE AudioProcessor — ring buffer, state persistence |
| `PluginEditor.h/.cpp` | JUCE AudioProcessorEditor — full GUI |
| `AudioEncoder.h/.cpp` | Background thread — pulls audio, resamples, Opus-encodes |
| `StreamServer.h/.cpp` | Local WebSocket broadcast + HTTP listener page server |
| `CloudRelayClient.h/.cpp` | Background thread — WS client pushing Opus to relay server |

---

## Architecture: Full Data Flow

```
DAW audio thread
    ↓  processBlock() — AbstractFifo lock-free write
AudioBuffer<float> ring buffer  (192 000 samples capacity)
    ↓  readFromRingBuffer() — AbstractFifo lock-free read
AudioEncoder thread  ("AudioStream Encoder")
    ↓  LagrangeInterpolator  (host rate → 48 kHz)
    ↓  opus_encode_float()  (960 samples = 20 ms frames, 192 kbps VBR)
    ├─→ packetQueue  (mutex-gated)  →  BroadcastThread  →  local WS clients  →  browser
    └─→ relayPacketQueue  (mutex-gated)  →  CloudRelayClient  →  relay.js  →  remote browsers

Local path:   plugin HTTP server (port 8766) serves listener HTML → browser WS → port 8765
Cloud path:   relay.js (port 9000) ← cloudflared tunnel ← browser wss://xxx.trycloudflare.com
```

Both paths are **fully independent** and can run simultaneously.

---

## Thread Model

| Thread | Name | Owns |
|---|---|---|
| DAW audio thread | host-managed | `processBlock()` — lock-free ring buffer writes only |
| Encoder thread | `AudioStream Encoder` | `AudioEncoder::run()` — reads ring buffer, encodes, fills both queues |
| Broadcast thread | `AudioStream Broadcast` | `BroadcastThread::run()` — pops `packetQueue`, sends to local WS clients |
| HTTP thread | `AudioStream HTTP` | `HttpThread::run()` — serves static listener HTML page |
| Relay client thread | `AudioStream Relay Client` | `CloudRelayClient::run()` — pops `relayPacketQueue`, sends to relay server |
| Message/UI thread | JUCE-managed | `PluginEditor` — 2 Hz timer polling via `startTimerHz(2)` |

**Audio thread rules**: no allocations, no locks, no blocking. Only `AbstractFifo` ops and `AudioBuffer::copyFrom`.

---

## Key Constants (AudioEncoder)

| Constant | Value | Meaning |
|---|---|---|
| `kOpusSampleRate` | 48 000 Hz | Fixed Opus output rate |
| `kOpusFrameSamples` | 960 | 20 ms at 48 kHz |
| `kOpusBitrate` | 192 000 bps | 192 kbps VBR stereo |
| `kMaxPacketBytes` | 4 000 | Opus packet buffer |
| `kMaxQueuedPackets` | 200 | ~4 s headroom per queue |
| `ringBufferCapacity` | 192 000 | ~2 s @ 96 kHz, ~4 s @ 48 kHz |

Encoder mode: `OPUS_APPLICATION_AUDIO` (music-optimised), complexity 10.

---

## Dual Packet Queue Design

`AudioEncoder::encodeFrame()` pushes every encoded packet to **two independent queues**:
- `packetQueue` → consumed by `BroadcastThread` (local streaming)
- `relayPacketQueue` → consumed by `CloudRelayClient` (cloud relay)

If one consumer is inactive its queue fills to `kMaxQueuedPackets` then drops — bounded memory, no blocking. Both queues are drained in `stopEncoding()`.

---

## Multi-Instance Port Registry

`SO_REUSEADDR` on Windows allows multiple sockets to bind the same port without error — `bind()` failure cannot detect conflicts between plugin instances. A **process-wide static registry** in `StreamServer.cpp` solves this:

```cpp
namespace {
    juce::CriticalSection portRegistryLock;
    std::set<int> claimedWsPorts;
    int claimWsPort(int preferred, int maxAttempts = 10);  // steps by 2
    void releaseWsPort(int port);
}
```

Port assignment per instance:

| Instance | WS Port | HTTP Port |
|---|---|---|
| 1 | 8765 | 8766 |
| 2 | 8767 | 8768 |
| 3 | 8769 | 8770 |

---

## State Persistence (XML)

`getStateInformation` / `setStateInformation` saves this XML:

```xml
<AudioStreamState
    wsPort="8765"
    httpPort="8766"
    sessionId="3f8a2b4e1c7d"
    listenerToken="a1b2c3d4e5f6g7h8"
    relayUrl="ws://localhost:9000"
    publicUrl="https://xxx.trycloudflare.com"
    streamName="My Stream"
    streamPasscode=""
/>
```

- `sessionId` — 12-char lowercase hex, generated once per instance via `generateHexString(12)`
- `listenerToken` — 16-char lowercase hex, generated once per instance via `generateHexString(16)`
- Both are generated in the constructor; `setStateInformation` overwrites them on project reload

---

## Cloud Relay

### relay.js (Node.js, `relay/` folder)
Single dependency: `ws ^8.18.0`. Start with `npm install` then `node relay.js` (or double-click `start-relay.bat`).

| Route | Role |
|---|---|
| `WS /produce?session=<id>&token=<tok>[&passcode=<pc>]` | Plugin connects here; sets session token and passcode |
| `WS /listen?session=<id>&token=<tok>[&passcode=<pc>]` | Browser connects here; token + passcode validated |
| `GET /?session=<id>&token=<tok>` | Serves listener HTML with correct WSS URL + `REQUIRES_PASSCODE` injected |

**Token flow**: first producer sets `session.token`. All subsequent `/listen` must match — rejected 4001 otherwise.

**Passcode flow**: first producer sets `session.passcode` (empty = no passcode). `/listen` connections with wrong passcode are rejected with close code **4003**. Browser detects 4003, shows "Incorrect passcode" message and re-enables the passcode input.

**Session registry fields**: `{ producer, listeners: Set, token, passcode, meta }` — `meta` stores the last metadata JSON string (forwarded to new listeners on connect).

### CloudRelayClient
- `connect(relayBaseUrl, sessionId, token, streamName, passcode, hostSampleRate, numChannels)` — starts thread
- `passcode` (if non-empty) appended to produce URL: `/produce?session=...&token=...&passcode=...`
- After first successful `Open`: sends metadata JSON text frame to relay (relay stores + forwards to listeners)
- Metadata JSON: `{"type":"meta","name":"...","sampleRate":44100,"channels":2}`
- Enables `ix::WebSocket` auto-reconnect (1 s min, 5 s max back-off) on first Open
- On mid-session drop: `reconnecting = true`, thread keeps running, ixwebsocket retries
- Send loop pauses when not connected, resumes automatically on reconnect
- `disconnect()` — disables auto-reconnect, stops WS, stops thread (up to 3 s wait)

### Three relay states (for UI)
| `isConnecting()` | `isConnected()` | `isReconnecting()` | UI meaning |
|---|---|---|---|
| true | false | false | Initial attempt — button disabled |
| false | true | false | Live — button shows Disconnect |
| false | false | true | Mid-session drop — button shows Disconnect, amber status |
| false | false | false | Idle / stopped |

### Share URL construction (`PluginEditor::buildShareUrl`)
```
query = "/?session=" + sessionId + "&token=" + listenerToken
if publicUrl set:  shareUrl = publicUrl + query
else:              shareUrl = server->getRelayListenerUrl()  (includes token via CloudRelayClient)
```

### Workflow to stream over internet
1. `start-relay.bat` — starts relay on port 9000
2. `start-cloudflared.bat` — exposes port 9000 via `https://xxx.trycloudflare.com`
3. Plugin: relay field = `ws://localhost:9000`, public URL field = `https://xxx.trycloudflare.com`
4. Click **Connect** → relay goes green
5. Share URL (shown in plugin) = `https://xxx.trycloudflare.com/?session=<id>&token=<tok>`
6. Remote browser opens URL → clicks Start Streaming → hears audio

---

## GUI Layout (PluginEditor, 400 × 360 px)

Background: `#1e1e1e`. Divider line at y=192.

**Local streaming section:**

| Element | y | Size | Notes |
|---|---|---|---|
| Title "AudioStream" | 12 | full width, h=24 | Bold white 20pt, centred |
| "1032 Studios" | 36 | full width, h=16 | Grey `#888`, 12pt, centred |
| Stream name field | 62 | w=270, h=24 | Editable mono; default "My Stream"; **locked while streaming** |
| Passcode field | 62 | w=84, h=24 | Optional 4-6 char alphanumeric; locked while streaming |
| Stream button | 94 | 200×34, centred | Green `#4caf50` / Red `#cc4444` |
| Local URL label | 138 | w=300 | Mono, blue-tinted `#88aaee`, 13pt |
| Local URL copy btn | 138 | w=54 | `#444` |
| Local status label | 164 | full width, h=18 | Green (clients live) / grey |

**Cloud relay section:**

| Element | y | Size | Notes |
|---|---|---|---|
| "CLOUD RELAY" heading | 198 | h=14 | Bold grey `#666`, 11pt |
| Relay URL field | 220 | w=288 | Editable mono, `ws://localhost:9000` |
| Connect button | 220 | w=66 | Green/grey/red per state |
| Public URL field | 252 | w=360 | Optional cloudflared URL, placeholder text |
| Share URL label | 282 | w=300 | Blue-tinted, built from public URL + session + token |
| Share URL copy btn | 282 | w=54 | `#444` |
| Relay status label | 312 | full width, h=18 | Green/amber/grey per state |

Timer: `startTimerHz(2)` → `updateUI()` + `updateRelayUI()` every 500 ms.

---

## Server Lifecycle

- **Encoder** starts/stops with DAW transport (`prepareToPlay` / `releaseResources`)
- **Local server** (WS + HTTP) started/stopped by "Start Streaming" button only — survives DAW transport stop/start
- **Cloud relay client** started/stopped by "Connect" / "Disconnect" button — independent of local server
- Both streaming modes can run simultaneously

---

## Windows-Specific Gotchas

### 1. `ix::initNetSystem()` is mandatory
ixwebsocket needs `WSAStartup` before any socket ops. JUCE's own Winsock init does NOT cover ixwebsocket. Called in `StreamServer` constructor; `ix::uninitNetSystem()` in destructor.

### 2. `SO_REUSEADDR` on Windows ≠ Linux
On Windows, multiple sockets can bind the same port without error. Use the process-wide port registry — do NOT rely on `bind()` failure to detect conflicts.

### 3. TCP RST / ERR_CONNECTION_ABORTED
If any bytes remain unread in the receive buffer when the socket closes, Windows issues a TCP RST instead of graceful FIN. `HttpThread::serveRequest()` loops to read the full HTTP request before responding, then drains briefly after writing.

### 4. IP address filtering in `getListenerURL()`
`juce::IPAddress::getAllAddresses()` can return loopback (127.x), APIPA (169.254.x — no router), and multicast/reserved (≥224). All are skipped; falls back to `"localhost"`.

### 5. `juce::String(const char*)` and non-ASCII
Asserts `CharPointer_ASCII::isValidString` in Debug builds — crashes on any byte > 127 (e.g. em-dash). Use `juce::String::fromUTF8(ptr)` for the HTML template. Replace em-dashes with `-` in all `DBG()` strings.

### 6. PowerShell falsely reports cmake exit code 1
PowerShell sets `$?=false` when any native command writes to stderr, so a successful cmake build reports failure. Use `cmd.exe /d /c` in `tasks.json` instead.

### 7. JUCE FontOptions API
Old `Font(name, size, style)` constructor is deprecated (C4996). Use:
```cpp
juce::Font(juce::FontOptions().withHeight(20.0f).withStyle("Bold"))
juce::Font(juce::FontOptions().withName(juce::Font::getDefaultMonospacedFontName()).withHeight(13.0f))
```

### 8. `juce::jmin` with 3 arguments in MSVC
`juce::jmin({a, b, c})` initializer-list form fails to compile. Use nested calls:
```cpp
juce::jmin(a, juce::jmin(b, c))
```

### 9. ixwebsocket `wss://` requires `USE_TLS ON`
Currently OFF. Plugin can only connect to `ws://` URLs. Cloudflare/VPS handle TLS on their side. For Phase 6c (plugin connecting directly to a remote VPS), TLS must be enabled and OpenSSL/mbedTLS linked.

---

## relay.js Node.js Notes

- Node v24.15.0 installed at `C:\Program Files\nodejs\`
- `url.parse()` is deprecated — use `new URL(req.url, 'http://x')` and `.searchParams.get()`
- `cloudflared-windows-amd64.exe` lives in `relay/`
- Batch files: `relay/start-relay.bat`, `relay/start-cloudflared.bat`
- Run relay before cloudflared; run both before clicking Connect in plugin

---

## Phase Completion

| Phase | Description | Status |
|---|---|---|
| 1 | CMake/JUCE/Pamplejuce setup, libopus | ✅ Done |
| 2 | AudioEncoder — ring buffer, resampling, Opus encoding | ✅ Done |
| 3 | Browser listener page (Web Codecs, no CDN) | ✅ Done |
| 4 | Local WebSocket + HTTP server | ✅ Done |
| 5 | Plugin GUI + multi-instance port registry + state persistence | ✅ Done |
| 6a | Cloud relay (relay.js + CloudRelayClient + GUI) | ✅ Done |
| 6b | Auto-reconnect + token-based listener protection | ✅ Done |
| 7 | Stream name, passcode, latency picker, volume fader, stream info | ✅ Done |
| 6c | VPS for permanent relay URL | 🔜 Next |

---

## Next Steps (Phase 6c and beyond)

**Phase 6c — VPS permanent relay**
Deploy `relay/relay.js` to a cheap always-on server (Fly.io free tier, Railway ~$5/mo, DigitalOcean $4/mo). Plugin default relay URL becomes the VPS address. Needs `USE_TLS ON` in CMakeLists.txt if the plugin connects directly to `wss://` (requires OpenSSL or mbedTLS).

## Phase 7 — Listener UX features (done)

### Browser listener page (both local HTTP and relay)
Identical HTML/JS served on both paths. Key variables injected at serve time:
- `WS_PORT` (local) or `WS_URL_BASE` (relay) — WebSocket endpoint
- `REQUIRES_PASSCODE` — `true`/`false`; shows passcode input section when true

**Latency picker** (shown before connecting, always visible):
- "Conservative (150 ms)" — default, matches previous behaviour
- "Low Latency (60 ms)" — smaller jitter buffer, tighter scheduling
- Controls `jitterMs` variable; used in `ws.onopen` (`nextTime = currentTime + jitterMs/1000`) and resync (`now + jitterMs/2000`)

**Volume fader** (hidden until WS opens, then shown):
- Range slider 0–100; default 86 ≈ 0 dB
- `sliderToGain(v)`: `v=0` → gain 0 (mute/-inf dB); `v=1..100` → dB = −60+(v/100)×70 (v=86→0 dB, v=100→+10 dB)
- `gainNode = audioCtx.createGain()` inserted between decoder output and `audioCtx.destination`

**Stream name** (h1, updates via metadata WebSocket text frame):
- Default: "AudioStream"; updated to `meta.name` when relay/server sends metadata

**Stream info** (p.stream-info, e.g. "44 100 Hz • Stereo"):
- Updated from `meta.sampleRate` + `meta.channels`

**Passcode** (shown when `REQUIRES_PASSCODE=true`):
- Monospaced input, maxlength=6, Enter key triggers connect
- Passcode appended to WS URL: `/?passcode=<input>` (local) or `&passcode=<input>` (relay)
- Server closes with code **4003** on mismatch; browser shows "Incorrect passcode - try again"

### Plugin (sender) changes

**Stream name field** — `streamNameField` (TextEditor, 270 px, row y=62):
- Default text "My Stream"; `setInputRestrictions` not applied (any text allowed)
- Disabled (`setEnabled(false)`) once streaming starts

**Passcode field** — `streamPasscodeField` (TextEditor, 84 px, row y=62):
- `setInputRestrictions(6, "[A-Za-z0-9]")` — max 6 alphanumeric chars
- Disabled once streaming starts

Both fields are saved to PluginProcessor state and persisted in project XML.

### BroadcastThread (local path)
- `start(port, passcode, metaJson)` — accepts expected passcode and metadata JSON string
- On `Open` callback: validates passcode from `msg->openInfo.uri` (query param `passcode=`); closes 4003 if wrong; marks accepted via `acceptedIds` set (UUID from `state->getId()`); sends `metaJson` as text frame
- On `Close` callback: only decrements `numClients` for accepted IDs (avoids counting rejected clients)
- Thread-safety: `std::mutex acceptedMutex` guards `std::set<std::string> acceptedIds`

### relay.js changes
- Session: `{ producer, listeners, token, passcode, meta }` — `meta` stores last producer text message
- Producer `/produce`: extracts `passcode` param, stores in `session.passcode` on first connect
- Producer message: text frames stored in `session.meta` + forwarded to all listeners immediately
- Listener `/listen`: validates passcode, closes 4003 if wrong; sends `session.meta` immediately on connect
- HTTP GET `/`: injects `%%REQUIRES_PASSCODE%%` based on `session.passcode !== ''`

**Other candidates**
- `OPUS_APPLICATION_RESTRICTED_LOWDELAY` mode option for monitoring use cases
- Windows installer / packaging (NSIS or Pamplejuce packaging pipeline)
- AAX format (requires Avid developer agreement)

---

## Code Style

`.clang-format`: Allman braces, 4-space indent, no column limit.
Treat all compile warnings as errors. Resolve before considering a task done.
LSP/clangd false positives (undeclared identifiers etc.) are normal — ignore unless the actual CMake build fails.
