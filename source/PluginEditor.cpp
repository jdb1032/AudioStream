#include "PluginEditor.h"
#include "StreamServer.h"  // full definition needed to call isRunning(), startServer(), etc.

//==============================================================================
PluginEditor::PluginEditor (PluginProcessor& p)
    : AudioProcessorEditor (&p), processorRef (p)
{
    setSize (400, 360);

    // -------------------------------------------------------------------------
    // Stream name field — editable before streaming starts, locked while live.
    // -------------------------------------------------------------------------
    streamNameField.setFont (juce::Font (juce::FontOptions()
                                             .withName (juce::Font::getDefaultMonospacedFontName())
                                             .withHeight (13.0f)));
    streamNameField.setText (processorRef.getStreamName(), false);
    streamNameField.setTextToShowWhenEmpty ("Stream Name", juce::Colour (0xff555555));
    streamNameField.setColour (juce::TextEditor::backgroundColourId,     juce::Colour (0xff2a2a2a));
    streamNameField.setColour (juce::TextEditor::textColourId,           juce::Colours::white);
    streamNameField.setColour (juce::TextEditor::outlineColourId,        juce::Colour (0xff444444));
    streamNameField.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (streamNameField);

    // -------------------------------------------------------------------------
    // Passcode field — 4-6 alphanumeric chars, optional, locked while streaming.
    // -------------------------------------------------------------------------
    streamPasscodeField.setFont (juce::Font (juce::FontOptions()
                                                 .withName (juce::Font::getDefaultMonospacedFontName())
                                                 .withHeight (13.0f)));
    streamPasscodeField.setText (processorRef.getStreamPasscode(), false);
    streamPasscodeField.setTextToShowWhenEmpty ("Passcode", juce::Colour (0xff555555));
    streamPasscodeField.setInputRestrictions (6, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789");
    streamPasscodeField.setColour (juce::TextEditor::backgroundColourId,     juce::Colour (0xff2a2a2a));
    streamPasscodeField.setColour (juce::TextEditor::textColourId,           juce::Colours::white);
    streamPasscodeField.setColour (juce::TextEditor::outlineColourId,        juce::Colour (0xff444444));
    streamPasscodeField.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (streamPasscodeField);

    // -------------------------------------------------------------------------
    // Local streaming — stream toggle button
    // -------------------------------------------------------------------------
    streamBtn.setButtonText ("Start Streaming");
    streamBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    streamBtn.onClick = [this] { toggleStreaming(); };
    addAndMakeVisible (streamBtn);

    // -------------------------------------------------------------------------
    // Local streaming — URL label (monospaced, blue-tinted, not editable)
    // -------------------------------------------------------------------------
    urlLabel.setFont (juce::Font (juce::FontOptions()
                                      .withName (juce::Font::getDefaultMonospacedFontName())
                                      .withHeight (13.0f)));
    urlLabel.setJustificationType (juce::Justification::centredLeft);
    urlLabel.setColour (juce::Label::textColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (urlLabel);

    // -------------------------------------------------------------------------
    // Local streaming — copy button
    // -------------------------------------------------------------------------
    copyBtn.setButtonText ("Copy");
    copyBtn.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff444444));
    copyBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    copyBtn.onClick = [this] { copyUrlToClipboard(); };
    addAndMakeVisible (copyBtn);

    // -------------------------------------------------------------------------
    // Local streaming — status label (client count or "Stopped")
    // -------------------------------------------------------------------------
    statusLabel.setJustificationType (juce::Justification::centred);
    statusLabel.setFont (juce::Font (juce::FontOptions().withHeight (13.0f)));
    addAndMakeVisible (statusLabel);

    // =========================================================================
    // Cloud relay section
    // =========================================================================

    relayHeaderLabel.setText ("CLOUD RELAY", juce::dontSendNotification);
    relayHeaderLabel.setFont (juce::Font (juce::FontOptions().withHeight (11.0f).withStyle ("Bold")));
    relayHeaderLabel.setColour (juce::Label::textColourId, juce::Colour (0xff666666));
    relayHeaderLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (relayHeaderLabel);

    // -------------------------------------------------------------------------
    // Relay connection URL (plugin -> relay, always ws://localhost:9000)
    // -------------------------------------------------------------------------
    relayUrlField.setFont (juce::Font (juce::FontOptions()
                                           .withName (juce::Font::getDefaultMonospacedFontName())
                                           .withHeight (13.0f)));
    relayUrlField.setText (processorRef.getRelayUrl(), false);
    relayUrlField.setColour (juce::TextEditor::backgroundColourId,     juce::Colour (0xff2a2a2a));
    relayUrlField.setColour (juce::TextEditor::textColourId,           juce::Colours::white);
    relayUrlField.setColour (juce::TextEditor::outlineColourId,        juce::Colour (0xff444444));
    relayUrlField.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (relayUrlField);

    // -------------------------------------------------------------------------
    // Connect / Disconnect button
    // -------------------------------------------------------------------------
    relayConnectBtn.setButtonText ("Connect");
    relayConnectBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    relayConnectBtn.onClick = [this] { toggleRelay(); };
    addAndMakeVisible (relayConnectBtn);

    // -------------------------------------------------------------------------
    // Public URL field — optional cloudflared / VPS URL for building share link.
    // -------------------------------------------------------------------------
    publicUrlField.setFont (juce::Font (juce::FontOptions()
                                            .withName (juce::Font::getDefaultMonospacedFontName())
                                            .withHeight (12.0f)));
    publicUrlField.setText (processorRef.getPublicUrl(), false);
    publicUrlField.setTextToShowWhenEmpty ("Public URL: https://xxx.trycloudflare.com  (optional)",
                                           juce::Colour (0xff555555));
    publicUrlField.setColour (juce::TextEditor::backgroundColourId,     juce::Colour (0xff242424));
    publicUrlField.setColour (juce::TextEditor::textColourId,           juce::Colour (0xffaaaaaa));
    publicUrlField.setColour (juce::TextEditor::outlineColourId,        juce::Colour (0xff3a3a3a));
    publicUrlField.setColour (juce::TextEditor::focusedOutlineColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (publicUrlField);

    // -------------------------------------------------------------------------
    // Share URL label + copy
    // -------------------------------------------------------------------------
    shareUrlLabel.setFont (juce::Font (juce::FontOptions()
                                           .withName (juce::Font::getDefaultMonospacedFontName())
                                           .withHeight (12.0f)));
    shareUrlLabel.setJustificationType (juce::Justification::centredLeft);
    shareUrlLabel.setColour (juce::Label::textColourId, juce::Colour (0xff88aaee));
    addAndMakeVisible (shareUrlLabel);

    shareUrlCopyBtn.setButtonText ("Copy");
    shareUrlCopyBtn.setColour (juce::TextButton::buttonColourId,  juce::Colour (0xff444444));
    shareUrlCopyBtn.setColour (juce::TextButton::textColourOffId, juce::Colours::white);
    shareUrlCopyBtn.onClick = [this] { copyShareUrl(); };
    addAndMakeVisible (shareUrlCopyBtn);

    // -------------------------------------------------------------------------
    // Relay status label
    // -------------------------------------------------------------------------
    relayStatusLabel.setJustificationType (juce::Justification::centred);
    relayStatusLabel.setFont (juce::Font (juce::FontOptions().withHeight (12.0f)));
    addAndMakeVisible (relayStatusLabel);

    updateUI();
    startTimerHz (2);
}

PluginEditor::~PluginEditor()
{
    stopTimer();
}

//==============================================================================
void PluginEditor::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colour (0xff1e1e1e));

    g.setColour (juce::Colours::white);
    g.setFont (juce::Font (juce::FontOptions().withHeight (20.0f).withStyle ("Bold")));
    g.drawText ("AudioStream", 0, 12, getWidth(), 24, juce::Justification::centred, false);

    g.setColour (juce::Colour (0xff888888));
    g.setFont (juce::Font (juce::FontOptions().withHeight (12.0f)));
    g.drawText ("1032 Studios", 0, 36, getWidth(), 16, juce::Justification::centred, false);

    // Divider between local and cloud sections
    g.setColour (juce::Colour (0xff333333));
    g.fillRect (20, 192, getWidth() - 40, 1);
}

void PluginEditor::resized()
{
    const int w  = getWidth();
    const int cx = w / 2;

    // All URL rows use the same 360 px total width, centred.
    constexpr int urlW  = 300;
    constexpr int copyW = 54;
    constexpr int gap   = 6;
    constexpr int rowW  = urlW + gap + copyW; // 360
    const int     rowX  = cx - rowW / 2;      // 20

    // ── Stream meta row: [name (270 px)] [gap] [passcode (84 px)] ─────────────
    constexpr int pcW   = 84;
    constexpr int nameW = rowW - gap - pcW; // 270
    streamNameField.setBounds     (rowX,              62, nameW, 24);
    streamPasscodeField.setBounds (rowX + nameW + gap, 62, pcW,   24);

    // ── Local streaming ───────────────────────────────────────────────────────
    streamBtn.setBounds (cx - 100, 94, 200, 34);

    urlLabel.setBounds (rowX,              138, urlW,  22);
    copyBtn.setBounds  (rowX + urlW + gap, 138, copyW, 22);

    statusLabel.setBounds (0, 164, w, 18);

    // ── Cloud relay ───────────────────────────────────────────────────────────
    relayHeaderLabel.setBounds (rowX, 198, rowW, 14);

    constexpr int connectW = 66;
    constexpr int fieldW   = rowW - gap - connectW; // 288
    relayUrlField.setBounds   (rowX,                220, fieldW,   24);
    relayConnectBtn.setBounds (rowX + fieldW + gap, 220, connectW, 24);

    publicUrlField.setBounds (rowX, 252, rowW, 22);

    shareUrlLabel.setBounds   (rowX,              282, urlW,  20);
    shareUrlCopyBtn.setBounds (rowX + urlW + gap, 282, copyW, 20);

    relayStatusLabel.setBounds (0, 312, w, 18);
}

//==============================================================================
void PluginEditor::timerCallback()
{
    updateUI();
}

void PluginEditor::updateUI()
{
    auto* server       = processorRef.getStreamServer();
    const bool running = (server != nullptr) && server->isRunning();

    // ── Stream name / passcode fields — locked while streaming ────────────────
    streamNameField.setEnabled     (! running);
    streamPasscodeField.setEnabled (! running);

    // ── Stream button ─────────────────────────────────────────────────────────
    streamBtn.setButtonText (running ? "Stop Streaming" : "Start Streaming");
    streamBtn.setColour (juce::TextButton::buttonColourId,
                         running ? juce::Colour (0xffcc4444)
                                 : juce::Colour (0xff4caf50));

    // ── Local URL row ─────────────────────────────────────────────────────────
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

    // ── Local status ──────────────────────────────────────────────────────────
    if (running && server != nullptr)
    {
        const int n = server->getNumConnectedClients();
        statusLabel.setText (juce::String (n) + (n == 1 ? " client connected"
                                                         : " clients connected"),
                             juce::dontSendNotification);
        statusLabel.setColour (juce::Label::textColourId,
                               n > 0 ? juce::Colour (0xff4caf50)
                                     : juce::Colour (0xff888888));
    }
    else
    {
        statusLabel.setText ("Stopped", juce::dontSendNotification);
        statusLabel.setColour (juce::Label::textColourId, juce::Colour (0xff888888));
    }

    updateRelayUI();
}

void PluginEditor::updateRelayUI()
{
    auto* server            = processorRef.getStreamServer();
    const bool connected    = (server != nullptr) && server->isRelayConnected();
    const bool connecting   = (server != nullptr) && server->isRelayConnecting();
    const bool reconnecting = (server != nullptr) && server->isRelayReconnecting();
    const bool active       = connected || connecting || reconnecting;

    // ── Connect button ────────────────────────────────────────────────────────
    if (connecting)
    {
        relayConnectBtn.setButtonText ("Connecting...");
        relayConnectBtn.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff888888));
        relayConnectBtn.setEnabled (false);
        relayUrlField.setEnabled (false);
    }
    else if (active)
    {
        relayConnectBtn.setButtonText ("Disconnect");
        relayConnectBtn.setColour (juce::TextButton::buttonColourId, juce::Colour (0xffcc4444));
        relayConnectBtn.setEnabled (true);
        relayUrlField.setEnabled (false);
    }
    else
    {
        relayConnectBtn.setButtonText ("Connect");
        relayConnectBtn.setColour (juce::TextButton::buttonColourId, juce::Colour (0xff4caf50));
        relayConnectBtn.setEnabled (true);
        relayUrlField.setEnabled (true);
    }

    // ── Share URL row ─────────────────────────────────────────────────────────
    if (connected)
    {
        shareUrlLabel.setText (buildShareUrl(), juce::dontSendNotification);
        shareUrlCopyBtn.setVisible (true);
    }
    else
    {
        shareUrlLabel.setText ({}, juce::dontSendNotification);
        shareUrlCopyBtn.setVisible (false);
    }

    // ── Relay status ──────────────────────────────────────────────────────────
    if (connected)
    {
        relayStatusLabel.setText ("Relay connected", juce::dontSendNotification);
        relayStatusLabel.setColour (juce::Label::textColourId, juce::Colour (0xff4caf50));
    }
    else if (reconnecting)
    {
        relayStatusLabel.setText ("Relay dropped - reconnecting...", juce::dontSendNotification);
        relayStatusLabel.setColour (juce::Label::textColourId, juce::Colour (0xffddaa44));
    }
    else if (connecting)
    {
        relayStatusLabel.setText ("Connecting to relay...", juce::dontSendNotification);
        relayStatusLabel.setColour (juce::Label::textColourId, juce::Colour (0xffaaaaaa));
    }
    else
    {
        relayStatusLabel.setText ("Relay disconnected", juce::dontSendNotification);
        relayStatusLabel.setColour (juce::Label::textColourId, juce::Colour (0xff555555));
    }
}

//==============================================================================
juce::String PluginEditor::buildShareUrl() const
{
    const juce::String sessionId = processorRef.getSessionId();
    const juce::String token     = processorRef.getListenerToken();
    const juce::String query     = "/?session=" + sessionId + "&token=" + token;

    juce::String pub = publicUrlField.getText().trim().trimCharactersAtEnd ("/");
    processorRef.setPublicUrl (pub);

    if (pub.isNotEmpty())
    {
        if      (pub.startsWith ("wss://")) pub = "https://" + pub.substring (6);
        else if (pub.startsWith ("ws://"))  pub = "http://"  + pub.substring (5);
        return pub + query;
    }

    auto* server = processorRef.getStreamServer();
    if (server != nullptr)
        return server->getRelayListenerUrl();

    return {};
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
        // Snapshot name / passcode before locking the fields.
        const juce::String name = streamNameField.getText().trim().isEmpty()
                                      ? "My Stream"
                                      : streamNameField.getText().trim();
        const juce::String pc   = streamPasscodeField.getText().trim();
        processorRef.setStreamName     (name);
        processorRef.setStreamPasscode (pc);

        server->startServer (processorRef.getPreferredWsPort(),
                             processorRef.getPreferredHttpPort(),
                             name,
                             pc,
                             (int) processorRef.currentSampleRate,
                             processorRef.getNumChannels());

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

//==============================================================================
void PluginEditor::toggleRelay()
{
    auto* server = processorRef.getStreamServer();
    if (server == nullptr) return;

    if (server->isRelayConnected() || server->isRelayConnecting())
    {
        server->disconnectRelay();
    }
    else
    {
        const juce::String relayUrl = relayUrlField.getText().trim();
        if (relayUrl.isEmpty()) return;

        processorRef.setRelayUrl (relayUrl);
        server->connectRelay (relayUrl,
                              processorRef.getSessionId(),
                              processorRef.getListenerToken(),
                              processorRef.getStreamName(),
                              processorRef.getStreamPasscode(),
                              (int) processorRef.currentSampleRate,
                              processorRef.getNumChannels());
    }

    updateRelayUI();
}

void PluginEditor::copyShareUrl()
{
    const juce::String url = buildShareUrl();
    if (url.isNotEmpty())
        juce::SystemClipboard::copyTextToClipboard (url);
}
