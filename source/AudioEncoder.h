#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <opus.h>

#include <queue>
#include <vector>

class PluginProcessor; // forward declare — full definition in AudioEncoder.cpp

//==============================================================================
/**
 *  AudioEncoder
 *
 *  Runs on its own background thread. Each iteration it:
 *    1. Pulls audio from PluginProcessor's ring buffer (written by the audio thread)
 *    2. Accumulates samples at the host sample rate until one Opus frame is ready
 *    3. Resamples to 48 kHz if the host is not already running at 48 kHz
 *    4. Encodes a 960-sample (20 ms) Opus frame
 *    5. Pushes the encoded packet into a queue for the network thread (Phase 4)
 *
 *  Thread model:
 *    Audio thread  → ring buffer → Encoder thread → packet queue → Network thread
 *    (lock-free)                   (this class)     (mutex-gated)
 */
class AudioEncoder : public juce::Thread
{
public:
    explicit AudioEncoder (PluginProcessor& processor);
    ~AudioEncoder() override;

    //==========================================================================
    // Called from prepareToPlay / releaseResources on the message thread.
    // startEncoding() stops any previous session before beginning a new one.

    void startEncoding (double sampleRate, int numChannels);
    void stopEncoding();

    bool isEncoding() const noexcept { return isThreadRunning(); }

    //==========================================================================
    // Called by the network thread to consume encoded Opus packets.
    // Returns true and fills packetOut if a packet was available; false if empty.

    bool popPacket        (std::vector<uint8_t>& packetOut); // local WS broadcast
    bool popPacketForRelay (std::vector<uint8_t>& packetOut); // cloud relay

    //==========================================================================
    // Diagnostics — safe to call from any thread.

    int  getPacketQueueSize() const;

private:
    //==========================================================================
    void run() override;

    bool initOpusEncoder();
    void destroyOpusEncoder();
    void processAvailableSamples();
    void encodeFrame();

    //==========================================================================
    PluginProcessor& processorRef;

    // --- Opus -----------------------------------------------------------------
    OpusEncoder* opusEncoder { nullptr };

    static constexpr int kOpusSampleRate   = 48000;
    static constexpr int kOpusFrameSamples = 960;      // 20 ms at 48 kHz
    static constexpr int kOpusBitrate      = 192000;   // 192 kbps — stereo music quality
    static constexpr int kMaxPacketBytes   = 4000;     // well above Opus practical max (~1500 B)

    // --- Session config (set in startEncoding) --------------------------------
    double inputSampleRate      { 48000.0 };
    int    numInputChannels     { 2 };
    int    inputSamplesPerFrame { kOpusFrameSamples }; // host-rate samples per Opus frame

    // --- Buffers --------------------------------------------------------------

    // Pulled from the ring buffer each thread iteration
    juce::AudioBuffer<float> readBuffer;

    // Accumulates host-rate samples until we have a full frame
    juce::AudioBuffer<float> accumulationBuffer;
    int accumulationFill { 0 };

    // Always kOpusFrameSamples wide at 48 kHz — the resampler writes here
    juce::AudioBuffer<float> resampledFrame;

    // One interpolator per channel; only used when inputSampleRate != 48000
    juce::OwnedArray<juce::LagrangeInterpolator> resamplers;

    // Interleaved float input for opus_encode_float: [L0,R0,L1,R1,...]
    std::vector<float> interleavedInput;

    // --- Packet queues (encoder thread → consumer threads) -------------------
    // packetQueue      — consumed by BroadcastThread (local WebSocket)
    // relayPacketQueue — consumed by CloudRelayClient (cloud relay)
    // Each packet is pushed to BOTH queues; each consumer pops independently.
    mutable juce::CriticalSection packetLock;
    std::queue<std::vector<uint8_t>> packetQueue;

    mutable juce::CriticalSection relayPacketLock;
    std::queue<std::vector<uint8_t>> relayPacketQueue;

    static constexpr int kMaxQueuedPackets = 200; // ~4 s of headroom at 20 ms/frame

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AudioEncoder)
};
