#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <cxxopts.hpp>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

enum class IpVersion {
    v4,
    v6,
};

struct ProgramOptions {
    IpVersion version;
    uint16_t port;
};

[[noreturn]] void die(const char* action, int fd_to_close = -1) {
    if (fd_to_close >= 0) {
        (void)::close(fd_to_close);
    }
    std::perror(action);
    std::exit(EXIT_FAILURE);
}

[[nodiscard]] ProgramOptions parse_options(int argc, char* argv[]) {
    cxxopts::Options options(argv[0], "Tiny TCP server that returns the remote peer IP address");

    options.add_options()
        ("i,ip-version", "Peer IP version to return: 4/ipv4 or 6/ipv6",
         cxxopts::value<std::string>()->default_value("4"))
        ("p,port", "TCP port to listen on (1-65535)",
         cxxopts::value<int>()->default_value("8080"))
        ("h,help", "Print usage");

    try {
        const auto result = options.parse(argc, argv);

        if (result.count("help") > 0) {
            std::cout << options.help() << '\n';
            std::exit(EXIT_SUCCESS);
        }

        const std::string ip_version = result["ip-version"].as<std::string>();
        IpVersion version;
        if (ip_version == "4" || ip_version == "ipv4") {
            version = IpVersion::v4;
        } else if (ip_version == "6" || ip_version == "ipv6") {
            version = IpVersion::v6;
        } else {
            std::cerr << "Invalid --ip-version value: " << ip_version
                      << " (expected 4/ipv4 or 6/ipv6)\n\n"
                      << options.help() << '\n';
            std::exit(EXIT_FAILURE);
        }

        const int port_value = result["port"].as<int>();
        if (port_value < 1 || port_value > 65535) {
            std::cerr << "Invalid --port value: " << port_value
                      << " (expected 1-65535)\n\n"
                      << options.help() << '\n';
            std::exit(EXIT_FAILURE);
        }

        return ProgramOptions{version, static_cast<uint16_t>(port_value)};
    } catch (const cxxopts::exceptions::exception& ex) {
        std::cerr << "Argument error: " << ex.what() << "\n\n"
                  << options.help() << '\n';
        std::exit(EXIT_FAILURE);
    }
}

[[nodiscard]] int create_listening_socket(IpVersion version, uint16_t listen_port) {
    const int domain = (version == IpVersion::v4) ? AF_INET : AF_INET6;
    const int listen_fd = ::socket(domain, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        die("socket");
    }

    const int reuse_addr = 1;
    if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr)) < 0) {
        die("setsockopt(SO_REUSEADDR)", listen_fd);
    }

    if (version == IpVersion::v6) {
        const int v6_only = 1;
        if (::setsockopt(listen_fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6_only, sizeof(v6_only)) < 0) {
            die("setsockopt(IPV6_V6ONLY)", listen_fd);
        }
    }

    if (version == IpVersion::v4) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(listen_port);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);

        if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
            die("bind", listen_fd);
        }
    } else {
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(listen_port);
        addr.sin6_addr = in6addr_any;

        if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
            die("bind", listen_fd);
        }
    }

    if (::listen(listen_fd, SOMAXCONN) < 0) {
        die("listen", listen_fd);
    }

    return listen_fd;
}

[[nodiscard]] std::string peer_to_string(const sockaddr_storage& peer) {
    char buffer[INET6_ADDRSTRLEN] = {0};

    if (peer.ss_family == AF_INET) {
        const auto* addr = reinterpret_cast<const sockaddr_in*>(&peer);
        if (::inet_ntop(AF_INET, &addr->sin_addr, buffer, sizeof(buffer)) == nullptr) {
            return {};
        }
        return buffer;
    }

    if (peer.ss_family == AF_INET6) {
        const auto* addr = reinterpret_cast<const sockaddr_in6*>(&peer);
        if (::inet_ntop(AF_INET6, &addr->sin6_addr, buffer, sizeof(buffer)) == nullptr) {
            return {};
        }
        return buffer;
    }

    return {};
}

[[nodiscard]] bool send_all(int fd, const std::string_view text) {
    size_t total = 0;

    while (total < text.size()) {
#ifdef MSG_NOSIGNAL
        const ssize_t sent = ::send(fd, text.data() + total, text.size() - total, MSG_NOSIGNAL);
#else
        const ssize_t sent = ::send(fd, text.data() + total, text.size() - total, 0);
#endif
        if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }

        if (sent == 0) {
            return false;
        }

        total += static_cast<size_t>(sent);
    }

    return true;
}

int main(int argc, char* argv[]) {
    (void)::signal(SIGPIPE, SIG_IGN);

    const ProgramOptions options = parse_options(argc, argv);
    const int listen_fd = create_listening_socket(options.version, options.port);

    std::cout << "Listening on port " << options.port << " and returning "
              << ((options.version == IpVersion::v4) ? "IPv4" : "IPv6")
              << " peer addresses\n";

    while (true) {
        sockaddr_storage peer{};
        socklen_t peer_len = sizeof(peer);

        const int client_fd =
            ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (client_fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::perror("accept");
            continue;
        }

        std::string response = peer_to_string(peer);
        if (response.empty()) {
            response = "unknown";
        }
        response.push_back('\n');

        if (!send_all(client_fd, response)) {
            std::perror("send");
        }

        if (::close(client_fd) < 0) {
            std::perror("close");
        }
    }
}
