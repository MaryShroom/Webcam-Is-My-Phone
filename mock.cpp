#include "protocol.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

    constexpr const char* kSocketName = "mycam";

    bool send_all(int fd, const uint8_t* data, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            const ssize_t n = ::send(fd, data + sent, len - sent, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    bool recv_exact(int fd, uint8_t* data, size_t len) {
        size_t got = 0;
        while (got < len) {
            const ssize_t n = ::recv(fd, data + got, len - got, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            got += static_cast<size_t>(n);
        }
        return true;
    }

    int bind_abstract_socket(const char* name) {
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        // Abstract namespace: sun_path[0] = '\0', followed by name.
        const size_t name_len = std::strlen(name);
        if (name_len + 1 >= sizeof(addr.sun_path)) {
            ::close(fd);
            return -1;
        }
        addr.sun_path[0] = '\0';
        std::memcpy(addr.sun_path + 1, name, name_len);

        const socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name_len);
        if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), len) < 0) {
            std::cerr << "bind failed: " << std::strerror(errno) << "\n";
            ::close(fd);
            return -1;
        }
        if (::listen(fd, 8) < 0) {
            std::cerr << "listen failed: " << std::strerror(errno) << "\n";
            ::close(fd);
            return -1;
        }
        return fd;
    }

} // namespace

int main() {
    std::signal(SIGPIPE, SIG_IGN);

    const int server_fd = bind_abstract_socket(kSocketName);
    if (server_fd < 0) return 1;

    std::cout << "listening on localabstract:" << kSocketName << "\n" << std::flush;

    while (true) {
        const int client_fd = ::accept(server_fd, nullptr, nullptr);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            break;
        }

        std::array<uint8_t, mycam::kHeaderSize> req_wire{};
        if (!recv_exact(client_fd, req_wire.data(), req_wire.size())) {
            ::close(client_fd);
            continue;
        }

        mycam::PacketHeader req{};
        if (!mycam::decode_header(req_wire.data(), req)) {
            std::cerr << "invalid header magic\n";
            ::close(client_fd);
            continue;
        }

        std::cout << "got magic="
        << req.magic[0] << req.magic[1] << req.magic[2] << req.magic[3]
        << " type=" << static_cast<unsigned>(req.msg_type)
        << " flags=" << req.flags
        << " len=" << req.payload_len << "\n" << std::flush;

        if (req.payload_len > 0) {
            std::vector<uint8_t> discard(req.payload_len);
            if (!recv_exact(client_fd, discard.data(), discard.size())) {
                ::close(client_fd);
                continue;
            }
        }

        const std::string ack_payload = "mock_mycam ok";
        mycam::PacketHeader ack{};
        ack.msg_type = mycam::MsgType::Ack;
        ack.flags = mycam::FlagNone;
        ack.pts_us = 0;
        ack.payload_len = static_cast<uint32_t>(ack_payload.size());

        std::array<uint8_t, mycam::kHeaderSize> ack_wire{};
        mycam::encode_header(ack, ack_wire.data());
        if (!send_all(client_fd, ack_wire.data(), ack_wire.size()) ||
            !send_all(client_fd, reinterpret_cast<const uint8_t*>(ack_payload.data()), ack_payload.size())) {
            ::close(client_fd);
        continue;
            }

            // Keep socket alive briefly for reconnect/disconnect testing, then close.
            ::sleep(2);
            ::close(client_fd);
    }

    ::close(server_fd);
    return 0;
}
