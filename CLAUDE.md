# CLAUDE.md

This file provides guidance to Claude Code when working with code in this repository.

---

## Project Overview

**AudioStream** by **1032 Studios** — a Windows DAW audio insert plugin that streams the audio signal from a DAW track to a browser over a local network (similar to Waves Stream / Audiomovers Listento). Built with CMake, JUCE, libopus, and ixwebsocket on the Pamplejuce template.

**Current status: Phases 1–5 complete and working. Phase 6 (cloud relay) is next.**

---

## Build System

### CMake Configuration
- Build folder: `D:\Program Files\Plugin Dev\AudioStream\build\`
- JUCE lives at sibling path: `D:\Program Files\Plugin Dev\JUCE\`
- Build formats: **Standalone** and **VST3** only (AAX excluded — requires Avid agreement)

### Build Commands
```bash
# Configure (run once, or after CMakeLists.txt changes)
cmake -B build

# Build Debug (used during development)
cmake --build build --config Debug

# Build Release
cmake --build build --config Release
```

### VS Code Integration
- **`.vscode/tasks.json`** — defines `cmake-build` task using `cmd.exe /d /c` (NOT PowerShell)
- **`.vscode/launch.json`** — Debug Standalone config has `"preLaunchTask": "cmake-build"` so F5 always rebuilds

> **CRITICAL — use cmd.exe for build tasks, not PowerShell**: PowerShell sets `$?=false`
> when any native command writes to stderr, so a successful cmake build falsely reports
> exit code 1. `cmd.exe` uses the real process exit code.

---

## Project Identity (CMakeLists.txt)

| Setting | Value |
|---|---|
| `PROJECT_NAME` | `AudioStream` |
| `PRODUCT_NAME` | `AudioStream` |
| `COMPANY_NAME` | `1032 Studios` |
| `BUNDLE_ID` | `com.1032studios.audiostream` |
| `PLUGIN_MANUFACTURER_CODE` | `TosS` |
| `PLUGIN_CODE` | `AuSt` |
| `FORMATS` | `Standalone VST3` |

---

## Source Files

All source files live in `source/`. CMakeLists.txt uses `GLOB_RECURSE` so new files are picked up automatically.

| File | Role |
|---|---|
| `PluginProcessor.h/.cpp` | JUCE AudioProcessor — ring buffer, state persistence |
| `PluginEditor.h/.cpp` | JUCE AudioProcessorEditor — GUI (toggle button, URL, status) |
| `AudioEncoder.h/.cpp` | Background thread — pulls audio, resamples, Opus-encodes |
| `StreamServer.h/.cpp` | WebSocket broadcast server + HTTP listener page server |

---

## Architecture: Data Flow

```
DAW audio thread
    ↓  processBlock() — lock-free write
AbstractFifo + AudioBuffer<float> ring buffer  (capacity: 192 000 samples ≈ 2s@96kHz)
    ↓  readFromRingBuffer() — lock-free read
AudioEncoder thread  (juce::Thread)
    ↓  LagrangeInterpolator  (host rate → 48 kHz)
    ↓  opus_encode_float()  (960 samples = 20 ms frames)
    ↓  packetQueue (mutex-gated std::queue)
BroadcastThread  (ix::WebSocketServer)
    ↓  sendBinary() to all connected WebSocket clients
Browser  (Web Codecs AudioDecoder → AudioContext → speakers)
```

---

## Key Libraries & Versions

| Library | Version | Notes |
|---|---|---|
| JUCE | latest (sibling folder) | Framework |
| libopus | v1.5.2 (via CPM) | Opus encoder |
| ixwebsocket | v11.4.5 (via CPM) | WebSocket server |

### libopus Settings
- Sample rate: **48 000 Hz** (`kOpusSampleRate`)
- Frame size: **960 samples** (20 ms at 48 kHz) (`kOpusFrameSamples`)
- Bitrate: **192 kbps VBR** (`kOpusBitrate`)
- Application mode: `OPUS_APPLICATION_AUDIO` (music-optimised)
- Complexity: 10 (highest quality)
- Max packet buffer: 4 000 bytes (`kMaxPacketBytes`)
- Max queued packets: 200 (~4 s headroom) (`kMaxQueuedPackets`)

### ixwebsocket Build Options
```cmake
"USE_TLS OFF"
"USE_ZLIB OFF"
"IXWEBSOCKET_INSTALL OFF"
"BUILD_SHARED_LIBS OFF"
```
TLS disabled for Phase 4/5 local streaming; will be enabled in Phase 6 for cloud relay.

---

## Windows-Specific Gotchas

### 1. `ix::initNetSystem()` is mandatory
ixwebsocket requires `WSAStartup` before any socket operations on Windows. JUCE's own
Winsock initialisation does **not** cover ixwebsocket — they manage separate WSA reference
counts. Call `ix::initNetSystem()` in `StreamServer` constructor and `ix::uninitNetSystem()`
in the destructor.

```cpp
#include <ixwebsocket/IXNetSystem.h>
StreamServer::StreamServer(AudioEncoder& encoder) : encoderRef(encoder) {
    ix::initNetSystem();
}
StreamServer::~StreamServer() {
    stopServer();
    ix::uninitNetSystem();
}
```

### 2. `SO_REUSEADDR` on Windows ≠ Linux
On Linux, `SO_REUSEADDR` allows `TIME_WAIT` reuse but still rejects a second bind to an
occupied port. On **Windows**, it allows *any* socket to bind to an already-occupied port
without error. This means `bind()` failure **cannot** be used to detect port conflicts
between multiple plugin instances in the same DAW process.

**Fix**: Process-wide port registry (`std::set<int>` + `juce::CriticalSection`) in
`StreamServer.cpp`. All instances share the same DAW process, so a static set works:

```cpp
namespace {
    juce::CriticalSection portRegistryLock;
    std::set<int> claimedWsPorts;
    int claimWsPort(int preferredPort, int maxAttempts = 10);  // steps by 2
    void releaseWsPort(int port);
}
```

### 3. TCP RST / ERR_CONNECTION_ABORTED
When `HttpThread` closes a socket before reading all bytes from the receive buffer, Windows
sends a TCP RST instead of FIN. Chrome sees `ERR_CONNECTION_ABORTED`. Fix: always drain
the full HTTP request (loop until `\r\n\r\n` found), then drain briefly after writing the
response.

### 4. IP address filtering in `getListenerURL()`
`juce::IPAddress::getAllAddresses()` can return loopback (127.x), APIPA link-local
(169.254.x — no router present), and multicast/reserved (224+). Skip all of these:

```cpp
if (s == "127.0.0.1")        continue; // loopback
if (s.startsWith("169.254")) continue; // APIPA
if (firstOctet >= 224)        continue; // multicast/reserved
```

### 5. JUCE `juce::String(const char*)` and non-ASCII characters
`juce::String(const char*)` asserts that the input is valid ASCII (`CharPointer_ASCII::isValidString`).
Any non-ASCII bytes (e.g. em-dash `—` = 0xE2 0x80 0x94 in UTF-8) cause an assertion crash
in Debug builds. **Always use `juce::String::fromUTF8(ptr)` for strings containing
non-ASCII characters** (e.g. the HTML template). Replace em-dashes with hyphens in
regular string literals and DBG() calls.

### 6. JUCE FontOptions API
JUCE deprecated the old `juce::Font(name, size, style)` constructor. Use `FontOptions`:

```cpp
// Old (C4996 warning):
juce::Font("Arial", 13.0f, juce::Font::bold)

// New (correct):
juce::Font(juce::FontOptions().withName("Arial").withHeight(13.0f).withStyle("Bold"))
juce::Font(juce::FontOptions().withHeight(20.0f).withStyle("Bold"))
juce::Font(juce::FontOptions().withName(juce::Font::getDefaultMonospacedFontName()).withHeight(13.0f))
```

### 7. `juce::jmin` with 3 arguments in MSVC
MSVC cannot deduce the template type for `juce::jmin({a, b, c})` initializer-list syntax.
Use nested calls instead:

```cpp
// FAILS on MSVC:
juce::jmin({a, b, c})

// Works:
juce::jmin(a, juce::jmin(b, c))
```

---

## Multi-Instance Port Assignment

Each plugin instance in the same DAW process gets an independent port pair:

| Instance | WS Port | HTTP Port |
|---|---|---|
| 1 | 8765 | 8766 |
| 2 | 8767 | 8768 |
| 3 | 8769 | 8770 |
| … | … | … |

Ports step by 2. The WS port is claimed from the registry; HTTP port = WS port + 1
(derived from offset: `httpPort + (assignedWs - wsPort)`).

Preferred ports are **persisted via `getStateInformation`/`setStateInformation`** (XML with
`wsPort` and `httpPort` attributes) so each instance reclaims the same URL after DAW reload.

---

## Thread Model

| Thread | Name | Owns | Safety |
|---|---|---|---|
| DAW audio thread | (host-managed) | `processBlock()` | Lock-free writes to ring buffer only |
| Encoder thread | `AudioStream Encoder` | `AudioEncoder::run()` | Reads ring buffer, writes packet queue |
| Broadcast thread | `AudioStream Broadcast` | `BroadcastThread::run()` | Reads packet queue, sends over WS |
| HTTP thread | `AudioStream HTTP` | `HttpThread::run()` | Serves static listener page |
| Message/UI thread | (JUCE-managed) | `PluginEditor`, timers | GUI polling at 2 Hz |

**Audio thread rules**: no allocations, no locks, no blocking. Only `AbstractFifo` lock-free
operations and `AudioBuffer::copyFrom`.

---

## Browser Client (Web Codecs)

The HTTP server serves a self-contained HTML page (embedded in `StreamServer.cpp` as
`kListenerHtmlTemplate`). Uses the browser-native **Web Codecs API** — no CDN, no internet
required.

- **Requires**: Chrome 94+ or Edge 94+ (or Firefox 130+)
- **No WASM download**: `AudioDecoder` is built into the browser engine
- Each WebSocket message = one raw Opus frame (20 ms, `type: 'key'`)
- `EncodedAudioChunk` timestamp increments by 20 000 µs per packet
- 150 ms initial jitter buffer (`nextTime = audioCtx.currentTime + 0.15`)
- Audio meter updates at stride-4 for performance

---

## GUI Layout (PluginEditor)

Window: **400 × 200 px**, background `#1e1e1e`.

| Element | Position | Description |
|---|---|---|
| Title "AudioStream" | y=12, h=24, centred | Bold, white, 20pt |
| Subtitle "1032 Studios" | y=36, h=16, centred | Grey `#888`, 12pt |
| Stream button | cx−100, y=68, 200×36 | Green `#4caf50` (start) / Red `#cc4444` (stop) |
| URL label | row at y=122, w=300 | Monospaced, blue-tinted `#88aaee`, 13pt |
| Copy button | row at y=122, w=54 | `#444`, white text |
| Status label | y=160, full width | Green `#4caf50` (clients) / Grey `#888` (no clients or stopped) |

Timer polling: `startTimerHz(2)` — `updateUI()` called every 500 ms.

---

## Server Lifecycle

The server is **not** started automatically. User clicks the GUI button:

1. `PluginEditor::toggleStreaming()` → calls `server->startServer(preferredWsPort, preferredHttpPort)`
2. `startServer()` claims a port from the registry, starts `BroadcastThread` + `HttpThread`
3. On success, `processorRef.updatePreferredPorts()` records the actual bound ports
4. `getStateInformation()` saves those ports to DAW project state

The **encoder** starts/stops with DAW transport (`prepareToPlay` / `releaseResources`).  
The **server** survives DAW transport stop/start — browsers stay connected.

---

## Phase Completion Status

| Phase | Description | Status |
|---|---|---|
| 1 | CMake/JUCE/Pamplejuce project setup, libopus integration | ✅ Done |
| 2 | AudioEncoder — ring buffer, resampling, Opus encoding | ✅ Done |
| 3 | Browser listener page (Web Codecs, no CDN) | ✅ Done |
| 4 | Local WebSocket relay (BroadcastThread, HttpThread) | ✅ Done |
| 5 | Plugin GUI + multi-instance support + state persistence | ✅ Done |
| 6a | Cloud relay via Cloudflare Tunnel | 🔜 Next |
| 6b | Move relay to VPS for permanent URL | 🔜 Later |

---

## Phase 6 Plan (Cloud Relay)

Architecture:
```
Plugin (ix::WebSocket client)
    → POST Opus frames to localhost:9000/produce?session=<uuid>
Node.js relay server (port 9000)
    ← cloudflared tunnel → https://abc.trycloudflare.com
Browser → wss://abc.trycloudflare.com/listen?session=<uuid>
```

Three pieces to build:
1. **`relay/relay.js`** — ~70-line Node.js server with `/produce`, `/listen`, `/` routes
2. **`CloudRelayClient`** — new C++ class using `ix::WebSocket` as a client pushing Opus packets
3. **GUI additions** — relay URL text field + Connect button in `PluginEditor`

Session IDs (UUID per instance, persisted in state) differentiate multiple simultaneous streams.

---

## Realtime Safety Checklist

For anything in `processBlock`:
- ✅ Only `AbstractFifo::prepareToWrite` / `finishedWrite` (lock-free)
- ✅ Only `AudioBuffer::copyFrom` (no allocation)
- ❌ No `new`, `delete`, `malloc`
- ❌ No `std::mutex`, `juce::CriticalSection`
- ❌ No blocking calls, no DBG()

---

## Build Commands Reference

```bash
# Full Debug build (used with F5 / preLaunchTask)
cmake --build "D:\Program Files\Plugin Dev\AudioStream\build" --config Debug

# CMake configure (if CMakeLists.txt changes)
cmake -B "D:\Program Files\Plugin Dev\AudioStream\build" -S "D:\Program Files\Plugin Dev\AudioStream"
```

## Code Style

`.clang-format`: Allman-style braces, 4-space indentation, no column limit.

Treat all compile warnings as errors — resolve before considering a task complete.

LSP/clangd often reports false-positive diagnostics (undeclared identifiers, file not found)
because it lacks full context of the JUCE module system. Ignore these unless the actual
CMake build fails.
