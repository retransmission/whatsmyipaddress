#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef LISTEN_PORT
#define LISTEN_PORT 8080
#endif

static_assert(LISTEN_PORT > 0 && LISTEN_PORT <= 65535, "LISTEN_PORT must be in [1, 65535]");

enum class IpVersion {
    v4,
    v6,
};

[[noreturn]] void die(const char* action, int fd_to_close = -1) {
    if (fd_to_close >= 0) {
        (void)::close(fd_to_close);
    }
    std::perror(action);
    std::exit(EXIT_FAILURE);
}

void print_usage(std::string_view program) {
    std::cout << "Usage: " << program << " [--ip-version 4|6]\\n"
              << "  --ip-version 4   return peer IPv4 address (default)\\n"
              << "  --ip-version 6   return peer IPv6 address\\n";
}

[[nodiscard]] IpVersion parse_ip_version(int argc, char* argv[]) {
    IpVersion version = IpVersion::v4;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);

        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            std::exit(EXIT_SUCCESS);
        }

        std::string_view value;
        if (arg == "--ip-version") {
            if (i + 1 >= argc) {
                std::cerr << "Missing value for --ip-version\\n";
                print_usage(argv[0]);
                std::exit(EXIT_FAILURE);
            }
            value = argv[++i];
        } else if (arg.rfind("--ip-version=", 0) == 0) {
            value = arg.substr(std::string_view("--ip-version=").size());
        } else {
            std::cerr << "Unknown argument: " << arg << "\\n";
            print_usage(argv[0]);
            std::exit(EXIT_FAILURE);
        }

        if (value == "4" || value == "ipv4") {
            version = IpVersion::v4;
        } else if (value == "6" || value == "ipv6") {
            version = IpVersion::v6;
        } else {
            std::cerr << "Invalid --ip-version value: " << value << " (expected 4 or 6)\\n";
            std::exit(EXIT_FAILURE);
        }
    }

    return version;
}

[[nodiscard]] int create_listening_socket(IpVersion version) {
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
        addr.sin_port = htons(static_cast<uint16_t>(LISTEN_PORT));
        addr.sin_addr.s_addr = htonl(INADDR_ANY);

        if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
            die("bind", listen_fd);
        }
    } else {
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(static_cast<uint16_t>(LISTEN_PORT));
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

    const IpVersion version = parse_ip_version(argc, argv);
    const int listen_fd = create_listening_socket(version);

    std::cout << "Listening on port " << LISTEN_PORT << " and returning "
              << ((version == IpVersion::v4) ? "IPv4" : "IPv6") << " peer addresses\\n";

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
