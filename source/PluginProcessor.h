#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#if (MSVC)
#include "ipps.h"
#endif

#include <memory>

class AudioEncoder;  // forward declare — keeps compile times fast
class StreamServer;  // forward declare

class PluginProcessor : public juce::AudioProcessor
{
public:
    PluginProcessor();
    ~PluginProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    //==============================================================================
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    //==============================================================================
    const juce::String getName() const override;
    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    //==============================================================================
    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    //==============================================================================
    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==============================================================================
    // Ring buffer — audio thread writes here, network thread reads from here.
    // Capacity covers ~2 seconds at 96kHz, ~4 seconds at 48kHz.
    static constexpr int ringBufferCapacity = 192000;

    // Called from any thread to check how many samples are waiting.
    int getNumSamplesAvailable() const noexcept { return abstractFifo.getNumReady(); }

    // Called from the network thread to read samples out of the ring buffer.
    // Returns the number of samples actually read (may be less than requested if buffer is low).
    int readFromRingBuffer (juce::AudioBuffer<float>& dest, int numSamples);

    // The sample rate set by the host in prepareToPlay — needed by the encoder.
    double currentSampleRate { 44100.0 };

    // Convenience accessors for the editor.
    AudioEncoder* getAudioEncoder()   const noexcept { return audioEncoder.get(); }
    StreamServer* getStreamServer()   const noexcept { return streamServer.get(); }

    // Preferred streaming ports — persisted with project state so each instance
    // reclaims the same URL on DAW reload. The server auto-increments from these
    // if they are already taken by another running instance.
    int  getPreferredWsPort()   const noexcept { return preferredWsPort; }
    int  getPreferredHttpPort() const noexcept { return preferredHttpPort; }
    void updatePreferredPorts (int ws, int http) noexcept
    {
        preferredWsPort   = ws;
        preferredHttpPort = http;
    }

private:
    // Owns the encoding thread and Opus state.
    std::unique_ptr<AudioEncoder> audioEncoder;

    // Owns the WebSocket + HTTP servers.
    std::unique_ptr<StreamServer> streamServer;

    // SPSC lock-free FIFO — audio thread is producer, network thread is consumer.
    // Must NOT be accessed with locks on the audio thread.
    juce::AbstractFifo abstractFifo { ringBufferCapacity };
    juce::AudioBuffer<float> ringBuffer;  // backing store, allocated in prepareToPlay()
    int numChannels { 2 };

    // Saved in getStateInformation / restored in setStateInformation.
    int preferredWsPort   { 8765 };
    int preferredHttpPort { 8766 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginProcessor)
};
