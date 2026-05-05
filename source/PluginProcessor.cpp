#include "PluginProcessor.h"
#include "AudioEncoder.h"
#include "StreamServer.h"
#include "PluginEditor.h"

//==============================================================================
PluginProcessor::PluginProcessor()
    : AudioProcessor (BusesProperties()
                    #if ! JucePlugin_IsMidiEffect
                     #if ! JucePlugin_IsSynth
                      .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                     #endif
                      .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                    #endif
                      )
{
    audioEncoder = std::make_unique<AudioEncoder> (*this);
    streamServer = std::make_unique<StreamServer> (*audioEncoder);
}

PluginProcessor::~PluginProcessor()
{
}

//==============================================================================
void PluginProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    juce::ignoreUnused (samplesPerBlock);

    currentSampleRate = sampleRate;
    numChannels = juce::jmax (1, getTotalNumInputChannels());

    // Allocate the ring buffer backing store with the correct channel count.
    // Capacity is fixed — the AbstractFifo manages the read/write heads within it.
    ringBuffer.setSize (numChannels, ringBufferCapacity);
    ringBuffer.clear();

    // Reset FIFO heads so any stale data from a previous session is discarded.
    abstractFifo.reset();

    // Start the encoding thread with the host's sample rate and channel count.
    // Phase 5 will move this behind a UI start/stop button.
    audioEncoder->startEncoding (sampleRate, numChannels);

    // Start the WebSocket + HTTP servers.
    // Listener URL is logged to the debug console — Phase 5 adds it to the GUI.
    streamServer->startServer (8765, 8766);
    DBG ("Listener URL: " + streamServer->getListenerURL());
}

void PluginProcessor::releaseResources()
{
    streamServer->stopServer();
    audioEncoder->stopEncoding();
    abstractFifo.reset();
}

//==============================================================================
bool PluginProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
  #if JucePlugin_IsMidiEffect
    juce::ignoreUnused (layouts);
    return true;
  #else
    // Support mono or stereo, but input and output layouts must match.
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
     && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

   #if ! JucePlugin_IsSynth
    if (layouts.getMainOutputChannelSet() != layouts.getMainInputChannelSet())
        return false;
   #endif

    return true;
  #endif
}

//==============================================================================
void PluginProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                    juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);
    juce::ScopedNoDenormals noDenormals;

    // Clear any output channels that have no corresponding input (prevents garbage noise).
    for (auto i = getTotalNumInputChannels(); i < getTotalNumOutputChannels(); ++i)
        buffer.clear (i, 0, buffer.getNumSamples());

    // -------------------------------------------------------------------------
    // Write incoming audio into the ring buffer for the network thread to consume.
    //
    // Rules on the audio thread:
    //   - No allocations, no locks, no blocking calls.
    //   - AbstractFifo::prepareToWrite / finishedWrite are lock-free.
    //   - If the ring buffer is full (network thread fell behind), we drop samples.
    //     This is intentional — the audio chain must never stall.
    // -------------------------------------------------------------------------
    const int numSamples = buffer.getNumSamples();
    const int numChans   = juce::jmin (buffer.getNumChannels(), numChannels);

    int start1, size1, start2, size2;
    abstractFifo.prepareToWrite (numSamples, start1, size1, start2, size2);

    for (int ch = 0; ch < numChans; ++ch)
    {
        // AbstractFifo may split the write across the wrap-around point.
        if (size1 > 0)
            ringBuffer.copyFrom (ch, start1, buffer, ch, 0,     size1);
        if (size2 > 0)
            ringBuffer.copyFrom (ch, start2, buffer, ch, size1, size2);
    }

    abstractFifo.finishedWrite (size1 + size2);

    // -------------------------------------------------------------------------
    // Passthrough: the buffer is left completely unmodified.
    // The plugin is transparent to the DAW signal chain.
    // -------------------------------------------------------------------------
}

//==============================================================================
int PluginProcessor::readFromRingBuffer (juce::AudioBuffer<float>& dest, int numSamples)
{
    // Called from the network thread — NOT the audio thread.
    // Reads up to numSamples from the ring buffer into dest.
    // Returns the number of samples actually read.

    const int available = juce::jmin (numSamples, abstractFifo.getNumReady());
    if (available == 0)
        return 0;

    int start1, size1, start2, size2;
    abstractFifo.prepareToRead (available, start1, size1, start2, size2);

    const int numChans = juce::jmin (dest.getNumChannels(), numChannels);
    for (int ch = 0; ch < numChans; ++ch)
    {
        if (size1 > 0)
            dest.copyFrom (ch, 0,     ringBuffer, ch, start1, size1);
        if (size2 > 0)
            dest.copyFrom (ch, size1, ringBuffer, ch, start2, size2);
    }

    abstractFifo.finishedRead (size1 + size2);
    return size1 + size2;
}

//==============================================================================
bool PluginProcessor::hasEditor() const        { return true; }
const juce::String PluginProcessor::getName() const { return JucePlugin_Name; }
bool PluginProcessor::acceptsMidi() const      { return false; }
bool PluginProcessor::producesMidi() const     { return false; }
bool PluginProcessor::isMidiEffect() const     { return false; }
double PluginProcessor::getTailLengthSeconds() const { return 0.0; }
int PluginProcessor::getNumPrograms()          { return 1; }
int PluginProcessor::getCurrentProgram()       { return 0; }
void PluginProcessor::setCurrentProgram (int)  {}
const juce::String PluginProcessor::getProgramName (int) { return {}; }
void PluginProcessor::changeProgramName (int, const juce::String&) {}

juce::AudioProcessorEditor* PluginProcessor::createEditor()
{
    return new PluginEditor (*this);
}

//==============================================================================
void PluginProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ignoreUnused (destData);
    // State persistence will be added when plugin parameters are introduced.
}

void PluginProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    juce::ignoreUnused (data, sizeInBytes);
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new PluginProcessor();
}
