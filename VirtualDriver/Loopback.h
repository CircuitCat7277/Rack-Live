#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <pthread.h>

// A fixed-delay, sample-time-addressed stereo loopback. Core Audio mixes all
// writers before WriteMix. Timestamp tags prevent replay after an underflow.
#define RACKLIVE_LOOP_FRAMES 32768
#define RACKLIVE_LOOP_DELAY 1024
static float rackLiveSamples[RACKLIVE_LOOP_FRAMES][2];
static int64_t rackLiveTimes[RACKLIVE_LOOP_FRAMES];
static pthread_mutex_t rackLiveLock = PTHREAD_MUTEX_INITIALIZER;

static void rackLiveLoopReset(void)
{
    pthread_mutex_lock(&rackLiveLock);
    memset(rackLiveSamples, 0, sizeof(rackLiveSamples));
    for (int i = 0; i < RACKLIVE_LOOP_FRAMES; ++i)
        rackLiveTimes[i] = INT64_MIN;
    pthread_mutex_unlock(&rackLiveLock);
}

static bool rackLiveLoopWrite(int64_t start, const float* samples, uint32_t frames)
{
    // Never wait on another audio callback.
    if (pthread_mutex_trylock(&rackLiveLock) != 0)
        return false;
    for (uint32_t i = 0; i < frames; ++i)
    {
        const int64_t time = start + i;
        const uint32_t slot = (uint64_t)time % RACKLIVE_LOOP_FRAMES;
        rackLiveSamples[slot][0] = samples[2 * i];
        rackLiveSamples[slot][1] = samples[2 * i + 1];
        rackLiveTimes[slot] = time;
    }
    pthread_mutex_unlock(&rackLiveLock);
    return true;
}

static void rackLiveLoopRead(int64_t start, float* samples, uint32_t frames)
{
    memset(samples, 0, frames * 2 * sizeof(float));
    if (pthread_mutex_trylock(&rackLiveLock) != 0)
        return;
    for (uint32_t i = 0; i < frames; ++i)
    {
        const int64_t time = start + i - RACKLIVE_LOOP_DELAY;
        const uint32_t slot = (uint64_t)time % RACKLIVE_LOOP_FRAMES;
        if (rackLiveTimes[slot] == time)
        {
            samples[2 * i] = rackLiveSamples[slot][0];
            samples[2 * i + 1] = rackLiveSamples[slot][1];
        }
    }
    pthread_mutex_unlock(&rackLiveLock);
}
