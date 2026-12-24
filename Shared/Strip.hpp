#pragma once
#if __has_include(<vecLib/vDSP.h>)
#include <vecLib/vDSP.h>
#else
#include <Accelerate/Accelerate.h>
#endif
#include <atomic>
#include <algorithm>
#include <cmath>

namespace racklive {
// Stereo balance follows Cortex Rack. Both taps share one scan of the samples.
// One writer on the audio thread. The display reads only the latest envelope.
struct Strip {
    std::atomic<float> gain{1}, pan{0};
    std::atomic<bool> muted{false};
    std::atomic<float> peakLeft{0}, peakRight{0}, preLeft{0}, preRight{0};
    float release=0.88f;
    unsigned lastFrames=0;
    double sampleRate=48000;
    // Only the render thread owns the transition state. A chain edit blends
    // from its last output for 2 ms, with no delay or steady-state processing.
    std::atomic<bool> edited{false};
    float tailSample[2]{}, anchor[2]{};
    unsigned remaining=0, duration=96;
    void prepare(double rate) {
        sampleRate=rate>0?rate:48000;
        tailSample[0]=tailSample[1]=0;
        remaining=0;
        edited=false;
        duration=std::max(1u,unsigned(sampleRate*.002));
        lastFrames=0;
        peakLeft=peakRight=preLeft=preRight=0;
    }
    void process(float* l,float* r,unsigned frames,bool meter=true) noexcept {
        if (!frames || !l || !r) return;
        const float g=muted.load(std::memory_order_relaxed)?0:gain.load(std::memory_order_relaxed);
        const float p=std::clamp(pan.load(std::memory_order_relaxed),-1.f,1.f);
        if(meter && frames!=lastFrames) {
            lastFrames=frames;
            release=float(std::exp(-double(frames)/(sampleRate*0.20)));
        }
        auto side=[&](float* data,float factor,std::atomic<float>& pre,std::atomic<float>& post){
            if(meter){
                float peak=0;
                vDSP_maxmgv(data,1,&peak,frames);
                if(!std::isfinite(peak)) peak=0;
                pre.store(std::max(peak,pre.load(std::memory_order_relaxed)*release),std::memory_order_relaxed);
                post.store(std::max(peak*factor,post.load(std::memory_order_relaxed)*release),std::memory_order_relaxed);
            }
            if(factor==0) vDSP_vclr(data,1,frames);
            else if(factor!=1) vDSP_vsmul(data,1,&factor,data,1,frames);
        };
        side(l,g*(1-std::max(0.f,p)),preLeft,peakLeft);
        side(r,g*(1+std::min(0.f,p)),preRight,peakRight);
        if(edited.load(std::memory_order_relaxed) && edited.exchange(false)){
            anchor[0]=tailSample[0];anchor[1]=tailSample[1];
            remaining=duration;
        }
        for(unsigned i=0;i<frames && remaining;++i){
            const float old=float(--remaining)/float(duration);
            l[i]+=old*(anchor[0]-l[i]);
            r[i]+=old*(anchor[1]-r[i]);
        }
        tailSample[0]=l[frames-1];tailSample[1]=r[frames-1];
    }
};
}
