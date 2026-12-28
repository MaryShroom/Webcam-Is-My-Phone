#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

    bool read_exact(int fd, void* dst, size_t n) {
        auto* p = static_cast<uint8_t*>(dst);
        size_t got = 0;
        while (got < n) {
            ssize_t r = ::recv(fd, p + got, n - got, 0);
            if (r <= 0) return false;
            got += static_cast<size_t>(r);
        }
        return true;
    }

    bool write_all(int fd, const void* src, size_t n) {
        auto* p = static_cast<const uint8_t*>(src);
        size_t sent = 0;
        while (sent < n) {
            ssize_t w = ::send(fd, p + sent, n - sent, 0);
            if (w <= 0) return false;
            sent += static_cast<size_t>(w);
        }
        return true;
    }

} // namespace

int main() {
    int srv = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) {
        std::perror("socket");
        return 1;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const char* name = "mycam";
    const size_t name_len = std::strlen(name);
    // Abstract namespace: leading NUL byte, no trailing NUL required.
    addr.sun_path[0] = '\0';
    std::memcpy(addr.sun_path + 1, name, name_len);
    socklen_t len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name_len);

    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), len) < 0) {
        std::perror("bind");
        ::close(srv);
        return 1;
    }
    if (::listen(srv, 4) < 0) {
        std::perror("listen");
        ::close(srv);
        return 1;
    }

    std::cout << "listening on localabstract:mycam\n" << std::flush;

    int client = ::accept(srv, nullptr, nullptr);
    if (client < 0) {
        std::perror("accept");
        ::close(srv);
        return 1;
    }

    uint8_t hdr[10];
    if (!read_exact(client, hdr, sizeof(hdr))) {
        std::cerr << "failed reading header\n";
        ::close(client);
        ::close(srv);
        return 1;
    }

    uint32_t net_len = 0;
    std::memcpy(&net_len, hdr + 6, sizeof(net_len));
    uint32_t payload_len = ntohl(net_len);

    std::vector<uint8_t> body(payload_len);
    if (payload_len > 0 && !read_exact(client, body.data(), payload_len)) {
        std::cerr << "failed reading body\n";
        ::close(client);
        ::close(srv);
        return 1;
    }

    std::cout << "got magic=" << std::string(reinterpret_cast<char*>(hdr), 4)
    << " type=" << int(hdr[4])
    << " flags=" << int(hdr[5])
    << " len=" << payload_len << "\n" << std::flush;

    const std::string ack = "ok";
    uint32_t ack_len_net = htonl(static_cast<uint32_t>(ack.size()));
    uint8_t resp[10 + 2];
    std::memcpy(resp, "MCAM", 4);
    resp[4] = 0x02; // MSG_ACK
    resp[5] = 0x00; // flags
    std::memcpy(resp + 6, &ack_len_net, sizeof(ack_len_net));
    std::memcpy(resp + 10, ack.data(), ack.size());

    write_all(client, resp, sizeof(resp));
    ::close(client);
    ::close(srv);
    return 0;
}
