#pragma once
#include <winsock2.h>
#include "protocol.hpp"
#include <atomic>

namespace phone {
class Winsock {
public:
    Winsock();
    ~Winsock();
    Winsock(const Winsock&)=delete;
};
class Socket {
    SOCKET socket_{INVALID_SOCKET};
    mutable std::atomic<bool> stopped_{};
    mutable unsigned receiveTimeoutMs_{};
    void close();
public:
    Socket()=default;
    ~Socket();
    Socket(const Socket&)=delete;
    void connect(uint16_t port);
    void connectVideo(uint16_t port);
    bool valid() const { return socket_!=INVALID_SOCKET; }
    void shutdown() const;
    void receiveTimeout(unsigned ms) const;
    Bytes read(size_t size) const;
    void write(View data) const;
};
}
