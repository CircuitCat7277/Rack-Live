#include "Loopback.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    float input[512], output[512];
    for (int i = 0; i < 512; ++i) input[i] = (float)i / 512.0f;
    rackLiveLoopReset();
    rackLiveLoopRead(0, output, 256);
    for (int i = 0; i < 512; ++i) assert(output[i] == 0);
    assert(rackLiveLoopWrite(0, input, 256));
    rackLiveLoopRead(RACKLIVE_LOOP_DELAY, output, 256);
    for (int i = 0; i < 512; ++i) assert(output[i] == input[i]);
    rackLiveLoopRead(RACKLIVE_LOOP_DELAY + 256, output, 256);
    for (int i = 0; i < 512; ++i) assert(output[i] == 0);
    assert(rackLiveLoopWrite(RACKLIVE_LOOP_FRAMES - 128, input, 256));
    rackLiveLoopRead(RACKLIVE_LOOP_FRAMES - 128 + RACKLIVE_LOOP_DELAY, output, 256);
    for (int i = 0; i < 512; ++i) assert(output[i] == input[i]);
    pthread_mutex_lock(&rackLiveLock);
    rackLiveLoopRead(RACKLIVE_LOOP_DELAY, output, 256);
    assert(!rackLiveLoopWrite(0, input, 256));
    pthread_mutex_unlock(&rackLiveLock);
    for (int i = 0; i < 512; ++i) assert(output[i] == 0);
    rackLiveLoopReset();
    rackLiveLoopRead(RACKLIVE_LOOP_FRAMES - 128 + RACKLIVE_LOOP_DELAY, output, 256);
    for (int i = 0; i < 512; ++i) assert(output[i] == 0);
    puts("Loopback tests passed");
}
