#include "protocol.hpp"
#include "jitter.hpp"
#include "input.hpp"
#include <cmath>
#include <iostream>
#include <functional>

using namespace phone;
static int checks=0;
static void require(bool value,const char* what) { ++checks; if(!value) throw std::runtime_error(what); }
static void bad(const std::function<void()>& fn) {
    bool threw=false; try { fn(); } catch(const ProtocolError&) { threw=true; }
    require(threw,"malformed input accepted");
}
int main() {
    try {
        // Literal byte fixtures from Streamer.java and scrcpy v5.0.1 demuxer.c.
        Bytes name(64); name[0]='P'; name[1]='C'; require(deviceName(name)=="PC","device name");
        bad([]{deviceName(Bytes(63));}); bad([]{deviceName(Bytes(64,'x'));});
        require(parseCodec(Bytes{'h','2','6','4'},true)==Codec::H264,"h264 codec");
        require(parseCodec(Bytes{'h','2','6','5'},true)==Codec::H265,"h265 codec");
        require(parseCodec(Bytes{'o','p','u','s'},false)==Codec::Opus,"opus codec");
        require(parseCodec(Bytes{0,0,0,0},false)==Codec::Disabled,"disabled audio");
        bad([]{parseCodec(Bytes{0,0,0,1},false);}); bad([]{parseCodec(Bytes{0,0,0,0},true);});
        bad([]{parseCodec(Bytes{'o','p','u','s'},true);}); bad([]{parseCodec(Bytes{0},true);});
        const Bytes session{0x80,0,0,0,0,0,4,0x38,0,0,7,0x80};
        auto h=parseHeader(session,true);
        require(h.session && h.width==1080 && h.height==1920 && !h.clientResize,"initial session");
        h=parseHeader(Bytes{0x80,0,0,1,0,0,7,0x80,0,0,4,0x38},true);
        require(h.clientResize && h.width==1920 && h.height==1080,"rotated/resized session");
        bad([&]{parseHeader(session,false);});
        bad([]{parseHeader(Bytes{0x80,0,0,0,0,0,0,0,0,0,0,1},true);});
        bad([]{parseHeader(Bytes{0x80,0,0,2,0,0,0,1,0,0,0,1},true);});
        bad([]{parseHeader(Bytes{0x80,0,0,0,0x7f,0xff,0xff,0xff,0,0,0,1},true);});
        h=parseHeader(Bytes{0x20,0,0,0,0,0,0x12,0x34,0,0,0,3},true);
        require(!h.session && h.key && !h.config && h.pts==0x1234 && h.size==3,"key frame PTS");
        h=parseHeader(Bytes{0x40,0,0,0,0,0,0,0,0,0,0,19},false);
        require(h.config && !h.key && h.size==19,"Opus config");
        h=parseHeader(Bytes{0,0,0,1,0,0,0,0,0,0,0,1},false);
        require(h.pts==0x100000000ULL,"64-bit PTS");
        bad([]{parseHeader(Bytes(11),true);}); bad([]{parseHeader(Bytes(12),true);});
        bad([]{parseHeader(Bytes{0,0,0,0,0,0,0,0,0xff,0xff,0xff,0xff},true);});

        // Byte expectations mirror app/tests/test_control_msg_serialize.c.
        require(key(1,66,5,0x41)==Bytes{0,1,0,0,0,0x42,0,0,0,5,0,0,0,0x41},"key byte fixture");
        require(text("hello, world!")==Bytes{1,0,0,0,13,'h','e','l','l','o',',',' ','w','o','r','l','d','!'},"text byte fixture");
        require(text(std::string(301,'a')).size()==305,"text truncation");
        auto utf=text(std::string(299,'a')+"\xe2\x82\xac");
        require(utf.size()==304 && be32(View(utf).subspan(1,4))==299,"UTF-8 truncation");
        require(touch(0,{100,200,1080,1920},65535,1,1)==Bytes{
            2,0,255,255,255,255,255,255,255,255,0,0,0,100,0,0,0,200,4,0x38,7,0x80,255,255,0,0,0,1,0,0,0,1},"mouse touch fixture");
        auto up=touch(1,{100,200,1080,1920},0,1,0);
        require(up[1]==1 && up[22]==0 && up[23]==0 && up[31]==0,"touch release");
        require(scroll({260,1026,1080,1920},16,-16,1)==Bytes{
            3,0,0,1,4,0,0,4,2,4,0x38,7,0x80,0x7f,0xff,0x80,0,0,0,0,1},"scroll fixture");
        auto fractional=scroll({1,2,3,4},1,-0.5);
        require(be16(View(fractional).subspan(13,2))==2048 && be16(View(fractional).subspan(15,2))==64512,"fractional wheel");
        require(back(1)==Bytes{4,1},"back fixture");
        require(displayPower(false)==Bytes{10,0} && displayPower(true)==Bytes{10,1},"power fixture");
        require(ack(0x0102030405060708ULL,0x11223344)==Bytes{
            1,0,0,0,1,2,3,4,5,6,7,8,0x11,0x22,0x33,0x44},"ACK 16-byte contract");
        require(ack(0,0)==Bytes{1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},"zero ACK");
        require(ack(UINT64_MAX,UINT32_MAX).size()==16,"ACK full unsigned range");
        require(deviceMessagePrefixSize(1)==8 && deviceMessagePayloadSize(1,Bytes(8))==0,"clipboard ACK");
        require(deviceMessagePayloadSize(0,Bytes{0,0,0,3})==3,"clipboard message");
        require(deviceMessagePayloadSize(2,Bytes{0,1,0,8})==8,"UHID message");
        bad([]{deviceMessagePrefixSize(3);}); bad([]{deviceMessagePayloadSize(0,Bytes{0xff,0xff,0xff,0xff});});
        bad([]{deviceMessagePayloadSize(1,Bytes(7));});

        JitterTarget jitter;
        require(jitter.target(0)==40,"minimum jitter target");
        for(int i=0;i<250;++i) jitter.observe(i*20,i*20);
        require(jitter.target(5000)==40,"steady arrivals");
        jitter.observe(5080,5000); require(jitter.target(5080)==40,"isolated outlier below p95");
        JitterTarget noisy;
        noisy.observe(0,0); noisy.observe(100,20);
        require(noisy.target(100)==180,"p95 jitter formula");
        noisy.observe(1000,40); require(noisy.target(1000)==300,"maximum target");
        require(noisy.target(7000)==40,"five-second sliding window expires");
        noisy.underrun(7000); require(noisy.target(7000)==60,"underrun raises target");
        require(noisy.target(27000)==40,"underrun boost decays");
        require(JitterTarget::compensation(10,100)>0,"low buffer stretches audio");
        require(JitterTarget::compensation(500,40)==-1920,"high buffer rate cap");
        require(JitterTarget::compensation(0,300)==1920,"low buffer rate cap");
        require(JitterTarget::compensation(42,40)==0,"deadband");
        require(std::abs(JitterTarget::compensation(60,40))<1920,"correction tapers near target");
        // Real-time arrivals and 10ms playback steps, using the resampler's
        // output/input ratio (distance / (distance - delta)). No samples dropped.
        double buffered=663;
        for(int i=0;i<2000;++i) {
            int delta=JitterTarget::compensation(buffered,122);
            buffered+=10.0*48000/(48000-delta)-10;
            if(i==499) require(buffered<475,"drain at least 188ms in five seconds");
        }
        require(buffered>=122 && buffered<130,"converge to target within twenty seconds");

        AudioBuffer audio;
        std::vector<float> queued(663*96);
        for(size_t i=0;i<queued.size();++i) queued[i]=float(i+1);
        audio.push(queued);
        std::vector<float> played(10*96);
        require(!audio.read(played,122),"startup playback available");
        require(played.front()==float((663-122)*96+1) && audio.bufferedMs()==112,"startup trims oldest 541ms before playback");
        audio.push(std::vector<float>(500*96,7));
        require(!audio.read(played,122) && audio.bufferedMs()==602,"steady playback never drops excess audio");
        audio.restartPlayback();
        require(!audio.read(played,122) && audio.bufferedMs()==112 && played.front()==7,"device reopen trims again");
        std::vector<float> drain(200*96);
        require(audio.read(drain,122) && audio.bufferedMs()==0,"underrun inserts silence and rebuffers");
        require(drain.back()==0,"underrun silence");
        audio.push(std::vector<float>(200*96,9));
        require(!audio.read(played,122) && audio.bufferedMs()==190,"rebuffer after underrun does not trim during steady state");
        AudioBuffer waiting;
        waiting.push(std::vector<float>(20*96,3));
        require(!waiting.read(played,40) && played.front()==0 && waiting.bufferedMs()==20,"wait silently for startup target");
        waiting.push(std::vector<float>(30*96,4));
        require(!waiting.read(played,40) && played.front()==3 && waiting.bufferedMs()==30,"trim starts only when target is reached");

        auto r=letterbox(1000,1000,1080,1920);
        require(r.w==562 && r.h==1000 && r.x==219,"portrait letterbox");
        require(!mapPosition(0,500,r,1080,1920,false),"ignore black bar");
        auto p=mapPosition(500,500,r,1080,1920,false);
        require(p && p->x==540 && p->y==960,"touch scaling");
        p=mapPosition(-10,2000,r,1080,1920,true);
        require(p && p->x==0 && p->y==1919,"captured drag clamps");
        require(androidKey(SDLK_RETURN,0)==66 && androidKey(SDLK_KP_ENTER,0)==160,"enter mapping");
        require(!androidKey(SDLK_a,0) && androidKey(SDLK_a,KMOD_CTRL)==29,"text mode avoids duplicate characters");
        require(androidKey(SDLK_KP_2,0)==20 && !androidKey(SDLK_KP_2,KMOD_NUM),"numpad navigation");
        require(androidMeta(KMOD_LCTRL|KMOD_LSHIFT)==0x3041,"Android modifier flags");
        std::cout<<"PASS: "<<checks<<" protocol/control/ACK/jitter/input checks\n";
        return 0;
    } catch(const std::exception& e) { std::cerr<<"FAIL after "<<checks<<" checks: "<<e.what()<<"\n"; return 1; }
}
