#include "CloudRelayClient.h"
#include "AudioEncoder.h"

#include <ixwebsocket/IXWebSocket.h>

//==============================================================================
CloudRelayClient::CloudRelayClient (AudioEncoder& encoder)
    : juce::Thread ("AudioStream Relay Client"),
      encoderRef (encoder)
{}

CloudRelayClient::~CloudRelayClient()
{
    disconnect();
}

//==============================================================================
void CloudRelayClient::connect (const juce::String& baseUrl,
                                 const juce::String& session,
                                 const juce::String& tok,
                                 const juce::String& name,
                                 const juce::String& passcode,
                                 int                 sampleRate,
                                 int                 channels)
{
    disconnect(); // clean up any previous connection before starting a new one

    relayBaseUrl    = baseUrl;
    sessionId       = session;
    token           = tok;
    streamName      = name.isEmpty() ? "My Stream" : name;
    streamPasscode  = passcode;
    hostSampleRate  = sampleRate;
    numChannels     = channels;

    connected.store    (false);
    connecting.store   (true);
    reconnecting.store (false);

    startThread (juce::Thread::Priority::normal);
}

void CloudRelayClient::disconnect()
{
    signalThreadShouldExit();
    stopThread (3000);
    connected.store    (false);
    connecting.store   (false);
    reconnecting.store (false);
}

//==============================================================================
bool CloudRelayClient::isConnected()    const noexcept { return connected.load();    }
bool CloudRelayClient::isConnecting()   const noexcept { return connecting.load();   }
bool CloudRelayClient::isReconnecting() const noexcept { return reconnecting.load(); }

juce::String CloudRelayClient::getRelayBaseUrl() const { return relayBaseUrl; }
juce::String CloudRelayClient::getSessionId()    const { return sessionId; }
juce::String CloudRelayClient::getToken()        const { return token; }

juce::String CloudRelayClient::getListenerUrl() const
{
    juce::String http = relayBaseUrl;
    if      (http.startsWith ("wss://")) http = "https://" + http.substring (6);
    else if (http.startsWith ("ws://"))  http = "http://"  + http.substring (5);

    juce::String url = http + "/?session=" + sessionId;
    if (token.isNotEmpty())
        url += "&token=" + token;
    return url;
}

//==============================================================================
void CloudRelayClient::run()
{
    // Build the produce URL with all auth params baked in.
    juce::String produceUrl = relayBaseUrl + "/produce?session=" + sessionId;
    if (token.isNotEmpty())         produceUrl += "&token="    + token;
    if (streamPasscode.isNotEmpty()) produceUrl += "&passcode=" + streamPasscode;

    // Build metadata JSON to send once connected (relay stores + forwards to listeners).
    juce::String safeName = streamName.replace ("\\", "\\\\").replace ("\"", "\\\"");
    const std::string metaJson =
        ("{\"type\":\"meta\",\"name\":\"" + safeName
         + "\",\"sampleRate\":"  + juce::String (hostSampleRate)
         + ",\"channels\":"      + juce::String (numChannels) + "}").toStdString();

    DBG ("CloudRelayClient: connecting to " + produceUrl);

    ix::WebSocket ws;
    ws.setUrl (produceUrl.toStdString());

    // ── Auto-reconnect ────────────────────────────────────────────────────────
    // ixwebsocket handles reconnection internally with exponential backoff.
    // We disable it initially so the first-connection timeout works cleanly,
    // then enable it the moment the first connection succeeds.
    ws.disableAutomaticReconnection();
    ws.setMinWaitBetweenReconnectionRetries (1000); // 1 s minimum back-off
    ws.setMaxWaitBetweenReconnectionRetries (5000); // 5 s maximum back-off

    // Callbacks fire on ixwebsocket's internal background thread.
    // Only touch atomics here — no JUCE locks.
    ws.setOnMessageCallback ([this, &ws, metaJson] (const ix::WebSocketMessagePtr& msg)
    {
        if (msg->type == ix::WebSocketMessageType::Open)
        {
            connecting.store   (false);
            reconnecting.store (false);
            connected.store    (true);
            // Now that we have a working connection, keep it alive automatically.
            ws.enableAutomaticReconnection();
            // Send stream metadata so relay can store it and deliver to listeners.
            if (! metaJson.empty())
                ws.sendText (metaJson);
            DBG ("CloudRelayClient: connected");
        }
        else if (msg->type == ix::WebSocketMessageType::Close)
        {
            connected.store    (false);
            connecting.store   (false);
            // If the thread is still running this is a mid-session drop —
            // ixwebsocket will retry; let the UI show "Reconnecting".
            if (! threadShouldExit())
                reconnecting.store (true);
            DBG ("CloudRelayClient: disconnected  code="
                 + juce::String (msg->closeInfo.code)
                 + "  reason=" + juce::String (msg->closeInfo.reason));
        }
        else if (msg->type == ix::WebSocketMessageType::Error)
        {
            // Error fires during reconnection attempts too — keep reconnecting.
            if (! connected.load())
                DBG ("CloudRelayClient: error - " + juce::String (msg->errorInfo.reason));
        }
    });

    ws.start();

    // ── Wait for the initial connection (5 s timeout) ─────────────────────────
    for (int i = 0; i < 50 && ! threadShouldExit() && ! connected.load(); ++i)
        wait (100);

    if (! connected.load())
    {
        DBG ("CloudRelayClient: initial connection timed out");
        connecting.store   (false);
        reconnecting.store (false);
        ws.disableAutomaticReconnection();
        ws.stop();
        return;
    }

    // ── Main send loop ────────────────────────────────────────────────────────
    // Runs until the user clicks Disconnect (threadShouldExit).
    // When a drop occurs, connected becomes false and ixwebsocket retries
    // in the background — we just pause forwarding until it reconnects.
    std::vector<uint8_t> packet;

    while (! threadShouldExit())
    {
        if (! connected.load())
        {
            // Mid-session drop — wait for auto-reconnect to restore the connection.
            wait (20);
            continue;
        }

        int sent = 0;
        while (encoderRef.popPacketForRelay (packet) && ! threadShouldExit())
        {
            const std::string payload (reinterpret_cast<const char*> (packet.data()),
                                       packet.size());
            ws.sendBinary (payload);
            ++sent;
        }

        if (sent == 0)
            wait (1);
    }

    // ── Shutdown ──────────────────────────────────────────────────────────────
    connected.store    (false);
    reconnecting.store (false);
    connecting.store   (false);
    ws.disableAutomaticReconnection();
    ws.stop();
    DBG ("CloudRelayClient: stopped");
}
