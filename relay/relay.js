'use strict';

/**
 * AudioStream relay server
 *
 * WebSocket routes
 *   /produce?session=<id>&token=<tok>[&passcode=<pc>]
 *       Plugin connects here and pushes raw Opus binary frames + JSON metadata text frames.
 *   /listen?session=<id>&token=<tok>[&passcode=<pc>]
 *       Browsers connect here to receive the stream.
 *
 * HTTP routes
 *   /?session=<id>&token=<tok>
 *       Serves the listener HTML page (Web Codecs player).
 *
 * Usage
 *   npm install
 *   node relay.js                         # local: http://localhost:9000
 *   cloudflared tunnel --url http://localhost:9000   # public HTTPS tunnel
 */

const http      = require ('http');
const WebSocket = require ('ws');

const PORT = parseInt (process.env.PORT || '9000', 10);

// ── Session registry ─────────────────────────────────────────────────────────
// Maps sessionId -> { producer, listeners, token, passcode, meta }
const sessions = new Map();

function getSession (sid)
{
    if (!sessions.has (sid))
        sessions.set (sid, {
            producer:  null,
            listeners: new Set(),
            token:     null,     // set by first producer; all subsequent must match
            passcode:  null,     // optional user-set gate; checked on /listen
            meta:      null,     // last metadata JSON string (forwarded to new listeners)
        });
    return sessions.get (sid);
}

function pruneSession (sid)
{
    const s = sessions.get (sid);
    if (s && s.producer === null && s.listeners.size === 0)
        sessions.delete (sid);
}

// ── Listener HTML template ────────────────────────────────────────────────────
// Placeholders replaced at request-time:
//   %%WS_URL%%            - full wss:// (or ws://) WebSocket URL including session+token
//   %%REQUIRES_PASSCODE%% - "true" or "false"
const HTML_TEMPLATE = /* html */`<!DOCTYPE html>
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
  var WS_URL_BASE      = '%%WS_URL%%';
  var REQUIRES_PASSCODE = %%REQUIRES_PASSCODE%%;

  if (REQUIRES_PASSCODE) {
    document.getElementById ('passcode-section').classList.add ('visible');
    document.getElementById ('passcode-input').addEventListener ('keydown', function (e) {
      if (e.key === 'Enter') startStreaming ();
    });
  }

  // ── Volume fader ───────────────────────────────────────────────────────────
  var volSlider = document.getElementById ('volume');
  var volDb     = document.getElementById ('vol-db');
  var gainNode  = null;

  function sliderToGain (v) {
    if (v === 0) return 0;
    var dB = -60 + (v / 100) * 70;  // v=86 -> 0 dB, v=100 -> +10 dB
    return Math.pow (10, dB / 20);
  }
  function gainToDbStr (v) {
    if (v === 0) return '-inf';
    var dB = -60 + (v / 100) * 70;
    return (dB >= 0 ? '+' : '') + dB.toFixed (1) + ' dB';
  }
  volSlider.addEventListener ('input', function () {
    var g = sliderToGain (parseInt (volSlider.value));
    if (gainNode) gainNode.gain.value = g;
    volDb.textContent = gainToDbStr (parseInt (volSlider.value));
  });

  // ── Latency selector ───────────────────────────────────────────────────────
  var jitterMs = 150;
  document.getElementById ('latency-sel').addEventListener ('change', function (e) {
    jitterMs = parseInt (e.target.value);
  });

  var audioCtx, decoder, ws, nextTime = 0, pktTimestamp = 0;

  async function startStreaming () {
    document.getElementById ('passcode-error').textContent = '';
    document.getElementById ('btn').disabled = true;
    setStatus ('Initialising...');

    if (typeof AudioDecoder === 'undefined') {
      setStatus ('Web Codecs not supported - use Chrome 94+ or Edge 94+', 'error');
      document.getElementById ('btn').disabled = false;
      return;
    }

    var cfg   = { codec: 'opus', sampleRate: 48000, numberOfChannels: 2 };
    var check = await AudioDecoder.isConfigSupported (cfg);
    if (!check.supported) {
      setStatus ('Opus not supported in this browser', 'error');
      document.getElementById ('btn').disabled = false;
      return;
    }

    try {
      audioCtx = new AudioContext ({ sampleRate: 48000 });
      await audioCtx.resume ();
    } catch (e) {
      setStatus ('AudioContext failed: ' + e.message, 'error');
      document.getElementById ('btn').disabled = false;
      return;
    }

    gainNode = audioCtx.createGain ();
    gainNode.gain.value = sliderToGain (parseInt (volSlider.value));
    gainNode.connect (audioCtx.destination);

    decoder = new AudioDecoder ({
      output: schedulePlayback,
      error:  function (e) { console.warn ('AudioDecoder error:', e); }
    });
    decoder.configure (cfg);

    // Append passcode to the WS URL when required.
    var pc    = REQUIRES_PASSCODE
                ? '&passcode=' + encodeURIComponent (document.getElementById ('passcode-input').value)
                : '';
    var wsUrl = WS_URL_BASE + pc;

    setStatus ('Connecting...');
    ws = new WebSocket (wsUrl);
    ws.binaryType = 'arraybuffer';

    ws.onopen = function () {
      setStatus ('&#11044; Live', 'live');
      document.getElementById ('meter').style.display   = 'block';
      document.getElementById ('vol-row').style.display = 'flex';
      nextTime     = audioCtx.currentTime + jitterMs / 1000;
      pktTimestamp = 0;
    };

    ws.onclose = function (e) {
      document.getElementById ('meter').style.display   = 'none';
      document.getElementById ('vol-row').style.display = 'none';
      document.getElementById ('btn').disabled = false;
      if (decoder && decoder.state !== 'closed') decoder.close ();
      if (e.code === 4003) {
        setStatus ('Wrong passcode', 'error');
        document.getElementById ('passcode-error').textContent = 'Incorrect passcode - try again';
      } else {
        setStatus ('Disconnected');
      }
    };

    ws.onerror = function () { setStatus ('Could not connect to stream', 'error'); };

    ws.onmessage = function (e) {
      // Text frames = JSON metadata; binary frames = raw Opus packets.
      if (typeof e.data === 'string') {
        try {
          var meta = JSON.parse (e.data);
          if (meta.type === 'meta') {
            if (meta.name)
              document.getElementById ('stream-name').textContent = meta.name;
            if (meta.sampleRate || meta.channels) {
              var sr = meta.sampleRate ? meta.sampleRate.toLocaleString () + ' Hz' : '';
              var ch = meta.channels === 1 ? 'Mono' : 'Stereo';
              document.getElementById ('stream-info').textContent =
                sr + (sr && meta.channels ? ' • ' : '') + (meta.channels ? ch : '');
            }
          }
        } catch (err) {}
        return;
      }
      if (!decoder || decoder.state === 'closed') return;
      try {
        decoder.decode (new EncodedAudioChunk ({
          type      : 'key',
          data      : new Uint8Array (e.data),
          timestamp : pktTimestamp,
          duration  : 20000
        }));
        pktTimestamp += 20000;
      } catch (err) { console.warn ('Decode error:', err); }
    };
  }

  function schedulePlayback (audioData) {
    var ch  = audioData.numberOfChannels;
    var len = audioData.numberOfFrames;
    var buf = audioCtx.createBuffer (ch, len, audioData.sampleRate);
    for (var c = 0; c < ch; c++)
      audioData.copyTo (buf.getChannelData (c), { planeIndex: c, format: 'f32-planar' });
    audioData.close ();

    var src = audioCtx.createBufferSource ();
    src.buffer = buf;
    src.connect (gainNode);

    var now = audioCtx.currentTime;
    if (nextTime < now) nextTime = now + jitterMs / 2000;
    src.start (nextTime);
    nextTime += buf.duration;

    updateMeter (buf.getChannelData (0));
  }

  function updateMeter (samples) {
    var peak = 0;
    for (var i = 0; i < samples.length; i += 4)
      peak = Math.max (peak, Math.abs (samples[i]));
    document.getElementById ('meter-bar').style.width = (peak * 100).toFixed (1) + '%';
  }

  function setStatus (msg, cls) {
    var el = document.getElementById ('status');
    el.innerHTML = msg;
    el.className = cls || '';
  }
</script>
</body>
</html>`;

// ── HTTP server ───────────────────────────────────────────────────────────────
const server = http.createServer ((req, res) =>
{
    if (req.method !== 'GET') { res.writeHead (405); res.end (); return; }

    const parsed    = new URL (req.url, 'http://x');
    const pathname  = parsed.pathname;
    const sessionId = parsed.searchParams.get ('session') || 'default';
    const token     = parsed.searchParams.get ('token')   || '';

    if (pathname === '/' || pathname === '')
    {
        const session = getSession (sessionId);

        // Derive correct WebSocket URL (wss when behind cloudflared, ws locally).
        const proto      = req.headers['x-forwarded-proto'] === 'https' ? 'wss' : 'ws';
        const host       = req.headers['x-forwarded-host'] || req.headers.host || `localhost:${PORT}`;
        const listenArgs = `session=${encodeURIComponent (sessionId)}${token ? '&token=' + encodeURIComponent (token) : ''}`;
        const wsUrl      = `${proto}://${host}/listen?${listenArgs}`;

        const requiresPasscode = (session.passcode !== null && session.passcode !== '') ? 'true' : 'false';

        const html = HTML_TEMPLATE
            .replace ('%%WS_URL%%',            wsUrl)
            .replace ('%%REQUIRES_PASSCODE%%', requiresPasscode);

        const buf = Buffer.from (html, 'utf8');
        res.writeHead (200, {
            'Content-Type':   'text/html; charset=utf-8',
            'Content-Length': buf.length,
            'Cache-Control':  'no-cache',
        });
        res.end (buf);
        return;
    }

    res.writeHead (404, { 'Content-Type': 'text/plain' });
    res.end ('Not found. Use /?session=<id>&token=<tok> to open the listener page.\n');
});

// ── WebSocket upgrade ─────────────────────────────────────────────────────────
const wss = new WebSocket.Server ({ noServer: true });

server.on ('upgrade', (req, socket, head) =>
{
    wss.handleUpgrade (req, socket, head, ws => wss.emit ('connection', ws, req));
});

wss.on ('connection', (ws, req) =>
{
    const parsed      = new URL (req.url, 'http://x');
    const path        = parsed.pathname;
    const sessionId   = parsed.searchParams.get ('session')  || 'default';
    const reqToken    = parsed.searchParams.get ('token')    || null;
    const reqPasscode = parsed.searchParams.get ('passcode') || '';
    const session     = getSession (sessionId);

    // ── Producer (plugin) ─────────────────────────────────────────────────────
    if (path === '/produce')
    {
        // Session-token check (reconnecting producer must present the same token).
        if (session.token !== null && reqToken !== session.token)
        {
            console.warn (`[${sessionId}] producer rejected - token mismatch`);
            ws.close (4001, 'Unauthorized');
            return;
        }

        // First producer sets the token.
        if (session.token === null && reqToken !== null)
            session.token = reqToken;

        // First producer sets the passcode (empty string = no passcode).
        if (session.passcode === null)
            session.passcode = reqPasscode || '';

        if (session.producer && session.producer.readyState === WebSocket.OPEN)
            session.producer.close (1000, 'Replaced by new producer');

        session.producer = ws;
        console.log (`[${sessionId}] producer connected  token=${session.token ? 'set' : 'none'}  passcode=${session.passcode ? 'set' : 'none'}  (${session.listeners.size} listener(s))`);

        ws.on ('message', (data, isBinary) =>
        {
            if (!isBinary)
            {
                // Text frame = metadata JSON from the plugin.
                // Store it so new listeners get it immediately on connect,
                // then forward to all currently connected listeners.
                try { session.meta = data.toString (); } catch (e) {}
                for (const listener of session.listeners)
                    if (listener.readyState === WebSocket.OPEN)
                        listener.send (session.meta);
                return;
            }
            // Binary frame = raw Opus packet - broadcast to all listeners.
            for (const listener of session.listeners)
                if (listener.readyState === WebSocket.OPEN)
                    listener.send (data);
        });

        ws.on ('close', () =>
        {
            if (session.producer === ws)
                session.producer = null;
            // Preserve token and passcode - producer will reconnect with the same ones.
            console.log (`[${sessionId}] producer disconnected`);
            pruneSession (sessionId);
        });

        ws.on ('error', err => console.error (`[${sessionId}] producer error:`, err.message));
    }

    // ── Listener (browser) ────────────────────────────────────────────────────
    else if (path === '/listen')
    {
        // Token check.
        if (session.token !== null && reqToken !== session.token)
        {
            console.warn (`[${sessionId}] listener rejected - invalid token`);
            ws.close (4001, 'Unauthorized');
            return;
        }

        // Passcode check.
        if (session.passcode !== null && session.passcode !== '' && reqPasscode !== session.passcode)
        {
            console.warn (`[${sessionId}] listener rejected - wrong passcode from ${req.socket.remoteAddress}`);
            ws.close (4003, 'Wrong passcode');
            return;
        }

        session.listeners.add (ws);
        const remote = req.socket.remoteAddress || '?';
        console.log (`[${sessionId}] listener connected from ${remote}  (total: ${session.listeners.size})`);

        // Send stored metadata immediately so the listener page can display
        // stream name and format info without waiting for the next audio packet.
        if (session.meta && ws.readyState === WebSocket.OPEN)
            ws.send (session.meta);

        ws.on ('close', () =>
        {
            session.listeners.delete (ws);
            console.log (`[${sessionId}] listener disconnected  (total: ${session.listeners.size})`);
            pruneSession (sessionId);
        });

        ws.on ('error', err => console.error (`[${sessionId}] listener error:`, err.message));
    }

    else
    {
        ws.close (1003, 'Unknown path. Use /produce or /listen.');
    }
});

// ── Start ─────────────────────────────────────────────────────────────────────
server.listen (PORT, () =>
{
    console.log (`\nAudioStream relay  v2.0  listening on port ${PORT}`);
    console.log (`  Local listener:  http://localhost:${PORT}/?session=<id>&token=<tok>`);
    console.log (`  For cloud relay: cloudflared tunnel --url http://localhost:${PORT}\n`);
});
