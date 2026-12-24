#include "AudioEngine.h"
#include <vecLib/vDSP.h>
#include <thread>

namespace
{
constexpr int requestedChannels = 8;
constexpr auto deferGraphUpdate = juce::AudioProcessorGraph::UpdateKind::none;

bool hasValidCodeSignature (const juce::File& bundle, juce::String& detail)
{
    juce::ChildProcess validator;
    juce::StringArray command { "/usr/bin/codesign", "--verify", "--deep", "--strict", bundle.getFullPathName() };
    if (! validator.start (command))
    {
        detail = "Could not start macOS code-signature validation.";
        return false;
    }
    if (! validator.waitForProcessToFinish (5000))
    {
        validator.kill();
        detail = "Code-signature validation timed out.";
        return false;
    }
    detail = validator.readAllProcessOutput().trim();
    return validator.getExitCode() == 0;
}

class PluginWindow final : public juce::DocumentWindow
{
public:
    PluginWindow (const juce::String& title, juce::AudioProcessor& owner)
        : DocumentWindow (title, juce::Colours::black, DocumentWindow::allButtons), processor (owner)
    {
        setUsingNativeTitleBar (true);
        setResizable (true, false);
        setResizeLimits (160, 100, 8192, 8192);
    }

    ~PluginWindow() override { closeButtonPressed(); }

    bool open (const juce::String& geometry, std::function<void(juce::String)> closed, int offset)
    {
        if (processor.getActiveEditor() != nullptr) return false;
        auto* editor = processor.hasEditor() ? processor.createEditorAndMakeActive() : nullptr;
        if (editor == nullptr) editor = new juce::GenericAudioProcessorEditor (processor);
        auto w = juce::jmax (200, editor->getWidth());
        auto h = juce::jmax (120, editor->getHeight());
        if (editor->isResizable())
            setContentOwned (editor, false);
        else
        {
            // Keep fixed-size vendor controls at their intended resolution.
            auto* viewport = new juce::Viewport();
            viewport->setViewedComponent (editor, true);
            setContentOwned (viewport, false);
        }
        if (geometry.isEmpty() || ! restoreWindowStateFromString (geometry))
        {
            auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
            if (display != nullptr)
            {
                w = juce::jmin (w, display->userArea.getWidth() - 60);
                h = juce::jmin (h, display->userArea.getHeight() - 80);
            }
            centreWithSize (w, h);
            setTopLeftPosition (getPosition() + juce::Point<int> (offset, offset));
        }
        onClose = std::move (closed);
        setVisible (true);
        toFront (true);
        return true;
    }

    void closeButtonPressed() override
    {
        if (getContentComponent() == nullptr) return;
        const auto saved = getWindowStateAsString().replace ("fs ", "");
        setVisible (false);
        clearContentComponent();
        if (auto callback = std::exchange (onClose, {})) callback (saved);
    }

    juce::AudioProcessor& processor;
private:
    std::function<void(juce::String)> onClose;
};
}

GainMeterProcessor::GainMeterProcessor (Metering mode) : GainMeterProcessor (juce::AudioChannelSet::stereo(), mode)
{
}

GainMeterProcessor::GainMeterProcessor (const juce::AudioChannelSet& channels, Metering mode)
    : AudioProcessor (BusesProperties().withInput ("Input", channels, true)
                                      .withOutput ("Output", channels, true)),
      metering (mode)
{
}

void GainMeterProcessor::prepareToPlay (double rate, int) { prepare(rate); }

bool GainMeterProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void GainMeterProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    if (buffer.getNumChannels() >= 2)
        process(buffer.getWritePointer(0), buffer.getWritePointer(1), (unsigned) buffer.getNumSamples(), metering == Metering::on);
}

class MasterOutputProcessor final : public GainMeterProcessor
{
public:
    explicit MasterOutputProcessor (int channels)
        : GainMeterProcessor (juce::AudioChannelSet::discreteChannels (channels)), meters ((size_t) channels) {}

    const juce::String getName() const override { return "Master output"; }

    bool isBusesLayoutSupported (const BusesLayout& layout) const override
    {
        return layout.getMainInputChannelSet().size() == (int) meters.size()
            && layout.getMainInputChannelSet() == layout.getMainOutputChannelSet();
    }

    void prepareToPlay (double sampleRate, int) override
    {
        rate = sampleRate > 0.0 ? sampleRate : 48000.0;
        meterBlockFrames = 0;
        faderGain.reset (rate, 0.002);
        faderGain.setCurrentAndTargetValue (targetGain());
        for (auto& meter : meters)
        {
            meter.peak = 0.0f;
            meter.meanSquare = 0.0f;
            meter.clipped = false;
        }
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        const int frames = buffer.getNumSamples();
        if (frames == 0) return;
        faderGain.setTargetValue (targetGain());
        const auto start = faderGain.getCurrentValue();
        const auto end = faderGain.skip (frames);
        if (juce::exactlyEqual (start, end))
        {
            if (! juce::exactlyEqual (start, 1.0f))
                buffer.applyGain (0, frames, start);
        }
        else
            buffer.applyGainRamp (0, frames, start, end);

        if (frames != meterBlockFrames)
        {
            meterBlockFrames = frames;
            peakRelease = (float) std::exp (-frames / (rate * 0.42));
            vuMemory = (float) std::exp (-frames / (rate * 0.13));
        }
        const bool silent = buffer.hasBeenCleared();
        const int count = juce::jmin (buffer.getNumChannels(), (int) meters.size());
        for (int channel = 0; channel < count; ++channel)
        {
            auto& meter = meters[(size_t) channel];
            const auto peak = buffer.getMagnitude (channel, 0, frames);
            float meanSquare = 0.0f;
            if (! silent)
                vDSP_measqv (buffer.getReadPointer (channel), 1, &meanSquare, (vDSP_Length) frames);
            meter.peak = juce::jmax (peak, meter.peak.load() * peakRelease);
            meter.meanSquare = vuMemory * meter.meanSquare.load() + (1.0f - vuMemory) * meanSquare;
            if (peak >= 1.0f)
                meter.clipped = true;
        }
    }

    MasterMeterReading getMeter (int channel) const
    {
        if (! juce::isPositiveAndBelow (channel, (int) meters.size())) return {};
        const auto& meter = meters[(size_t) channel];
        return { meter.peak.load(), std::sqrt (meter.meanSquare.load()), meter.clipped.load() };
    }

    void clearClips()
    {
        for (auto& meter : meters)
            meter.clipped = false;
    }

private:
    float targetGain() const { return muted.load() ? 0.0f : gain.load(); }
    struct ChannelMeter
    {
        std::atomic<float> peak { 0 }, meanSquare { 0 };
        std::atomic<bool> clipped { false };
    };
    std::vector<ChannelMeter> meters;
    juce::SmoothedValue<float> faderGain;
    double rate = 48000.0;
    int meterBlockFrames = 0;
    float peakRelease = 0.0f, vuMemory = 0.0f;
};

RackEngine::RackEngine (bool testMode, juce::File profile, bool hardware)
    : profileDirectory (profile == juce::File() ? workspaceDirectory() : std::move (profile)),
      hardwareOnly (hardware), testing (testMode)
{
    juce::addDefaultFormatsToManager (formatManager);
    racks.reserve (4);
    for (int index = 0; testing && index < 4; ++index)
    {
        RackModel rack;
        rack.id = "channel-" + juce::String (index);
        rack.name = "CORTEX " + juce::String (index + 1);
        rack.colourIndex = index;
        rack.inputPair = ! testing && profileDirectory != workspaceDirectory() ? -1 : index;
        rack.outputPair = index;
        racks.push_back (std::move (rack));
    }

    if (testing)
    {
        initialiseGraph();
        return;
    }
    // An unconfigured bank should not claim the system's default output.
    deviceManager.getAvailableDeviceTypes();
    status = "Choose an input and output";

    restoringState = true;
    console = true;
    initialiseGraph();
    scanPlugins (false);
    if (auto settings = juce::parseXML (getShowFile().getSiblingFile ("devices.xml")))
    {
        const auto input = settings->getStringAttribute ("input");
        const auto output = settings->getStringAttribute ("output");
        selectedInput = input;
        selectedOutput = output;
        previousNonAppInput = settings->getStringAttribute ("previousNonAppInput");
        const auto sampleRate = settings->getDoubleAttribute ("sampleRate");
        const auto bufferSize = settings->getIntAttribute ("bufferSize");
        preferredSampleRate = sampleRate;
        preferredBufferSize = bufferSize;
    }
    restoringState = false;
}

RackEngine::~RackEngine()
{
    saveShow();
    closePluginWindows();
    stopAudio();
    player.setProcessor (nullptr);
    if (! openingDevice) deviceManager.closeAudioDevice();
    deviceResources.reset();
}

juce::StringArray RackEngine::getAudioDeviceNames (bool inputs)
{
    if (openingDevice) return inputs ? cachedInputs : cachedOutputs;
    juce::StringArray names;
    // CoreAudio's device type already rescans on device and stream changes.
    for (auto* type : deviceManager.getAvailableDeviceTypes())
        names.addArray (type->getDeviceNames (inputs));
    names.removeDuplicates (false);
    for (int i = names.size(); --i >= 0;)
        if (names[i].startsWith ("Rack Live Capture ") || names[i].startsWith ("Cortex Capture ")
            || (hardwareOnly && NativeAudioTap::isVirtualDevice (names[i])))
            names.remove (i);
    if (! hardwareOnly)
    {
        const auto members = NativeAudioTap::virtualGroupMembers (inputs);
        if (std::all_of (members.begin(), members.end(), [&] (const auto& member) { return names.contains (member); }))
            names.add (NativeAudioTap::virtualGroupName (inputs));
    }
    if (inputs && ! hardwareOnly)
    {
        const auto captureSources = NativeAudioTap::sources();
        if (captureSources.contains ("Mac Audio"))
        {
            names.add ("Mac Audio");
            if (! configuredApps().empty())
                names.add (NativeAudioTap::appGroupName());
        }
        // Keep old shows usable without listing every helper process as an input.
        if (selectedInput.startsWith ("App Audio | "))
            names.addIfNotAlreadyThere (selectedInput);
    }
    (inputs ? cachedInputs : cachedOutputs) = names;
    return names;
}

juce::String RackEngine::getCurrentDeviceName() const
{
    if (openingDevice) return selectedOutput;
    if (auto* device = deviceManager.getCurrentAudioDevice())
        return device->getName();
    return "No device";
}

juce::StringArray RackEngine::getActiveChannelNames (bool inputs) const
{
    juce::StringArray names;
    if (openingDevice) return names;
    if (auto* device = deviceManager.getCurrentAudioDevice(); running && device != nullptr)
    {
        const auto channels = inputs ? device->getInputChannelNames() : device->getOutputChannelNames();
        const auto active = inputs ? device->getActiveInputChannels() : device->getActiveOutputChannels();
        const auto& selection = inputs ? selectedInput : selectedOutput;
        const auto members = NativeAudioTap::virtualGroupMembers (inputs);
        const bool grouped = selection == NativeAudioTap::virtualGroupName (inputs);
        for (int channel = active.findNextSetBit (0); channel >= 0; channel = active.findNextSetBit (channel + 1))
        {
            if (inputs && isAppGroupSelected() && deviceResources != nullptr
                && (size_t) (channel / 2) < deviceResources->input.activeApps.size())
                names.add (deviceResources->input.activeApps[(size_t) (channel / 2)].name + (channel % 2 == 0 ? " L" : " R"));
            else if (grouped && channel / 2 < members.size())
                names.add (members[channel / 2] + (channel % 2 == 0 ? " L" : " R"));
            else
                names.add (juce::String (channel + 1) + ": " + channels[channel]
                    .replace ("LeftElementName", "Left").replace ("RightElementName", "Right"));
        }
    }
    return names;
}

std::array<int, 2> RackEngine::routeChannels (int route)
{
    if (route < 0) return { -1, -1 };
    if (route >= 200) return { route - 200, route - 199 };
    if (route >= 100) return { route - 100, -1 };
    return { route * 2, route * 2 + 1 };
}

double RackEngine::getSampleRate() const
{
    if (openingDevice) return 0;
    if (auto* device = deviceManager.getCurrentAudioDevice())
        return device->getCurrentSampleRate();
    return 0.0;
}

int RackEngine::getBufferSize() const
{
    if (openingDevice) return 0;
    if (auto* device = deviceManager.getCurrentAudioDevice())
        return device->getCurrentBufferSizeSamples();
    return 0;
}

int RackEngine::getRackLatencySamples (int rackIndex) const
{
    const auto& rack = racks.at ((size_t) rackIndex);
    int total = 0;
    for (int slot = 0; slot < (int) rack.pluginNodes.size(); ++slot)
        if (rack.pluginNodes[(size_t) slot] != nullptr && isPluginEnabled (rackIndex, slot))
            total += rack.pluginNodes[(size_t) slot]->getProcessor()->getLatencySamples();
    return total;
}

bool RackEngine::selectDevice (const juce::String& input, const juce::String& output,
                                      double sampleRate, int bufferSize)
{
    return openDevice (input, output, sampleRate, bufferSize, {});
}

std::vector<AppAudioSource> RackEngine::configuredApps() const
{
    std::vector<AppAudioSource> apps;
    for (const auto& rack : racks)
        if (rack.appAudio.id.isNotEmpty()
            && std::none_of (apps.begin(), apps.end(), [&] (const auto& app) { return app.id == rack.appAudio.id; }))
            apps.push_back (rack.appAudio);
    return apps;
}

bool RackEngine::addAppAudio (const AppAudioSource& source, const juce::String& output)
{
    if (output.isEmpty() || hardwareOnly || source.id.isEmpty()) return false;
    const bool sameOutput = output == selectedOutput;
    return openDevice (NativeAudioTap::appGroupName(), output, sameOutput ? preferredSampleRate : 0.0,
                       sameOutput ? preferredBufferSize : 0, source);
}

bool RackEngine::isAppGroupSelected() const
{
    return selectedInput == NativeAudioTap::appGroupName();
}

int RackEngine::getRackInputRoute (const RackModel& rack) const
{
    if (! isAppGroupSelected())
        return rack.appAudio.id.isEmpty() ? rack.inputPair : -1;
    if (deviceResources == nullptr || rack.appAudio.id.isEmpty())
        return -1;
    const auto& apps = deviceResources->input.activeApps;
    const auto match = std::find_if (apps.begin(), apps.end(), [&] (const auto& app) { return app.id == rack.appAudio.id; });
    return match != apps.end() ? (int) std::distance (apps.begin(), match) : -1;
}

juce::String RackEngine::getAppInputLabel (int index) const
{
    const auto& rack = getRack (index);
    const auto label = rack.appAudio.name.isNotEmpty() ? rack.appAudio.name : rack.appAudio.id;
    return getRackInputRoute (rack) >= 0 && running && ! openingDevice ? label : label + " (offline)";
}

bool RackEngine::openDevice (const juce::String& input, const juce::String& output,
                                   double sampleRate, int bufferSize, const AppAudioSource& appToAdd)
{
    if (openingDevice)
    {
        status = "Waiting for Core Audio to finish the current device change";
        sendChangeMessage();
        return false;
    }
    if (hardwareOnly && (NativeAudioTap::isSource (input) || NativeAudioTap::isVirtualDevice (input)
                         || NativeAudioTap::isVirtualDevice (output)))
    {
        status = "Choose physical audio devices for Live Rack";
        sendChangeMessage();
        return false;
    }
    const bool groupedInput = input == NativeAudioTap::virtualGroupName (true);
    const bool groupedOutput = output == NativeAudioTap::virtualGroupName (false);
    if ((input == output && NativeAudioTap::isVirtualDevice (input))
         || (groupedInput && NativeAudioTap::virtualGroupMembers (true).contains (output))
         || (groupedOutput && NativeAudioTap::virtualGroupMembers (false).contains (input)))
    {
        status = "Choose separate virtual input and output endpoints to avoid feedback";
        sendChangeMessage();
        return false;
    }

    auto pendingResources = std::make_shared<DeviceResources>();
    juce::String error;
    bool inputReady = false;
    if (input == NativeAudioTap::appGroupName())
    {
        auto apps = configuredApps();
        if (appToAdd.id.isNotEmpty()
            && std::none_of (apps.begin(), apps.end(), [&] (const auto& app) { return app.id == appToAdd.id; }))
        {
            if (apps.size() >= 32)
            {
                status = "App Audio supports up to 32 stereo apps per bank.";
                sendChangeMessage();
                return false;
            }
            apps.push_back (appToAdd);
            pendingResources->appToAdd = appToAdd;
        }
        if (std::any_of (apps.begin(), apps.end(), [] (const auto& app) { return app.id == NativeAudioTap::virtualUID; }))
        {
            if (NativeAudioTap::isLoopName (output))
            {
                status = "Choose a physical output for Rack Live Audio Loop to prevent feedback.";
                sendChangeMessage();
                return false;
            }
            if (const auto loopName = NativeAudioTap::installedLoopName(); loopName.isNotEmpty())
                NativeAudioTap::alignVirtualDeviceRates (loopName, output);
        }
        inputReady = pendingResources->input.openApps (apps, error);
        if (inputReady && appToAdd.id.isNotEmpty()
            && std::none_of (pendingResources->input.activeApps.begin(), pendingResources->input.activeApps.end(),
                             [&] (const auto& app) { return app.id == appToAdd.id; }))
        {
            inputReady = false;
            error = "Start playback in " + appToAdd.name + " and try again.";
        }
    }
    else if (groupedInput)
        inputReady = pendingResources->input.openVirtualGroup (true, output, error);
    else
        inputReady = ! NativeAudioTap::isSource (input) || pendingResources->input.open (input, error);
    if (! inputReady || (groupedOutput && ! pendingResources->output.openVirtualGroup (false, input, error)))
    {
        status = error;
        sendChangeMessage();
        return false;
    }
    const auto physicalInput = pendingResources->input.deviceName.isNotEmpty() ? pendingResources->input.deviceName : input;
    const auto physicalOutput = pendingResources->output.deviceName.isNotEmpty() ? pendingResources->output.deviceName : output;
    auto* type = deviceManager.getCurrentDeviceTypeObject();
    if (type != nullptr)
        type->scanForDevices();
    const int inputs = juce::jmin (64, NativeAudioTap::channelCount (physicalInput, true));
    const int outputs = juce::jmin (64, NativeAudioTap::channelCount (physicalOutput, false));
    if (inputs == 0 || outputs == 0)
    {
        status = "Selected input or output is unavailable";
        sendChangeMessage();
        return false;
    }
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.inputDeviceName = physicalInput;
    setup.outputDeviceName = physicalOutput;
    setup.sampleRate = juce::jmax (0.0, sampleRate);
    setup.bufferSize = juce::jmax (0, bufferSize);
    setup.useDefaultInputChannels = false;
    setup.useDefaultOutputChannels = false;
    setup.inputChannels.setRange (0, inputs, true);
    setup.outputChannels.setRange (0, outputs, true);
    beginDeviceChange (setup, input, output, std::move (pendingResources), running && (appToAdd.id.isNotEmpty()
        || (recovery.pending && input == selectedInput && output == selectedOutput)));
    return true;
}

juce::Array<double> RackEngine::getAvailableSampleRates() const
{
    if (! openingDevice)
        if (auto* device = deviceManager.getCurrentAudioDevice())
            return device->getAvailableSampleRates();
    return {};
}

juce::Array<int> RackEngine::getAvailableBufferSizes() const
{
    if (! openingDevice)
        if (auto* device = deviceManager.getCurrentAudioDevice())
            return device->getAvailableBufferSizes();
    return {};
}

bool RackEngine::applyAudioSettings (double sampleRate, int bufferSize)
{
    if (openingDevice || ! running
        || (sampleRate > 0 && ! getAvailableSampleRates().contains (sampleRate))
        || (bufferSize != 0 && ! getAvailableBufferSizes().contains (bufferSize)))
        return false;
    if (std::abs (sampleRate - preferredSampleRate) < 0.5 && bufferSize == preferredBufferSize)
        return true;

    auto setup = deviceManager.getAudioDeviceSetup();
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;
    beginDeviceChange (setup, selectedInput, selectedOutput, deviceResources, true);
    return true;
}

void RackEngine::beginDeviceChange (juce::AudioDeviceManager::AudioDeviceSetup setup,
                                           juce::String input, juce::String output,
                                           std::shared_ptr<DeviceResources> pendingResources, bool keepCurrentOnFailure)
{
    auto fallback = keepCurrentOnFailure ? deviceManager.getAudioDeviceSetup() : setup;
    const auto fallbackRate = keepCurrentOnFailure ? preferredSampleRate : 0.0;
    const auto fallbackSize = keepCurrentOnFailure ? preferredBufferSize : 0;
    const bool restoreRunning = running && keepCurrentOnFailure;
    const auto previousInput = selectedInput;
    const auto previousOutput = selectedOutput;
    if (! keepCurrentOnFailure)
    {
        fallback.sampleRate = 0;
        fallback.bufferSize = 0;
    }
    stopAudio();
    openingDevice = true;
    selectedInput = input;
    selectedOutput = output;
    status = "Connecting " + input + " to " + output;
    auto manager = deviceManagerOwner;
    auto previousResources = deviceResources;
    std::thread ([manager, previousResources, pendingResources, setup, fallback, fallbackRate, fallbackSize,
                  keepCurrentOnFailure, restoreRunning, previousInput, previousOutput, input, output, safe = juce::WeakReference<RackEngine> (this)] () mutable
    {
        if (! keepCurrentOnFailure || setup.inputDeviceName != fallback.inputDeviceName || setup.outputDeviceName != fallback.outputDeviceName)
            NativeAudioTap::alignVirtualDeviceRates (setup.inputDeviceName, setup.outputDeviceName);
        auto openError = manager->setAudioDeviceSetup (setup, true);
        if (auto* device = manager->getCurrentAudioDevice(); openError.isEmpty() && device != nullptr)
        {
            if ((setup.sampleRate > 0 && std::abs (device->getCurrentSampleRate() - setup.sampleRate) > 0.5)
                || (setup.bufferSize > 0 && device->getCurrentBufferSizeSamples() != setup.bufferSize))
                openError = "The devices could not use the requested sample rate or buffer size.";
            if (keepCurrentOnFailure && NativeAudioTap::isSource (input)
                && (device->getActiveInputChannels() != setup.inputChannels
                    || (setup.outputChannels[1] && (!device->getActiveOutputChannels()[0]
                                                    || !device->getActiveOutputChannels()[1]))))
                openError = "Core Audio did not restore the complete stereo route.";
        }

        juce::String recoveredError;
        if (openError.isNotEmpty() && (keepCurrentOnFailure || setup.sampleRate > 0 || setup.bufferSize > 0))
        {
            const auto recovery = manager->setAudioDeviceSetup (fallback, true);
            if (recovery.isEmpty())
            {
                recoveredError = openError;
                openError.clear();
                setup.sampleRate = fallbackRate;
                setup.bufferSize = fallbackSize;
            }
        }

        const bool restored = restoreRunning && recoveredError.isNotEmpty();
        juce::MessageManager::callAsync ([manager, previousResources,
                                         resources = restored ? previousResources : pendingResources, openError, recoveredError,
                                         source = restored ? previousInput : input, destination = restored ? previousOutput : output,
                                         rate = setup.sampleRate, size = setup.bufferSize, safe]
        {
            (void) previousResources;
            if (safe == nullptr)
            {
                manager->closeAudioDevice();
                return;
            }
            safe->finishDeviceChange (openError, source, destination, resources, rate, size);
            if (safe->running && recoveredError.isNotEmpty())
            {
                safe->status += " | Audio change rejected: " + recoveredError;
                safe->sendChangeMessage();
            }
        });
    }).detach();
    sendChangeMessage();
}

void RackEngine::finishDeviceChange (const juce::String& error, const juce::String& input,
                                            const juce::String& output, std::shared_ptr<DeviceResources> pendingResources,
                                            double sampleRate, int bufferSize)
{
    openingDevice = false;
    if (cancelOpen) { disconnect(); return; }
    if (error.isNotEmpty())
    {
        deviceManager.closeAudioDevice();
        deviceResources.reset();
        status = "Device error: " + error;
        sendChangeMessage();
        return;
    }
    auto* active = deviceManager.getCurrentAudioDevice();
    if (active == nullptr || active->getActiveInputChannels().isZero() || active->getActiveOutputChannels().isZero())
    {
        deviceManager.closeAudioDevice();
        deviceResources.reset();
        status = "The audio configuration needs active input and output channels";
        sendChangeMessage();
        return;
    }
    selectedInput = input;
    selectedOutput = output;
    if (pendingResources != deviceResources)
    {
        recovery = {};
    }
    deviceResources = std::move (pendingResources);
    if (! isAppGroupSelected())
        previousNonAppInput = input;
    else if (deviceResources != nullptr && deviceResources->appToAdd.id.isNotEmpty())
    {
        auto source = std::exchange (deviceResources->appToAdd, {});
        RackModel rack;
        rack.id = juce::Uuid().toString();
        rack.name = source.name;
        rack.appAudio = std::move (source);
        rack.inputPair = -1;
        rack.outputPair = 0;
        rack.gain = 1.0f;
        rack.colourIndex = (int) racks.size();
        createChannelNodes (rack);
        racks.push_back (std::move (rack));
    }

    graph->setPlayConfigDetails (active->getActiveInputChannels().countNumberOfSetBits(),
                                active->getActiveOutputChannels().countNumberOfSetBits(),
                                getSampleRate(), getBufferSize());
    configureMasterOutput (graph->getTotalNumOutputChannels());
    rebuildGraph();
    preferredSampleRate = sampleRate;
    preferredBufferSize = bufferSize;
    saveDeviceSettings();
    startAudio();
    sendChangeMessage();
}

void RackEngine::saveDeviceSettings() const
{
    juce::XmlElement settings ("devices");
    settings.setAttribute ("input", selectedInput);
    settings.setAttribute ("output", selectedOutput);
    settings.setAttribute ("sampleRate", preferredSampleRate);
    settings.setAttribute ("bufferSize", preferredBufferSize);
    settings.setAttribute ("previousNonAppInput", previousNonAppInput);
    const auto file = getShowFile().getSiblingFile ("devices.xml");
    if (file.getParentDirectory().createDirectory().wasOk())
        settings.writeTo (file);
}

void RackEngine::initialiseGraph()
{
    graph->clear();
    graph->setPlayConfigDetails (requestedChannels, requestedChannels, 48000.0, 128);
    inputNode = graph->addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
        juce::AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));
    outputNode = graph->addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor> (
        juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));
    configureMasterOutput (requestedChannels);
    for (auto& rack : racks)
        createChannelNodes (rack);
    rebuildGraph();
    player.setProcessor (graph.get());
}

void RackEngine::configureMasterOutput (int channels)
{
    if (masterNode != nullptr && masterProcessor().getTotalNumOutputChannels() == channels)
        return;
    auto processor = std::make_unique<MasterOutputProcessor> (channels);
    if (masterNode != nullptr)
    {
        processor->gain = getMasterGain();
        processor->muted = isMasterMuted();
        graph->removeNode (masterNode->nodeID, deferGraphUpdate);
    }
    masterNode = graph->addNode (std::move (processor), std::nullopt, deferGraphUpdate);
}

MasterOutputProcessor& RackEngine::masterProcessor() const
{
    return *static_cast<MasterOutputProcessor*> (masterNode->getProcessor());
}

float RackEngine::getMasterGain() const { return masterProcessor().gain.load(); }
bool RackEngine::isMasterMuted() const { return masterProcessor().muted.load(); }
void RackEngine::setMasterGain (float gain) { masterProcessor().gain = juce::jlimit (0.0f, 2.0f, gain); }

void RackEngine::setMasterMuted (bool muted)
{
    masterProcessor().muted = muted;
    saveShow();
    sendChangeMessage();
}

MasterMeterReading RackEngine::getMasterMeter (int channel) const
{
    return running ? masterProcessor().getMeter (channel) : MasterMeterReading {};
}

void RackEngine::clearMasterClips() { masterProcessor().clearClips(); }

void RackEngine::createChannelNodes (RackModel& rack)
{
    rack.busInput = graph->addNode (std::make_unique<GainMeterProcessor>(console ? GainMeterProcessor::Metering::off : GainMeterProcessor::Metering::on), std::nullopt, deferGraphUpdate);
    rack.meterNode = graph->addNode (std::make_unique<GainMeterProcessor>(), std::nullopt, deferGraphUpdate);
    for (auto& send : rack.sends)
        send.node = graph->addNode (std::make_unique<GainMeterProcessor> (GainMeterProcessor::Metering::off), std::nullopt, deferGraphUpdate);
}

bool RackEngine::startAudio()
{
    if (running)
        return true;
    if (deviceManager.getCurrentAudioDevice() == nullptr)
    {
        status = "No audio device is open";
        sendChangeMessage();
        return false;
    }
    deviceManager.addAudioCallback (&player);
    running = true;
    status = juce::String (getSampleRate() / 1000.0, 1) + " kHz | "
        + juce::String (getBufferSize()) + " samples | Audio running";
    sendChangeMessage();
    return true;
}

void RackEngine::stopAudio()
{
    if (running)
        deviceManager.removeAudioCallback (&player);
    running = false;
    status = "Audio stopped";
    sendChangeMessage();
}

void RackEngine::rebuildGraph()
{
    if (inputNode == nullptr || outputNode == nullptr || masterNode == nullptr)
        return;
    for (const auto& connection : graph->getConnections())
        graph->removeConnection (connection, deferGraphUpdate);

    const int outputs = graph->getTotalNumOutputChannels();
    if (!console) for (int channel = 0; channel < outputs; ++channel)
        graph->addConnection ({ { masterNode->nodeID, channel }, { outputNode->nodeID, channel } }, deferGraphUpdate);

    for (auto& rack : racks)
    {
        if (rack.meterNode == nullptr)
            continue;
        auto source = rack.busInput->nodeID;
        auto sourceChannels = routeChannels (getRackInputRoute (rack));
        const auto destinations = routeChannels (rack.outputPair);
        if (sourceChannels[1] < 0)
            sourceChannels[1] = sourceChannels[0];
        if (! rack.isAux)
            for (int side = 0; side < 2; ++side)
                if (juce::isPositiveAndBelow (sourceChannels[(size_t) side], graph->getTotalNumInputChannels()))
                    graph->addConnection ({ { inputNode->nodeID, sourceChannels[(size_t) side] }, { source, side } }, deferGraphUpdate);
        for (size_t slot = 0; slot < rack.pluginNodes.size(); ++slot)
        {
            if (rack.pluginDisabled[slot] || rack.pluginNodes[slot] == nullptr)
                continue;
            const auto& plugin = rack.pluginNodes[slot];
            const auto inputCount = plugin->getProcessor()->getTotalNumInputChannels();
            if (inputCount > 0)
                graph->addConnection ({ { source, 0 }, { plugin->nodeID, 0 } }, deferGraphUpdate);
            if (inputCount > 1)
                graph->addConnection ({ { source, 1 }, { plugin->nodeID, 1 } }, deferGraphUpdate);
            source = plugin->nodeID;
        }
        graph->addConnection ({ { source, 0 }, { rack.meterNode->nodeID, 0 } }, deferGraphUpdate);
        graph->addConnection ({ { source, 1 }, { rack.meterNode->nodeID, 1 } }, deferGraphUpdate);
        for (int side = 0; side < 2; ++side)
            if (soloAllows ((int) (&rack - racks.data()), true)
                && juce::isPositiveAndBelow (destinations[(size_t) side], outputs))
                graph->addConnection ({ { rack.meterNode->nodeID, side },
                    { console ? (&rack != &racks.back() ? racks.back().busInput->nodeID : outputNode->nodeID) : masterNode->nodeID,
                      destinations[(size_t) side] } }, deferGraphUpdate);
        for (auto& send : rack.sends)
        {
            if (! send.enabled) continue;
            const auto target = std::find_if (racks.begin(), racks.end(), [&] (const auto& channel)
            {
                return channel.isAux && channel.id == send.target;
            });
            if (target == racks.end() || send.node == nullptr) continue;
            static_cast<GainMeterProcessor*> (send.node->getProcessor())->gain = send.gain;
            for (int side = 0; side < 2; ++side)
            {
                graph->addConnection ({ { console ? source : rack.meterNode->nodeID, side }, { send.node->nodeID, side } }, deferGraphUpdate);
                graph->addConnection ({ { send.node->nodeID, side }, { target->busInput->nodeID, side } }, deferGraphUpdate);
            }
        }
    }
    if (running)
        graph->rebuild();
    else
        graph->prepareToPlay (getSampleRate() > 0 ? getSampleRate() : 48000.0,
                             getBufferSize() > 0 ? getBufferSize() : 128);
    applyMuteAndSolo();
}

void RackEngine::setPan (int index, float value)
{
    auto& rack = racks.at ((size_t) index);
    rack.pan = juce::jlimit (-1.0f, 1.0f, value);
    static_cast<GainMeterProcessor*> (rack.meterNode->getProcessor())->pan = rack.pan;
}

void RackEngine::setName (int index, const juce::String& value)
{
    if (value.trim().isEmpty()) return;
    racks.at ((size_t) index).name = value.trim();
    saveShow();
    sendChangeMessage();
}

int RackEngine::addChannel (bool aux)
{
    RackModel rack;
    rack.id = juce::Uuid().toString();
    const juce::String prefix = aux ? "Aux " : "CORTEX ";
    int number = 1;
    do
    {
        rack.name = prefix + juce::String (number++);
    }
    while (std::any_of (racks.begin(), racks.end(), [&] (const auto& r) { return r.name.equalsIgnoreCase (rack.name); }));
    rack.isAux = aux;
    while (std::any_of (racks.begin(), racks.end(), [&] (const auto& r) { return r.colourIndex == rack.colourIndex; }))
        ++rack.colourIndex;
    rack.inputPair = -1;
    rack.outputPair = 0;
    rack.gain = 1.0f;
    createChannelNodes (rack);
    racks.push_back (std::move (rack));
    rebuildGraph();
    return (int) racks.size() - 1;
}

void RackEngine::removeChannelNodes (RackModel& rack)
{
    for (const auto& node : rack.pluginNodes)
        if (node != nullptr) graph->removeNode (node->nodeID, deferGraphUpdate);
    for (const auto& send : rack.sends)
        graph->removeNode (send.node->nodeID, deferGraphUpdate);
    graph->removeNode (rack.busInput->nodeID, deferGraphUpdate);
    graph->removeNode (rack.meterNode->nodeID, deferGraphUpdate);
}

void RackEngine::moveChannel (const juce::String& sourceID, const juce::String& targetID)
{
    const auto find = [&] (const auto& id)
    {
        return std::find_if (racks.begin(), racks.end(), [&] (const auto& rack) { return rack.id == id; });
    };
    const auto source = find (sourceID), target = find (targetID);
    if (source == racks.end() || target == racks.end() || source == target) return;
    // Console sends are indexed in return order. Move their existing nodes
    // with the return so the next knob edit still controls the same target.
    if (console && source->isAux && target->isAux)
        for (auto& rack : racks)
        {
            auto& sends = rack.sends;
            auto byId = [&] (const auto& id) {
                return std::find_if (sends.begin(), sends.end(), [&] (const auto& send) { return send.target == id; });
            };
            auto from = byId (sourceID), to = byId (targetID);
            if (from == sends.end() || to == sends.end()) continue;
            if (from < to) std::rotate (from, from + 1, to + 1);
            else std::rotate (to, from, from + 1);
        }
    if (source < target)
        std::rotate (source, source + 1, target + 1);
    else
        std::rotate (target, source, source + 1);

    // Routes are attached to graph nodes and stable channel IDs, so reordering
    // changes the show layout without rebuilding or restarting the audio graph.
    saveShow();
    sendChangeMessage();
}

void RackEngine::removeChannel (const juce::String& id)
{
    const auto channel = std::find_if (racks.begin(), racks.end(), [&] (const auto& rack) { return rack.id == id; });
    if (channel == racks.end())
        return;

    if (!console && openingDevice && channel->appAudio.id.isNotEmpty()) return;
    closePluginWindows();
    if (channel->isAux)
        for (auto& rack : racks)
        {
            auto& sends = rack.sends;
            sends.erase (std::remove_if (sends.begin(), sends.end(), [&] (const auto& send)
            {
                if (send.target != id) return false;
                graph->removeNode (send.node->nodeID, deferGraphUpdate);
                return true;
            }), sends.end());
        }
    const bool appChanged = channel->appAudio.id.isNotEmpty();
    if (appChanged) captureWatches.erase (channel->appAudio.id);
    removeChannelNodes (*channel);
    racks.erase (channel);
    rebuildGraph();
    // Rack Live owns selected-app capture and never falls back to whole-Mac capture.
    if (appChanged && !console)
        refreshAppAudioRoutes();
}

void RackEngine::systemDidWake()
{
    if (running && NativeAudioTap::isSource (selectedInput))
    {
        recovery.wake (juce::Time::getMillisecondCounter());
        lastCaptureRetry = 0;
    }
}

void RackEngine::checkAppCapture (const std::vector<AppAudioProcessState>& playing)
{
    if (!running || openingDevice || selectedOutput.isEmpty() || ! NativeAudioTap::isSource (selectedInput)) return;

    const auto now = juce::Time::getMillisecondCounter();
    const bool canRetry = lastCaptureRetry == 0 || now - lastCaptureRetry >= 10000;
    // A stale stereo tap may still deliver one side with unchanged process IDs.
    // Recreate the aggregate once after wake or extended inactivity. Never infer
    // a broken tap from stereo balance (hard-panned material is legitimate).
    const bool activeSource = ! isAppGroupSelected() || std::any_of (racks.begin(), racks.end(), [&] (const auto& rack)
    {
        const auto& id = rack.appAudio.id;
        return id == NativeAudioTap::virtualUID || (id.isNotEmpty() &&
            std::any_of (playing.begin(), playing.end(), [&] (const auto& app) { return app.source.id == id; }));
    });
    if (recovery.due (now, activeSource) && canRetry && NativeAudioTap::channelCount (selectedOutput, false) >= 2)
    {
        lastCaptureRetry = now;
        selectDevice (selectedInput, selectedOutput, preferredSampleRate, preferredBufferSize);
        return;
    }
    if (recovery.pending || ! isAppGroupSelected()) return;
    for (const auto& rack : racks)
    {
        if (rack.appAudio.id.isEmpty()) continue;
        const auto& id = rack.appAudio.id;
        auto& watch = captureWatches[id];
        const auto active = std::find_if (playing.begin(), playing.end(), [&] (const auto& app) { return app.source.id == id; });
        if (active == playing.end())
        {
            watch = {};
            continue;
        }

        const auto* meter = static_cast<const GainMeterProcessor*> (rack.meterNode->getProcessor());
        const bool hasSignal = running && juce::jmax (meter->preLeft.load(), meter->preRight.load()) > 0.00001f;
        if (hasSignal)
            watch = {};
        else
            watch.silentPolls = juce::jmin (watch.silentPolls + 1, 2);

        bool newPlayback = ! running || deviceResources == nullptr;
        if (! newPlayback)
        {
            const auto& attached = deviceResources->input.attachedPlayingProcesses;
            const auto match = std::find_if (attached.begin(), attached.end(),
                                             [&] (const auto& app) { return app.source.id == id; });
            newPlayback = match == attached.end() || match->stereoOutput != active->stereoOutput
                || std::any_of (active->processes.begin(), active->processes.end(),
                [&] (auto process) { return ! match->processes.contains (process); });
        }

        // Some players keep the same process while switching playback engines. In
        // that case, try reattaching once after sustained silence on an active output.
        const bool stalled = watch.silentPolls >= 2 && ! watch.retriedSilence;
        if (canRetry && (newPlayback || stalled))
        {
            lastCaptureRetry = now;
            if (! hasSignal) watch.retriedSilence = true;
            addAppAudio (rack.appAudio, selectedOutput);
            return;
        }
    }
}

void RackEngine::refreshAppAudioRoutes()
{
    if (! isAppGroupSelected() || openingDevice) return;
    if (! configuredApps().empty() && selectDevice (selectedInput, selectedOutput, preferredSampleRate, preferredBufferSize))
        return;

    // Release the old taps even if none of the remaining apps are currently playing.
    stopAudio();
    deviceManager.closeAudioDevice();
    deviceResources.reset();
    selectedInput.clear();
    saveDeviceSettings();
    if (previousNonAppInput.isNotEmpty() && selectDevice (previousNonAppInput, selectedOutput))
        return;
    status = "App capture stopped. Start playback and add or refresh App Audio.";
    sendChangeMessage();
}

bool RackEngine::sendWouldCycle (int source, const juce::String& target) const
{
    // A disabled send still reserves its route so re-enabling it cannot create feedback.
    return channelReaches (target, racks[(size_t) source].id, true);
}

bool RackEngine::channelReaches (const juce::String& from, const juce::String& target, bool includeDisabled) const
{
    juce::StringArray visited;
    std::function<bool(const juce::String&)> reachesSource = [&] (const juce::String& id)
    {
        if (id == target) return true;
        if (visited.contains (id)) return false;
        visited.add (id);
        for (const auto& rack : racks)
            if (rack.id == id)
                for (const auto& send : rack.sends)
                    if ((send.enabled || includeDisabled) && reachesSource (send.target)) return true;
        return false;
    };
    return reachesSource (from);
}

bool RackEngine::soloAllows (int index, bool physicalOutput) const
{
    const auto& rack = racks[(size_t) index];
    bool anySolo = false;
    for (const auto& solo : racks)
    {
        if (! solo.soloed) continue;
        anySolo = true;
        if (channelReaches (solo.id, rack.id)) return true;
        if (! physicalOutput && channelReaches (rack.id, solo.id)) return true;
    }
    return ! anySolo;
}

bool RackEngine::setSend (int source, int slot, const juce::String& target, juce::String& error)
{
    auto& rack = racks.at ((size_t) source);
    const auto destination = std::find_if (racks.begin(), racks.end(), [&] (const auto& r) { return r.isAux && r.id == target; });
    if (destination == racks.end() || sendWouldCycle (source, target))
    {
        error = "This send would create a feedback loop or targets an unavailable aux.";
        return false;
    }
    if (slot < 0) return false;
    while (slot >= (int) rack.sends.size())
    {
        SendModel send;
        send.node = graph->addNode (std::make_unique<GainMeterProcessor> (GainMeterProcessor::Metering::off), std::nullopt, deferGraphUpdate);
        rack.sends.push_back (std::move (send));
    }
    rack.sends[(size_t) slot].target = target;
    rebuildGraph();
    return true;
}

void RackEngine::setSendEnabled (int source, int slot, bool enabled)
{
    auto& send = racks.at ((size_t) source).sends.at ((size_t) slot);
    if (send.enabled == enabled) return;
    send.enabled = enabled;
    rebuildGraph();
}

void RackEngine::setSendGain (int source, int slot, float value)
{
    auto& send = racks.at ((size_t) source).sends.at ((size_t) slot);
    send.gain = juce::jlimit (0.0f, 2.0f, value);
    static_cast<GainMeterProcessor*> (send.node->getProcessor())->gain = send.gain;
}

void RackEngine::removeSend (int source, int slot)
{
    auto& sends = racks.at ((size_t) source).sends;
    if (! juce::isPositiveAndBelow (slot, (int) sends.size())) return;
    graph->removeNode (sends[(size_t) slot].node->nodeID, deferGraphUpdate);
    sends.erase (sends.begin() + slot);
    rebuildGraph();
}

void RackEngine::setInputPair (int rack, int pair) { racks.at ((size_t) rack).inputPair = pair; rebuildGraph(); saveShow(); }
void RackEngine::setOutputPair (int rack, int pair) { racks.at ((size_t) rack).outputPair = pair; rebuildGraph(); saveShow(); }
void RackEngine::setGain (int rack, float value)
{
    auto& model = racks.at ((size_t) rack);
    model.gain = value;
    if (auto* meter = dynamic_cast<GainMeterProcessor*> (model.meterNode->getProcessor()))
        meter->gain = value;
}
void RackEngine::setMute (int rack, bool value) { racks.at ((size_t) rack).muted = value; applyMuteAndSolo(); }
void RackEngine::setSolo (int rack, bool value) { racks.at ((size_t) rack).soloed = value; rebuildGraph(); }

void RackEngine::setRecallSafe (int rack, bool value)
{
    racks.at ((size_t) rack).recallSafe = value;
    saveShow();
    sendChangeMessage();
}

void RackEngine::applyMuteAndSolo()
{
    for (auto& rack : racks)
        if (auto* meter = dynamic_cast<GainMeterProcessor*> (rack.meterNode->getProcessor()))
        {
            meter->gain = rack.gain;
            meter->pan = rack.pan;
            meter->muted = rack.muted || ! soloAllows ((int) (&rack - racks.data()), false);
        }
    if (! restoringState)
        saveShow();
    sendChangeMessage();
}

void RackEngine::scanPlugins (bool fullScan)
{
    knownPlugins.clear();
    pluginScanReport.clear();
    if (auto* app = juce::JUCEApplicationBase::getInstance(); app && app->getCommandLineParameters().contains("--check")) return;
    const auto cache = workspaceDirectory().getChildFile ("plugins.xml");
    if (! fullScan)
        if (auto xml = juce::parseXML (cache))
            knownPlugins.recreateFromXml (*xml);

    if (!fullScan) return;
    juce::Array<juce::File> candidates {
        juce::File ("/Library/Audio/Plug-Ins/VST3/SGear.vst3"),
        juce::File ("/Library/Audio/Plug-Ins/Components/SGearAU2.component")
    };
    if (fullScan)
    {
        const auto userLibrary = juce::File::getSpecialLocation (juce::File::userHomeDirectory)
            .getChildFile ("Library/Audio/Plug-Ins/VST3");
        for (const auto& directory : { juce::File ("/Library/Audio/Plug-Ins/VST3"), userLibrary })
            for (const auto& bundle : directory.findChildFiles (juce::File::findDirectories, true, "*.vst3"))
                candidates.addIfNotAlreadyThere (bundle);
    }
    int rejected = 0;
    for (auto* format : formatManager.getFormats())
    {
        for (const auto& candidate : candidates)
        {
            const auto isVst3 = candidate.hasFileExtension ("vst3");
            if (! candidate.exists() || (isVst3 != format->getName().containsIgnoreCase ("VST3")))
                continue;
            juce::String signatureDetail;
            if (! hasValidCodeSignature (candidate, signatureDetail))
            {
                ++rejected;
                continue;
            }
            juce::OwnedArray<juce::PluginDescription> found;
            format->findAllTypesForFile (found, candidate.getFullPathName());
            for (auto* description : found)
                knownPlugins.addType (*description);
        }
    }
    pluginScanReport = juce::String (knownPlugins.getNumTypes()) + " plug-in types found";
    if (rejected > 0)
        pluginScanReport += " | " + juce::String (rejected) + " failed signature checks";
    if (fullScan)
    {
        cache.getParentDirectory().createDirectory();
        if (auto xml = knownPlugins.createXml())
            xml->writeTo (cache);
        if (showLoadFailed && ! running)
            loadShow();
    }
    sendChangeMessage();
}

bool RackEngine::addPlugin (int rackIndex, const juce::PluginDescription& description, juce::String& error)
{
    const auto& slots = racks.at ((size_t) rackIndex).pluginNodes;
    const auto empty = std::find (slots.begin(), slots.end(), nullptr);
    if (empty == slots.end())
    {
        error = "Each rack supports up to eight plug-in slots.";
        return false;
    }
    return insertPlugin (rackIndex, (int) std::distance (slots.begin(), empty), description, error);
}

bool RackEngine::insertPlugin (int rackIndex, int slot, const juce::PluginDescription& description, juce::String& error)
{
    if (! juce::isPositiveAndBelow (slot, 8)) return false;
    auto instance = formatManager.createPluginInstance (description,
                                                        getSampleRate() > 0 ? getSampleRate() : 48000.0,
                                                        getBufferSize() > 0 ? getBufferSize() : 128,
                                                        error);
    if (instance == nullptr)
        return false;
    auto node = graph->addNode (std::move (instance), std::nullopt, deferGraphUpdate);
    if (node == nullptr)
    {
        error = "The plug-in could not be added to the audio graph.";
        return false;
    }
    auto& rack = racks.at ((size_t) rackIndex);
    closePluginWindows();
    if (rack.pluginNodes[(size_t) slot] != nullptr)
        graph->removeNode (rack.pluginNodes[(size_t) slot]->nodeID, deferGraphUpdate);
    rack.pluginNodes[(size_t) slot] = node;
    rack.pluginBypassed[(size_t) slot] = false;
    rack.pluginDisabled[(size_t) slot] = false;
    rebuildGraph();
    smoothInsertEdit(rack);
    saveShow();
    sendChangeMessage();
    return true;
}

void RackEngine::removePlugin (int rackIndex, int slot)
{
    auto& plugins = racks.at ((size_t) rackIndex).pluginNodes;
    if (! juce::isPositiveAndBelow (slot, (int) plugins.size()) || plugins[(size_t) slot] == nullptr) return;
    closePluginWindows();
    graph->removeNode (plugins[(size_t) slot]->nodeID, deferGraphUpdate);
    plugins[(size_t) slot] = nullptr;
    auto& rack = racks.at ((size_t) rackIndex);
    rack.pluginBypassed[(size_t) slot] = false;
    rack.pluginDisabled[(size_t) slot] = false;
    rebuildGraph();
    saveShow();
    sendChangeMessage();
}

void RackEngine::movePlugin (int rackIndex, int slot, int delta)
{
    movePluginTo (rackIndex, slot, slot + delta);
}

void RackEngine::movePluginTo (int rackIndex, int fromSlot, int toSlot)
{
    auto& rack = racks.at ((size_t) rackIndex);
    auto& plugins = rack.pluginNodes;
    if (! juce::isPositiveAndBelow (fromSlot, (int) plugins.size())
        || ! juce::isPositiveAndBelow (toSlot, (int) plugins.size())
        || fromSlot == toSlot)
        return;
    const int step = fromSlot < toSlot ? 1 : -1;
    for (int position = fromSlot; position != toSlot; position += step)
    {
        std::swap (plugins[(size_t) position], plugins[(size_t) (position + step)]);
        std::swap (rack.pluginBypassed[(size_t) position], rack.pluginBypassed[(size_t) (position + step)]);
        std::swap (rack.pluginDisabled[(size_t) position], rack.pluginDisabled[(size_t) (position + step)]);
    }
    rebuildGraph();
    saveShow();
    sendChangeMessage();
}

void RackEngine::setPluginBypassed (int rackIndex, int slot, bool bypassed)
{
    auto& rack = racks.at ((size_t) rackIndex);
    if (! juce::isPositiveAndBelow (slot, (int) rack.pluginNodes.size()) || rack.pluginNodes[(size_t) slot] == nullptr) return;
    rack.pluginBypassed[(size_t) slot] = bypassed;
    applyPluginSlotState (rack, slot);
    saveShow();
    sendChangeMessage();
}

void RackEngine::setPluginEnabled (int rackIndex, int slot, bool enabled)
{
    auto& rack = racks.at ((size_t) rackIndex);
    if (! juce::isPositiveAndBelow (slot, (int) rack.pluginNodes.size()) || rack.pluginNodes[(size_t) slot] == nullptr) return;
    rack.pluginDisabled[(size_t) slot] = ! enabled;
    applyPluginSlotState (rack, slot);
    rebuildGraph();
    saveShow();
    sendChangeMessage();
}

bool RackEngine::isPluginBypassed (int rackIndex, int slot) const
{
    const auto& rack = racks.at ((size_t) rackIndex);
    return juce::isPositiveAndBelow (slot, (int) rack.pluginBypassed.size()) && rack.pluginBypassed[(size_t) slot];
}

bool RackEngine::isPluginEnabled (int rackIndex, int slot) const
{
    const auto& rack = racks.at ((size_t) rackIndex);
    return ! juce::isPositiveAndBelow (slot, (int) rack.pluginDisabled.size()) || ! rack.pluginDisabled[(size_t) slot];
}

void RackEngine::applyPluginSlotState (RackModel& rack, int slot)
{
    if (! juce::isPositiveAndBelow (slot, (int) rack.pluginNodes.size()) || rack.pluginNodes[(size_t) slot] == nullptr) return;
    auto* processor = rack.pluginNodes[(size_t) slot]->getProcessor();
    const auto bypassed = rack.pluginBypassed[(size_t) slot];
    const auto disabled = rack.pluginDisabled[(size_t) slot];
    processor->suspendProcessing (disabled);
    rack.pluginNodes[(size_t) slot]->setBypassed (bypassed);
}

juce::DocumentWindow* RackEngine::togglePluginEditor (int rackIndex, int slot, const juce::String& geometry, std::function<void(juce::String)> onClose)
{
    auto& rack = getRack (rackIndex);
    if (! juce::isPositiveAndBelow (slot, (int) rack.pluginNodes.size())) return nullptr;
    auto node = rack.pluginNodes[(size_t) slot];
    if (! node) return nullptr;
    auto& processor = *node->getProcessor();
    PluginWindow* target = nullptr;
    int visible = 0;
    for (auto* item : pluginWindows)
    {
        auto* window = static_cast<PluginWindow*> (item);
        if (&window->processor == &processor) target = window;
        if (window->isVisible()) ++visible;
    }
    if (target != nullptr && target->getContentComponent() != nullptr)
    {
        if (target->isMinimised()) { target->setMinimised (false); target->toFront (true); }
        else target->closeButtonPressed();
        return target;
    }
    if (target == nullptr)
    {
        const auto title = rack.name + "  /  " + juce::String (slot + 1) + "  " + processor.getName();
        target = new PluginWindow (title, processor);
        pluginWindows.add (target);
    }
    return target->open (geometry, std::move (onClose), 22 * (visible % 5)) ? target : nullptr;
}

float RackEngine::getPeak (int rack, int channel) const
{
    const auto& model = racks.at ((size_t) rack);
    if (auto* meter = dynamic_cast<GainMeterProcessor*> (model.meterNode->getProcessor()))
        return channel == 0 ? meter->peakLeft.load() : meter->peakRight.load();
    return 0.0f;
}

juce::var RackEngine::captureState() const
{
    auto root = new juce::DynamicObject();
    root->setProperty ("masterGain", getMasterGain());
    root->setProperty ("masterMuted", isMasterMuted());
    juce::Array<juce::var> rackArray;
    for (const auto& rack : racks)
    {
        auto object = new juce::DynamicObject();
        object->setProperty ("id", rack.id);
        object->setProperty ("isAux", rack.isAux);
        if (rack.appAudio.id.isNotEmpty())
        {
            object->setProperty ("appAudioID", rack.appAudio.id);
            object->setProperty ("appAudioName", rack.appAudio.name);
        }
        object->setProperty ("colourIndex", rack.colourIndex);
        object->setProperty ("name", rack.name);
        object->setProperty ("inputPair", rack.inputPair);
        object->setProperty ("outputPair", rack.outputPair);
        object->setProperty ("gain", rack.gain);
        object->setProperty ("pan", rack.pan);
        object->setProperty ("muted", rack.muted);
        object->setProperty ("soloed", rack.soloed);
        object->setProperty ("recallSafe", rack.recallSafe);
        juce::Array<juce::var> sends;
        for (const auto& send : rack.sends)
        {
            auto value = new juce::DynamicObject();
            value->setProperty ("target", send.target);
            value->setProperty ("gain", send.gain);
            value->setProperty ("enabled", send.enabled);
            sends.add (value);
        }
        object->setProperty ("sends", sends);
        juce::Array<juce::var> plugins;
        for (int slot = 0; slot < (int) rack.pluginNodes.size(); ++slot)
        {
            const auto& node = rack.pluginNodes[(size_t) slot];
            if (node == nullptr)
            {
                plugins.add (juce::var());
                continue;
            }
            juce::PluginDescription description;
            if (auto* instance = dynamic_cast<juce::AudioPluginInstance*> (node->getProcessor()))
                instance->fillInPluginDescription (description);
            juce::MemoryBlock state;
            node->getProcessor()->getStateInformation (state);
            auto plugin = new juce::DynamicObject();
            plugin->setProperty ("name", description.name);
            plugin->setProperty ("format", description.pluginFormatName);
            plugin->setProperty ("identifier", description.fileOrIdentifier);
            plugin->setProperty ("uid", description.uniqueId);
            plugin->setProperty ("state", state.toBase64Encoding());
            plugin->setProperty ("bypassed", juce::isPositiveAndBelow (slot, (int) rack.pluginBypassed.size()) && rack.pluginBypassed[(size_t) slot]);
            plugin->setProperty ("disabled", juce::isPositiveAndBelow (slot, (int) rack.pluginDisabled.size()) && rack.pluginDisabled[(size_t) slot]);
            plugins.add (plugin);
        }
        object->setProperty ("plugins", plugins);
        rackArray.add (object);
    }
    root->setProperty ("racks", rackArray);
    return root;
}

bool RackEngine::restoreState (const juce::var& state, juce::String& error, bool respectRecallSafe)
{
    const juce::ScopedValueSetter<bool> restoreGuard (restoringState, true);
    auto* root = state.getDynamicObject();
    if (root == nullptr || ! root->hasProperty ("racks")) { error = "Invalid snapshot"; return false; }
    const auto rackArray = root->getProperty ("racks").getArray();
    if (rackArray == nullptr) { error = "Invalid channel list"; return false; }
    if (respectRecallSafe)
        for (size_t index = 0; index < racks.size(); ++index)
        {
            const auto& current = racks[index];
            if (! current.recallSafe) continue;
            auto* saved = index < (size_t) rackArray->size() ? (*rackArray)[(int) index].getDynamicObject() : nullptr;
            if (saved != nullptr)
            {
                const auto savedID = saved->hasProperty ("id") ? saved->getProperty ("id").toString()
                                                              : "channel-" + juce::String ((int) index);
                if (savedID == current.id) continue;
            }
            error = "Turn off channel Recall Safe before recalling a snapshot that moves or removes a protected channel.";
            return false;
        }

    struct PendingRack
    {
        RackModel model;
        std::array<std::unique_ptr<juce::AudioPluginInstance>, 8> instances;
    };
    std::vector<PendingRack> pending ((size_t) rackArray->size());
    const auto availablePluginTypes = knownPlugins.getTypes();
    for (int rackIndex = 0; rackIndex < rackArray->size(); ++rackIndex)
    {
        if (respectRecallSafe && juce::isPositiveAndBelow (rackIndex, (int) racks.size()) && racks[(size_t) rackIndex].recallSafe)
            continue;
        auto* object = rackArray->getReference (rackIndex).getDynamicObject();
        if (object == nullptr) { error = "Invalid rack in snapshot"; return false; }
        auto& entry = pending[(size_t) rackIndex];
        auto& rack = entry.model;
        rack.id = object->hasProperty ("id") ? object->getProperty ("id").toString() : "channel-" + juce::String (rackIndex);
        rack.isAux = (bool) object->getProperty ("isAux");
        if (! rack.isAux)
            rack.appAudio = { object->getProperty ("appAudioID").toString(), object->getProperty ("appAudioName").toString() };
        rack.colourIndex = juce::jmax (0, object->hasProperty ("colourIndex") ? (int) object->getProperty ("colourIndex") : rackIndex);
        rack.name = object->getProperty ("name").toString();
        rack.inputPair = (int) object->getProperty ("inputPair");
        rack.outputPair = (int) object->getProperty ("outputPair");
        rack.gain = (float) object->getProperty ("gain");
        rack.pan = juce::jlimit (-1.0f, 1.0f, (float) object->getProperty ("pan"));
        rack.muted = (bool) object->getProperty ("muted");
        rack.soloed = (bool) object->getProperty ("soloed");
        rack.recallSafe = ! respectRecallSafe && (bool) object->getProperty ("recallSafe");
        if (auto* sends = object->getProperty ("sends").getArray())
            for (const auto& sendValue : *sends)
                if (auto* send = sendValue.getDynamicObject())
                    rack.sends.push_back ({ send->getProperty ("target").toString(),
                        juce::jlimit (0.0f, 2.0f, (float) send->getProperty ("gain")),
                        ! send->hasProperty ("enabled") || (bool) send->getProperty ("enabled"), nullptr });
        if (auto* pluginArray = object->getProperty ("plugins").getArray())
            for (int slot = 0; slot < juce::jmin (8, pluginArray->size()); ++slot)
            {
                const auto& pluginValue = pluginArray->getReference (slot);
                if (pluginValue.isVoid()) continue;
                auto* pluginObject = pluginValue.getDynamicObject();
                if (pluginObject == nullptr) { error = "Invalid plug-in in snapshot"; return false; }
                const auto identifier = pluginObject->getProperty ("identifier").toString();
                const auto uid = (int) pluginObject->getProperty ("uid");
                const auto match = std::find_if (availablePluginTypes.begin(), availablePluginTypes.end(), [&] (const auto& type)
                {
                    return type.fileOrIdentifier == identifier && type.uniqueId == uid;
                });
                if (match == availablePluginTypes.end()) { error = "A saved plug-in is unavailable: " + identifier; return false; }
                juce::String loadError;
                auto instance = formatManager.createPluginInstance (*match, getSampleRate() > 0 ? getSampleRate() : 48000.0,
                                                                    getBufferSize() > 0 ? getBufferSize() : 128, loadError);
                if (instance == nullptr) { error = loadError; return false; }
                juce::MemoryBlock pluginState;
                pluginState.fromBase64Encoding (pluginObject->getProperty ("state").toString());
                instance->setStateInformation (pluginState.getData(), (int) pluginState.getSize());
                entry.instances[(size_t) slot] = std::move (instance);
                rack.pluginBypassed[(size_t) slot] = (bool) pluginObject->getProperty ("bypassed");
                rack.pluginDisabled[(size_t) slot] = (bool) pluginObject->getProperty ("disabled");
            }
    }
    // Validate send endpoints and cycles before touching the active graph.
    std::vector<RackModel> routing;
    for (size_t index = 0; index < pending.size(); ++index)
        routing.push_back (respectRecallSafe && index < racks.size() && racks[index].recallSafe ? racks[index] : pending[index].model);
    for (size_t source = 0; source < routing.size(); ++source)
    {
        juce::StringArray visiting, finished;
        std::function<bool(size_t)> cyclic = [&] (size_t index)
        {
            const auto& channel = routing[index];
            if (visiting.contains (channel.id)) return true;
            if (finished.contains (channel.id)) return false;
            visiting.add (channel.id);
            for (const auto& send : channel.sends)
            {
                if (send.target.isEmpty()) continue;
                const auto target = std::find_if (routing.begin(), routing.end(), [&] (const auto& r) { return r.isAux && r.id == send.target; });
                if (target == routing.end() || cyclic ((size_t) std::distance (routing.begin(), target))) return true;
            }
            visiting.removeString (channel.id);
            finished.add (channel.id);
            return false;
        };
        if (cyclic (source)) { error = "Snapshot contains an unavailable aux or a send feedback loop"; return false; }
    }
    closePluginWindows();
    for (size_t index = 0; index < racks.size(); ++index)
    {
        auto& current = racks[index];
        if (respectRecallSafe && current.recallSafe)
            continue;
        removeChannelNodes (current);
    }
    racks.resize (pending.size());
    for (size_t index = 0; index < racks.size(); ++index)
    {
        if (respectRecallSafe && racks[index].recallSafe) continue;
        auto& entry = pending[index];
        racks[index] = std::move (entry.model);
        auto& current = racks[index];
        createChannelNodes (current);
        for (size_t slot = 0; slot < entry.instances.size(); ++slot)
        {
            if (entry.instances[slot] == nullptr) continue;
            current.pluginNodes[slot] = graph->addNode (std::move (entry.instances[slot]), std::nullopt, deferGraphUpdate);
            applyPluginSlotState (current, (int) slot);
        }
    }
    if (root->hasProperty ("masterGain"))
        setMasterGain ((float) root->getProperty ("masterGain"));
    if (root->hasProperty ("masterMuted"))
        masterProcessor().muted = (bool) root->getProperty ("masterMuted");
    rebuildGraph();
    applyMuteAndSolo();
    return true;
}

juce::String RackEngine::getSnapshotName (int index) const
{
    return juce::isPositiveAndBelow (index, (int) snapshots.size()) ? snapshots[(size_t) index].name : juce::String();
}

void RackEngine::storeSnapshot (const juce::String& name)
{
    snapshots.push_back ({ name.isNotEmpty() ? name : "Snapshot " + juce::String ((int) snapshots.size() + 1), captureState() });
    selectedSnapshot = (int) snapshots.size() - 1;
    saveShow();
    sendChangeMessage();
}

bool RackEngine::recallSnapshot (int index, juce::String& error)
{
    if (! juce::isPositiveAndBelow (index, (int) snapshots.size())) return false;
    if (isAppGroupSelected() && openingDevice)
    {
        error = "Wait for the App Audio connection before recalling a snapshot.";
        return false;
    }
    const auto before = configuredApps();
    if (! restoreState (snapshots[(size_t) index].payload, error, true)) return false;
    const auto after = configuredApps();
    if (before.size() != after.size() || ! std::equal (before.begin(), before.end(), after.begin(), after.end(),
                                                       [] (const auto& a, const auto& b) { return a.id == b.id; }))
        refreshAppAudioRoutes();
    selectedSnapshot = index;
    saveShow();
    sendChangeMessage();
    return true;
}

void RackEngine::deleteSnapshot (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) snapshots.size())) return;
    snapshots.erase (snapshots.begin() + index);
    selectedSnapshot = juce::jlimit (-1, (int) snapshots.size() - 1, selectedSnapshot);
    saveShow();
    sendChangeMessage();
}

juce::File RackEngine::workspaceDirectory()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("RackLiveConsoleHost");
}

juce::File RackEngine::getShowFile() const
{
    return profileDirectory.getChildFile ("show.json");
}

void RackEngine::saveShow()
{
    if (console || showLoadFailed || testing)
        return;
    auto root = new juce::DynamicObject();
    root->setProperty ("current", captureState());
    juce::Array<juce::var> snapshotArray;
    for (const auto& snapshot : snapshots)
    {
        auto object = new juce::DynamicObject();
        object->setProperty ("name", snapshot.name);
        object->setProperty ("payload", snapshot.payload);
        snapshotArray.add (object);
    }
    root->setProperty ("snapshots", snapshotArray);
    root->setProperty ("selected", selectedSnapshot);
    auto file = getShowFile();
    file.getParentDirectory().createDirectory();
    file.replaceWithText (juce::JSON::toString (juce::var (root), true));
}

void RackEngine::loadShow()
{
    auto file = getShowFile();
    if (! file.existsAsFile()) return;
    const auto parsed = juce::JSON::parse (file);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
    {
        showLoadFailed = true;
        status = "Show file is unreadable; saving paused";
        return;
    }
    juce::String error;
    showLoadFailed = root->hasProperty ("current") && ! restoreState (root->getProperty ("current"), error);
    if (showLoadFailed)
        status = error + " | Show saving paused";
    snapshots.clear();
    if (auto* array = root->getProperty ("snapshots").getArray())
        for (const auto& value : *array)
            if (auto* object = value.getDynamicObject())
                snapshots.push_back ({ object->getProperty ("name").toString(), object->getProperty ("payload") });
    selectedSnapshot = (int) root->getProperty ("selected");
}

void RackEngine::closePluginWindows()
{
    pluginWindows.clear();
}

// Exercise the selected test strip through the real graph without opening hardware.
bool RackEngine::checkOfflineBlock(bool prepare)
{
    if (running || isConnecting() || getRackCount()<2 || getRack(0).appAudio.id!="test.audio.player") return false;
    if (prepare) {
        selectedInput=NativeAudioTap::appGroupName();
        deviceResources=std::make_shared<DeviceResources>();
        deviceResources->input.activeApps={{"test.audio.player","Test player"}};
        rebuildGraph();
    }
    juce::AudioBuffer<float> audio(8,64);
    juce::MidiBuffer events;
    audio.clear();
    for(int n=0;n<64;++n) {
        audio.setSample(0,n,.25f);
        audio.setSample(1,n,-.125f);
    }
    graph->processBlock(audio,events);
    const auto gain=juce::Decibels::decibelsToGain(-7.f);
    for(int n=0;n<64;++n)
        if(!(std::abs(audio.getSample(0,n)-.25f*gain)<.00001f &&
             std::abs(audio.getSample(1,n)+.125f*gain)<.00001f))return false;
    return true;
}

juce::String RackEngine::runRoutingTests()
{
    RackEngine engine (true);
    engine.setGain (0, 1.0f);
    const int aux = engine.addAux();
    engine.setOutputPair (aux, 1);
    juce::String error;
    if (! engine.setSend (0, 0, engine.getRack (aux).id, error)) return error;
    engine.setSendGain (0, 0, 0.5f);
    const auto render = [&] (float dryLeft, float dryRight, float wetLeft, float wetRight, float inputLevel = 0.25f)
    {
        juce::AudioBuffer<float> audio (8, 64);
        juce::MidiBuffer midi;
        for (int block = 0; block < 3; ++block)
        {
            audio.clear();
            for (int sample = 0; sample < 64; ++sample)
            {
                audio.setSample (0, sample, inputLevel);
                audio.setSample (1, sample, inputLevel);
            }
            engine.graph->processBlock (audio, midi);
        }
        const std::array<float, 4> expected { dryLeft, dryRight, wetLeft, wetRight };
        for (int channel = 0; channel < 4; ++channel)
            for (int sample = 0; sample < 64; ++sample)
                if (std::abs (audio.getSample (channel, sample) - expected[(size_t) channel]) > 0.00001f)
                    return false;
        return true;
    };
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Parallel send gain or dry path failed";
    engine.setMasterGain (0.5f);
    if (! render (0.125f, 0.125f, 0.0625f, 0.0625f)) return "Master fader did not scale both output pairs";
    const auto masterState = juce::JSON::parse (juce::JSON::toString (engine.captureState()));
    engine.setMasterGain (2.0f);
    if (! render (1.2f, 1.2f, 0.6f, 0.6f, 0.6f)) return "Master boost did not reach the output";
    const auto overload = engine.masterProcessor().getMeter (0);
    if (! overload.clipped || overload.rms <= 0.0f || engine.masterProcessor().getMeter (2).clipped)
        return "Master meter did not isolate a clipped output pair";
    engine.clearMasterClips();
    if (engine.masterProcessor().getMeter (0).clipped) return "Master clip reset failed";
    engine.setMasterMuted (true);
    if (! render (0, 0, 0, 0)) return "Master mute did not silence both output pairs";
    if (! engine.restoreState (masterState, error) || ! render (0.125f, 0.125f, 0.0625f, 0.0625f))
        return "Master gain and mute were not restored";
    engine.setMasterGain (1.0f);
    const auto firstID = engine.getRack (0).id;
    const auto secondID = engine.getRack (1).id;
    engine.moveChannel (firstID, secondID);
    if (engine.getRack (0).id != secondID || engine.getRack (1).id != firstID
        || engine.getRack (1).sends.empty() || ! render (0.25f, 0.25f, 0.125f, 0.125f))
        return "Reordering channels changed the strip identity or its signal path";
    engine.moveChannel (firstID, secondID);
    if (engine.getRack (0).id != firstID || ! render (0.25f, 0.25f, 0.125f, 0.125f))
        return "Reordering a channel back changed its signal path";
    engine.setSendEnabled (0, 0, false);
    if (! render (0.25f, 0.25f, 0, 0)) return "Disabled send did not silence only the wet path";
    const auto disabledState = juce::JSON::parse (juce::JSON::toString (engine.captureState()));
    engine.setSendEnabled (0, 0, true);
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Re-enabled send did not restore its level";
    if (! engine.restoreState (disabledState, error)) return "Disabled send restore failed: " + error;
    if (! render (0.25f, 0.25f, 0, 0)) return "Disabled send did not survive JSON round-trip";
    engine.setSendEnabled (0, 0, true);
    engine.setPan (0, 0.5f);
    if (! render (0.125f, 0.25f, 0.0625f, 0.125f)) return "Pan/send balance failed";
    engine.setPan (0, 0);
    engine.setMute (0, true);
    if (! render (0, 0, 0, 0)) return "Mute did not silence dry and send paths";
    engine.setMute (0, false);
    engine.setSolo (aux, true);
    if (! render (0, 0, 0.125f, 0.125f)) return "Aux solo did not preserve upstream send or isolate dry output";
    engine.setSolo (aux, false);
    engine.setSolo (0, true);
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Source solo did not preserve aux return";
    engine.setSolo (0, false);
    const auto state = juce::JSON::parse (juce::JSON::toString (engine.captureState()));
    engine.setSendGain (0, 0, 0);
    if (! engine.restoreState (state, error)) return "Show restore failed: " + error;
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Send state did not survive JSON round-trip";

    auto invalid = juce::JSON::parse (juce::JSON::toString (state));
    auto* first = invalid.getDynamicObject()->getProperty ("racks").getArray()->getReference (0).getDynamicObject();
    auto* plugins = first->getProperty ("plugins").getArray();
    auto missing = new juce::DynamicObject();
    missing->setProperty ("identifier", "/missing-test-plugin.vst3");
    plugins->set (0, missing);
    if (engine.restoreState (invalid, error)) return "Missing plug-in was accepted";
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Failed recall changed the current signal";

    const int secondAux = engine.addAux();
    if (! engine.setSend (aux, 0, engine.getRack (secondAux).id, error)) return error;
    if (engine.setSend (secondAux, 0, engine.getRack (aux).id, error)) return "Aux feedback cycle was accepted";
    if (engine.setSend (aux, 1, engine.getRack (aux).id, error)) return "Aux self-send was accepted";
    auto effect = std::make_unique<GainMeterProcessor>();
    effect->gain = 2.0f;
    engine.racks[0].pluginNodes[3] = engine.graph->addNode (std::move (effect), std::nullopt, deferGraphUpdate);
    engine.rebuildGraph();
    if (! render (0.5f, 0.5f, 0.25f, 0.25f)) return "Sparse insert slot did not process audio";
    engine.setPluginEnabled (0, 3, false);
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Disabled insert still processed";
    engine.movePluginTo (0, 3, 7);
    if (engine.racks[0].pluginNodes[7] == nullptr || ! engine.racks[0].pluginDisabled[7])
        return "Insert reorder lost node or disabled state";
    engine.setPluginEnabled (0, 7, true);
    engine.setPluginBypassed (0, 7, true);
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Bypassed insert still processed";
    engine.removePlugin (0, 7);
    if (! render (0.25f, 0.25f, 0.125f, 0.125f)) return "Removing an insert changed the dry/send gain";

    const int addedChannel = engine.addChannel();
    const auto addedID = engine.getRack (addedChannel).id;
    if (engine.getRack (addedChannel).isAux || engine.getRack (addedChannel).inputPair != -1)
        return "A new input channel is not unpatched";
    if (! engine.setSend (addedChannel, 0, engine.getRack (aux).id, error)) return error;
    const auto auxID = engine.getRack (aux).id;
    engine.removeChannel (auxID);
    if (! engine.getRack (0).sends.empty() || ! engine.getRack (addedChannel - 1).sends.empty())
        return "Removing an aux left sends targeting it";
    if (! render (0.25f, 0.25f, 0, 0)) return "Removing the aux affected the dry signal";
    engine.removeChannel (addedID);
    while (engine.getRackCount() != 0)
    {
        const auto id = engine.getRack (0).id;
        engine.removeChannel (id);
    }
    const auto empty = juce::JSON::parse (juce::JSON::toString (engine.captureState()));
    engine.addChannel();
    if (! engine.restoreState (empty, error) || engine.getRackCount() != 0)
        return "An empty mixer could not be recalled";
    const int appChannel = engine.addChannel();
    engine.getRack (appChannel).appAudio = { "test.source", "Test App" };
    engine.selectedInput = NativeAudioTap::appGroupName();
    engine.deviceResources = std::make_shared<DeviceResources>();
    auto& activeApps = engine.deviceResources->input.activeApps;
    activeApps = { { "test.other", "Other App" }, { "test.source", "Test App" } };
    engine.rebuildGraph();
    if (! render (0, 0, 0, 0)) return "An app strip processed the other app's audio";
    activeApps.erase (activeApps.begin());
    engine.rebuildGraph();
    if (! render (0.25f, 0.25f, 0, 0)) return "Changing tap order lost the stable app route";
    const auto appState = juce::JSON::parse (juce::JSON::toString (engine.captureState()));
    if (! engine.restoreState (appState, error) || engine.getRack (appChannel).appAudio.id != "test.source")
        return "App identity did not survive JSON round-trip";
    activeApps.clear();
    engine.rebuildGraph();
    if (! render (0, 0, 0, 0)) return "An offline app strip received audio";
    // Exercise the actual Rack Live layout through the same graph as the Mac host.
    engine.selectedInput.clear();
    engine.console=true;
    auto layout=juce::JSON::parse(R"([{"id":"in","input":0,"bus":false,"fx":[]},{"id":"return","bus":true,"fx":[]},{"id":"master","bus":true,"fx":[]}])");
    engine.sync(layout);
    engine.mix(0,0.5f,0,0,juce::JSON::parse("[[0.25,0]]"));
    engine.mix(1,1,0,0,{});
    engine.mix(2,1,0,0,{});
    if(!render(0.1875f,0.1875f,0,0))return "Rack Live dry and parallel return failed";
    engine.mix(0,0,0,0,juce::JSON::parse("[[0.25,0]]"));
    if(!render(0.0625f,0.0625f,0,0))return "PRE send did not survive dry mute";
    engine.mix(2,0,0,0,{});
    if(!render(0,0,0,0))return "Master did not silence returns";
    engine.mix(2,1,0,0,{});
    engine.mix(0,1,0,0,juce::JSON::parse("[[0,0]]"));
    engine.running=true; // manual rendering, no audio device
    auto edit=[&](const char* ids){
        layout[0].getDynamicObject()->setProperty("fx",juce::JSON::parse(ids));
        return engine.syncInserts(layout) && engine.running && render(.25f,.25f,0,0);
    };
    auto addTestNode=[&](size_t slot){
        auto& r=engine.racks[0];
        r.pluginNodes[slot]=engine.graph->addNode(std::make_unique<GainMeterProcessor>(),std::nullopt,deferGraphUpdate);
        engine.rebuildGraph();
        engine.smoothInsertEdit(r);
        return r.pluginNodes[slot]!=nullptr;
    };
    if(!addTestNode(0))return "Routing node failed";
    engine.racks[0].ids[0]=41;
    if(!edit("[41]") || !addTestNode(1))return "Live add failed";
    engine.racks[0].ids[1]=42;
    if(!edit("[42,41]") || engine.racks[0].ids[0]!=42 || !edit("[41]") || !edit("[]"))
        return "Live reorder or removal failed";
    juce::AudioBuffer<float> dry(8,64);
    juce::MidiBuffer events;
    dry.clear();
    for(int n=0;n<64;++n){dry.setSample(0,n,float(n-31)/37);dry.setSample(1,n,float(23-n)/53);}
    juce::AudioBuffer<float> original(dry);
    engine.graph->processBlock(dry,events);
    for(int side=0;side<2;++side)
        if(std::memcmp(dry.getReadPointer(side),original.getReadPointer(side),64*sizeof(float)))
            return "Unity signal changed";
    engine.removeChannel("return");
    if(!engine.running || engine.getRackCount()!=2 || !engine.getRack(0).sends.empty()
       || !render(.25f,.25f,0,0))return "Live return deletion interrupted dry signal";
    engine.running=false;
    engine.sync(layout);
    engine.mix(1,1,0,0,{});
    engine.mix(0,1,0,-1,juce::JSON::parse("[[0,0]]"));
    if(!render(.25f,0,0,0))return "Rack Live pan failed";
    CaptureRecovery resume;
    resume.wake (100);
    if (resume.due (1000,true) || resume.due (2200,false) || !resume.due (2300,true))
        return "Wake must wait for device settling and playback";
    resume = {};
    if (resume.due (0,false) || resume.due (8000,true) || resume.due (9000,false)
        || !resume.due (309000,true)) return "Idle app capture recovery";
    engine.disconnect();
    engine.selectedInput=NativeAudioTap::appGroupName();
    engine.deviceResources=std::make_shared<DeviceResources>();
    engine.deviceResources->input.activeApps={{"other","Other"},{"player","Player"}};
    layout[0].getDynamicObject()->setProperty("app",juce::JSON::parse(R"({"id":"player","name":"Player"})"));
    engine.sync(layout);
    if(engine.getRackInputRoute(engine.getRack(0))!=1)return "Selected application mapping";
    {
        const auto reordered=juce::JSON::parse(R"([{"id":"in","input":0,"app":{"id":"player"}},{"id":"idle","input":1},{"id":"a","bus":true},{"id":"b","bus":true},{"id":"master","bus":true}])");
        engine.sync(reordered);
        engine.mix(0,1,0,0,juce::JSON::parse("[[0.5,0],[0,0]]"));
        engine.mix(2,1,0,0,{});
        engine.mix(3,0,0,0,{});
        engine.mix(4,1,0,0,{});
        const auto* taps=engine.deviceResources.get();
        const auto sendNode=engine.getRack(0).sends[0].node;
        engine.running=true;
        engine.moveChannel("in","idle");
        engine.moveChannel("a","b");
        if(!engine.running || engine.deviceResources.get()!=taps || engine.getRackInputRoute(engine.getRack(1))!=1
            || engine.getRack(1).sends[1].node!=sendNode || engine.getRack(1).sends[1].target!="a")
            return "Channel move changed the capture or send identity";
        engine.mix(1,1,0,0,juce::JSON::parse("[[0,0],[0.5,0]]"));
        juce::AudioBuffer<float> stereo(8,64);
        stereo.clear();
        for(int n=0;n<64;++n){stereo.setSample(2,n,.25f);stereo.setSample(3,n,-.125f);}
        engine.graph->processBlock(stereo,events);
        if(std::abs(stereo.getSample(0,63)-.375f)>1e-5f || std::abs(stereo.getSample(1,63)+.1875f)>1e-5f)
            return "Channel move lost stereo or changed return routing";
        engine.running=false;
        engine.sync(layout);
    }
    {
        RackEngine next(true);
        next.console=true;
        next.sync(layout);
        next.mix(0,.5f,0,0,juce::JSON::parse("[[0,0]]"));
        next.mix(2,1,0,0,{});
        const auto* taps=engine.deviceResources.get();
        engine.running=true;
        if(engine.recallOnLiveDevice(next,false) || !engine.recallOnLiveDevice(next,true)
           || !engine.running || engine.deviceResources.get()!=taps || engine.getRackInputRoute(engine.getRack(0))!=1)
            return "Snapshot lost the selected app tap";
        juce::AudioBuffer<float> signal(8,64);
        signal.clear();
        for(int n=0;n<64;++n){signal.setSample(2,n,.5f);signal.setSample(3,n,-.25f);}
        engine.graph->processBlock(signal,events);
        if(signal.getSample(0,0)!=.25f || signal.getSample(1,0)!=-.125f)
            return "Snapshot first block did not use recalled levels";
        engine.running=false;
    }
    engine.deviceResources->input.activeApps.clear();
    if(engine.getRackInputRoute(engine.getRack(0))!=-1)return "Missing app fallback";
    engine.selectedInput.clear();
    auto strips=juce::JSON::parse(R"([{"id":"unused","input":1},{"id":"in","input":0},{"id":"return","bus":true},{"id":"master","bus":true}])");
    engine.sync(strips);
    engine.mix(1,1,0,0,juce::JSON::parse("[[0.25,0]]"));
    engine.mix(2,1,0,0,{});
    engine.mix(3,1,0,0,{});
    engine.running=true;
    engine.sync(strips,true);
    if(!engine.running || !render(.3125f,.3125f,0,0))return "Live graph edit interrupted monitoring";
    engine.removeChannel("unused");
    if(!engine.running || engine.getRack(0).id!="in" || !render(.3125f,.3125f,0,0))
        return "Live input deletion interrupted dry or return signal";
    engine.running=false;
    return {};
}


void RackEngine::disconnect()
{
    recovery = {};
    stopAudio();
    closePluginWindows();
    if (openingDevice) { cancelOpen = true; return; }
    cancelOpen = false;
    deviceManager.closeAudioDevice();
    deviceResources.reset();
    status = "Stopped";
    sendChangeMessage();
}

void RackEngine::smoothInsertEdit(RackModel& rack)
{
    if (!running) return;
    static_cast<GainMeterProcessor*>(rack.meterNode->getProcessor())->edited=true;
    for (auto& send:rack.sends)
        static_cast<GainMeterProcessor*>(send.node->getProcessor())->edited=true;
}

// Insert-only changes never touch the device, app taps, channel nodes or routing.
// JUCE publishes the rebuilt render sequence at a block boundary.
bool RackEngine::syncInserts(const juce::var& layout)
{
    if (!layout.isArray() || layout.size()!=int(racks.size())) return false;
    std::vector<size_t> changed;
    for(size_t i=0;i<racks.size();++i){
        const auto& rack=racks[i];
        auto row=layout[int(i)];
        auto ids=row["fx"];
        if(row["id"].toString()!=rack.id || !ids.isArray() || ids.size()>8)return false;
        std::array<int,8> wanted{};
        for(int j=0;j<ids.size();++j){
            int id=int(ids[j]);
            if(!id || std::find(rack.ids.begin(),rack.ids.end(),id)==rack.ids.end()
               || std::find(wanted.begin(),wanted.end(),id)!=wanted.end())return false;
            wanted[size_t(j)]=id;
        }
        if(wanted!=rack.ids)changed.push_back(i);
    }
    if(changed.empty())return true; // load already installed the new processor
    closePluginWindows();
    for(auto i:changed){
        auto& rack=racks[i];
        auto ids=layout[int(i)]["fx"];
        auto old=rack.pluginNodes;
        auto previous=rack.ids;
        auto bypass=rack.pluginBypassed;
        auto disabled=rack.pluginDisabled;
        rack.ids={}; rack.pluginNodes={}; rack.pluginBypassed={}; rack.pluginDisabled={};
        for(int j=0;j<ids.size();++j){
            const int id=int(ids[j]);
            auto k=size_t(std::find(previous.begin(),previous.end(),id)-previous.begin());
            auto slot=size_t(j);
            rack.ids[slot]=id;
            rack.pluginNodes[slot]=old[k]; old[k]=nullptr;
            rack.pluginBypassed[slot]=bypass[k];
            rack.pluginDisabled[slot]=disabled[k];
        }
        for(auto& node:old)if(node)graph->removeNode(node->nodeID,deferGraphUpdate);
    }
    rebuildGraph();
    for(auto i:changed)smoothInsertEdit(racks[i]);
    return true;
}

// The existing device player owns the callback and process taps. Keep it
// rendering the old graph until the entire replacement mix has been prepared.
bool RackEngine::recallOnLiveDevice(RackEngine& staged, bool selectedApps)
{
    if(!running || openingDevice || !console || staged.running || selectedApps!=isAppGroupSelected())
        return false;
    if(selectedApps){
        const auto active=configuredApps(), wanted=staged.configuredApps();
        if(active.size()!=wanted.size() || wanted.empty())return false;
        for(const auto& app:wanted)
            if(std::none_of(active.begin(),active.end(),[&](const auto& x){return x.id==app.id;}))
                return false;
    }
    closePluginWindows();
    staged.player.setProcessor(nullptr);
    const auto ins=graph->getTotalNumInputChannels(), outs=graph->getTotalNumOutputChannels();
    // The outgoing graph stays alive in staged until setProcessor has returned.
    std::swap(graph,staged.graph);
    std::swap(inputNode,staged.inputNode);
    std::swap(outputNode,staged.outputNode);
    std::swap(masterNode,staged.masterNode);
    racks.swap(staged.racks);
    const auto rate=getSampleRate()>0?getSampleRate():48000.;
    const auto block=getBufferSize()>0?getBufferSize():128;
    graph->setPlayConfigDetails(ins,outs,rate,block);
    configureMasterOutput(outs);
    rebuildGraph();
    graph->prepareToPlay(rate,block);
    player.setProcessor(graph.get());
    return true;
}

// The console owns channel order and effect identity. Preserve nodes across moves.
void RackEngine::sync(const juce::var& layout, bool keepDevice)
{
    const auto* list=layout.getArray();
    if (!list || list->size()<2 || list->size()>maxStrips) return;
    if (!keepDevice && (running || openingDevice)) disconnect();
    closePluginWindows();
    std::vector<RackModel> next;
    for (const auto& item : *list) {
        const auto id=item["id"].toString();
        auto old=std::find_if(racks.begin(),racks.end(),[&](auto& r){return r.id==id;});
        RackModel r;
        if(old!=racks.end()) { r=std::move(*old); racks.erase(old); }
        else { r.id=id; createChannelNodes(r); }
        r.isAux=bool(item["bus"]);
        r.outputPair=0;
        int in=int(item["input"]);
        r.inputPair=r.isAux || in==1 ? -1 : in==0 ? 0 : 100+in-2;
        r.name=item["name"].toString();
        r.appAudio={};
        if(!hardwareOnly && !r.isAux && item["app"].isObject()){
            const auto app=item["app"];
            r.appAudio={app["id"].toString(),app["name"].toString()};
            r.inputPair=-1;
        }
        auto slots=r.pluginNodes;
        auto ids=r.ids;
        auto bypass=r.pluginBypassed;
        r.pluginNodes={}; r.ids={}; r.pluginBypassed={};
        auto chain=item["fx"];
        for(int j=0;j<std::min(8,chain.size());j++){
            int wanted=int(chain[j]);
            for(size_t k=0;k<8;k++) if(wanted && ids[k]==wanted){
                r.pluginNodes[(size_t)j]=slots[k]; r.ids[(size_t)j]=wanted;
                r.pluginBypassed[(size_t)j]=bypass[k]; slots[k]=nullptr; break;
            }
        }
        for(auto& node:slots) if(node)graph->removeNode(node->nodeID,deferGraphUpdate);
        next.push_back(std::move(r));
    }
    for(auto& r:racks)removeChannelNodes(r);
    racks=std::move(next);
    for(auto& r:racks) if(!r.isAux){
        size_t b=0;
        for(auto& target:racks) if(target.isAux && &target!=&racks.back()){
            if(b==r.sends.size()){
                SendModel send;
                send.node=graph->addNode(std::make_unique<GainMeterProcessor>(GainMeterProcessor::Metering::off),std::nullopt,deferGraphUpdate);
                r.sends.push_back(std::move(send));
            }
            r.sends[b++].target=target.id;
        }
        while(r.sends.size()>b){
            graph->removeNode(r.sends.back().node->nodeID,deferGraphUpdate);
            r.sends.pop_back();
        }
    }
    rebuildGraph();
}

void RackEngine::mix(int index,float gain,float trim,float pan,const juce::var& sends)
{
    if(!juce::isPositiveAndBelow(index,getRackCount())) return;
    auto& r=getRack(index);
    auto* head=static_cast<GainMeterProcessor*>(r.busInput->getProcessor());
    head->gain=juce::Decibels::decibelsToGain(juce::jlimit(-24.f,24.f,trim));
    setGain(index,juce::jlimit(0.f,2.f,gain));
    setPan(index,pan);
    for(int b=0;b<std::min(sends.size(),int(r.sends.size()));b++){
        if(sends[b].size()!=2) continue;
        setSendGain(index,b,float(sends[b][0]));
        static_cast<GainMeterProcessor*>(r.sends[(size_t)b].node->getProcessor())->pan=float(sends[b][1]);
    }
}

