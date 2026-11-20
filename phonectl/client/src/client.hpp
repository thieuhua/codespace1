#pragma once
#include "media.hpp"
#include <string>

namespace phone {
struct Options {
    uint16_t port{};
    std::string title,log;
    bool audio{true},control{true},screenOff{},help{};
};
Options parseOptions(int argc,char** argv);
int runClient(const Options& options,Logger& log);
}
