#pragma once

#include <juce_core/juce_core.h>

#include <atomic>

class AudioEncoder;

//==============================================================================
/**
 *  CloudRelayClient
 *
 *  Background thread that connects to the relay server as a WebSocket producer
 *  and forwards Opus packets from AudioEncoder's relay queue to that server.
 *  The relay server fans the packets out to any listening browsers.
 *
 *  Thread model:
 *    Encoder thread → relayPacketQueue → CloudRelayClient thread → WS → relay → browsers
 *
 *  Usage:
 *    client.connect ("ws://localhost:9000", "abc123def456");
 *    // ... the thread connects and starts forwarding packets ...
 *    client.disconnect();
 */
class CloudRelayClient : public juce::Thread
{
public:
    explicit CloudRelayClient (AudioEncoder& encoder);
    ~CloudRelayClient() override;

    //==========================================================================
    // Starts the connection thread.  Calling connect() while already running
    // first stops the previous connection cleanly.
    // token          - shared secret; relay rejects listeners without it.
    // streamName     - displayed on the listener page (sent as metadata text frame).
    // passcode       - optional per-stream passcode sent in the produce URL.
    // hostSampleRate / numChannels - shown as stream info on the listener page.
    void connect    (const juce::String& relayBaseUrl,
                     const juce::String& sessionId,
                     const juce::String& token          = {},
                     const juce::String& streamName     = "My Stream",
                     const juce::String& passcode       = {},
                     int                 hostSampleRate = 48000,
                     int                 numChannels    = 2);

    // Signals the thread to exit and blocks until it does (up to 3 s).
    void disconnect ();

    //==========================================================================
    // Thread-safe queries — safe to call from the message thread at any time.

    /** True once the WebSocket handshake completes (or re-completes after a drop). */
    bool isConnected()    const noexcept;

    /** True during the very first connection attempt before any Open/Error fires. */
    bool isConnecting()   const noexcept;

    /** True when a previously-established connection has dropped and auto-reconnect
     *  is retrying.  The thread keeps running; the user can click Disconnect to stop. */
    bool isReconnecting() const noexcept;

    juce::String getRelayBaseUrl() const;
    juce::String getSessionId()    const;
    juce::String getToken()        const;

    /** Returns the HTTP(S) URL that browsers open to listen to this session,
     *  including the token query parameter when a token is set.  */
    juce::String getListenerUrl()  const;

private:
    //==========================================================================
    void run() override;

    AudioEncoder& encoderRef;

    // Set by connect() before the thread starts; read-only inside run().
    juce::String relayBaseUrl;
    juce::String sessionId;
    juce::String token;
    juce::String streamName     { "My Stream" };
    juce::String streamPasscode;
    int          hostSampleRate { 48000 };
    int          numChannels    { 2 };

    std::atomic<bool> connected    { false };
    std::atomic<bool> connecting   { false };
    std::atomic<bool> reconnecting { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (CloudRelayClient)
};
