#include "jitter.hpp"
#include <algorithm>
#include <cmath>
#include <vector>

namespace phone {
void JitterTarget::observe(double now, double pts) {
    if (started_) samples_.emplace_back(now, std::abs((now-lastArrival_)-(pts-lastPts_)));
    lastArrival_=now; lastPts_=pts; started_=true;
    while (!samples_.empty() && samples_.front().first < now-5000) samples_.pop_front();
}
void JitterTarget::underrun(double now) {
    boost_ = std::min(260.0, std::max(0.0,boost_-(now-boostDate_)/1000.0)+20);
    boostDate_=now;
}
double JitterTarget::target(double now) const {
    std::vector<double> values;
    for (auto [date,jitter] : samples_) if (date >= now-5000) values.push_back(jitter);
    std::sort(values.begin(),values.end());
    double p95 = values.empty() ? 0 : values[size_t(std::ceil(values.size()*0.95))-1];
    return std::clamp(std::max(40.0,2*p95+20)+std::max(0.0,boost_-(now-boostDate_)/1000.0),40.0,300.0);
}
int JitterTarget::compensation(double buffered, double target) {
    // Over one second: at most ~4% rate change. Taper near the target to avoid jumps.
    if (std::abs(buffered-target) < 5) return 0;
    return int(std::clamp((target-buffered)*24.0,-1920.0,1920.0));
}
void AudioBuffer::restartPlayback() {
    buffering_=true; everPlayed_=false; trimOnStart_=true;
}
void AudioBuffer::push(std::span<const float> samples) {
    samples_.insert(samples_.end(),samples.begin(),samples.end());
}
bool AudioBuffer::read(std::span<float> output,double targetMs) {
    std::fill(output.begin(),output.end(),0);
    if(buffering_) {
        // Round to whole stereo frames and retain the newest target-sized tail.
        size_t target=size_t(std::ceil(targetMs*48))*2;
        if(samples_.size()<target) return false;
        if(trimOnStart_) {
            samples_.erase(samples_.begin(),samples_.end()-target);
            trimOnStart_=false;
        }
        buffering_=false; everPlayed_=true;
    }
    size_t count=std::min(output.size(),samples_.size());
    for(size_t i=0;i<count;++i) { output[i]=samples_.front(); samples_.pop_front(); }
    if(count<output.size() && everPlayed_) { buffering_=true; return true; }
    return false;
}
}
