#include <CoreAudio/CoreAudio.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>

struct Probe
{
    std::atomic<unsigned> matches { 0 }, mismatches { 0 };
};

static float testSample(double time)
{
    // -100 dBFS to keep an inadvertently monitored probe inaudible.
    return 0.00001f * std::sin(static_cast<float>(time) * 0.007f);
}

static OSStatus process(AudioObjectID, const AudioTimeStamp*,
                        const AudioBufferList* input, const AudioTimeStamp* inputTime,
                        AudioBufferList* output, const AudioTimeStamp* outputTime, void* context)
{
    auto& probe = *static_cast<Probe*>(context);
    if (output && output->mNumberBuffers == 1 && output->mBuffers[0].mNumberChannels == 2)
    {
        auto& buffer = output->mBuffers[0];
        auto* samples = static_cast<float*>(buffer.mData);
        if (samples)
            for (unsigned frame = 0; frame < buffer.mDataByteSize / (2 * sizeof(float)); ++frame)
                samples[frame * 2] = samples[frame * 2 + 1] = testSample(outputTime->mSampleTime + frame);
    }
    if (input && input->mNumberBuffers == 1 && input->mBuffers[0].mNumberChannels == 2
        && inputTime->mSampleTime > 4096)
    {
        const auto& buffer = input->mBuffers[0];
        const auto* samples = static_cast<const float*>(buffer.mData);
        if (samples)
            for (unsigned frame = 0; frame < buffer.mDataByteSize / (2 * sizeof(float)); ++frame)
            {
                const auto expected = testSample(inputTime->mSampleTime + frame - 1024);
                if (std::abs(samples[frame * 2] - expected) < 0.00000001f
                    && std::abs(samples[frame * 2 + 1] - expected) < 0.00000001f)
                    ++probe.matches;
                else
                    ++probe.mismatches;
            }
    }
    return noErr;
}

int main()
{
    const auto uid = CFSTR("au.racklive.audio.device");
    AudioObjectID device = 0;
    AudioObjectPropertyAddress address { kAudioHardwarePropertyTranslateUIDToDevice,
        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    UInt32 size = sizeof(device);
    auto result = AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, sizeof(uid), &uid, &size, &device);

    if (result != noErr || device == 0)
    {
        std::fprintf(stderr, "Rack Live Audio Loop is not loaded by Core Audio.\n");
        return 2;
    }
    Probe probe;
    AudioDeviceIOProcID callback = nullptr;
    result = AudioDeviceCreateIOProcID(device, process, &probe, &callback);
    if (result == noErr) result = AudioDeviceStart(device, callback);
    if (result != noErr)
    {
        if (callback) AudioDeviceDestroyIOProcID(device, callback);
        std::fprintf(stderr, "Could not start virtual device (%d).\n", (int)result);
        return 3;
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));
    AudioDeviceStop(device, callback);
    AudioDeviceDestroyIOProcID(device, callback);
    std::printf("Rack Live Audio Loop: %u matching frames, %u mismatches\n", probe.matches.load(), probe.mismatches.load());
    return probe.matches > 10000 && probe.mismatches == 0 ? 0 : 4;
}
