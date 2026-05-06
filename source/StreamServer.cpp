#include "StreamServer.h"
#include "AudioEncoder.h"
#include "CloudRelayClient.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <juce_core/juce_core.h>

#include <mutex>
#include <set>

//==============================================================================
// Process-wide port registry.
//
// ixwebsocket sets SO_REUSEADDR on Windows, which (unlike Linux) lets a second
// socket bind to an already-occupied port without error.  Trying to detect
// conflicts via bind() therefore doesn't work on Windows.  Instead we keep a
// process-wide set of claimed WS ports - all plugin instances share the same
// DAW process, so a static set is sufficient.
//==============================================================================
namespace
{
    juce::CriticalSection portRegistryLock;
    std::set<int>         claimedWsPorts;

    // Atomically claim the first free WS port >= preferredPort (stepping by 2).
    // Returns -1 if no port is available within maxAttempts.
    int claimWsPort (int preferredPort, int maxAttempts = 10)
    {
        juce::ScopedLock sl (portRegistryLock);
        for (int i = 0; i < maxAttempts; ++i)
        {
            const int candidate = preferredPort + i * 2;
            if (claimedWsPorts.count (candidate) == 0)
            {
                claimedWsPorts.insert (candidate);
                return candidate;
            }
        }
        return -1;
    }

    void releaseWsPort (int port)
    {
        juce::ScopedLock sl (portRegistryLock);
        claimedWsPorts.erase (port);
    }

    // Minimal URL query-param extractor (no URL-decoding needed for alphanumeric passcodes).
    std::string parseQueryParam (const std::string& uri, const std::string& key)
    {
        const std::string needle = key + "=";
        const auto pos = uri.find (needle);
        if (pos == std::string::npos) return {};
        const auto start = pos + needle.size();
        const auto end   = uri.find ('&', start);
        return uri.substr (start, end == std::string::npos ? std::string::npos : end - start);
    }
} // namespace

//==============================================================================
// Listener page - served over HTTP.
//
// Placeholders replaced at runtime:
//   %%WS_PORT%%          - WebSocket port number (integer)
//   %%REQUIRES_PASSCODE%% - "true" or "false"
//==============================================================================
static const char* kListenerHtmlTemplate = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>AudioStream - 1032 Studios</title>
<style>
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif;
    background: #111; color: #eee;
    display: flex; flex-direction: column;
    align-items: center; justify-content: center;
    min-height: 100vh; gap: 16px; padding: 24px;
  }
  h1 { font-size: 1.6em; font-weight: 600; letter-spacing: 0.02em; }
  .badge { font-size: 0.75em; color: #888; margin-top: -8px; }
  .stream-info { font-size: 0.8em; color: #666; min-height: 1em; }
  #status { font-size: 0.95em; color: #888; transition: color 0.3s; }
  #status.live  { color: #4caf50; }
  #status.error { color: #f44336; }
  #meter { width: 280px; height: 6px; background: #333; border-radius: 3px; overflow: hidden; display: none; }
  #meter-bar { height: 100%; width: 0%; background: #4caf50; transition: width 0.08s linear; }
  .controls { display: flex; flex-direction: column; gap: 12px; width: 280px; }
  .ctrl-row { display: flex; align-items: center; gap: 10px; font-size: 0.85em; color: #999; }
  .ctrl-row label { min-width: 68px; }
  .ctrl-row select, .ctrl-row input[type="range"] { flex: 1; }
  select { background: #222; color: #eee; border: 1px solid #444; border-radius: 4px; padding: 4px 6px; font-size: 0.9em; }
  input[type="range"] { accent-color: #4caf50; cursor: pointer; }
  .ctrl-row .val { min-width: 56px; text-align: right; color: #ccc; }
  #passcode-section { display: none; flex-direction: column; align-items: center; gap: 8px; }
  #passcode-section.visible { display: flex; }
  #passcode-input {
    font-family: monospace; font-size: 1.4em; letter-spacing: 0.3em;
    background: #222; color: #eee; border: 1px solid #555;
    border-radius: 6px; padding: 8px 16px; width: 160px;
    text-align: center; outline: none;
  }
  #passcode-input:focus { border-color: #88aaee; }
  #passcode-error { font-size: 0.8em; color: #f44336; min-height: 1em; }
  button {
    padding: 12px 32px; font-size: 1em; border-radius: 8px;
    background: #4caf50; color: #fff; border: none;
    cursor: pointer; transition: background 0.2s;
  }
  button:hover:not(:disabled) { background: #43a047; }
  button:disabled { background: #333; color: #666; cursor: default; }
</style>
</head>
<body>
  <h1 id="stream-name">AudioStream</h1>
  <p class="badge">1032 Studios</p>
  <p id="stream-info" class="stream-info"></p>

  <div id="passcode-section">
    <input id="passcode-input" type="text" maxlength="6" placeholder="Passcode"
           autocomplete="off" spellcheck="false">
    <p id="passcode-error"></p>
  </div>

  <div class="controls">
    <div class="ctrl-row">
      <label>Latency</label>
      <select id="latency-sel">
        <option value="150" selected>Conservative (150 ms)</option>
        <option value="60">Low Latency (60 ms)</option>
      </select>
    </div>
    <div class="ctrl-row" id="vol-row" style="display:none">
      <label>Volume</label>
      <input id="volume" type="range" min="0" max="100" value="86">
      <span class="val" id="vol-db">0.0 dB</span>
    </div>
  </div>

  <div id="meter"><div id="meter-bar"></div></div>
  <p id="status">Click Start to begin listening</p>
  <button id="btn" onclick="startStreaming()">&#9654; Start Streaming</button>

<script>
  const WS_PORT          = %%WS_PORT%%;
  const REQUIRES_PASSCODE = %%REQUIRES_PASSCODE%%;

  if (REQUIRES_PASSCODE) {
    document.getElementById('passcode-section').classList.add('visible');
    document.getElementById('passcode-input').addEventListener('keydown', function(e) {
      if (e.key === 'Enter') startStreaming();
    });
  }

  // ── Volume fader ───────────────────────────────────────────────────────────
  var volSlider = document.getElementById('volume');
  var volDb     = document.getElementById('vol-db');
  var gainNode  = null;

  function sliderToGain(v) {
    if (v === 0) return 0;
    var dB = -60 + (v / 100) * 70;  // v=86 -> 0 dB, v=100 -> +10 dB
    return Math.pow(10, dB / 20);
  }
  function gainToDbStr(v) {
    if (v === 0) return '-inf';
    var dB = -60 + (v / 100) * 70;
    return (dB >= 0 ? '+' : '') + dB.toFixed(1) + ' dB';
  }
  volSlider.addEventListener('input', function() {
    var g = sliderToGain(parseInt(volSlider.value));
    if (gainNode) gainNode.gain.value = g;
    volDb.textContent = gainToDbStr(parseInt(volSlider.value));
  });

  // ── Latency selector ───────────────────────────────────────────────────────
  var jitterMs = 150;
  document.getElementById('latency-sel').addEventListener('change', function(e) {
    jitterMs = parseInt(e.target.value);
  });

  var audioCtx, decoder, ws, nextTime = 0, pktTimestamp = 0;

  async function startStreaming() {
    document.getElementById('passcode-error').textContent = '';
    document.getElementById('btn').disabled = true;
    setStatus('Initialising...');

    if (typeof AudioDecoder === 'undefined') {
      setStatus('Web Codecs not supported - use Chrome 94+ or Edge 94+', 'error');
      document.getElementById('btn').disabled = false;
      return;
    }

    var cfg = { codec: 'opus', sampleRate: 48000, numberOfChannels: 2 };
    var check = await AudioDecoder.isConfigSupported(cfg);
    if (!check.supported) {
      setStatus('Opus not supported in this browser', 'error');
      document.getElementById('btn').disabled = false;
      return;
    }

    try {
      audioCtx = new AudioContext({ sampleRate: 48000 });
      await audioCtx.resume();
    } catch(e) {
      setStatus('AudioContext failed: ' + e.message, 'error');
      document.getElementById('btn').disabled = false;
      return;
    }

    gainNode = audioCtx.createGain();
    gainNode.gain.value = sliderToGain(parseInt(volSlider.value));
    gainNode.connect(audioCtx.destination);

    decoder = new AudioDecoder({
      output: schedulePlayback,
      error: function(e) { console.warn('AudioDecoder error:', e); }
    });
    decoder.configure(cfg);

    // Build WebSocket URL (passcode appended if required)
    var pc  = REQUIRES_PASSCODE
              ? '?passcode=' + encodeURIComponent(document.getElementById('passcode-input').value)
              : '';
    var wsUrl = 'ws://' + window.location.hostname + ':' + WS_PORT + '/' + pc;

    setStatus('Connecting to ' + wsUrl + '...');
    ws = new WebSocket(wsUrl);
    ws.binaryType = 'arraybuffer';

    ws.onopen = function() {
      setStatus('&#11044; Live', 'live');
      document.getElementById('meter').style.display = 'block';
      document.getElementById('vol-row').style.display  = 'flex';
      nextTime     = audioCtx.currentTime + jitterMs / 1000;
      pktTimestamp = 0;
    };

    ws.onclose = function(e) {
      document.getElementById('meter').style.display   = 'none';
      document.getElementById('vol-row').style.display = 'none';
      document.getElementById('btn').disabled = false;
      if (decoder && decoder.state !== 'closed') decoder.close();
      if (e.code === 4003) {
        setStatus('Wrong passcode', 'error');
        document.getElementById('passcode-error').textContent = 'Incorrect passcode - try again';
      } else {
        setStatus('Disconnected');
      }
    };

    ws.onerror = function() { setStatus('Could not connect - is the plugin running?', 'error'); };

    ws.onmessage = function(e) {
      // Text frames carry JSON metadata; binary frames are raw Opus packets.
      if (typeof e.data === 'string') {
        try {
          var meta = JSON.parse(e.data);
          if (meta.type === 'meta') {
            if (meta.name)
              document.getElementById('stream-name').textContent = meta.name;
            if (meta.sampleRate || meta.channels) {
              var sr = meta.sampleRate ? meta.sampleRate.toLocaleString() + ' Hz' : '';
              var ch = meta.channels  === 1 ? 'Mono' : 'Stereo';
              document.getElementById('stream-info').textContent =
                sr + (sr && meta.channels ? ' • ' : '') + (meta.channels ? ch : '');
            }
          }
        } catch(err) {}
        return;
      }
      if (!decoder || decoder.state === 'closed') return;
      try {
        decoder.decode(new EncodedAudioChunk({
          type      : 'key',
          data      : new Uint8Array(e.data),
          timestamp : pktTimestamp,
          duration  : 20000
        }));
        pktTimestamp += 20000;
      } catch(err) { console.warn('Decode error:', err); }
    };
  }

  function schedulePlayback(audioData) {
    var ch  = audioData.numberOfChannels;
    var len = audioData.numberOfFrames;
    var buf = audioCtx.createBuffer(ch, len, audioData.sampleRate);
    for (var c = 0; c < ch; c++)
      audioData.copyTo(buf.getChannelData(c), { planeIndex: c, format: 'f32-planar' });
    audioData.close();

    var src = audioCtx.createBufferSource();
    src.buffer = buf;
    src.connect(gainNode);

    var now = audioCtx.currentTime;
    if (nextTime < now) nextTime = now + jitterMs / 2000;
    src.start(nextTime);
    nextTime += buf.duration;

    updateMeter(buf.getChannelData(0));
  }

  function updateMeter(samples) {
    var peak = 0;
    for (var i = 0; i < samples.length; i += 4)
      peak = Math.max(peak, Math.abs(samples[i]));
    document.getElementById('meter-bar').style.width = (peak * 100).toFixed(1) + '%';
  }

  function setStatus(msg, cls) {
    var el = document.getElementById('status');
    el.innerHTML = msg;
    el.className = cls || '';
  }
</script>
</body>
</html>)HTML";

//==============================================================================
// BroadcastThread: pops Opus packets from the encoder and sends them to all
// connected WebSocket clients.
//==============================================================================
class StreamServer::BroadcastThread : public juce::Thread
{
public:
    BroadcastThread (AudioEncoder& enc, std::atomic<int>& clientCount)
        : juce::Thread ("AudioStream Broadcast"),
          encoderRef (enc),
          numClients (clientCount)
    {}

    ~BroadcastThread() override { stop(); }

    bool start (int port, const std::string& passcode, const std::string& metaJson)
    {
        currentPort      = port;
        expectedPasscode = passcode;
        metaToSend       = metaJson;

        wsServer = std::make_unique<ix::WebSocketServer> (port, "0.0.0.0");

        wsServer->setOnClientMessageCallback (
            [this] (std::shared_ptr<ix::ConnectionState> state,
                    ix::WebSocket& ws,
                    const ix::WebSocketMessagePtr& msg)
            {
                if (msg->type == ix::WebSocketMessageType::Open)
                {
                    // ── Passcode validation ───────────────────────────────────
                    // The URI from the WS upgrade request (e.g. "/?passcode=1234")
                    // is available in msg->openInfo.uri for server-side connections.
                    if (! expectedPasscode.empty())
                    {
                        const std::string provided =
                            parseQueryParam (msg->openInfo.uri, "passcode");
                        if (provided != expectedPasscode)
                        {
                            DBG ("StreamServer: client rejected (wrong passcode)");
                            ws.close (4003, "Wrong passcode");
                            return;
                        }
                    }

                    // Mark as accepted so Close knows whether to decrement.
                    {
                        std::lock_guard<std::mutex> lk (acceptedMutex);
                        acceptedIds.insert (state->getId());
                    }
                    numClients.fetch_add (1);
                    DBG ("StreamServer: client connected from " + juce::String (state->getRemoteIp())
                         + "  total=" + juce::String (numClients.load()));

                    // Send stream metadata immediately so the listener page can
                    // display the stream name and format before audio starts.
                    if (! metaToSend.empty())
                        ws.sendText (metaToSend);
                }
                else if (msg->type == ix::WebSocketMessageType::Close)
                {
                    bool wasAccepted = false;
                    {
                        std::lock_guard<std::mutex> lk (acceptedMutex);
                        wasAccepted = (acceptedIds.erase (state->getId()) > 0);
                    }
                    if (wasAccepted)
                    {
                        numClients.fetch_sub (1);
                        DBG ("StreamServer: client disconnected  total=" + juce::String (numClients.load()));
                    }
                }
            });

        auto [ok, error] = wsServer->listen();
        if (! ok)
        {
            DBG ("StreamServer: WebSocket listen failed on port " + juce::String (port) + " - " + juce::String (error));
            wsServer.reset();
            return false;
        }

        wsServer->start();
        startThread (juce::Thread::Priority::normal);

        DBG ("StreamServer: WebSocket server listening on port " + juce::String (port));
        return true;
    }

    void stop()
    {
        signalThreadShouldExit();
        stopThread (2000);
        if (wsServer) { wsServer->stop(); wsServer.reset(); }

        std::lock_guard<std::mutex> lk (acceptedMutex);
        acceptedIds.clear();
    }

    bool isListening() const noexcept { return wsServer != nullptr && isThreadRunning(); }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            std::vector<uint8_t> packet;
            int sent = 0;

            while (encoderRef.popPacket (packet) && ! threadShouldExit())
            {
                broadcastPacket (packet);
                ++sent;
            }

            if (sent == 0)
                wait (1);
        }
    }

    void broadcastPacket (const std::vector<uint8_t>& packet)
    {
        if (wsServer == nullptr) return;
        const std::string payload (reinterpret_cast<const char*> (packet.data()), packet.size());
        for (auto& client : wsServer->getClients())
            if (client->getReadyState() == ix::ReadyState::Open)
                client->sendBinary (payload);
    }

    AudioEncoder& encoderRef;
    std::atomic<int>& numClients;
    std::unique_ptr<ix::WebSocketServer> wsServer;
    int currentPort { 8765 };

    std::string expectedPasscode;
    std::string metaToSend;

    mutable std::mutex  acceptedMutex;
    std::set<std::string> acceptedIds; // connection IDs that passed passcode check
};

//==============================================================================
// HttpThread: serves the listener page over plain HTTP so the browser can
// load the opus-decoder WASM module from the CDN without CORS errors.
//==============================================================================
class StreamServer::HttpThread : public juce::Thread
{
public:
    HttpThread() : juce::Thread ("AudioStream HTTP") {}
    ~HttpThread() override { stop(); }

    bool start (int port, const juce::String& htmlContent)
    {
        currentPort = port;
        html = htmlContent;

        serverSocket = std::make_unique<juce::StreamingSocket>();
        if (! serverSocket->createListener (port))
        {
            DBG ("StreamServer: HTTP listen failed on port " + juce::String (port));
            serverSocket.reset();
            return false;
        }

        startThread (juce::Thread::Priority::low);
        DBG ("StreamServer: HTTP server listening on port " + juce::String (port));
        return true;
    }

    void stop()
    {
        signalThreadShouldExit();
        if (serverSocket) serverSocket->close();
        stopThread (2000);
        serverSocket.reset();
    }

    bool isListening() const noexcept { return serverSocket != nullptr && isThreadRunning(); }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            if (auto* raw = serverSocket->waitForNextConnection())
            {
                std::unique_ptr<juce::StreamingSocket> conn (raw);
                serveRequest (*conn);
            }
        }
    }

    void serveRequest (juce::StreamingSocket& conn)
    {
        // Read and drain the complete HTTP request (until \r\n\r\n).
        std::string req;
        char chunk[512];
        for (int i = 0; i < 32; ++i)
        {
            if (conn.waitUntilReady (true, 300) != 1)
                break;
            const int n = conn.read (chunk, (int) sizeof (chunk), false);
            if (n <= 0)
                break;
            req.append (chunk, (size_t) n);
            if (req.find ("\r\n\r\n") != std::string::npos)
                break;
        }

        const juce::String body   = html;
        const auto bodyUTF8       = body.toUTF8();
        const int  bodyLen        = (int) strlen (bodyUTF8);

        const juce::String header =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html; charset=utf-8\r\n"
            "Content-Length: " + juce::String (bodyLen) + "\r\n"
            "Connection: close\r\n"
            "Cache-Control: no-cache\r\n"
            "\r\n";

        conn.write (header.toRawUTF8(), (int) header.getNumBytesAsUTF8());
        conn.write (bodyUTF8,           bodyLen);

        // Brief drain so TCP can flush before destructor fires (avoids Windows RST).
        char drain[64];
        for (int i = 0; i < 5; ++i)
        {
            if (conn.waitUntilReady (true, 100) != 1)
                break;
            if (conn.read (drain, (int) sizeof (drain), false) <= 0)
                break;
        }
    }

    int    currentPort { 8766 };
    juce::String html;
    std::unique_ptr<juce::StreamingSocket> serverSocket;
};

//==============================================================================
// StreamServer
//==============================================================================
StreamServer::StreamServer (AudioEncoder& encoder)
    : encoderRef (encoder)
{
    ix::initNetSystem();
}

StreamServer::~StreamServer()
{
    stopServer();
    ix::uninitNetSystem();
}

//==============================================================================
void StreamServer::startServer (int wsPort, int httpPort,
                                const juce::String& name,
                                const juce::String& passcode,
                                int hostSampleRate,
                                int numChannels)
{
    stopServer();

    streamName     = name;
    streamPasscode = passcode;

    const int assignedWs = claimWsPort (wsPort);
    if (assignedWs == -1)
    {
        DBG ("StreamServer: no free WebSocket port available");
        return;
    }
    const int assignedHttp = httpPort + (assignedWs - wsPort);

    // ── Build metadata JSON (sent to each new WS client) ─────────────────────
    // Escape backslash and double-quote in the stream name.
    juce::String safeName = name.replace ("\\", "\\\\").replace ("\"", "\\\"");
    const std::string metaJson =
        ("{\"type\":\"meta\",\"name\":\"" + safeName
         + "\",\"sampleRate\":"  + juce::String (hostSampleRate)
         + ",\"channels\":"      + juce::String (numChannels) + "}").toStdString();

    // ── Start WebSocket broadcast thread ──────────────────────────────────────
    broadcastThread = std::make_unique<BroadcastThread> (encoderRef, numClients);
    if (! broadcastThread->start (assignedWs, passcode.toStdString(), metaJson))
    {
        releaseWsPort (assignedWs);
        broadcastThread.reset();
        DBG ("StreamServer: socket bind failed on port " + juce::String (assignedWs));
        return;
    }

    currentWsPort   = assignedWs;
    currentHttpPort = assignedHttp;

    // ── Build listener HTML with runtime values baked in ─────────────────────
    listenerHtml = juce::String::fromUTF8 (kListenerHtmlTemplate)
                       .replace ("%%WS_PORT%%",           juce::String (currentWsPort))
                       .replace ("%%REQUIRES_PASSCODE%%", passcode.isNotEmpty() ? "true" : "false");

    // ── Start HTTP thread ─────────────────────────────────────────────────────
    httpThread = std::make_unique<HttpThread>();
    if (! httpThread->start (currentHttpPort, listenerHtml))
    {
        httpThread.reset();
        DBG ("StreamServer: failed to start HTTP server (listener page unavailable)");
    }

    DBG ("StreamServer: listener URL = " + getListenerURL());
}

void StreamServer::stopServer()
{
    if (broadcastThread)
    {
        releaseWsPort (currentWsPort);
        broadcastThread->stop();
        broadcastThread.reset();
    }
    if (httpThread) { httpThread->stop(); httpThread.reset(); }
    numClients.store (0);
}

//==============================================================================
bool StreamServer::isRunning() const noexcept
{
    return broadcastThread != nullptr && broadcastThread->isListening();
}

juce::String StreamServer::getListenerURL() const
{
    juce::String ip = "localhost";
    const auto addrs = juce::IPAddress::getAllAddresses (false);

    for (auto& addr : addrs)
    {
        const auto s          = addr.toString();
        const int  firstOctet = s.upToFirstOccurrenceOf (".", false, false).getIntValue();

        if (s == "127.0.0.1")        continue;
        if (s.startsWith ("169.254")) continue;
        if (firstOctet >= 224)        continue;
        {
            ip = s;
            break;
        }
    }

    return "http://" + ip + ":" + juce::String (currentHttpPort);
}

//==============================================================================
// Cloud relay
//==============================================================================
void StreamServer::connectRelay (const juce::String& relayBaseUrl,
                                  const juce::String& sessionId,
                                  const juce::String& token,
                                  const juce::String& name,
                                  const juce::String& passcode,
                                  int  hostSampleRate,
                                  int  numChannels)
{
    if (relayClient == nullptr)
        relayClient = std::make_unique<CloudRelayClient> (encoderRef);

    relayClient->connect (relayBaseUrl, sessionId, token, name, passcode, hostSampleRate, numChannels);
    DBG ("StreamServer: relay connecting to " + relayBaseUrl + "  session=" + sessionId);
}

void StreamServer::disconnectRelay()
{
    if (relayClient != nullptr)
    {
        relayClient->disconnect();
        DBG ("StreamServer: relay disconnected");
    }
}

bool StreamServer::isRelayConnected()   const noexcept { return relayClient != nullptr && relayClient->isConnected();    }
bool StreamServer::isRelayConnecting()  const noexcept { return relayClient != nullptr && relayClient->isConnecting();   }
bool StreamServer::isRelayReconnecting() const noexcept { return relayClient != nullptr && relayClient->isReconnecting(); }

juce::String StreamServer::getRelayListenerUrl() const
{
    if (relayClient != nullptr)
        return relayClient->getListenerUrl();
    return {};
}
