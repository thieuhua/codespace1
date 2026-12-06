#pragma once
#include "protocol.hpp"
#include <SDL.h>
#include <optional>

namespace phone {
SDL_Rect letterbox(int windowWidth, int windowHeight, int frameWidth, int frameHeight);
std::optional<Position> mapPosition(int x, int y, SDL_Rect content, int width, int height, bool clamp);
// scrcpy SDK text mode: printable keys use INJECT_TEXT, Ctrl+letters use keycodes.
std::optional<uint32_t> androidKey(SDL_Keycode key, uint16_t mod);
uint32_t androidMeta(uint16_t mod);
}
