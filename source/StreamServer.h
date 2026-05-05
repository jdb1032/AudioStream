#pragma once

#include <juce_core/juce_core.h>

#include <atomic>
#include <memory>

class AudioEncoder;

//==============================================================================
/**
 *  StreamServer
 *
 *  Manages two servers that together deliver live audio to a browser:
 *
 *  Port 8765 — WebSocket server (ixwebsocket)
 *    Broadcasts encoded Opus packets to every connected browser tab.
 *    Each binary WebSocket message is exactly one raw Opus packet.
 *
 *  Port 8766 — HTTP server (JUCE StreamingSocket)
 *    Serves the self-contained listener.html page.
 *    Serving via HTTP (not file://) is required so the browser can load
 *    the opus-decoder WASM module from the CDN without CORS errors.
 *
 *  Listener URL: http://<LAN-IP>:8766
 */
class StreamServer
{
public:
    explicit StreamServer (AudioEncoder& encoder);
    ~StreamServer();

    //==========================================================================
    void startServer (int wsPort = 8765, int httpPort = 8766);
    void stopServer();

    bool isRunning() const noexcept;

    // URL the user (or a LAN listener) opens in a browser.
    juce::String getListenerURL() const;

    int  getNumConnectedClients() const noexcept { return numClients.load(); }
    int  getWsPort()              const noexcept { return currentWsPort; }
    int  getHttpPort()            const noexcept { return currentHttpPort; }

private:
    //==========================================================================
    // Broadcasts packets from the encoder queue to WebSocket clients.
    class BroadcastThread;

    // Serves listener.html over plain HTTP so the browser can load WASM from CDN.
    class HttpThread;

    //==========================================================================
    AudioEncoder& encoderRef;

    std::unique_ptr<BroadcastThread> broadcastThread;
    std::unique_ptr<HttpThread>      httpThread;

    std::atomic<int> numClients { 0 };
    int currentWsPort   { 8765 };
    int currentHttpPort { 8766 };

    // The HTML page — built once in startServer() with the correct port baked in.
    juce::String listenerHtml;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StreamServer)
};
