#include "StreamServer.h"
#include "AudioEncoder.h"

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <juce_core/juce_core.h>

#include <set>

//==============================================================================
// Process-wide port registry.
//
// ixwebsocket sets SO_REUSEADDR on Windows, which (unlike Linux) lets a second
// socket bind to an already-occupied port without error.  Trying to detect
// conflicts via bind() therefore doesn't work on Windows.  Instead we keep a
// process-wide set of claimed WS ports — all plugin instances share the same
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
} // namespace

//==============================================================================
// Listener page — served over HTTP so the browser can load WASM from CDN.
// %%WS_PORT%% is replaced at runtime with the actual WebSocket port number.
//==============================================================================
static const char* kListenerHtmlTemplate = R"HTML(
<!DOCTYPE html>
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
    min-height: 100vh; gap: 20px;
  }
  h1 { font-size: 1.6em; font-weight: 600; letter-spacing: 0.02em; }
  .badge { font-size: 0.75em; color: #888; margin-top: -12px; }
  #status {
    font-size: 0.95em; color: #888;
    transition: color 0.3s;
  }
  #status.live { color: #4caf50; }
  #status.error { color: #f44336; }
  button {
    padding: 12px 32px; font-size: 1em; border-radius: 8px;
    background: #4caf50; color: #fff; border: none;
    cursor: pointer; transition: background 0.2s;
  }
  button:hover:not(:disabled) { background: #43a047; }
  button:disabled { background: #333; color: #666; cursor: default; }
  #meter {
    width: 280px; height: 6px; background: #333; border-radius: 3px;
    overflow: hidden; display: none;
  }
  #meter-bar {
    height: 100%; width: 0%; background: #4caf50;
    transition: width 0.08s linear;
  }
</style>
</head>
<body>
  <h1>AudioStream</h1>
  <p class="badge">1032 Studios</p>
  <div id="meter"><div id="meter-bar"></div></div>
  <p id="status">Click Start to begin listening</p>
  <button id="btn" onclick="startStreaming()">&#9654; Start Streaming</button>

  <script>
    // Uses the browser-native Web Codecs AudioDecoder (Chrome/Edge 94+).
    // No CDN or internet connection required — Opus is decoded in the browser engine.
    const WS_PORT     = %%WS_PORT%%;
    const SAMPLE_RATE = 48000;
    const CHANNELS    = 2;

    let audioCtx, decoder, ws, nextTime = 0, pktTimestamp = 0;

    async function startStreaming() {
      document.getElementById('btn').disabled = true;
      setStatus('Initialising...');

      // Check Web Codecs support (Chrome/Edge 94+, Firefox 130+).
      if (typeof AudioDecoder === 'undefined') {
        setStatus('Web Codecs not supported - use Chrome 94+ or Edge 94+', 'error');
        document.getElementById('btn').disabled = false;
        return;
      }

      // Verify the browser can decode Opus before touching the audio device.
      const cfg = { codec: 'opus', sampleRate: SAMPLE_RATE, numberOfChannels: CHANNELS };
      const { supported } = await AudioDecoder.isConfigSupported(cfg);
      if (!supported) {
        setStatus('Opus not supported in this browser', 'error');
        document.getElementById('btn').disabled = false;
        return;
      }

      try {
        audioCtx = new AudioContext({ sampleRate: SAMPLE_RATE });
        await audioCtx.resume();
      } catch (e) {
        setStatus('AudioContext failed: ' + e.message, 'error');
        document.getElementById('btn').disabled = false;
        return;
      }

      // AudioDecoder.output fires synchronously-ish as packets are decoded.
      decoder = new AudioDecoder({
        output: schedulePlayback,
        error: (e) => console.warn('AudioDecoder error:', e)
      });
      decoder.configure(cfg);

      const wsUrl = 'ws://' + window.location.hostname + ':' + WS_PORT;
      setStatus('Connecting to ' + wsUrl + '...');
      ws = new WebSocket(wsUrl);
      ws.binaryType = 'arraybuffer';

      ws.onopen = () => {
        setStatus('&#11044; Live', 'live');
        document.getElementById('meter').style.display = 'block';
        nextTime    = audioCtx.currentTime + 0.15; // 150 ms initial jitter buffer
        pktTimestamp = 0;
      };
      ws.onclose = () => {
        setStatus('Disconnected');
        document.getElementById('meter').style.display = 'none';
        document.getElementById('btn').disabled = false;
        if (decoder && decoder.state !== 'closed') decoder.close();
      };
      ws.onerror = () => setStatus('Could not connect - is the plugin running?', 'error');

      ws.onmessage = (e) => {
        if (!decoder || decoder.state === 'closed') return;
        try {
          // Each WebSocket message is exactly one raw Opus frame (20 ms).
          decoder.decode(new EncodedAudioChunk({
            type      : 'key',           // Opus has no P-frames; every packet is self-contained
            data      : new Uint8Array(e.data),
            timestamp : pktTimestamp,    // microseconds
            duration  : 20000            // 20 ms = 20 000 us
          }));
          pktTimestamp += 20000;
        } catch (err) {
          console.warn('Decode error:', err);
        }
      };
    }

    // Called by AudioDecoder with decoded PCM for each Opus frame.
    function schedulePlayback(audioData) {
      const ch  = audioData.numberOfChannels;
      const len = audioData.numberOfFrames;
      const buf = audioCtx.createBuffer(ch, len, audioData.sampleRate);

      for (let c = 0; c < ch; c++)
        audioData.copyTo(buf.getChannelData(c), { planeIndex: c, format: 'f32-planar' });
      audioData.close(); // release the AudioData back to the browser

      const src = audioCtx.createBufferSource();
      src.buffer = buf;
      src.connect(audioCtx.destination);

      const now = audioCtx.currentTime;
      if (nextTime < now) nextTime = now + 0.05; // resync if we fell behind
      src.start(nextTime);
      nextTime += buf.duration;

      updateMeter(buf.getChannelData(0));
    }

    function updateMeter(samples) {
      let peak = 0;
      for (let i = 0; i < samples.length; i += 4) // stride for speed
        peak = Math.max(peak, Math.abs(samples[i]));
      document.getElementById('meter-bar').style.width = (peak * 100).toFixed(1) + '%';
    }

    function setStatus(msg, cls = '') {
      const el = document.getElementById('status');
      el.innerHTML = msg;
      el.className = cls;
    }
  </script>
</body>
</html>
)HTML";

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

    bool start (int port)
    {
        currentPort = port;
        wsServer = std::make_unique<ix::WebSocketServer> (port, "0.0.0.0");

        wsServer->setOnClientMessageCallback (
            [this] (std::shared_ptr<ix::ConnectionState> state,
                    ix::WebSocket&,
                    const ix::WebSocketMessagePtr& msg)
            {
                if (msg->type == ix::WebSocketMessageType::Open)
                {
                    numClients.fetch_add (1);
                    DBG ("StreamServer: client connected from " + juce::String (state->getRemoteIp())
                         + "  total=" + juce::String (numClients.load()));
                }
                else if (msg->type == ix::WebSocketMessageType::Close)
                {
                    numClients.fetch_sub (1);
                    DBG ("StreamServer: client disconnected  total=" + juce::String (numClients.load()));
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
                wait (1); // no packets ready — sleep 1 ms then check again
        }
    }

    void broadcastPacket (const std::vector<uint8_t>& packet)
    {
        if (wsServer == nullptr) return;

        // ixwebsocket sendBinary takes std::string as the payload container.
        const std::string payload (reinterpret_cast<const char*> (packet.data()), packet.size());

        for (auto& client : wsServer->getClients())
        {
            if (client->getReadyState() == ix::ReadyState::Open)
                client->sendBinary (payload);
        }
    }

    AudioEncoder& encoderRef;
    std::atomic<int>& numClients;
    std::unique_ptr<ix::WebSocketServer> wsServer;
    int currentPort { 8765 };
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
        if (serverSocket) serverSocket->close(); // unblocks waitForNextConnection()
        stopThread (2000);
        serverSocket.reset();
    }

    bool isListening() const noexcept { return serverSocket != nullptr && isThreadRunning(); }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            // waitForNextConnection blocks until a client arrives or socket is closed.
            if (auto* raw = serverSocket->waitForNextConnection())
            {
                std::unique_ptr<juce::StreamingSocket> conn (raw);
                serveRequest (*conn);
            }
        }
    }

    void serveRequest (juce::StreamingSocket& conn)
    {
        // -----------------------------------------------------------------------
        // 1. Read and drain the complete HTTP request (until \r\n\r\n).
        //
        // Modern browsers send 800-1200 bytes of headers. If any bytes remain
        // unread in the receive buffer when the socket closes, Windows issues a
        // TCP RST instead of a graceful FIN — Chrome sees ERR_CONNECTION_ABORTED.
        // We don't care about the request content; we just need it gone.
        // -----------------------------------------------------------------------
        std::string req;
        char chunk[512];
        for (int i = 0; i < 32; ++i)
        {
            if (conn.waitUntilReady (true, 300) != 1) // 1 = data available
                break;
            const int n = conn.read (chunk, (int) sizeof (chunk), false);
            if (n <= 0)
                break;
            req.append (chunk, (size_t) n);
            if (req.find ("\r\n\r\n") != std::string::npos)
                break;
        }

        // -----------------------------------------------------------------------
        // 2. Send the response.
        // -----------------------------------------------------------------------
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

        // -----------------------------------------------------------------------
        // 3. Drain briefly after writing so TCP can flush the send buffer before
        //    the socket destructor fires (avoids RST on graceful close).
        // -----------------------------------------------------------------------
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
    // Initialise Winsock for ixwebsocket (no-op on macOS/Linux).
    // JUCE's own Winsock init only covers JUCE's StreamingSocket —
    // ixwebsocket manages its own WSAStartup/WSACleanup pair independently.
    ix::initNetSystem();
}

StreamServer::~StreamServer()
{
    stopServer();
    ix::uninitNetSystem();
}

//==============================================================================
void StreamServer::startServer (int wsPort, int httpPort)
{
    stopServer(); // releases any previously claimed port (no-op if not running)

    // -------------------------------------------------------------------------
    // Claim a free WS port from the process-wide registry.
    //
    // SO_REUSEADDR on Windows lets any socket bind to an occupied port without
    // error, so we cannot rely on bind() to detect conflicts.  The registry
    // (claimWsPort / releaseWsPort) gives us a reliable process-wide view of
    // which ports are already in use by other plugin instances in this DAW.
    //
    //   Instance 1 → WS 8765 / HTTP 8766
    //   Instance 2 → WS 8767 / HTTP 8768  (8765 already claimed)
    //   Instance 3 → WS 8769 / HTTP 8770  …
    // -------------------------------------------------------------------------
    const int assignedWs   = claimWsPort (wsPort);
    if (assignedWs == -1)
    {
        DBG ("StreamServer: no free WebSocket port available (all 10 pairs taken)");
        return;
    }
    const int assignedHttp = httpPort + (assignedWs - wsPort);

    if (assignedWs != wsPort)
        DBG ("StreamServer: port " + juce::String (wsPort) + " already claimed, "
             "using " + juce::String (assignedWs));

    // Actually bind the socket.  If this fails despite the registry saying the
    // port is free (e.g., a non-plugin process is using it), release the claim
    // and bail out rather than retrying — rare edge case, user can click again.
    broadcastThread = std::make_unique<BroadcastThread> (encoderRef, numClients);
    if (! broadcastThread->start (assignedWs))
    {
        releaseWsPort (assignedWs);
        broadcastThread.reset();
        DBG ("StreamServer: socket bind failed on port " + juce::String (assignedWs));
        return;
    }

    currentWsPort   = assignedWs;
    currentHttpPort = assignedHttp;

    // Build the listener page with the actual WS port baked in.
    listenerHtml = juce::String::fromUTF8 (kListenerHtmlTemplate)
                       .replace ("%%WS_PORT%%", juce::String (currentWsPort));

    // Start HTTP thread (serves the listener page on httpPort).
    httpThread = std::make_unique<HttpThread>();
    if (! httpThread->start (currentHttpPort, listenerHtml))
    {
        httpThread.reset();
        DBG ("StreamServer: failed to start HTTP server (listener page unavailable)");
        // WebSocket is still running — partial functionality.
    }

    DBG ("StreamServer: listener URL = " + getListenerURL());
}

void StreamServer::stopServer()
{
    if (broadcastThread)
    {
        releaseWsPort (currentWsPort); // give back the claimed port before tearing down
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
    // Prefer a real LAN IP so the URL works from phones / other devices too.
    // Fall back to "localhost" if no suitable address is found.
    juce::String ip = "localhost";
    const auto addrs = juce::IPAddress::getAllAddresses (false); // false = IPv4 only

    for (auto& addr : addrs)
    {
        const auto s         = addr.toString();
        const int  firstOctet = s.upToFirstOccurrenceOf (".", false, false).getIntValue();

        if (s == "127.0.0.1")        continue; // loopback
        if (s.startsWith ("169.254")) continue; // APIPA link-local
        if (firstOctet >= 224)        continue; // multicast (224-239) and reserved (240+)
        {
            ip = s;
            break;
        }
    }

    return "http://" + ip + ":" + juce::String (currentHttpPort);
}
