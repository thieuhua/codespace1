#include "net.hpp"
#include <ws2tcpip.h>
#include <algorithm>
#include <thread>
#include <chrono>

namespace phone {
static std::runtime_error netError(const char* operation) {
    return std::runtime_error(std::string(operation)+" (Winsock "+std::to_string(WSAGetLastError())+")");
}
Winsock::Winsock() { WSADATA data{}; if (WSAStartup(MAKEWORD(2,2),&data)) throw std::runtime_error("WSAStartup failed"); }
Winsock::~Winsock() { WSACleanup(); }
Socket::~Socket() { close(); }
void Socket::close() {
    if(valid()) closesocket(socket_);
    socket_=INVALID_SOCKET;
}
void Socket::connect(uint16_t port) {
    close(); stopped_=false;
    socket_=::socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(!valid()) throw netError("socket");
    u_long nonblock=1;
    ioctlsocket(socket_,FIONBIO,&nonblock);
    sockaddr_in addr{}; addr.sin_family=AF_INET; addr.sin_port=htons(port); addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    if(::connect(socket_,reinterpret_cast<sockaddr*>(&addr),sizeof(addr))==SOCKET_ERROR) {
        if(WSAGetLastError()!=WSAEWOULDBLOCK) throw netError("connect");
        fd_set writes,errors; FD_ZERO(&writes); FD_ZERO(&errors); FD_SET(socket_,&writes); FD_SET(socket_,&errors);
        timeval timeout{5,0};
        if(select(0,nullptr,&writes,&errors,&timeout)<=0) throw std::runtime_error("loopback connect timed out");
        int error=0,len=sizeof(error);
        if(getsockopt(socket_,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&error),&len) || error) {
            WSASetLastError(error); throw netError("connect");
        }
    }
    nonblock=0; ioctlsocket(socket_,FIONBIO,&nonblock);
    int yes=1; setsockopt(socket_,IPPROTO_TCP,TCP_NODELAY,reinterpret_cast<const char*>(&yes),sizeof(yes));
    DWORD sendTimeout=2000;
    setsockopt(socket_,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<const char*>(&sendTimeout),sizeof(sendTimeout));
    receiveTimeout(0);
}
void Socket::connectVideo(uint16_t port) {
    for(int attempt=0;attempt<100;++attempt) {
        uint8_t dummy;
        try {
            connect(port);
            receiveTimeout(10000);
            dummy=read(1)[0];
        } catch(const std::runtime_error& e) {
            close();
            if(attempt==99) throw std::runtime_error(std::string("video connection failed after 100 attempts: ")+e.what());
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        if(dummy!=0) throw ProtocolError("invalid dummy byte");
        receiveTimeout(0);
        return;
    }
}
void Socket::shutdown() const { stopped_=true; if(valid()) ::shutdown(socket_,SD_BOTH); }
void Socket::receiveTimeout(unsigned ms) const {
    receiveTimeoutMs_=ms;
    // shutdown(SD_BOTH) does not reliably cancel an already-blocking recv on all
    // Windows providers. Bounded reads guarantee reader threads can be joined.
    DWORD value=ms?ms:100;
    if(setsockopt(socket_,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&value),sizeof(value))) throw netError("receive timeout");
}
Bytes Socket::read(size_t size) const {
    Bytes data(size); size_t offset=0;
    while(offset<size) {
        if(stopped_) throw std::runtime_error("socket stopped");
        int n=recv(socket_,reinterpret_cast<char*>(data.data()+offset),int(std::min<size_t>(size-offset,1<<20)),0);
        if(!n) throw std::runtime_error("peer disconnected during read ("+std::to_string(offset)+"/"+std::to_string(size)+" bytes)");
        if(n<0) {
            if(WSAGetLastError()==WSAETIMEDOUT && receiveTimeoutMs_==0) continue;
            throw netError("recv");
        }
        offset+=size_t(n);
    }
    return data;
}
void Socket::write(View data) const {
    while(!data.empty()) {
        int n=send(socket_,reinterpret_cast<const char*>(data.data()),int(std::min<size_t>(data.size(),1<<20)),0);
        if(n<=0) throw netError("send");
        data=data.subspan(size_t(n));
    }
}
}
