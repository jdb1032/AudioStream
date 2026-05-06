#include "AudioEncoder.h"
#include "PluginProcessor.h"

//==============================================================================
AudioEncoder::AudioEncoder (PluginProcessor& processor)
    : juce::Thread ("AudioStream Encoder"),
      processorRef (processor)
{
}

AudioEncoder::~AudioEncoder()
{
    stopEncoding();
}

//==============================================================================
void AudioEncoder::startEncoding (double sampleRate, int numChannels)
{
    // Stop any previous session cleanly before reconfiguring.
    stopEncoding();

    inputSampleRate  = sampleRate;
    numInputChannels = juce::jmax (1, juce::jmin (numChannels, 2)); // Opus max: stereo

    // How many host-rate samples equal one 20 ms Opus frame?
    // e.g. 44100 Hz → 882,  48000 Hz → 960,  96000 Hz → 1920
    inputSamplesPerFrame = juce::roundToInt (kOpusFrameSamples * inputSampleRate
                                             / (double) kOpusSampleRate);

    // Size the accumulation buffer to hold several frames worth — prevents
    // stalling if the thread wakes up slightly late.
    const int accumulationCapacity = inputSamplesPerFrame * 8;
    accumulationBuffer.setSize (numInputChannels, accumulationCapacity);
    accumulationBuffer.clear();
    accumulationFill = 0;

    resampledFrame.setSize (numInputChannels, kOpusFrameSamples);
    resampledFrame.clear();

    readBuffer.setSize (numInputChannels, inputSamplesPerFrame);
    readBuffer.clear();

    interleavedInput.resize ((size_t)(kOpusFrameSamples * numInputChannels));

    // Initialise one fresh interpolator per channel.
    resamplers.clear();
    for (int i = 0; i < numInputChannels; ++i)
        resamplers.add (new juce::LagrangeInterpolator());

    if (! initOpusEncoder())
    {
        DBG ("AudioEncoder: failed to create Opus encoder - encoding disabled");
        return;
    }

    startThread (juce::Thread::Priority::normal);

    DBG ("AudioEncoder: started  SR=" + juce::String (inputSampleRate)
         + "  ch=" + juce::String (numInputChannels)
         + "  inputSamplesPerFrame=" + juce::String (inputSamplesPerFrame));
}

void AudioEncoder::stopEncoding()
{
    signalThreadShouldExit();
    stopThread (2000); // wait up to 2 s for graceful exit

    destroyOpusEncoder();

    // Drain both queues so the next session starts clean.
    {
        juce::ScopedLock sl (packetLock);
        while (! packetQueue.empty())
            packetQueue.pop();
    }
    {
        juce::ScopedLock sl (relayPacketLock);
        while (! relayPacketQueue.empty())
            relayPacketQueue.pop();
    }
}

//==============================================================================
bool AudioEncoder::initOpusEncoder()
{
    destroyOpusEncoder();

    int error = OPUS_OK;
    opusEncoder = opus_encoder_create (
        kOpusSampleRate,
        numInputChannels,
        OPUS_APPLICATION_AUDIO, // optimised for music; use RESTRICTED_LOWDELAY for lower latency
        &error
    );

    if (error != OPUS_OK || opusEncoder == nullptr)
    {
        DBG ("opus_encoder_create failed: " + juce::String (opus_strerror (error)));
        opusEncoder = nullptr;
        return false;
    }

    opus_encoder_ctl (opusEncoder, OPUS_SET_BITRATE      (kOpusBitrate));
    opus_encoder_ctl (opusEncoder, OPUS_SET_VBR          (1));  // variable bitrate — better quality
    opus_encoder_ctl (opusEncoder, OPUS_SET_COMPLEXITY   (10)); // 0–10; 10 = highest quality

    return true;
}

void AudioEncoder::destroyOpusEncoder()
{
    if (opusEncoder != nullptr)
    {
        opus_encoder_destroy (opusEncoder);
        opusEncoder = nullptr;
    }
}

//==============================================================================
void AudioEncoder::run()
{
    while (! threadShouldExit())
    {
        processAvailableSamples();
        wait (5); // check every 5 ms — well within the 20 ms frame budget
    }
}

//==============================================================================
void AudioEncoder::processAvailableSamples()
{
    if (opusEncoder == nullptr)
        return;

    // Pull as many samples as we can fit without overflowing the accumulation buffer.
    // Also cap to readBuffer's capacity — it is sized to exactly inputSamplesPerFrame.
    const int space  = accumulationBuffer.getNumSamples() - accumulationFill;
    const int toRead = juce::jmin (processorRef.getNumSamplesAvailable(),
                                   juce::jmin (space, readBuffer.getNumSamples()));

    if (toRead <= 0)
        return;

    const int actualRead = processorRef.readFromRingBuffer (readBuffer, toRead);
    if (actualRead <= 0)
        return;

    // Append the new samples to the accumulation buffer.
    for (int ch = 0; ch < numInputChannels; ++ch)
        accumulationBuffer.copyFrom (ch, accumulationFill, readBuffer, ch, 0, actualRead);

    accumulationFill += actualRead;

    // Encode as many complete Opus frames as the accumulation buffer holds.
    while (accumulationFill >= inputSamplesPerFrame)
        encodeFrame();
}

//==============================================================================
void AudioEncoder::encodeFrame()
{
    // -------------------------------------------------------------------------
    // 1. Resample inputSamplesPerFrame host-rate samples → 960 samples at 48 kHz
    // -------------------------------------------------------------------------
    if ((int) inputSampleRate == kOpusSampleRate)
    {
        // Host is already at 48 kHz — no resampling needed.
        for (int ch = 0; ch < numInputChannels; ++ch)
            resampledFrame.copyFrom (ch, 0, accumulationBuffer, ch, 0, kOpusFrameSamples);
    }
    else
    {
        // speedRatio = inputRate / outputRate
        // e.g. 44100/48000 = 0.919 (downsampling to 48 kHz)
        //      96000/48000 = 2.0   (downsampling from 96 kHz)
        const double ratio = inputSampleRate / (double) kOpusSampleRate;

        for (int ch = 0; ch < numInputChannels; ++ch)
        {
            resamplers[ch]->process (
                ratio,
                accumulationBuffer.getReadPointer (ch),
                resampledFrame.getWritePointer (ch),
                kOpusFrameSamples
            );
        }
    }

    // -------------------------------------------------------------------------
    // 2. Consume inputSamplesPerFrame from the accumulation buffer.
    //    The interpolator's internal state carries the fractional remainder
    //    forward, so we always advance by exactly inputSamplesPerFrame.
    // -------------------------------------------------------------------------
    const int remaining = accumulationFill - inputSamplesPerFrame;
    if (remaining > 0)
    {
        for (int ch = 0; ch < numInputChannels; ++ch)
        {
            float* data = accumulationBuffer.getWritePointer (ch);
            std::memmove (data,
                          data + inputSamplesPerFrame,
                          (size_t) remaining * sizeof (float));
        }
    }
    accumulationFill = juce::jmax (0, remaining);

    // -------------------------------------------------------------------------
    // 3. Interleave channels for opus_encode_float: [L0,R0,L1,R1,...]
    // -------------------------------------------------------------------------
    for (int s = 0; s < kOpusFrameSamples; ++s)
        for (int ch = 0; ch < numInputChannels; ++ch)
            interleavedInput[(size_t)(s * numInputChannels + ch)] = resampledFrame.getSample (ch, s);

    // -------------------------------------------------------------------------
    // 4. Encode the frame with Opus.
    // -------------------------------------------------------------------------
    std::vector<uint8_t> packet ((size_t) kMaxPacketBytes);

    const int bytesEncoded = opus_encode_float (
        opusEncoder,
        interleavedInput.data(),
        kOpusFrameSamples,      // samples per channel
        packet.data(),
        kMaxPacketBytes
    );

    if (bytesEncoded < 0)
    {
        DBG ("opus_encode_float error: " + juce::String (opus_strerror (bytesEncoded)));
        return;
    }

    packet.resize ((size_t) bytesEncoded);

    // -------------------------------------------------------------------------
    // 5. Push encoded packet to both consumer queues.
    //    Local broadcast (BroadcastThread) and cloud relay (CloudRelayClient)
    //    consume independently.  If either queue is full the oldest data is
    //    simply not pushed — the consumer is behind and will catch up.
    // -------------------------------------------------------------------------
    {
        juce::ScopedLock sl (packetLock);
        if ((int) packetQueue.size() < kMaxQueuedPackets)
            packetQueue.push (packet); // copy — relay queue also needs it
    }
    {
        juce::ScopedLock sl (relayPacketLock);
        if ((int) relayPacketQueue.size() < kMaxQueuedPackets)
            relayPacketQueue.push (std::move (packet));
    }
}

//==============================================================================
bool AudioEncoder::popPacket (std::vector<uint8_t>& packetOut)
{
    juce::ScopedLock sl (packetLock);
    if (packetQueue.empty())
        return false;

    packetOut = std::move (packetQueue.front());
    packetQueue.pop();
    return true;
}

bool AudioEncoder::popPacketForRelay (std::vector<uint8_t>& packetOut)
{
    juce::ScopedLock sl (relayPacketLock);
    if (relayPacketQueue.empty())
        return false;

    packetOut = std::move (relayPacketQueue.front());
    relayPacketQueue.pop();
    return true;
}

int AudioEncoder::getPacketQueueSize() const
{
    juce::ScopedLock sl (packetLock);
    return (int) packetQueue.size();
}
