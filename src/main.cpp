#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

#include <cxxopts.hpp>

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum class IpVersion {
    v4,
    v6,
};

struct ProgramOptions {
    IpVersion version;
    uint16_t port;
    std::string bind_address;
    bool http_mode;
    bool trust_xff_from_loopback;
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
        ("b,bind-address", "Explicit bind address (default: all interfaces for the selected family)",
         cxxopts::value<std::string>()->default_value(""))
        ("http", "Serve a valid HTTP/1.1 text/plain response instead of raw TCP text",
         cxxopts::value<bool>()->default_value("false")->implicit_value("true"))
        ("trust-x-forwarded-for-from-loopback",
         "With --http, trust X-Forwarded-For only when the direct peer is loopback",
         cxxopts::value<bool>()->default_value("false")->implicit_value("true"))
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

        const std::string bind_address = result["bind-address"].as<std::string>();
        if (!bind_address.empty()) {
            if (version == IpVersion::v4) {
                in_addr addr4{};
                if (::inet_pton(AF_INET, bind_address.c_str(), &addr4) != 1) {
                    std::cerr << "Invalid --bind-address for IPv4 mode: " << bind_address
                              << "\n\n"
                              << options.help() << '\n';
                    std::exit(EXIT_FAILURE);
                }
            } else {
                in6_addr addr6{};
                if (::inet_pton(AF_INET6, bind_address.c_str(), &addr6) != 1) {
                    std::cerr << "Invalid --bind-address for IPv6 mode: " << bind_address
                              << "\n\n"
                              << options.help() << '\n';
                    std::exit(EXIT_FAILURE);
                }
            }
        }

        return ProgramOptions{
            version,
            static_cast<uint16_t>(port_value),
            bind_address,
            result["http"].as<bool>(),
            result["trust-x-forwarded-for-from-loopback"].as<bool>()
        };
    } catch (const cxxopts::exceptions::exception& ex) {
        std::cerr << "Argument error: " << ex.what() << "\n\n"
                  << options.help() << '\n';
        std::exit(EXIT_FAILURE);
    }
}

[[nodiscard]] bool is_ipv4_address(const std::string_view ip_text) {
    in_addr addr4{};
    return ::inet_pton(AF_INET, std::string(ip_text).c_str(), &addr4) == 1;
}

[[nodiscard]] bool is_ipv6_address(const std::string_view ip_text) {
    in6_addr addr6{};
    return ::inet_pton(AF_INET6, std::string(ip_text).c_str(), &addr6) == 1;
}

[[nodiscard]] bool ip_matches_version(const std::string_view ip_text, const IpVersion version) {
    return (version == IpVersion::v4) ? is_ipv4_address(ip_text) : is_ipv6_address(ip_text);
}

[[nodiscard]] int create_listening_socket(const ProgramOptions& options) {
    const int domain = (options.version == IpVersion::v4) ? AF_INET : AF_INET6;
    const int listen_fd = ::socket(domain, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        die("socket");
    }

    const int reuse_addr = 1;
    if (::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr)) < 0) {
        die("setsockopt(SO_REUSEADDR)", listen_fd);
    }

    if (options.version == IpVersion::v6) {
        const int v6_only = 1;
        if (::setsockopt(listen_fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6_only, sizeof(v6_only)) < 0) {
            die("setsockopt(IPV6_V6ONLY)", listen_fd);
        }
    }

    if (options.version == IpVersion::v4) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(options.port);
        if (options.bind_address.empty()) {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        } else if (::inet_pton(AF_INET, options.bind_address.c_str(), &addr.sin_addr) != 1) {
            std::cerr << "bind-address validation failed unexpectedly\n";
            std::exit(EXIT_FAILURE);
        }

        if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) < 0) {
            die("bind", listen_fd);
        }
    } else {
        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons(options.port);
        if (options.bind_address.empty()) {
            addr.sin6_addr = in6addr_any;
        } else if (::inet_pton(AF_INET6, options.bind_address.c_str(), &addr.sin6_addr) != 1) {
            std::cerr << "bind-address validation failed unexpectedly\n";
            std::exit(EXIT_FAILURE);
        }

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

[[nodiscard]] bool is_loopback_peer(const sockaddr_storage& peer) {
    if (peer.ss_family == AF_INET) {
        const auto* addr = reinterpret_cast<const sockaddr_in*>(&peer);
        return addr->sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    }

    if (peer.ss_family == AF_INET6) {
        const auto* addr = reinterpret_cast<const sockaddr_in6*>(&peer);
        return std::memcmp(&addr->sin6_addr, &in6addr_loopback, sizeof(in6addr_loopback)) == 0;
    }

    return false;
}

[[nodiscard]] std::string trim_ascii(const std::string& text) {
    const auto not_space = [](const unsigned char ch) { return std::isspace(ch) == 0; };

    auto begin = std::find_if(text.begin(), text.end(), not_space);
    auto end = std::find_if(text.rbegin(), text.rend(), not_space).base();

    if (begin >= end) {
        return {};
    }

    return std::string(begin, end);
}

[[nodiscard]] std::string to_lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

[[nodiscard]] std::string read_http_headers(int fd) {
    const timeval receive_timeout{2, 0};
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receive_timeout, sizeof(receive_timeout));

    std::string request;
    request.reserve(1024);

    char buffer[1024] = {0};
    while (request.size() < 16 * 1024) {
        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), 0);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        if (received == 0) {
            break;
        }

        request.append(buffer, static_cast<size_t>(received));
        if (request.find("\r\n\r\n") != std::string::npos || request.find("\n\n") != std::string::npos) {
            break;
        }
    }

    return request;
}

[[nodiscard]] std::string extract_header_value(const std::string& request,
                                               const std::string_view header_name) {
    std::istringstream stream(request);
    std::string line;
    const std::string target = to_lower_ascii(std::string(header_name));

    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            break;
        }

        const auto colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }

        const std::string key = to_lower_ascii(trim_ascii(line.substr(0, colon)));
        if (key != target) {
            continue;
        }

        return trim_ascii(line.substr(colon + 1));
    }

    return {};
}

[[nodiscard]] std::string normalize_forwarded_for(std::string value) {
    value = trim_ascii(value);
    if (value.empty()) {
        return {};
    }

    const auto comma = value.find(',');
    if (comma != std::string::npos) {
        value = value.substr(0, comma);
        value = trim_ascii(value);
    }

    if (value.size() >= 2 && value.front() == '[') {
        const auto closing_bracket = value.find(']');
        if (closing_bracket != std::string::npos && closing_bracket > 1) {
            value = value.substr(1, closing_bracket - 1);
        }
    }

    return value;
}

[[nodiscard]] std::string select_response_ip(const ProgramOptions& options,
                                             const sockaddr_storage& peer,
                                             const std::string& http_request) {
    if (options.http_mode && options.trust_xff_from_loopback && is_loopback_peer(peer)) {
        const std::string forwarded = normalize_forwarded_for(
            extract_header_value(http_request, "x-forwarded-for"));

        if (!forwarded.empty() && ip_matches_version(forwarded, options.version)) {
            return forwarded;
        }
    }

    const std::string direct_peer = peer_to_string(peer);
    if (ip_matches_version(direct_peer, options.version)) {
        return direct_peer;
    }

    return "unknown";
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

[[nodiscard]] bool send_http_response(int fd, const std::string_view body) {
    std::string response;
    response.reserve(128 + body.size());
    response += "HTTP/1.1 200 OK\r\n";
    response += "Content-Type: text/plain; charset=utf-8\r\n";
    response += "Content-Length: ";
    response += std::to_string(body.size());
    response += "\r\n";
    response += "Connection: close\r\n\r\n";
    response += body;

    return send_all(fd, response);
}

int main(int argc, char* argv[]) {
    (void)::signal(SIGPIPE, SIG_IGN);

    const ProgramOptions options = parse_options(argc, argv);
    const int listen_fd = create_listening_socket(options);

    std::cout << "Listening on "
              << (options.bind_address.empty()
                      ? ((options.version == IpVersion::v4) ? "0.0.0.0" : "::")
                      : options.bind_address)
              << ':' << options.port << " and returning "
              << ((options.version == IpVersion::v4) ? "IPv4" : "IPv6")
              << " peer addresses"
              << (options.http_mode ? " via HTTP" : " via raw TCP")
              << '\n';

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

        std::string http_request;
        if (options.http_mode) {
            http_request = read_http_headers(client_fd);
        }

        std::string response = select_response_ip(options, peer, http_request);
        response.push_back('\n');

        const bool sent_ok = options.http_mode
            ? send_http_response(client_fd, response)
            : send_all(client_fd, response);
        if (!sent_ok) {
            std::perror("send");
        }

        if (::close(client_fd) < 0) {
            std::perror("close");
        }
    }
}
