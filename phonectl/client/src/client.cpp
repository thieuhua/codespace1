#include "net.hpp"
#include "client.hpp"
#include "input.hpp"
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <map>
#include <thread>

namespace phone {
Options parseOptions(int argc,char** argv) {
    Options o;
    for(int i=1;i<argc;++i) {
        std::string arg=argv[i];
        auto value=[&]() -> std::string { if(++i>=argc) throw std::runtime_error("missing value for "+arg); return argv[i]; };
        if(arg=="--help" || arg=="-h") o.help=true;
        else if(arg=="--port") {
            auto s=value(); unsigned p{}; auto [end,err]=std::from_chars(s.data(),s.data()+s.size(),p);
            if(err!=std::errc() || end!=s.data()+s.size() || !p || p>65535) throw std::runtime_error("invalid --port");
            o.port=uint16_t(p);
        } else if(arg=="--title") o.title=value();
        else if(arg=="--log") o.log=value();
        else if(arg=="--no-audio") o.audio=false;
        else if(arg=="--no-control") o.control=false;
        else if(arg=="--turn-screen-off") o.screenOff=true;
        else throw std::runtime_error("unknown option: "+arg);
    }
    if(!o.help && !o.port) throw std::runtime_error("--port is required");
    if(o.screenOff && !o.control) throw std::runtime_error("--turn-screen-off requires control");
    return o;
}
namespace {
class Session {
    const Options& options_;
    Logger& log_;
    Socket video_,audio_,control_;
    AudioOutput audioOutput_;
    LatestFrame latest_;
    std::mutex stateMutex_;
    std::string deviceName_;
    std::atomic<bool> stop_{},failed_{};
    std::atomic<uint64_t> completed_{};
    std::condition_variable ackWake_;
    std::mutex ackMutex_;
    std::vector<std::thread> workers_;
    SDL_Window* window_{};
    SDL_Renderer* renderer_{};
    SDL_Texture* texture_{};
    int frameWidth_{},frameHeight_{},textureFormat_{-1};
    bool touching_{},rendered_{},titleSet_{};
    std::map<SDL_Keycode,std::pair<uint32_t,uint32_t>> heldKeys_;
    void failure(const std::string& message) {
        if(stop_.load()) return;
        if(!failed_.exchange(true)) log_.write("ERROR: "+message);
        stop_=true; ackWake_.notify_all();
    }
    template<class Fn> void start(const char* role,Fn fn) {
        workers_.emplace_back([this,role,fn] {
            try { fn(); } catch(const std::exception& e) { failure(std::string(role)+": "+e.what()); }
            log_.write(std::string(role)+" thread stopped");
        });
    }
    void completed(uint64_t value) { completed_=value; ackWake_.notify_one(); }
    void videoLoop() {
        auto device=phone::deviceName(video_.read(64));
        { std::lock_guard lock(stateMutex_); deviceName_=device; }
        log_.write("device: "+device);
        Codec codec=parseCodec(video_.read(4),true);
        uint64_t received=68;
        std::unique_ptr<Decoder> decoder;
        while(!stop_) {
            Header h=parseHeader(video_.read(12),true); received+=12;
            if(h.session) {
                completed(received);
                log_.write("video session: "+std::to_string(h.width)+"x"+std::to_string(h.height)+(h.clientResize?" client resize":""));
                decoder=std::make_unique<Decoder>(log_,codec,int(h.width),int(h.height));
            } else {
                if(!decoder) throw ProtocolError("video media before initial session");
                Bytes data=video_.read(h.size); received+=data.size();
                completed(received); // Receive feedback is independent of decoding/rendering.
                auto frames=decoder->push(h,data);
                for(auto& frame:frames) latest_.publish(std::move(frame));
            }
        }
    }
    void audioLoop() {
        Codec codec=parseCodec(audio_.read(4),false);
        if(codec==Codec::Disabled) { log_.write("audio: explicitly disabled by server"); return; }
        Decoder decoder(log_,codec);
        while(!stop_) {
            Header h=parseHeader(audio_.read(12),false);
            Bytes data=audio_.read(h.size);
            if(!h.config) audioOutput_.arrival(nowMs(),double(h.pts)/1000);
            auto frames=decoder.push(h,data);
            for(auto& frame:frames) audioOutput_.push(*frame);
        }
    }
    void controlLoop() {
        while(!stop_) {
            auto type=control_.read(1)[0];
            auto prefix=control_.read(deviceMessagePrefixSize(type));
            auto length=deviceMessagePayloadSize(type,prefix);
            control_.read(length); // Drain clipboard/ACK/UHID notifications; host clipboard is opt-in future work.
        }
    }
    void ackLoop() {
        uint64_t sent=0; double next=0;
        std::unique_lock lock(ackMutex_);
        while(!stop_) {
            // Bounded wait also covers shutdown racing the condition-variable notification.
            ackWake_.wait_for(lock,std::chrono::milliseconds(10),[&]{ return stop_ || completed_.load()!=sent; });
            if(stop_) break;
            if(completed_.load()==sent) continue;
            double remaining=next-nowMs();
            if(remaining>0) ackWake_.wait_for(lock,std::chrono::duration<double,std::milli>(remaining),[&]{return stop_.load();});
            if(stop_) break;
            sent=completed_.load();
            lock.unlock(); video_.write(ack(sent,audioOutput_.bufferedMs())); lock.lock();
            next=nowMs()+10;
        }
    }
    void send(const Bytes& data) { if(options_.control) control_.write(data); }
    SDL_Rect content() {
        int w,h; SDL_GetWindowSize(window_,&w,&h);
        return letterbox(w,h,frameWidth_,frameHeight_);
    }
    void releaseInput() {
        if(touching_) {
            int x,y; SDL_GetMouseState(&x,&y);
            auto p=mapPosition(x,y,content(),frameWidth_,frameHeight_,true);
            if(p) send(touch(3,*p,0,0,0));
            touching_=false; SDL_CaptureMouse(SDL_FALSE);
        }
        for(auto [sdl,held]:heldKeys_) { (void)sdl; send(key(1,held.first)); }
        heldKeys_.clear();
    }
    void input(const SDL_Event& e) {
        if(!options_.control) return;
        if(e.type==SDL_WINDOWEVENT && e.window.event==SDL_WINDOWEVENT_FOCUS_LOST) { releaseInput(); return; }
        if(e.type==SDL_TEXTINPUT) {
            if(!(SDL_GetModState()&(KMOD_CTRL|KMOD_GUI))) send(text(e.text.text));
        } else if(e.type==SDL_KEYDOWN || e.type==SDL_KEYUP) {
            auto k=e.key.keysym.sym;
            if(e.type==SDL_KEYUP) {
                auto it=heldKeys_.find(k);
                if(it!=heldKeys_.end()) { send(key(1,it->second.first,0,androidMeta(e.key.keysym.mod))); heldKeys_.erase(it); }
            } else if(auto code=androidKey(k,e.key.keysym.mod)) {
                auto& held=heldKeys_[k];
                held.first=*code; held.second=e.key.repeat?held.second+1:0;
                send(key(0,*code,held.second,androidMeta(e.key.keysym.mod)));
            }
        } else if(e.type==SDL_MOUSEBUTTONDOWN || e.type==SDL_MOUSEBUTTONUP) {
            bool down=e.type==SDL_MOUSEBUTTONDOWN;
            if(e.button.button==SDL_BUTTON_RIGHT) send(back(down?0:1));
            else if(e.button.button==SDL_BUTTON_MIDDLE) send(key(down?0:1,3));
            else if(e.button.button==SDL_BUTTON_LEFT && (down || touching_)) {
                auto p=mapPosition(e.button.x,e.button.y,content(),frameWidth_,frameHeight_,touching_);
                if(p) {
                    send(touch(down?0:1,*p,down?65535:0,1,down?1:0));
                    touching_=down; SDL_CaptureMouse(down?SDL_TRUE:SDL_FALSE);
                }
            }
        } else if(e.type==SDL_MOUSEMOTION && touching_) {
            auto p=mapPosition(e.motion.x,e.motion.y,content(),frameWidth_,frameHeight_,true);
            if(p) send(touch(2,*p,65535,0,1));
        } else if(e.type==SDL_MOUSEWHEEL) {
            int x,y; auto buttons=SDL_GetMouseState(&x,&y);
            auto p=mapPosition(x,y,content(),frameWidth_,frameHeight_,false);
            float sign=e.wheel.direction==SDL_MOUSEWHEEL_FLIPPED?-1.0f:1.0f;
            if(p) send(scroll(*p,e.wheel.preciseX*sign,e.wheel.preciseY*sign,(buttons&SDL_BUTTON_LMASK)?1:0));
        }
    }
    void render(Frame frame) {
        int format=frame->format;
        if(format!=AV_PIX_FMT_NV12 && format!=AV_PIX_FMT_YUV420P && format!=AV_PIX_FMT_YUVJ420P)
            throw std::runtime_error("unsupported decoded pixel format "+std::to_string(format)+" (MVP requires 8-bit NV12/YUV420P)");
        if(frame->width!=frameWidth_ || frame->height!=frameHeight_ || textureFormat_!=format) {
            releaseInput();
            if(texture_) SDL_DestroyTexture(texture_);
            texture_=SDL_CreateTexture(renderer_,format==AV_PIX_FMT_NV12?SDL_PIXELFORMAT_NV12:SDL_PIXELFORMAT_IYUV,
                                       SDL_TEXTUREACCESS_STREAMING,frame->width,frame->height);
            if(!texture_) throw std::runtime_error(std::string("create texture: ")+SDL_GetError());
            frameWidth_=frame->width; frameHeight_=frame->height; textureFormat_=format;
            SDL_Rect bounds{0,0,1280,900}; SDL_GetDisplayUsableBounds(SDL_GetWindowDisplayIndex(window_),&bounds);
            auto fit=letterbox(std::max(1,bounds.w-80),std::max(1,bounds.h-100),frameWidth_,frameHeight_);
            double scale=std::min(1.0,std::min(double(fit.w)/frameWidth_,double(fit.h)/frameHeight_));
            SDL_SetWindowSize(window_,std::max(1,int(frameWidth_*scale)),std::max(1,int(frameHeight_*scale)));
            log_.write("video texture: "+std::to_string(frameWidth_)+"x"+std::to_string(frameHeight_));
        }
        int result;
        if(format==AV_PIX_FMT_NV12) result=SDL_UpdateNVTexture(texture_,nullptr,frame->data[0],frame->linesize[0],frame->data[1],frame->linesize[1]);
        else result=SDL_UpdateYUVTexture(texture_,nullptr,frame->data[0],frame->linesize[0],frame->data[1],frame->linesize[1],frame->data[2],frame->linesize[2]);
        if(result) throw std::runtime_error(std::string("update texture: ")+SDL_GetError());
        if(!rendered_) { rendered_=true; log_.write("video: rendered first frame"); }
    }
public:
    Session(const Options& options,Logger& log):options_(options),log_(log),audioOutput_(log) {}
    ~Session() {
        stop_=true; ackWake_.notify_all(); video_.shutdown(); audio_.shutdown(); control_.shutdown();
        for(auto& worker:workers_) if(worker.joinable()) worker.join();
        log_.write("session workers joined");
        if(texture_) SDL_DestroyTexture(texture_);
        if(renderer_) SDL_DestroyRenderer(renderer_);
        if(window_) SDL_DestroyWindow(window_);
    }
    int run() {
        video_.connect(options_.port);
        video_.receiveTimeout(10000);
        if(video_.read(1)[0]!=0) throw ProtocolError("invalid dummy byte");
        video_.receiveTimeout(0);
        if(options_.audio) audio_.connect(options_.port);
        if(options_.control) control_.connect(options_.port);
        log_.write("connected video"+std::string(options_.audio?"/audio":"")+(options_.control?"/control":""));
        window_=SDL_CreateWindow(options_.title.empty()?"phonectl":options_.title.c_str(),SDL_WINDOWPOS_CENTERED,SDL_WINDOWPOS_CENTERED,480,800,SDL_WINDOW_RESIZABLE);
        if(!window_) throw std::runtime_error(std::string("create window: ")+SDL_GetError());
        if(!SDL_GetHint(SDL_HINT_RENDER_DRIVER)) SDL_SetHint(SDL_HINT_RENDER_DRIVER,"direct3d11");
        renderer_=SDL_CreateRenderer(window_,-1,0);
        if(!renderer_) { SDL_SetHint(SDL_HINT_RENDER_DRIVER,""); renderer_=SDL_CreateRenderer(window_,-1,SDL_RENDERER_SOFTWARE); }
        if(!renderer_) throw std::runtime_error(std::string("create renderer: ")+SDL_GetError());
        SDL_RendererInfo info{}; SDL_GetRendererInfo(renderer_,&info); log_.write(std::string("renderer: ")+info.name);
        if(options_.control) SDL_StartTextInput();
        start("video",[this]{videoLoop();}); start("ACK",[this]{ackLoop();});
        if(options_.audio) start("audio",[this]{audioLoop();});
        if(options_.control) start("control",[this]{controlLoop();});
        if(options_.screenOff) send(displayPower(false));
        while(!stop_) {
            SDL_Event e;
            while(SDL_PollEvent(&e)) {
                if(e.type==SDL_QUIT || (e.type==SDL_WINDOWEVENT && e.window.event==SDL_WINDOWEVENT_CLOSE)) {
                    stop_=true; log_.write("window closed"); return failed_?1:0;
                }
                input(e);
            }
            if(options_.title.empty() && !titleSet_) {
                std::lock_guard lock(stateMutex_);
                if(!deviceName_.empty()) { SDL_SetWindowTitle(window_,deviceName_.c_str()); titleSet_=true; }
            }
            if(auto frame=latest_.take()) render(std::move(frame));
            SDL_SetRenderDrawColor(renderer_,0,0,0,255); SDL_RenderClear(renderer_);
            if(texture_) {
                int w,h; SDL_GetRendererOutputSize(renderer_,&w,&h);
                auto r=letterbox(w,h,frameWidth_,frameHeight_);
                if(SDL_RenderCopy(renderer_,texture_,nullptr,&r)) throw std::runtime_error(std::string("render copy: ")+SDL_GetError());
            }
            SDL_RenderPresent(renderer_); SDL_Delay(5);
        }
        return failed_?1:0;
    }
};
}
int runClient(const Options& options,Logger& log) {
    Winsock winsock;
    SDL_SetMainReady();
    if(SDL_Init(SDL_INIT_VIDEO|SDL_INIT_EVENTS|(options.audio?SDL_INIT_AUDIO:0))) throw std::runtime_error(std::string("SDL init: ")+SDL_GetError());
    struct Cleanup { ~Cleanup(){SDL_Quit();} } cleanup;
    Session session(options,log);
    return session.run();
}
}
