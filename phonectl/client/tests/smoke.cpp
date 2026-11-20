#include "net.hpp"
#include "media.hpp"
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
extern "C" {
#include <libavutil/opt.h>
}
using namespace phone;
static void require(bool value,const std::string& message) { if(!value) throw std::runtime_error(message); }
struct Peer {
    SOCKET value=INVALID_SOCKET;
    explicit Peer(SOCKET s=INVALID_SOCKET):value(s) {}
    ~Peer(){ if(value!=INVALID_SOCKET)closesocket(value); }
    Peer(const Peer&)=delete;
    void send(View data) {
        while(!data.empty()) {
            // Force fragmentation across protocol fields, not just packet boundaries.
            int n=::send(value,reinterpret_cast<const char*>(data.data()),int(std::min<size_t>(data.size(),71)),0);
            require(n>0,"fake server send failed"); data=data.subspan(size_t(n));
        }
    }
    Bytes read(size_t size) {
        Bytes b(size); size_t pos=0;
        while(pos<size) { int n=recv(value,reinterpret_cast<char*>(b.data()+pos),int(size-pos),0); require(n>0,"fake server read failed"); pos+=size_t(n); }
        return b;
    }
    void timeouts() { DWORD ms=3000; setsockopt(value,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<char*>(&ms),sizeof(ms)); setsockopt(value,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<char*>(&ms),sizeof(ms)); }
};
struct Listener {
    Peer peer;
    uint16_t port{};
    Listener():peer(::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP)) {
        require(peer.value!=INVALID_SOCKET,"listen socket");
        sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        require(bind(peer.value,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==0,"bind");
        int len=sizeof(addr); getsockname(peer.value,reinterpret_cast<sockaddr*>(&addr),&len); port=ntohs(addr.sin_port);
        require(listen(peer.value,3)==0,"listen");
    }
    SOCKET accept() {
        fd_set reads; FD_ZERO(&reads); FD_SET(peer.value,&reads); timeval t{5,0};
        require(select(0,&reads,nullptr,nullptr,&t)>0,"accept timeout");
        SOCKET s=::accept(peer.value,nullptr,nullptr); require(s!=INVALID_SOCKET,"accept"); return s;
    }
};
struct Process {
    PROCESS_INFORMATION info{};
    Process(const std::string& exe,const std::string& args) {
        std::string command='"'+exe+"\" "+args;
        STARTUPINFOA startup{}; startup.cb=sizeof(startup);
        require(CreateProcessA(nullptr,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&info),"launch client");
    }
    ~Process() {
        if(info.hProcess) {
            if(WaitForSingleObject(info.hProcess,0)==WAIT_TIMEOUT) { TerminateProcess(info.hProcess,99); WaitForSingleObject(info.hProcess,2000); }
            CloseHandle(info.hProcess); CloseHandle(info.hThread);
        }
    }
    DWORD exitCode() {
        require(WaitForSingleObject(info.hProcess,5000)==WAIT_OBJECT_0,"client did not exit");
        DWORD code; GetExitCodeProcess(info.hProcess,&code); return code;
    }
};
static bool contains(const std::filesystem::path& path,const std::string& text) {
    std::ifstream f(path); std::string data((std::istreambuf_iterator<char>(f)),{}); return data.find(text)!=std::string::npos;
}
template<class Fn> static void until(Fn fn,const char* message) {
    double deadline=nowMs()+5000;
    while(nowMs()<deadline) { if(fn()) return; std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
    throw std::runtime_error(message);
}
static Bytes session(int w,int h,bool resize=false) { Bytes b{0x80,0,0,uint8_t(resize)}; put(b,w,4); put(b,h,4); return b; }
static Bytes packet(const Bytes& data,uint64_t pts,bool config=false,bool keyframe=false) {
    Bytes b; put(b,pts|(config?(1ULL<<62):0)|(keyframe?(1ULL<<61):0),8); put(b,data.size(),4); b.insert(b.end(),data.begin(),data.end()); return b;
}
struct Encoded { Bytes config,frame; };
static Encoded videoFixture(int w,int h,bool hevc) {
    const AVCodec* codec=avcodec_find_encoder_by_name(hevc?"libx265":"libx264");
    require(codec,"synthetic H26x encoder missing");
    AVCodecContext* raw=avcodec_alloc_context3(codec); require(raw,"allocate encoder");
    std::unique_ptr<AVCodecContext,void(*)(AVCodecContext*)> ctx(raw,[](AVCodecContext* p){avcodec_free_context(&p);});
    raw->width=w; raw->height=h; raw->pix_fmt=AV_PIX_FMT_YUV420P; raw->time_base={1,30}; raw->framerate={30,1}; raw->gop_size=1; raw->max_b_frames=0; raw->thread_count=1;
    av_opt_set(raw->priv_data,"preset","ultrafast",0); av_opt_set(raw->priv_data,"tune","zerolatency",0);
    if(hevc) av_opt_set(raw->priv_data,"x265-params","pools=none:frame-threads=1:log-level=error",0);
    require(avcodec_open2(raw,codec,nullptr)>=0,"open synthetic encoder");
    Frame frame(av_frame_alloc()); require(bool(frame),"allocate synthetic frame");
    frame->format=raw->pix_fmt; frame->width=w; frame->height=h; frame->pts=0;
    require(av_frame_get_buffer(frame.get(),32)>=0,"frame buffer");
    for(int plane=0;plane<3;++plane) for(int y=0;y<(plane?h/2:h);++y)
        std::fill_n(frame->data[plane]+y*frame->linesize[plane],plane?w/2:w,uint8_t(plane?128:90));
    require(avcodec_send_frame(raw,frame.get())>=0,"encode frame");
    AVPacket* p=av_packet_alloc(); require(p,"encode packet allocation");
    std::unique_ptr<AVPacket,void(*)(AVPacket*)> pkt(p,[](AVPacket* x){av_packet_free(&x);});
    require(avcodec_receive_packet(raw,p)>=0,"read encoded frame");
    Bytes bytes(p->data,p->data+p->size);
    // Split Annex B parameter sets/config from the first VCL NAL.
    for(size_t i=0;i+5<bytes.size();++i) {
        size_t prefix=0;
        if(bytes[i]==0 && bytes[i+1]==0 && bytes[i+2]==1) prefix=3;
        else if(bytes[i]==0 && bytes[i+1]==0 && bytes[i+2]==0 && bytes[i+3]==1) prefix=4;
        if(!prefix) continue;
        int type=hevc?((bytes[i+prefix]>>1)&63):(bytes[i+prefix]&31);
        if(hevc?type<=31:(type==1 || type==5)) return {{bytes.begin(),bytes.begin()+i},{bytes.begin()+i,bytes.end()}};
        i+=prefix;
    }
    throw std::runtime_error("synthetic encoder produced no Annex B VCL NAL");
}
static uint64_t readAck(Peer& video,uint64_t expected,uint32_t* audioMs=nullptr) {
    uint64_t got=0;
    for(int i=0;i<100 && got<expected;++i) {
        auto a=video.read(16);
        require(a[0]==1 && a[1]==0 && a[2]==0 && a[3]==0,"ACK reserved/type contract");
        auto next=be64(View(a).subspan(4,8)); require(next>=got && next<=expected,"ACK counted dummy or bytes not yet delivered"); got=next;
        if(audioMs) *audioMs=be32(View(a).subspan(12,4));
    }
    require(got==expected,"ACK offset omitted device/codec/session/header/payload bytes"); return got;
}
static void streamSmoke(const std::string& exe,const std::filesystem::path& dir,bool hevc) {
    Listener listener;
    auto log=dir/(hevc?"smoke-hevc.log":"smoke-h264.log");
    std::ofstream(log,std::ios::trunc).close();
    Process process(exe,"--port "+std::to_string(listener.port)+" --turn-screen-off --title phonectl-loopback --log \""+log.string()+"\"");
    if(!hevc) {
        double last=0;
        for(int i=0;i<3;++i) {
            Peer notReady(listener.accept());
            double date=nowMs();
            if(i) require(date-last>=90,"video retries must wait 100ms");
            last=date;
            // Relay accepts locally but the not-yet-listening server returns EOF.
            ::shutdown(notReady.value,SD_BOTH);
        }
    }
    Peer video(listener.accept()); video.timeouts(); video.send(Bytes{0});
    Peer audio(listener.accept()); audio.timeouts(); Peer control(listener.accept()); control.timeouts();
    require(control.read(2)==Bytes{10,0},"SET_DISPLAY_POWER off handshake");
    Bytes meta(64); const std::string name="synthetic phone"; std::copy(name.begin(),name.end(),meta.begin());
    Bytes codec=hevc?Bytes{'h','2','6','5'}:Bytes{'h','2','6','4'};
    meta.insert(meta.end(),codec.begin(),codec.end()); video.send(meta);
    uint64_t offset=meta.size();
    audio.send(Bytes{'o','p','u','s'});
    Bytes opusHead{'O','p','u','s','H','e','a','d',1,2,0,0,0x80,0xbb,0,0,0,0,0};
    audio.send(packet(opusHead,0,true));
    // Hardware codecs often reject tiny dimensions; keep HEVC above their minimum.
    int width=hevc?256:64,height=hevc?384:96;
    auto f=videoFixture(width,height,hevc);
    auto sendVideo=[&](const Bytes& b){video.send(b);offset+=b.size();};
    sendVideo(session(width,height)); readAck(video,offset);
    sendVideo(packet(f.config,0,true)); sendVideo(packet(f.frame,1000,false,true)); readAck(video,offset);
    // Valid Opus 20ms silence packets, played through SDL's dummy audio backend.
    for(int i=0;i<12;++i) { audio.send(packet(Bytes{0xf8,0xff,0xfe},uint64_t(i)*20000)); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    until([&]{return contains(log,"rendered first frame") && contains(log,"opened 48000Hz");},"video/audio did not decode and open SDL output");
    auto rotated=videoFixture(height,width,hevc);
    sendVideo(session(height,width,true)); sendVideo(packet(rotated.config,0,true)); sendVideo(packet(rotated.frame,2000,false,true));
    uint32_t buffer=0; readAck(video,offset,&buffer);
    require(buffer>0,"ACK audio_buffer_ms did not reflect queued audio");
    until([&]{return contains(log,"video texture: "+std::to_string(height)+"x"+std::to_string(width));},"decoded frame resize not handled");
    // Exercise receive-direction control draining without touching the host clipboard.
    control.send(Bytes{0,0,0,0,3,'a','b','c',1,0,0,0,0,0,0,0,1,2,0,1,0,1,42});
    HWND window=nullptr;
    until([&]{window=FindWindowA(nullptr,"phonectl-loopback");return window!=nullptr;},"SDL window missing");
    PostMessage(window,WM_CLOSE,0,0);
    require(process.exitCode()==0,"window close must exit 0");
    require(contains(log,"window closed"),"window close log missing");
    std::cout<<"PASS: "<<(hevc?"H265":"H264")<<" loopback, fragmented meta/config/media, Opus, ACK offsets/audio, rotation, control, close=0\n";
}
static void retryLimitSmoke() {
    Listener listener;
    std::string failure;
    double started=nowMs();
    std::jthread client([&]{
        try { Socket socket; socket.connectVideo(listener.port); }
        catch(const std::exception& e) { failure=e.what(); }
    });
    for(int i=0;i<100;++i) {
        Peer notReady(listener.accept());
        ::shutdown(notReady.value,SD_BOTH);
    }
    client.join();
    require(failure.find("after 100 attempts")!=std::string::npos,"video retry must fail after exactly 100 attempts");
    require(nowMs()-started>=9800,"exhausted retries must be spaced 100ms apart");
    std::cout<<"PASS: first-socket EOF retries stop after 100 attempts, 100ms apart\n";
}
static void invalidDummySmoke(const std::string& exe,const std::filesystem::path& dir) {
    Listener listener;
    auto log=dir/"smoke-dummy.log";
    std::ofstream(log,std::ios::trunc).close();
    Process process(exe,"--port "+std::to_string(listener.port)+" --no-audio --no-control --log \""+log.string()+"\"");
    Peer video(listener.accept()); video.send(Bytes{1});
    require(process.exitCode()!=0 && contains(log,"invalid dummy byte"),"invalid dummy must fail immediately without retry");
    std::cout<<"PASS: invalid dummy fails without retry\n";
}
static void failureSmoke(const std::string& exe,const std::filesystem::path& dir,bool malformed) {
    Listener listener; auto log=dir/(malformed?"smoke-protocol.log":"smoke-disconnect.log");
    std::ofstream(log,std::ios::trunc).close();
    Process process(exe,"--port "+std::to_string(listener.port)+" --no-audio --no-control --log \""+log.string()+"\"");
    Peer video(listener.accept()); video.timeouts(); video.send(Bytes{0});
    Bytes meta(64); meta[0]='P'; meta.insert(meta.end(),{'h','2','6','4'}); video.send(meta);
    if(malformed) video.send(Bytes(12));
    else { video.send(Bytes{0x80,0,0}); ::shutdown(video.value,SD_BOTH); }
    require(process.exitCode()!=0,"broken stream must exit nonzero");
    require(contains(log,malformed?"invalid media packet size":"disconnected"),"failure reason missing from --log");
    std::cout<<"PASS: "<<(malformed?"malformed protocol":"truncated disconnect")<<" nonzero exit and diagnostic log\n";
}
int main(int argc,char** argv) {
    try {
        require(argc==2,"client exe argument required"); Winsock winsock;
        SetEnvironmentVariableA("SDL_AUDIODRIVER","dummy"); SetEnvironmentVariableA("SDL_RENDER_DRIVER","software");
        SetEnvironmentVariableA("PHONECTL_VIDEO_DECODER","software");
        LatestFrame latest;
        Frame first(av_frame_alloc()),second(av_frame_alloc());
        require(bool(first) && bool(second),"allocate latest-frame fixture");
        first->pts=1; second->pts=2;
        latest.publish(std::move(first)); latest.publish(std::move(second));
        auto newest=latest.take(); require(newest && newest->pts==2 && !latest.take(),"video slot queued a stale frame");
        std::filesystem::path exe=std::filesystem::absolute(argv[1]);
        streamSmoke(exe.string(),exe.parent_path(),false);
        // Try the real D3D11VA negotiation on synthetic HEVC. Unavailable hardware
        // follows the same software fallback used with a real server.
        SetEnvironmentVariableA("PHONECTL_VIDEO_DECODER",nullptr);
        SetEnvironmentVariableA("SDL_RENDER_DRIVER",nullptr);
        streamSmoke(exe.string(),exe.parent_path(),true);
        failureSmoke(exe.string(),exe.parent_path(),false); failureSmoke(exe.string(),exe.parent_path(),true);
        retryLimitSmoke();
        invalidDummySmoke(exe.string(),exe.parent_path());
        return 0;
    } catch(const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<"\n"; return 1; }
}
