#include "logger.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>

namespace {

struct Endpoint {
    std::string ip;
    uint16_t port = 0;
    in_addr addr{};
};

bool parse_endpoint(const std::string& spec, Endpoint& out, std::string& err) {
    const auto colon = spec.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size()) {
        err = "invalid endpoint '" + spec + "': expected IPv4:port";
        return false;
    }

    const std::string ip_part = spec.substr(0, colon);
    const std::string port_part = spec.substr(colon + 1);

    for (char ch : port_part) {
        if (ch < '0' || ch > '9') {
            err = "invalid port in '" + spec + "': must be digits only";
            return false;
        }
    }

    errno = 0;
    char* end_ptr = nullptr;
    unsigned long parsed_port = std::strtoul(port_part.c_str(), &end_ptr, 10);
    if (errno != 0 || end_ptr == port_part.c_str() || *end_ptr != '\0' ||
        parsed_port < 1 || parsed_port > 65535) {
        err = "invalid port in '" + spec + "': must be between 1 and 65535";
        return false;
    }

    in_addr ipv4{};
    if (::inet_pton(AF_INET, ip_part.c_str(), &ipv4) != 1) {
        err = "invalid IPv4 address in '" + spec + "'";
        return false;
    }

    out.ip = ip_part;
    out.port = static_cast<uint16_t>(parsed_port);
    out.addr = ipv4;
    return true;
}

bool send_all(int fd, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

void close_socket(int& fd) {
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
        fd = -1;
    }
}

void forward_one_way(int src_fd, int dst_fd, const char* direction) {
    char buffer[8192];
    while (true) {
        ssize_t n = ::recv(src_fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            if (!send_all(dst_fd, buffer, static_cast<size_t>(n))) {
                Logger::log("WARN", std::string("send failed on ") + direction +
                                    ": " + std::strerror(errno));
                break;
            }
        } else if (n == 0) {
            Logger::log("INFO", std::string("peer closed on ") + direction);
            break;
        } else {
            if (errno == EINTR) {
                continue;
            }
            Logger::log("WARN", std::string("recv failed on ") + direction +
                                ": " + std::strerror(errno));
            break;
        }
    }
    ::shutdown(dst_fd, SHUT_RDWR);
}

int connect_to_authorizer(const Endpoint& auth) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        Logger::log("ERROR", std::string("failed to create authorizer socket: ") +
                                   std::strerror(errno));
        return -1;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(auth.port);
    addr.sin_addr = auth.addr;

    while (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        if (errno == EINTR) {
            continue;
        }
        Logger::log("ERROR", "failed to connect to authorizer " + auth.ip + ":" +
                                   std::to_string(auth.port) + " - " +
                                   std::strerror(errno));
        ::close(fd);
        return -1;
    }

    return fd;
}

void handle_session(int client_fd, Endpoint auth) {
    int auth_fd = connect_to_authorizer(auth);
    if (auth_fd < 0) {
        close_socket(client_fd);
        return;
    }

    Logger::log("INFO", "session started (client_fd=" + std::to_string(client_fd) +
                                ", auth_fd=" + std::to_string(auth_fd) + ")");

    std::thread c2a(forward_one_way, client_fd, auth_fd, "client->authorizer");
    std::thread a2c(forward_one_way, auth_fd, client_fd, "authorizer->client");

    c2a.join();
    a2c.join();

    close_socket(client_fd);
    close_socket(auth_fd);

    Logger::log("INFO", "session closed and resources released");
}

}  // namespace

int main(int argc, char* argv[]) {
    if (argc != 3) {
        std::cerr << "Usage: " << (argc > 0 ? argv[0] : "./gateway")
                  << " <listen_ip:port> <authorizer_ip:port>\n";
        return 1;
    }

    Endpoint listen_ep{};
    Endpoint auth_ep{};
    std::string err;

    if (!parse_endpoint(argv[1], listen_ep, err)) {
        std::cerr << "Error in listen endpoint: " << err << '\n';
        return 1;
    }
    if (!parse_endpoint(argv[2], auth_ep, err)) {
        std::cerr << "Error in authorizer endpoint: " << err << '\n';
        return 1;
    }

    std::signal(SIGPIPE, SIG_IGN);

    int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        std::cerr << "Failed to create listening socket: " << std::strerror(errno) << '\n';
        return 1;
    }

    int opt = 1;
    ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in listen_addr{};
    listen_addr.sin_family = AF_INET;
    listen_addr.sin_port = htons(listen_ep.port);
    listen_addr.sin_addr = listen_ep.addr;

    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&listen_addr),
               sizeof(listen_addr)) < 0) {
        std::cerr << "Failed to bind " << listen_ep.ip << ":" << listen_ep.port
                  << " - " << std::strerror(errno) << '\n';
        ::close(listen_fd);
        return 1;
    }

    if (::listen(listen_fd, 64) < 0) {
        std::cerr << "Failed to listen on " << listen_ep.ip << ":" << listen_ep.port
                  << " - " << std::strerror(errno) << '\n';
        ::close(listen_fd);
        return 1;
    }

    Logger::log("INFO", "gateway listening on " + listen_ep.ip + ":" +
                                std::to_string(listen_ep.port) +
                                " -> authorizer " + auth_ep.ip + ":" +
                                std::to_string(auth_ep.port));

    while (true) {
        sockaddr_in client_addr{};
        socklen_t client_len = sizeof(client_addr);
        int client_fd = ::accept(listen_fd, reinterpret_cast<sockaddr*>(&client_addr),
                                 &client_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            Logger::log("ERROR", std::string("accept failed: ") + std::strerror(errno));
            continue;
        }

        std::thread session_thread(handle_session, client_fd, auth_ep);
        session_thread.detach();
    }

    ::close(listen_fd);
    return 0;
}