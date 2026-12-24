#pragma once
#include <juce_core/juce_core.h>

struct AppAudioSource
{
    juce::String id;
    juce::String name;
};

struct AppAudioProcessState
{
    AppAudioSource source;
    juce::Array<unsigned int> processes;
    unsigned int stereoOutput = 0;
};

class NativeAudioTap
{
public:
    NativeAudioTap() = default;
    ~NativeAudioTap();
    NativeAudioTap (const NativeAudioTap&) = delete;
    NativeAudioTap& operator= (const NativeAudioTap&) = delete;
    static constexpr auto virtualName = "Rack Live Audio Loop";
    static constexpr auto legacyVirtualName = "Rack Live Audio";
    static juce::String installedLoopName();
    static bool isLoopName (const juce::String& name) { return name == virtualName || name == legacyVirtualName; }
    static constexpr auto virtualUID = "au.racklive.audio.device";
    static juce::StringArray sources();
    static juce::String appGroupName() { return "Selected App Audio"; }
    static std::vector<AppAudioProcessState> playingAppProcesses();
    static std::vector<AppAudioSource> playingApps();
    static bool playsToLoopback (const AppAudioProcessState&);
    static juce::String virtualGroupName (bool inputs);
    static juce::StringArray virtualGroupMembers (bool inputs);
    static bool isVirtualDevice (const juce::String& name);
    static bool isSource (const juce::String& name);
    static int channelCount (const juce::String& deviceName, bool inputs);
    static void alignVirtualDeviceRates (const juce::String& input, const juce::String& output);
    bool openVirtualGroup (bool inputs, const juce::String& clockReference, juce::String& error);
    bool openApps (const std::vector<AppAudioSource>& sources, juce::String& error);
    bool open (const juce::String& source, juce::String& error);
    juce::String deviceName;
    std::vector<AppAudioSource> activeApps;
    std::vector<AppAudioProcessState> attachedPlayingProcesses;
private:
    std::vector<unsigned int> tapIDs;
    unsigned int aggregateID = 0;
};
