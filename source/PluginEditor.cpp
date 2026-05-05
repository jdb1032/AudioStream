#include "PluginEditor.h"
#include "StreamServer.h"  // full definition needed to call isRunning(), startServer(), etc.

//==============================================================================
PluginEditor::PluginEditor (PluginProcessor& p)
    : AudioProcessorEditor (&p), processorRef (p)
{
    setSize (400, 200);

    // -------------------------------------------------------------------------
    // Stream toggle button
    // -------------------------------------------------------------------------
    streamBtn.setButtonText ("Start Streaming");
    streamBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    streamBtn.onClick = [this] { toggleStreaming(); };
    addAndMakeVisible (streamBtn);

    // -------------------------------------------------------------------------
    // URL label — monospaced, blue-tinted, not editable
    // -------------------------------------------------------------------------
    urlLabel.setFont (juce::Font (juce::FontOptions().withName (juce::Font::getDefaultMonospacedFontName())
                                                    .withHeight (13.0f)));
    urlLabel.setJustificationType (juce::Justification::centredLeft);
    urlLabel.setColour (juce::Label::textColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (urlLabel);

    // -------------------------------------------------------------------------
    // Copy button — small, sits to the right of the URL label
    // -------------------------------------------------------------------------
    copyBtn.setButtonText ("Copy");
    copyBtn.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff444444));
    copyBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    copyBtn.onClick = [this] { copyUrlToClipboard(); };
    addAndMakeVisible (copyBtn);

    // -------------------------------------------------------------------------
    // Status label — client count or "Stopped"
    // -------------------------------------------------------------------------
    statusLabel.setJustificationType (juce::Justification::centred);
    statusLabel.setFont (juce::Font (juce::FontOptions().withHeight (13.0f)));
    addAndMakeVisible (statusLabel);

    // Sync UI to current server state and start polling.
    updateUI();
    startTimerHz (2); // refresh twice per second
}

PluginEditor::~PluginEditor()
{
    stopTimer();
}

//==============================================================================
void PluginEditor::paint (juce::Graphics& g)
{
    // Background
    g.fillAll (juce::Colour (0xff1e1e1e));

    // Title
    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (juce::FontOptions().withHeight (20.0f).withStyle ("Bold")));
    g.drawText ("AudioStream", 0, 12, getWidth(), 24, juce::Justification::centred, false);

    // Subtitle
    g.setColour (juce::Colour (0xff888888));
    g.setFont (juce::Font (juce::FontOptions().withHeight (12.0f)));
    g.drawText ("1032 Studios", 0, 36, getWidth(), 16, juce::Justification::centred, false);
}

void PluginEditor::resized()
{
    const int w  = getWidth();
    const int cx = w / 2;

    // Stream button: 200 px wide, centred, at y = 68
    streamBtn.setBounds (cx - 100, 68, 200, 36);

    // URL row: label (300 px) + gap (6) + copy button (54 px), centred
    constexpr int urlW  = 300;
    constexpr int copyW = 54;
    constexpr int gap   = 6;
    const int rowW = urlW + gap + copyW;
    const int rowX = cx - rowW / 2;
    urlLabel.setBounds (rowX,              122, urlW,  22);
    copyBtn.setBounds  (rowX + urlW + gap, 122, copyW, 22);

    // Status label: full width, centred text at y = 160
    statusLabel.setBounds (0, 160, w, 20);
}

//==============================================================================
void PluginEditor::timerCallback()
{
    updateUI();
}

void PluginEditor::updateUI()
{
    auto* server        = processorRef.getStreamServer();
    const bool running  = (server != nullptr) && server->isRunning();

    // -------------------------------------------------------------------------
    // Toggle button
    // -------------------------------------------------------------------------
    streamBtn.setButtonText (running ? "Stop Streaming" : "Start Streaming");
    streamBtn.setColour (juce::TextButton::buttonColourId,
                         running ? juce::Colour (0xffcc4444)   // red — click to stop
                                 : juce::Colour (0xff4caf50)); // green — click to start

    // -------------------------------------------------------------------------
    // URL label + copy button
    // -------------------------------------------------------------------------
    if (running && server != nullptr)
    {
        urlLabel.setText (server->getListenerURL(), juce::dontSendNotification);
        copyBtn.setVisible (true);
    }
    else
    {
        urlLabel.setText ({}, juce::dontSendNotification);
        copyBtn.setVisible (false);
    }

    // -------------------------------------------------------------------------
    // Client count / status
    // -------------------------------------------------------------------------
    if (running && server != nullptr)
    {
        const int n = server->getNumConnectedClients();
        statusLabel.setText (juce::String (n) + (n == 1 ? " client connected"
                                                         : " clients connected"),
                             juce::dontSendNotification);
        statusLabel.setColour (juce::Label::textColourId,
                               n > 0 ? juce::Colour (0xff4caf50)  // green — live
                                     : juce::Colour (0xff888888)); // grey — waiting
    }
    else
    {
        statusLabel.setText ("Stopped", juce::dontSendNotification);
        statusLabel.setColour (juce::Label::textColourId, juce::Colour (0xff888888));
    }
}

//==============================================================================
void PluginEditor::toggleStreaming()
{
    auto* server = processorRef.getStreamServer();
    if (server == nullptr) return;

    if (server->isRunning())
    {
        server->stopServer();
    }
    else
    {
        // Use the ports saved from the last session (or defaults 8765/8766).
        // startServer() auto-increments if those ports are taken by another instance.
        server->startServer (processorRef.getPreferredWsPort(),
                             processorRef.getPreferredHttpPort());

        // Write back whatever ports were actually bound so getStateInformation()
        // saves the real URL — next reload will try these ports first.
        if (server->isRunning())
            processorRef.updatePreferredPorts (server->getWsPort(),
                                               server->getHttpPort());
    }

    updateUI();
}

void PluginEditor::copyUrlToClipboard()
{
    auto* server = processorRef.getStreamServer();
    if (server != nullptr && server->isRunning())
        juce::SystemClipboard::copyTextToClipboard (server->getListenerURL());
}
