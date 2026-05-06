#include "PluginProcessor.h"
#include "AudioEncoder.h"
#include "StreamServer.h"
#include "PluginEditor.h"

//==============================================================================
namespace
{
    // Generates a random lowercase hex string of the requested character length.
    // Called once per plugin instance; results are persisted in project state.
    juce::String generateHexString (int chars)
    {
        juce::Random rng;
        juce::String s;
        while (s.length() < chars)
            s += juce::String::toHexString (rng.nextInt()).paddedLeft ('0', 8);
        return s.substring (0, chars).toLowerCase();
    }
} // namespace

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

    // Generate session ID (12 hex chars) and listener token (16 hex chars).
    // setStateInformation() overwrites these with saved values on DAW project reload.
    sessionId     = generateHexString (12);
    listenerToken = generateHexString (16);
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
    // The encoder runs continuously; start/stop of the server is driven by the
    // GUI button in PluginEditor, not by the audio lifecycle.
    audioEncoder->startEncoding (sampleRate, numChannels);
}

void PluginProcessor::releaseResources()
{
    // Stop the encoder only — the server stays alive so the browser stays connected
    // across DAW transport stop/start. The StreamServer destructor handles final cleanup.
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
    // Persist the preferred ports so each plugin instance reclaims the same
    // listener URL when the DAW project is reloaded.
    //
    // If the server is currently running we save the *actual* bound ports
    // (which may differ from the defaults after auto-increment).
    // If it is not running we save whatever was last successfully bound —
    // the server will try those ports first on the next Start press.
    auto* server = streamServer.get();
    const int wsPort   = (server && server->isRunning()) ? server->getWsPort()
                                                         : preferredWsPort;
    const int httpPort = (server && server->isRunning()) ? server->getHttpPort()
                                                         : preferredHttpPort;

    juce::XmlElement xml ("AudioStreamState");
    xml.setAttribute ("wsPort",    wsPort);
    xml.setAttribute ("httpPort",  httpPort);
    xml.setAttribute ("sessionId",     sessionId);
    xml.setAttribute ("listenerToken", listenerToken);
    xml.setAttribute ("relayUrl",      preferredRelayUrl);
    xml.setAttribute ("publicUrl",     publicRelayUrl);
    xml.setAttribute ("streamName",    streamName);
    xml.setAttribute ("streamPasscode", streamPasscode);
    copyXmlToBinary (xml, destData);
}

void PluginProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
    {
        preferredWsPort   = xml->getIntAttribute    ("wsPort",    8765);
        preferredHttpPort = xml->getIntAttribute    ("httpPort",  8766);
        preferredRelayUrl = xml->getStringAttribute ("relayUrl",  "ws://localhost:9000");
        publicRelayUrl    = xml->getStringAttribute ("publicUrl", "");

        const juce::String savedSession = xml->getStringAttribute ("sessionId");
        if (savedSession.isNotEmpty()) sessionId = savedSession;

        const juce::String savedToken = xml->getStringAttribute ("listenerToken");
        if (savedToken.isNotEmpty()) listenerToken = savedToken;

        const juce::String savedName = xml->getStringAttribute ("streamName");
        if (savedName.isNotEmpty()) streamName = savedName;

        streamPasscode = xml->getStringAttribute ("streamPasscode", "");
    }
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new PluginProcessor();
}
