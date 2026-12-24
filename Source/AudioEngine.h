#pragma once

#include <JuceHeader.h>
#include "NativeAudioTap.h"
#include <map>
#include "../Shared/Strip.hpp"

class GainMeterProcessor : public juce::AudioProcessor, public racklive::Strip
{
public:
    enum class Metering { off, on };
    explicit GainMeterProcessor (Metering = Metering::on);
    const juce::String getName() const override { return "Rack gain and meter"; }
    void prepareToPlay (double, int) override;
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

protected:
    explicit GainMeterProcessor (const juce::AudioChannelSet&, Metering = Metering::on);

private:
    const Metering metering;
};

struct MasterMeterReading
{
    float peak = 0;
    float rms = 0;
    bool clipped = false;
};

class MasterOutputProcessor;

struct SendModel
{
    juce::String target;
    float gain = 0.0f;
    bool enabled = true;
    juce::AudioProcessorGraph::Node::Ptr node;
};

struct RackModel
{
    juce::String id;
    juce::String name;
    AppAudioSource appAudio;
    bool isAux = false;
    std::array<int,8> ids{};
    int colourIndex = 0;
    int inputPair = 0;
    int outputPair = 0;
    float gain = 0.75f;
    float pan = 0.0f;
    bool muted = false;
    bool soloed = false;
    bool recallSafe = false;
    std::array<juce::AudioProcessorGraph::Node::Ptr, 8> pluginNodes {};
    std::array<bool, 8> pluginBypassed {};
    std::array<bool, 8> pluginDisabled {};
    std::vector<SendModel> sends;
    juce::AudioProcessorGraph::Node::Ptr busInput;
    juce::AudioProcessorGraph::Node::Ptr meterNode;
};

struct SnapshotModel
{
    juce::String name;
    juce::var payload;
};

class RackEngine final : public juce::ChangeBroadcaster
{
public:
    static constexpr int maxInputs = 32, maxAux = 8, maxStrips = maxInputs + maxAux + 1;
    explicit RackEngine (bool testMode = false, juce::File profile = {}, bool hardwareOnly = false);
    static juce::File workspaceDirectory();
    ~RackEngine() override;

    juce::StringArray getAudioDeviceNames (bool inputs);
    juce::StringArray getActiveChannelNames (bool inputs) const;
    static std::array<int, 2> routeChannels (int route);
    juce::String selectedInput, selectedOutput;
    juce::String getCurrentDeviceName() const;
    juce::String getStatus() const { return status; }
    bool isRunning() const { return running; }
    bool isConnecting() const { return openingDevice; }
    double getSampleRate() const;
    int getBufferSize() const;
    double getCpuUsage() const { return openingDevice ? 0 : deviceManager.getCpuUsage(); }
    int getXRunCount() const { return openingDevice ? 0 : deviceManager.getXRunCount(); }
    int getRackLatencySamples (int rack) const;

    bool selectDevice (const juce::String& input, const juce::String& output,
                       double sampleRate = 0, int bufferSize = 0);
    bool addAppAudio (const AppAudioSource&, const juce::String& output);
    juce::String getAppInputLabel (int rack) const;
    bool isAppGroupSelected() const;
    void systemDidWake();
    void checkAppCapture (const std::vector<AppAudioProcessState>& playing);
    juce::Array<double> getAvailableSampleRates() const;
    juce::Array<int> getAvailableBufferSizes() const;
    double getPreferredSampleRate() const { return preferredSampleRate; }
    int getPreferredBufferSize() const { return preferredBufferSize; }
    bool applyAudioSettings (double sampleRate, int bufferSize);
    bool startAudio();
    void stopAudio();

    int getRackCount() const { return static_cast<int> (racks.size()); }
    RackModel& getRack (int index) { return racks.at (static_cast<size_t> (index)); }
    const RackModel& getRack (int index) const { return racks.at (static_cast<size_t> (index)); }
    void setInputPair (int rack, int pair);
    void setOutputPair (int rack, int pair);
    void setGain (int rack, float value);
    void setPan (int rack, float value);
    void setName (int rack, const juce::String&);
    int addChannel (bool aux = false);
    int addAux() { return addChannel (true); }
    void removeChannel (const juce::String& id);
    void moveChannel (const juce::String& sourceID, const juce::String& targetID);
    bool setSend (int rack, int slot, const juce::String& target, juce::String& error);
    void setSendEnabled (int rack, int slot, bool enabled);
    void setSendGain (int rack, int slot, float gain);
    void removeSend (int rack, int slot);
    void setMute (int rack, bool value);
    void setSolo (int rack, bool value);
    void setRecallSafe (int rack, bool value);

    void scanPlugins (bool fullScan = true);
    const juce::KnownPluginList& getKnownPlugins() const { return knownPlugins; }
    juce::String getPluginScanReport() const { return pluginScanReport; }
    bool addPlugin (int rack, const juce::PluginDescription& description, juce::String& error);

    bool insertPlugin (int rack, int slot, const juce::PluginDescription&, juce::String& error);
    void removePlugin (int rack, int slot);
    void movePlugin (int rack, int slot, int delta);
    void movePluginTo (int rack, int fromSlot, int toSlot);
    void setPluginBypassed (int rack, int slot, bool bypassed);
    void setPluginEnabled (int rack, int slot, bool enabled);
    bool isPluginBypassed (int rack, int slot) const;
    bool isPluginEnabled (int rack, int slot) const;
    juce::DocumentWindow* togglePluginEditor (int rack, int slot, const juce::String& geometry, std::function<void(juce::String)> onClose);

    float getPeak (int rack, int channel) const;
    float getMasterGain() const;
    bool isMasterMuted() const;
    void setMasterGain (float gain);
    void setMasterMuted (bool muted);
    MasterMeterReading getMasterMeter (int channel) const;
    void clearMasterClips();

    int getSnapshotCount() const { return static_cast<int> (snapshots.size()); }
    juce::String getSnapshotName (int index) const;
    int getSelectedSnapshot() const { return selectedSnapshot; }
    void storeSnapshot (const juce::String& name);
    bool recallSnapshot (int index, juce::String& error);
    void deleteSnapshot (int index);
    void saveShow();
    void loadShow();
    bool checkOfflineBlock(bool prepare);
    static juce::String runRoutingTests();
    void sync(const juce::var& layout, bool keepDevice = false);
    bool recallOnLiveDevice(RackEngine& staged, bool selectedApps);
    bool syncInserts(const juce::var& layout);
    void smoothInsertEdit(RackModel&);
    void disconnect();
    void mix(int index, float gain, float trim, float pan, const juce::var& sends);
    bool console = false, cancelOpen = false;

private:
    void initialiseGraph();
    void configureMasterOutput (int channels);
    MasterOutputProcessor& masterProcessor() const;
    void rebuildGraph();
    void applyMuteAndSolo();
    juce::var captureState() const;
    bool restoreState (const juce::var&, juce::String& error, bool respectRecallSafe = false);
    juce::File getShowFile() const;
    void closePluginWindows();
    void applyPluginSlotState (RackModel&, int slot);
    void createChannelNodes (RackModel&);
    bool sendWouldCycle (int rack, const juce::String& target) const;
    bool channelReaches (const juce::String& from, const juce::String& target, bool includeDisabled = false) const;
    bool soloAllows (int rack, bool physicalOutput) const;
    struct DeviceResources
    {
        NativeAudioTap input;
        NativeAudioTap output;
        AppAudioSource appToAdd;
    };

    bool openDevice (const juce::String& input, const juce::String& output, double sampleRate, int bufferSize,
                     const AppAudioSource& appToAdd);
    std::vector<AppAudioSource> configuredApps() const;
    int getRackInputRoute (const RackModel&) const;
    void refreshAppAudioRoutes();
    void saveDeviceSettings() const;
    void beginDeviceChange (juce::AudioDeviceManager::AudioDeviceSetup setup,
                            juce::String input, juce::String output, std::shared_ptr<DeviceResources>,
                            bool keepCurrentOnFailure);
    void finishDeviceChange (const juce::String& error, const juce::String& input, const juce::String& output,
                             std::shared_ptr<DeviceResources>, double sampleRate, int bufferSize);
    void removeChannelNodes (RackModel&);

    const juce::File profileDirectory;
    const bool hardwareOnly;
    std::shared_ptr<juce::AudioDeviceManager> deviceManagerOwner = std::make_shared<juce::AudioDeviceManager>();
    juce::AudioDeviceManager& deviceManager = *deviceManagerOwner;
    std::shared_ptr<DeviceResources> deviceResources;
    bool openingDevice = false;
    double preferredSampleRate = 0;
    int preferredBufferSize = 0;
    juce::String previousNonAppInput;
    struct AppCaptureWatch
    {
        int silentPolls = 0;
        bool retriedSilence = false;
    };
    std::map<juce::String, AppCaptureWatch> captureWatches;
    juce::uint32 lastCaptureRetry = 0;
    struct CaptureRecovery
    {
        juce::uint32 since = 0;
        bool pending = false, idle = false;
        void wake (juce::uint32 now) { since = now; pending = true; idle = false; }
        bool due (juce::uint32 now, bool playing)
        {
            if (! pending && ! playing && ! idle) { idle = true; since = now; }
            if (idle && now - since >= 300000) pending = true;
            if (playing) idle = false;
            return playing && pending && now - since >= 2000;
        }
    } recovery;
    juce::StringArray cachedInputs, cachedOutputs;
    juce::AudioProcessorPlayer player;
    std::unique_ptr<juce::AudioProcessorGraph> graph = std::make_unique<juce::AudioProcessorGraph>();
    juce::AudioProcessorGraph::Node::Ptr inputNode;
    juce::AudioProcessorGraph::Node::Ptr outputNode;
    juce::AudioProcessorGraph::Node::Ptr masterNode;
    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPlugins;
    std::vector<RackModel> racks;
    std::vector<SnapshotModel> snapshots;
    juce::OwnedArray<juce::DocumentWindow> pluginWindows;
    juce::String status { "Audio stopped" };
    juce::String pluginScanReport;
    bool running = false;
    bool restoringState = false;
    bool showLoadFailed = false;
    int selectedSnapshot = -1;
    bool testing = false;
    JUCE_DECLARE_WEAK_REFERENCEABLE (RackEngine)
};

