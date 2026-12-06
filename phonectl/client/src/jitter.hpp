#pragma once
#include <deque>
#include <utility>
#include <span>

namespace phone {
// All times in milliseconds. Arrival jitter = abs(delta arrival - delta PTS).
class JitterTarget {
    std::deque<std::pair<double,double>> samples_;
    double lastArrival_{}, lastPts_{}, boost_{}, boostDate_{};
    bool started_{};
public:
    void observe(double arrival, double pts);
    void underrun(double now);
    double target(double now) const;
    static int compensation(double bufferedMs, double targetMs);
};
// Fixed 48kHz stereo float queue. Owned under AudioOutput's callback mutex.
class AudioBuffer {
    std::deque<float> samples_;
    bool buffering_{true}, everPlayed_{}, trimOnStart_{true};
public:
    void restartPlayback();
    void push(std::span<const float> samples);
    // Writes silence when buffering/short; returns true on a playback underrun.
    bool read(std::span<float> output, double targetMs);
    double bufferedMs() const { return double(samples_.size())/96; }
};
}
