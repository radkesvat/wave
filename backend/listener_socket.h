#pragma once

#include <httplib.h>

namespace wave {

class ListenerSocket {
  public:
    virtual ~ListenerSocket() = default;
    virtual socket_t bound_socket() const = 0;
    virtual socket_t release_socket() = 0;
    virtual void adopt_socket(socket_t socket) = 0;
};

template <typename Server>
class TransferableListener final : public Server, public ListenerSocket {
  public:
    using Server::Server;

    socket_t bound_socket() const override { return this->svr_sock_.load(); }
    socket_t release_socket() override { return this->svr_sock_.exchange(INVALID_SOCKET); }
    void adopt_socket(socket_t socket) override { this->svr_sock_.store(socket); }
};

} // namespace wave
