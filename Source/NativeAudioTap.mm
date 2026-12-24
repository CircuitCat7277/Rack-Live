#include "NativeAudioTap.h"
#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>
#include <libproc.h>
#include <algorithm>
#import <CoreAudio/CoreAudio.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/AudioHardwareTapping.h>
#include <unistd.h>

namespace
{
// Suppress direct playback only while our aggregate is reading the tap.
// Leave the original route available during device setup and teardown.
OSStatus createSerialTap (CATapDescription* description, AudioObjectID* result) API_AVAILABLE(macos(14.2))
{
    description.privateTap = YES;
    description.muteBehavior = CATapMutedWhenTapped;
    const auto status = AudioHardwareCreateProcessTap (description, result);
    if (status != noErr) return status;

    AudioObjectPropertyAddress address { kAudioTapPropertyDescription,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    void* value = nullptr;
    UInt32 size = sizeof (value);
    const auto read = AudioObjectGetPropertyData (*result, &address, 0, nullptr, &size, &value);
    CATapDescription* actual = (__bridge_transfer CATapDescription*) value;
    if (read == noErr && actual != nil && actual.muteBehavior == CATapMutedWhenTapped)
        return noErr;

    AudioHardwareDestroyProcessTap (*result);
    *result = kAudioObjectUnknown;
    return read != noErr ? read : kAudioHardwareIllegalOperationError;
}

juce::Array<AudioObjectID> audioProcesses()
{
    juce::Array<AudioObjectID> result;
    AudioObjectPropertyAddress address { kAudioHardwarePropertyProcessObjectList,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize (kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr)
        return result;
    result.resize ((int) (size / sizeof (AudioObjectID)));
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject, &address, 0, nullptr, &size, result.getRawDataPointer()) != noErr)
        result.clear();
    return result;
}

juce::String bundleID (AudioObjectID process)
{
    AudioObjectPropertyAddress address { kAudioProcessPropertyBundleID,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    CFStringRef value = nullptr;
    UInt32 size = sizeof (value);
    if (AudioObjectGetPropertyData (process, &address, 0, nullptr, &size, &value) != noErr || value == nullptr)
        return {};
    const auto result = juce::String::fromCFString (value);
    CFRelease (value);
    return result;
}

template <typename Value>
Value processProperty (AudioObjectID process, AudioObjectPropertySelector property)
{
    AudioObjectPropertyAddress address { property, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    Value value {};
    UInt32 size = sizeof (value);
    if (AudioObjectGetPropertyData (process, &address, 0, nullptr, &size, &value) != noErr)
        return {};
    return value;
}

// TIDAL's native player can bypass the mute on a process mixdown.
// Bind to its actual stereo stream only when there is a single unambiguous route.
AudioObjectID singleOutputObject (AudioObjectID object, AudioObjectPropertySelector selector)
{
    AudioObjectPropertyAddress address { selector, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    AudioObjectID value = 0;
    if (AudioObjectGetPropertyDataSize (object, &address, 0, nullptr, &size) != noErr
        || size != sizeof (value)
        || AudioObjectGetPropertyData (object, &address, 0, nullptr, &size, &value) != noErr)
        return 0;
    return value;
}

AudioObjectID playerOutput (const AppAudioProcessState& state)
{
    if (state.source.id != "com.tidal.desktop" || state.processes.size() != 1) return 0;
    const auto player = state.processes[0];
    if (bundleID (player) != "com.tidal.desktop.player") return 0;
    const auto device = singleOutputObject (player, kAudioProcessPropertyDevices);
    if (! device) return 0;
    const auto stream = singleOutputObject (device, kAudioDevicePropertyStreams);
    if (! stream || processProperty<AudioStreamBasicDescription> (stream, kAudioStreamPropertyVirtualFormat).mChannelsPerFrame != 2)
        return 0;
    return device;
}

struct RunningAppAudio
{
    AppAudioSource source;
    pid_t pid = 0;
    juce::String path;
    juce::Array<AudioObjectID> processes;
    juce::Array<AudioObjectID> playingProcesses;
};

std::vector<RunningAppAudio> runningAppAudio (bool playingOnly = false)
{
    auto processes = audioProcesses();
    if (playingOnly)
    {
        for (int index = processes.size(); --index >= 0;)
            if (processProperty<UInt32> (processes[index], kAudioProcessPropertyIsRunningOutput) == 0
                || processProperty<pid_t> (processes[index], kAudioProcessPropertyPID) == getpid())
                processes.remove (index);
        if (processes.isEmpty())
            return {};
    }

    std::vector<RunningAppAudio> apps;
    for (NSRunningApplication* app in NSWorkspace.sharedWorkspace.runningApplications)
    {
        if (app.activationPolicy != NSApplicationActivationPolicyRegular || app.processIdentifier == getpid()
            || app.bundleIdentifier.length == 0)
            continue;
        const auto id = juce::String::fromUTF8 (app.bundleIdentifier.UTF8String);
        if (id == "au.racklive.console" || id == "au.com.cortexrack.live") continue;
        apps.push_back ({ { id, juce::String::fromUTF8 (app.localizedName.UTF8String) },
                          app.processIdentifier, juce::String::fromUTF8 (app.bundleURL.path.UTF8String), {}, {} });
    }
    for (auto process : processes)
    {
        const auto pid = processProperty<pid_t> (process, kAudioProcessPropertyPID);
        if (pid <= 0 || pid == getpid()) continue;
        auto match = std::find_if (apps.begin(), apps.end(), [pid] (const auto& app) { return app.pid == pid; });
        if (match == apps.end())
        {
            const auto id = bundleID (process);
            char path[PROC_PIDPATHINFO_MAXSIZE] {};
            const int pathLength = proc_pidpath (pid, path, sizeof (path));
            const auto processPath = pathLength > 0 ? juce::String::fromUTF8 (path) : juce::String();
            match = std::find_if (apps.begin(), apps.end(), [&] (const auto& app)
            {
                return id == app.source.id || (app.path.isNotEmpty() && processPath.startsWith (app.path + "/"));
            });
        }
        if (match == apps.end()) continue;
        match->processes.add (process);
        if (playingOnly || processProperty<UInt32> (process, kAudioProcessPropertyIsRunningOutput) != 0)
            match->playingProcesses.add (process);
    }
    return apps;
}
}

juce::StringArray NativeAudioTap::sources()
{
    juce::StringArray result;
    if (@available (macOS 14.2, *))
    {
        result.add ("Mac Audio");
    }
    return result;
}

std::vector<AppAudioProcessState> NativeAudioTap::playingAppProcesses()
{
    std::vector<AppAudioProcessState> result;
    if (@available (macOS 14.2, *))
        for (const auto& app : runningAppAudio (true))
        {
            if (app.playingProcesses.isEmpty()) continue;
            const auto match = std::find_if (result.begin(), result.end(), [&] (const auto& other)
            {
                return other.source.id == app.source.id;
            });
            if (match == result.end())
                result.push_back ({ app.source, app.playingProcesses });
            else
                for (auto process : app.playingProcesses)
                    match->processes.addIfNotAlreadyThere (process);
        }
    for (auto& state : result)
        state.stereoOutput = playerOutput (state);
    return result;
}

bool NativeAudioTap::playsToLoopback (const AppAudioProcessState& state)
{
    for (auto process : state.processes)
    {
        const auto device = singleOutputObject (process, kAudioProcessPropertyDevices);
        if (! device) continue;
        NSString* uid = CFBridgingRelease (processProperty<CFStringRef> (device, kAudioDevicePropertyDeviceUID));
        if ([uid isEqualToString:@(virtualUID)]) return true;
    }
    return false;
}

std::vector<AppAudioSource> NativeAudioTap::playingApps()
{
    std::vector<AppAudioSource> result;
    for (auto& app : playingAppProcesses())
        result.push_back (std::move (app.source));
    std::sort (result.begin(), result.end(), [] (const auto& a, const auto& b)
    {
        return a.name.compareIgnoreCase (b.name) < 0;
    });
    return result;
}

juce::String NativeAudioTap::virtualGroupName (bool inputs)
{
    return inputs ? "Cortex Rack Receives (1-3)" : "Cortex Rack Sends (1-3)";
}

juce::StringArray NativeAudioTap::virtualGroupMembers (bool inputs)
{
    const juce::String base = inputs ? "Cortex Rack Receive" : "Cortex Rack Send";
    return { base, base + " 2", base + " 3" };
}

bool NativeAudioTap::isVirtualDevice (const juce::String& name)
{
    return isLoopName (name) || name == virtualGroupName (true) || name == virtualGroupName (false)
        || virtualGroupMembers (true).contains (name) || virtualGroupMembers (false).contains (name);
}

bool NativeAudioTap::isSource (const juce::String& name)
{
    return name == "Mac Audio" || name == appGroupName() || name.startsWith ("App Audio | ");
}

static AudioObjectID findDevice (const juce::String& name)
{
    AudioObjectPropertyAddress address { kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize (kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr) return 0;
    juce::Array<AudioObjectID> devices;
    devices.resize ((int) (size / sizeof (AudioObjectID)));
    if (AudioObjectGetPropertyData (kAudioObjectSystemObject, &address, 0, nullptr, &size, devices.getRawDataPointer()) != noErr) return 0;
    for (auto device : devices)
    {
        AudioObjectPropertyAddress nameAddress { kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
        CFStringRef deviceName = nullptr;
        size = sizeof (deviceName);
        if (AudioObjectGetPropertyData (device, &nameAddress, 0, nullptr, &size, &deviceName) != noErr || deviceName == nullptr) continue;
        const bool matches = juce::String::fromCFString (deviceName) == name;
        CFRelease (deviceName);
        if (! matches) continue;
        return device;
    }
    return 0;
}

juce::String NativeAudioTap::installedLoopName()
{
    for (const auto* name : { virtualName, legacyVirtualName })
    {
        const auto device = findDevice (name);
        if (device == 0) continue;
        NSString* uid = CFBridgingRelease (processProperty<CFStringRef> (device, kAudioDevicePropertyDeviceUID));
        if ([uid isEqualToString:@(virtualUID)] && channelCount (name, true) == 2)
            return name;
    }
    return {};
}

int NativeAudioTap::channelCount (const juce::String& name, bool inputs)
{
    const auto device = findDevice (name);
    if (device == 0) return 0;
    AudioObjectPropertyAddress streams { kAudioDevicePropertyStreamConfiguration,
        inputs ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize (device, &streams, 0, nullptr, &size) != noErr) return 0;
    juce::MemoryBlock storage (size);
    auto* buffers = static_cast<AudioBufferList*> (storage.getData());
    if (AudioObjectGetPropertyData (device, &streams, 0, nullptr, &size, buffers) != noErr) return 0;
    int count = 0;
    for (UInt32 index = 0; index < buffers->mNumberBuffers; ++index)
        count += (int) buffers->mBuffers[index].mNumberChannels;
    return count;
}

void NativeAudioTap::alignVirtualDeviceRates (const juce::String& input, const juce::String& output)
{
    if (! isVirtualDevice (input) && ! isVirtualDevice (output)) return;
    AudioObjectPropertyAddress rateAddress { kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    double target = 48000;
    UInt32 size = sizeof (target);
    const auto clock = findDevice (isVirtualDevice (output) ? input : output);
    if (clock != 0) AudioObjectGetPropertyData (clock, &rateAddress, 0, nullptr, &size, &target);
    if (std::abs (target - 44100) > 0.5 && std::abs (target - 48000) > 0.5) return;
    for (const auto& name : { input, output })
    {
        if (! isVirtualDevice (name)) continue;
        const auto device = findDevice (name);
        if (device == 0) continue;
        double current = 0;
        size = sizeof (current);
        if (AudioObjectGetPropertyData (device, &rateAddress, 0, nullptr, &size, &current) != noErr || std::abs (current - target) < 0.5) continue;
        if (AudioObjectSetPropertyData (device, &rateAddress, 0, nullptr, sizeof (target), &target) != noErr) continue;
        // HAL applies virtual-device rate requests asynchronously.
        for (int attempt = 0; attempt < 50; ++attempt)
        {
            size = sizeof (current);
            if (AudioObjectGetPropertyData (device, &rateAddress, 0, nullptr, &size, &current) != noErr || std::abs (current - target) < 0.5) break;
            juce::Thread::sleep (10);
        }
    }
}

NativeAudioTap::~NativeAudioTap()
{
    if (aggregateID != 0)
        AudioHardwareDestroyAggregateDevice (aggregateID);
    if (@available (macOS 14.2, *))
        for (auto tapID : tapIDs)
            AudioHardwareDestroyProcessTap (tapID);
}

bool NativeAudioTap::openVirtualGroup (bool inputs, const juce::String& clockReference, juce::String& error)
{
    @autoreleasepool
    {
        const auto names = virtualGroupMembers (inputs);
        auto* subdevices = [NSMutableArray<NSDictionary*> array];
        auto* expectedUIDs = [NSMutableArray<NSString*> array];
        for (const auto& member : names)
        {
            const auto device = findDevice (member);
            AudioObjectPropertyAddress uidAddress { kAudioDevicePropertyDeviceUID,
                kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
            CFStringRef uidRef = nullptr;
            UInt32 size = sizeof (uidRef);
            if (device == 0 || AudioObjectGetPropertyData (device, &uidAddress, 0, nullptr, &size, &uidRef) != noErr
                || uidRef == nullptr)
            {
                error = "Install the updated virtual routing package and restart macOS to use all three endpoints.";
                return false;
            }
            NSString* uid = CFBridgingRelease (uidRef);
            [expectedUIDs addObject:uid];
            [subdevices addObject:@{ @kAudioSubDeviceUIDKey: uid,
                @kAudioSubDeviceDriftCompensationKey: @(subdevices.count != 0) }];
            alignVirtualDeviceRates (clockReference, member);
        }

        NSString* uid = NSUUID.UUID.UUIDString;
        NSString* name = [@"Rack Live Capture " stringByAppendingString:uid];
        const auto configuration = @{
            @kAudioAggregateDeviceNameKey: name,
            @kAudioAggregateDeviceUIDKey: uid,
            @kAudioAggregateDeviceIsPrivateKey: @YES,
            @kAudioAggregateDeviceMainSubDeviceKey: expectedUIDs[0],
            @kAudioAggregateDeviceSubDeviceListKey: subdevices
        };
        const auto code = AudioHardwareCreateAggregateDevice ((__bridge CFDictionaryRef) configuration, &aggregateID);
        if (code != noErr)
        {
            error = "Could not combine the virtual endpoints (" + juce::String (code) + ").";
            return false;
        }

        // Do not expose a saved channel number if the HAL reports a different order.
        AudioObjectPropertyAddress listAddress { kAudioAggregateDevicePropertyFullSubDeviceList,
            kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
        CFArrayRef list = nullptr;
        UInt32 size = sizeof (list);
        const auto listResult = AudioObjectGetPropertyData (aggregateID, &listAddress, 0, nullptr, &size, &list);
        NSArray* actualUIDs = CFBridgingRelease (list);
        deviceName = juce::String::fromUTF8 (name.UTF8String);
        if (listResult != noErr || ! [actualUIDs isEqualToArray:expectedUIDs]
            || channelCount (deviceName, inputs) != 2 * names.size())
        {
            error = "Core Audio did not expose the expected six channels in endpoint order.";
            return false;
        }
        return true;
    }
}

bool NativeAudioTap::openApps (const std::vector<AppAudioSource>& sources, juce::String& error)
{
    if (@available (macOS 14.2, *))
    {
        @autoreleasepool
        {
            const auto apps = runningAppAudio();
            auto* entries = [NSMutableArray<NSDictionary*> array];
            auto* orderedUIDs = [NSMutableArray<NSString*> array];
            // HAL places hardware/loopback subdevice channels before process taps.
            // Match by stable source ID so strip order is independent of input order.
            const auto loop = std::find_if (sources.begin(), sources.end(),
                [] (const auto& source) { return source.id == virtualUID; });
            const bool useLoop = loop != sources.end();
            const auto loopName = useLoop ? installedLoopName() : juce::String();
            if (useLoop)
            {
                if (loopName.isEmpty())
                {
                    error = "Rack Live Audio Loop is unavailable. Install the driver and restart macOS.";
                    return false;
                }
                activeApps.push_back (*loop);
            }
            for (const auto& source : sources)
            {
                if (source.id == virtualUID) continue;
                auto* processes = [NSMutableArray<NSNumber*> array];
                AppAudioProcessState playing { source, {} };
                for (const auto& app : apps)
                {
                    if (app.source.id != source.id) continue;
                    for (auto process : app.processes)
                        [processes addObject:@(process)];
                    for (auto process : app.playingProcesses)
                        playing.processes.addIfNotAlreadyThere (process);
                }

                // Idle browser helpers need no tap. With a loopback source,
                // let HAL open the stereo device directly until a player starts.
                // checkAppCapture reconnects when an assigned app begins output.
                if (processes.count == 0 || (useLoop && playing.processes.isEmpty()))
                    continue;
                playing.stereoOutput = playerOutput (playing);
                CATapDescription* tap = nil;
                if (playing.stereoOutput)
                {
                    NSString* uid = CFBridgingRelease (processProperty<CFStringRef> (playing.stereoOutput, kAudioDevicePropertyDeviceUID));
                    if (uid.length)
                        tap = [[CATapDescription alloc] initWithProcesses:@[@(playing.processes[0])]
                                                           andDeviceUID:uid withStream:0];
                }
                if (tap == nil)
                    tap = [[CATapDescription alloc] initStereoMixdownOfProcesses:processes];
                NSString* label = [NSString stringWithUTF8String:source.name.toRawUTF8()];
                tap.name = label != nil ? label : @"Rack Live App Capture";

                AudioObjectID tapID = 0;
                const auto code = createSerialTap (tap, &tapID);
                if (code != noErr)
                {
                    error = "Could not capture " + source.name + " (" + juce::String (code) + "). Check macOS system audio recording permission.";
                    return false;
                }
                tapIDs.push_back (tapID);
                [orderedUIDs addObject:tap.UUID.UUIDString];
                [entries addObject:@{ @kAudioSubTapUIDKey: tap.UUID.UUIDString, @kAudioSubTapDriftCompensationKey: @YES }];
                activeApps.push_back (source);
                attachedPlayingProcesses.push_back (std::move (playing));
            }
            if (entries.count == 0 && useLoop)
            {
                deviceName = loopName;
                return true;
            }
            if (entries.count == 0)
            {
                error = "None of the selected apps has audio available. Start playback and refresh App Audio.";
                return false;
            }

            NSString* uid = NSUUID.UUID.UUIDString;
            NSString* name = [@"Rack Live Capture " stringByAppendingString:uid];
            NSMutableDictionary* configuration = [@{
                @kAudioAggregateDeviceNameKey: name,
                @kAudioAggregateDeviceUIDKey: uid,
                @kAudioAggregateDeviceIsPrivateKey: @YES,
                @kAudioAggregateDeviceTapAutoStartKey: @YES,
                @kAudioAggregateDeviceTapListKey: entries
            } mutableCopy];
            if (useLoop)
            {
                configuration[@kAudioAggregateDeviceMainSubDeviceKey] = @(virtualUID);
                configuration[@kAudioAggregateDeviceSubDeviceListKey] = @[@{ @kAudioSubDeviceUIDKey: @(virtualUID) }];
            }
            const auto code = AudioHardwareCreateAggregateDevice ((__bridge CFDictionaryRef) configuration, &aggregateID);
            if (code != noErr)
            {
                error = "Could not combine the selected apps (" + juce::String (code) + ").";
                return false;
            }
            AudioObjectPropertyAddress address { kAudioAggregateDevicePropertyTapList,
                kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
            CFArrayRef tapList = nullptr;
            UInt32 size = sizeof (tapList);
            const auto listResult = AudioObjectGetPropertyData (aggregateID, &address, 0, nullptr, &size, &tapList);
            NSArray* actualUIDs = CFBridgingRelease (tapList);
            deviceName = juce::String::fromUTF8 (name.UTF8String);
            if (listResult != noErr || ! [actualUIDs isEqualToArray:orderedUIDs]
                || channelCount (deviceName, true) != 2 * (int) activeApps.size())
            {
                error = "Core Audio did not expose a stereo input for every app in the expected order.";
                return false;
            }
            return true;
        }
    }
    error = "App audio capture requires macOS 14.2 or later.";
    return false;
}

bool NativeAudioTap::open (const juce::String& source, juce::String& error)
{
    if (@available (macOS 14.2, *))
    {
        @autoreleasepool
        {
            NSMutableArray<NSNumber*>* selected = [NSMutableArray array];
            if (source == "Mac Audio")
            {
                pid_t pid = getpid();
                AudioObjectID ownProcess = 0;
                UInt32 size = sizeof (ownProcess);
                AudioObjectPropertyAddress address { kAudioHardwarePropertyTranslatePIDToProcessObject,
                    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
                const auto code = AudioObjectGetPropertyData (kAudioObjectSystemObject, &address,
                    sizeof (pid), &pid, &size, &ownProcess);
                if (code != noErr || ownProcess == 0)
                {
                    error = "Could not exclude Rack Live from Mac audio capture.";
                    return false;
                }
                [selected addObject:@(ownProcess)];
            }
            else
            {
                const auto identifier = source.fromFirstOccurrenceOf ("App Audio | ", false, false);
                for (auto process : audioProcesses())
                    if (bundleID (process) == identifier)
                        [selected addObject:@(process)];
                if (selected.count == 0)
                {
                    error = "The source app is unavailable. Start playback in the app and select it again.";
                    return false;
                }
            }
            CATapDescription* description = source == "Mac Audio"
                ? [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:selected]
                : [[CATapDescription alloc] initStereoMixdownOfProcesses:selected];
            description.name = @"Rack Live App Capture";
            AudioObjectID tapID = 0;
            auto code = createSerialTap (description, &tapID);
            if (code != noErr)
            {
                error = "App capture failed (" + juce::String (code) + "). Allow system audio recording in macOS Privacy settings.";
                return false;
            }
            tapIDs.push_back (tapID);
            NSString* uid = NSUUID.UUID.UUIDString;
            NSString* name = [@"Rack Live Capture " stringByAppendingString:uid];
            NSDictionary* configuration = @{
                @kAudioAggregateDeviceNameKey: name,
                @kAudioAggregateDeviceUIDKey: uid,
                @kAudioAggregateDeviceIsPrivateKey: @YES,
                @kAudioAggregateDeviceTapAutoStartKey: @YES,
                @kAudioAggregateDeviceTapListKey: @[
                    @{ @kAudioSubTapUIDKey: description.UUID.UUIDString,
                       @kAudioSubTapDriftCompensationKey: @YES }]
            };
            code = AudioHardwareCreateAggregateDevice ((__bridge CFDictionaryRef) configuration, &aggregateID);
            if (code != noErr)
            {
                error = "Could not open captured audio (" + juce::String (code) + ").";
                return false;
            }
            deviceName = juce::String::fromUTF8 (name.UTF8String);
            return true;
        }
    }
    error = "App audio capture requires macOS 14.2 or later.";
    return false;
}
