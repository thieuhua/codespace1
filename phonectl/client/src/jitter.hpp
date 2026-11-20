#pragma once
#include <deque>
#include <utility>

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
}
