#include "input.hpp"
#include <algorithm>

namespace phone {
SDL_Rect letterbox(int ww, int wh, int fw, int fh) {
    if (ww<=0 || wh<=0 || fw<=0 || fh<=0) return {};
    double scale=std::min(double(ww)/fw,double(wh)/fh);
    int w=std::max(1,int(fw*scale)),h=std::max(1,int(fh*scale));
    return {(ww-w)/2,(wh-h)/2,w,h};
}
std::optional<Position> mapPosition(int x,int y,SDL_Rect r,int w,int h,bool clamp) {
    if (!r.w || !r.h || w<=0 || h<=0) return {};
    if (!clamp && (x<r.x || y<r.y || x>=r.x+r.w || y>=r.y+r.h)) return {};
    return Position{uint32_t(std::clamp(int64_t(x-r.x)*w/r.w,int64_t(0),int64_t(w-1))),
                    uint32_t(std::clamp(int64_t(y-r.y)*h/r.h,int64_t(0),int64_t(h-1))),uint16_t(w),uint16_t(h)};
}
std::optional<uint32_t> androidKey(SDL_Keycode k,uint16_t mod) {
    // Values checked against scrcpy 5.0.1 keyboard_sdk.c and android/keycodes.h.
    switch(k) {
    case SDLK_RETURN:return 66; case SDLK_KP_ENTER:return 160; case SDLK_ESCAPE:return 111;
    case SDLK_BACKSPACE:return 67; case SDLK_TAB:return 61; case SDLK_PAGEUP:return 92;
    case SDLK_DELETE:return 112; case SDLK_HOME:return 122; case SDLK_END:return 123;
    case SDLK_PAGEDOWN:return 93; case SDLK_RIGHT:return 22; case SDLK_LEFT:return 21;
    case SDLK_DOWN:return 20; case SDLK_UP:return 19;
    case SDLK_LCTRL:return 113; case SDLK_RCTRL:return 114; case SDLK_LSHIFT:return 59;
    case SDLK_RSHIFT:return 60; case SDLK_LALT:return 57; case SDLK_RALT:return 58;
    case SDLK_LGUI:return 117; case SDLK_RGUI:return 118;
    default:break;
    }
    if (!(mod & (KMOD_NUM|KMOD_SHIFT))) {
        switch(k) {
        case SDLK_KP_0:return 124; case SDLK_KP_1:return 123; case SDLK_KP_2:return 20;
        case SDLK_KP_3:return 93; case SDLK_KP_4:return 21; case SDLK_KP_6:return 22;
        case SDLK_KP_7:return 122; case SDLK_KP_8:return 19; case SDLK_KP_9:return 92;
        case SDLK_KP_PERIOD:return 112; default:break;
        }
    }
    if (mod & KMOD_CTRL) {
        if (k>=SDLK_a && k<=SDLK_z) return 29+uint32_t(k-SDLK_a);
        if (k==SDLK_SPACE) return 62;
    }
    return {};
}
uint32_t androidMeta(uint16_t m) {
    uint32_t v=0;
    if(m&KMOD_LSHIFT)v|=0x41;
    if(m&KMOD_RSHIFT)v|=0x81;
    if(m&KMOD_LCTRL)v|=0x3000;
    if(m&KMOD_RCTRL)v|=0x5000;
    if(m&KMOD_LALT)v|=0x12;
    if(m&KMOD_RALT)v|=0x22;
    if(m&KMOD_LGUI)v|=0x30000;
    if(m&KMOD_RGUI)v|=0x50000;
    if(m&KMOD_NUM)v|=0x200000;
    if(m&KMOD_CAPS)v|=0x100000;
    return v;
}
}
