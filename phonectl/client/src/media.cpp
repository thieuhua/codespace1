#include "media.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <cstdlib>
#include <filesystem>
extern "C" {
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

namespace phone {
double nowMs() { return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static void check(int code,const char* name) {
    if(code<0) { char error[AV_ERROR_MAX_STRING_SIZE]; av_strerror(code,error,sizeof(error)); throw std::runtime_error(std::string(name)+": "+error); }
}
Logger::Logger(const std::string& path) {
    if(!path.empty()) {
        file_.open(std::filesystem::path(std::u8string(path.begin(),path.end())),std::ios::app);
        if(!file_) throw std::runtime_error("cannot open log file");
    }
}
void Logger::write(const std::string& message) {
    std::lock_guard lock(mutex_);
    auto timestamp=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::cerr<<timestamp<<" "<<message<<std::endl;
    if(file_) { file_<<timestamp<<" "<<message<<std::endl; }
}
void LatestFrame::publish(Frame frame) { std::lock_guard lock(mutex_); frame_=std::move(frame); }
Frame LatestFrame::take() { std::lock_guard lock(mutex_); return std::move(frame_); }
AVPixelFormat Decoder::chooseFormat(AVCodecContext* ctx,const AVPixelFormat* formats) {
    auto* self=static_cast<Decoder*>(ctx->opaque);
    if(self->useHardware_) {
        for(auto p=formats;*p!=AV_PIX_FMT_NONE;++p) if(*p==AV_PIX_FMT_D3D11) return *p;
        self->log_.write("video: D3D11VA format unavailable, using software");
        self->useHardware_=false;
    }
    for(auto p=formats;*p!=AV_PIX_FMT_NONE;++p) if(*p==AV_PIX_FMT_YUV420P || *p==AV_PIX_FMT_NV12 || *p==AV_PIX_FMT_YUVJ420P) return *p;
    return formats[0];
}
Decoder::Decoder(Logger& log,Codec codec,int width,int height):log_(log),codec_(codec),width_(width),height_(height) {
    if(codec_!=Codec::Opus) {
        const char* mode=std::getenv("PHONECTL_VIDEO_DECODER");
        if(!mode || std::strcmp(mode,"software")) {
            int result=av_hwdevice_ctx_create(&hardware_,AV_HWDEVICE_TYPE_D3D11VA,nullptr,nullptr,0);
            useHardware_=result>=0;
            log_.write(useHardware_?"video: trying D3D11VA":"video: D3D11VA unavailable, using software");
        } else log_.write("video: software decoding requested");
    }
    // Open lazily: Opus config must become extradata before avcodec_open2().
}
Decoder::~Decoder() { avcodec_free_context(&context_); av_buffer_unref(&hardware_); }
void Decoder::open() {
    AVCodecID id=codec_==Codec::H264?AV_CODEC_ID_H264:codec_==Codec::H265?AV_CODEC_ID_HEVC:AV_CODEC_ID_OPUS;
    const AVCodec* decoder=avcodec_find_decoder(id);
    if(!decoder) throw std::runtime_error("FFmpeg decoder not available");
    context_=avcodec_alloc_context3(decoder);
    if(!context_) throw std::bad_alloc();
    context_->pkt_timebase={1,1000000}; context_->thread_count=1;
    context_->flags|=AV_CODEC_FLAG_LOW_DELAY;
    context_->width=width_; context_->height=height_;
    context_->opaque=this;
    if(codec_==Codec::Opus) {
        context_->sample_rate=48000; av_channel_layout_default(&context_->ch_layout,2);
        context_->extradata=static_cast<uint8_t*>(av_mallocz(config_.size()+AV_INPUT_BUFFER_PADDING_SIZE));
        if(!context_->extradata) throw std::bad_alloc();
        std::memcpy(context_->extradata,config_.data(),config_.size()); context_->extradata_size=int(config_.size());
    } else {
        context_->get_format=chooseFormat;
        if(useHardware_) { context_->hw_device_ctx=av_buffer_ref(hardware_); if(!context_->hw_device_ctx) throw std::bad_alloc(); }
    }
    check(avcodec_open2(context_,decoder,nullptr),"open decoder");
}
std::vector<Frame> Decoder::decode(View data,const Header& h) {
    if(!context_) open();
    AVPacket* raw=av_packet_alloc();
    if(!raw) throw std::bad_alloc();
    std::unique_ptr<AVPacket,void(*)(AVPacket*)> packet(raw,[](AVPacket* p){ av_packet_free(&p); });
    check(av_new_packet(raw,int(data.size())),"allocate packet");
    std::memcpy(raw->data,data.data(),data.size()); raw->pts=raw->dts=int64_t(h.pts);
    if(h.key) raw->flags|=AV_PKT_FLAG_KEY;
    check(avcodec_send_packet(context_,raw),"send packet");
    std::vector<Frame> result;
    for(;;) {
        Frame frame(av_frame_alloc()); if(!frame) throw std::bad_alloc();
        int status=avcodec_receive_frame(context_,frame.get());
        if(status==AVERROR(EAGAIN) || status==AVERROR_EOF) break;
        check(status,"receive frame");
        if(frame->format==AV_PIX_FMT_D3D11) {
            Frame cpu(av_frame_alloc()); if(!cpu) throw std::bad_alloc();
            check(av_hwframe_transfer_data(cpu.get(),frame.get(),0),"transfer D3D11 frame");
            check(av_frame_copy_props(cpu.get(),frame.get()),"copy frame properties"); frame=std::move(cpu);
            if(!hardwareFrameLogged_) { hardwareFrameLogged_=true; log_.write("video: transferred D3D11VA frame to CPU"); }
        }
        result.push_back(std::move(frame));
    }
    return result;
}
std::vector<Frame> Decoder::push(const Header& h,const Bytes& data) {
    if(h.config) {
        if(codec_==Codec::Opus) {
            if(data.size()<19 || std::memcmp(data.data(),"OpusHead",8) || data[8]>15 || data[9]<1 || data[9]>2 || data[18]!=0)
                throw ProtocolError("invalid or unsupported OpusHead");
            avcodec_free_context(&context_);
        }
        config_=data; mergeConfig_=true; return {};
    }
    if(codec_==Codec::Opus && config_.empty()) throw ProtocolError("Opus media before config");
    if(waitKey_ && !h.key) return {};
    waitKey_=false;
    Bytes merged;
    View packet=data;
    if(codec_!=Codec::Opus && mergeConfig_) {
        merged=config_; merged.insert(merged.end(),data.begin(),data.end()); packet=merged; mergeConfig_=false;
    }
    try { return decode(packet,h); }
    catch(const std::runtime_error& e) {
        if(!useHardware_) throw;
        log_.write(std::string("video: D3D11VA failed; falling back to software: ")+e.what());
        useHardware_=false; avcodec_free_context(&context_); av_buffer_unref(&hardware_);
        if(!h.key) { waitKey_=true; mergeConfig_=true; return {}; }
        merged=config_; merged.insert(merged.end(),data.begin(),data.end());
        return decode(merged,h);
    }
}
AudioOutput::~AudioOutput() {
    if(device_) SDL_CloseAudioDevice(device_);
    swr_free(&swr_); av_channel_layout_uninit(&inputLayout_);
}
void AudioOutput::callback(void* userdata,Uint8* stream,int len) {
    auto& self=*static_cast<AudioOutput*>(userdata);
    std::memset(stream,0,size_t(len));
    auto* out=reinterpret_cast<float*>(stream); size_t wanted=size_t(len)/sizeof(float);
    std::lock_guard lock(self.mutex_);
    if(self.buffering_) {
        if(self.samples_.size()<size_t(self.targetMs_.load()*96)) return;
        self.buffering_=false; self.everPlayed_=true;
    }
    size_t count=std::min(wanted,self.samples_.size());
    for(size_t i=0;i<count;++i) { out[i]=self.samples_.front(); self.samples_.pop_front(); }
    self.bufferedMs_=uint32_t(self.samples_.size()/96);
    if(count<wanted && self.everPlayed_) { self.buffering_=true; ++self.underruns_; }
}
void AudioOutput::arrival(double date,double pts) {
    jitter_.observe(date,pts);
    unsigned count=underruns_.exchange(0);
    for(unsigned i=0;i<count;++i) jitter_.underrun(date);
    targetMs_=jitter_.target(date);
    if(date-lastStats_>5000) {
        log_.write("audio: buffer="+std::to_string(bufferedMs())+"ms target="+std::to_string(int(targetMs_.load()))+"ms");
        lastStats_=date;
    }
}
void AudioOutput::push(const AVFrame& frame) {
    if(!device_) {
        SDL_AudioSpec requested{},obtained{}; requested.freq=48000; requested.format=AUDIO_F32SYS;
        requested.channels=2; requested.samples=512; requested.callback=callback; requested.userdata=this;
        device_=SDL_OpenAudioDevice(nullptr,0,&requested,&obtained,0);
        if(!device_) throw std::runtime_error(std::string("open SDL audio: ")+SDL_GetError());
        SDL_PauseAudioDevice(device_,0);
        log_.write("audio: opened 48000Hz stereo float output");
    }
    if(!swr_ || inputRate_!=frame.sample_rate || inputFormat_!=frame.format || av_channel_layout_compare(&inputLayout_,&frame.ch_layout)) {
        swr_free(&swr_); av_channel_layout_uninit(&inputLayout_);
        check(av_channel_layout_copy(&inputLayout_,&frame.ch_layout),"copy audio layout");
        inputRate_=frame.sample_rate; inputFormat_=frame.format;
        AVChannelLayout stereo=AV_CHANNEL_LAYOUT_STEREO;
        check(swr_alloc_set_opts2(&swr_,&stereo,AV_SAMPLE_FMT_FLT,48000,&inputLayout_,AVSampleFormat(frame.format),frame.sample_rate,0,nullptr),"allocate resampler");
        check(swr_init(swr_),"init resampler");
    }
    check(swr_set_compensation(swr_,JitterTarget::compensation(bufferedMs(),targetMs_),48000),"compensate audio clock");
    int capacity=swr_get_out_samples(swr_,frame.nb_samples);
    check(capacity,"audio capacity");
    std::vector<float> output(size_t(capacity)*2); uint8_t* dest=reinterpret_cast<uint8_t*>(output.data());
    int count=swr_convert(swr_,&dest,capacity,const_cast<const uint8_t**>(frame.extended_data),frame.nb_samples);
    check(count,"resample audio");
    std::lock_guard lock(mutex_);
    samples_.insert(samples_.end(),output.begin(),output.begin()+count*2);
    bufferedMs_=uint32_t(samples_.size()/96);
}
}
