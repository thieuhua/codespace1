#pragma once
#include "protocol.hpp"
#include "jitter.hpp"
#include <SDL.h>
#include <atomic>
#include <deque>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libswresample/swresample.h>
}

namespace phone {
double nowMs();
class Logger {
    std::mutex mutex_;
    std::ofstream file_;
public:
    explicit Logger(const std::string& path);
    void write(const std::string& message);
};
struct FrameDeleter { void operator()(AVFrame* frame) const { av_frame_free(&frame); } };
using Frame = std::unique_ptr<AVFrame,FrameDeleter>;
class LatestFrame {
    std::mutex mutex_;
    Frame frame_;
public:
    void publish(Frame frame);
    Frame take();
};
// Owned by a single demux thread. FFmpeg-owned buffers never cross it except AVFrame references.
class Decoder {
    Logger& log_;
    Codec codec_;
    AVCodecContext* context_{};
    AVBufferRef* hardware_{};
    Bytes config_;
    bool useHardware_{}, mergeConfig_{}, waitKey_{}, hardwareFrameLogged_{};
    int width_{},height_{};
    void open();
    std::vector<Frame> decode(View data,const Header& header);
    static AVPixelFormat chooseFormat(AVCodecContext*,const AVPixelFormat*);
public:
    Decoder(Logger& log,Codec codec,int width=0,int height=0);
    ~Decoder();
    Decoder(const Decoder&)=delete;
    std::vector<Frame> push(const Header& header,const Bytes& data);
};
class AudioOutput {
    Logger& log_;
    SDL_AudioDeviceID device_{};
    SwrContext* swr_{};
    AVChannelLayout inputLayout_{};
    int inputRate_{},inputFormat_{-1};
    std::mutex mutex_;
    std::deque<float> samples_;
    bool buffering_{true},everPlayed_{};
    std::atomic<unsigned> underruns_{};
    std::atomic<uint32_t> bufferedMs_{};
    std::atomic<double> targetMs_{40};
    JitterTarget jitter_;
    double lastStats_{};
    static void callback(void* userdata,Uint8* stream,int len);
public:
    explicit AudioOutput(Logger& log):log_(log) {}
    ~AudioOutput();
    void arrival(double date,double pts);
    void push(const AVFrame& frame);
    uint32_t bufferedMs() const { return bufferedMs_.load(); }
};
}
