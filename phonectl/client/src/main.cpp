#include "client.hpp"
#include <iostream>
#include <windows.h>

int wmain(int argc,wchar_t** wideArgv) {
    try {
        std::vector<std::string> arguments;
        std::vector<char*> argv;
        arguments.reserve(size_t(argc));
        for(int i=0;i<argc;++i) {
            int size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wideArgv[i],-1,nullptr,0,nullptr,nullptr);
            if(!size) throw std::runtime_error("invalid Unicode command line");
            std::string value(size_t(size),'\0');
            WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wideArgv[i],-1,value.data(),size,nullptr,nullptr);
            value.pop_back(); arguments.push_back(std::move(value));
        }
        for(auto& value:arguments) argv.push_back(value.data());
        auto options=phone::parseOptions(argc,argv.data());
        if(options.help) {
            std::cout<<"phonectl-client (scrcpy 5.0.1)\n"
                "Usage: phonectl-client --port R [--title NAME] [--no-audio] [--no-control]\n"
                "                       [--turn-screen-off] [--log FILE]\n"
                "Connects to 127.0.0.1:R. Exit 0: window closed; exit 1: connection/protocol/media error.\n";
            return 0;
        }
        phone::Logger log(options.log);
        try { return phone::runClient(options,log); }
        catch(const std::exception& e) { log.write(std::string("ERROR: ")+e.what()); return 1; }
    } catch(const std::exception& e) { std::cerr<<"ERROR: "<<e.what()<<std::endl; return 1; }
}
