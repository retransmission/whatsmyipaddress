#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <cxxopts.hpp>

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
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

// Returns `text` in canonical form if it is an address of the given version.
// The result is rebuilt from the parsed address, so nothing else in `text` can
// reach the response.
[[nodiscard]] std::optional<std::string> canonical_ip(const std::string_view text,
                                                      const IpVersion version) {
    // inet_pton() stops reading at a NUL.
    if (text.find('\0') != std::string_view::npos) {
        return {};
    }

    const std::string terminated{text};
    char buffer[INET6_ADDRSTRLEN] = {0};

    if (version == IpVersion::v4) {
        in_addr addr4{};
        if (::inet_pton(AF_INET, terminated.c_str(), &addr4) != 1 ||
            ::inet_ntop(AF_INET, &addr4, buffer, sizeof(buffer)) == nullptr) {
            return {};
        }
        return buffer;
    }

    // An IPv4-mapped address is an IPv4 address, not an IPv6 one.
    in6_addr addr6{};
    if (::inet_pton(AF_INET6, terminated.c_str(), &addr6) != 1 ||
        IN6_IS_ADDR_V4MAPPED(&addr6) ||
        ::inet_ntop(AF_INET6, &addr6, buffer, sizeof(buffer)) == nullptr) {
        return {};
    }
    return buffer;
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

#ifdef TCP_DEFER_ACCEPT
    if (options.http_mode) {
        // Keep a connection in the kernel until its request arrives. A reverse
        // proxy may hold spare connections open without using them, and each
        // would otherwise make every other client wait for RequestDeadline.
        // The time is longer than proxies keep an idle connection: Caddy's
        // default is two minutes.
        const int defer_seconds = 150;
        (void)::setsockopt(listen_fd, IPPROTO_TCP, TCP_DEFER_ACCEPT, &defer_seconds,
                           sizeof(defer_seconds));
    }
#endif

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

[[nodiscard]] std::optional<std::string> peer_ip(const sockaddr_storage& peer,
                                                 const IpVersion version) {
    return canonical_ip(peer_to_string(peer), version);
}

[[nodiscard]] std::string_view trim_ascii(std::string_view text) noexcept {
    const auto is_space = [](const unsigned char ch) { return std::isspace(ch) != 0; };

    while (!text.empty() && is_space(text.front())) {
        text.remove_prefix(1);
    }
    while (!text.empty() && is_space(text.back())) {
        text.remove_suffix(1);
    }

    return text;
}

[[nodiscard]] bool equals_ignore_case(const std::string_view lhs,
                                      const std::string_view rhs) noexcept {
    return std::ranges::equal(lhs, rhs, [](const unsigned char a, const unsigned char b) {
        return std::tolower(a) == std::tolower(b);
    });
}

// The server handles one connection at a time, so this is how long one client
// can make all the others wait. A reverse proxy sends the whole request head at
// once, though Go's (and so Caddy's) can take 200ms after connecting to do it.
constexpr auto RequestDeadline = std::chrono::milliseconds{500};

constexpr std::size_t MaxRequestHeadSize = 16 * 1024;

enum class ReadResult {
    Complete,
    TimedOut,
    TooLarge,
    Closed,
};

struct HttpRequest {
    ReadResult result;
    // The request line and the header lines, without the blank line after them.
    // Empty unless `result` is Complete.
    std::string head;
};

// Returns where the request head ends: the newline before the blank line.
[[nodiscard]] std::optional<std::size_t> find_head_end(const std::string_view text,
                                                       const std::size_t search_from) noexcept {
    // The blank line is "\r\n" or "\n", after a line that ends in either.
    // npos is the largest value, so this is the earlier match, or npos if neither.
    const auto end = std::min(text.find("\n\r\n", search_from), text.find("\n\n", search_from));
    if (end == std::string_view::npos) {
        return {};
    }
    return end;
}

[[nodiscard]] HttpRequest read_http_request(const int fd) {
    const auto deadline = std::chrono::steady_clock::now() + RequestDeadline;

    std::string head;
    head.reserve(1024);

    char buffer[1024];
    while (true) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            return {ReadResult::TimedOut, {}};
        }

        pollfd pfd{fd, POLLIN, 0};
        const int ready = ::poll(&pfd, 1, static_cast<int>(remaining.count()));
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return {ReadResult::Closed, {}};
        }
        if (ready == 0) {
            return {ReadResult::TimedOut, {}};
        }

        const ssize_t received = ::recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
        if (received < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return {ReadResult::Closed, {}};
        }
        if (received == 0) {
            return {ReadResult::Closed, {}};
        }

        // The blank line may straddle two reads.
        const std::size_t search_from = head.size() < 3 ? 0 : head.size() - 3;
        head.append(buffer, static_cast<std::size_t>(received));

        if (const auto end = find_head_end(head, search_from); end) {
            head.resize(*end);
            return {ReadResult::Complete, std::move(head)};
        }
        if (head.size() >= MaxRequestHeadSize) {
            return {ReadResult::TooLarge, {}};
        }
    }
}

// Returns the value of the last header line with this name.
[[nodiscard]] std::optional<std::string_view> last_header_value(
    const std::string_view head,
    const std::string_view header_name) noexcept {
    std::optional<std::string_view> value;

    std::string_view rest = head;
    bool is_request_line = true;
    while (!rest.empty()) {
        const auto newline = rest.find('\n');
        std::string_view line = rest.substr(0, newline);
        rest = (newline == std::string_view::npos) ? std::string_view{} : rest.substr(newline + 1);

        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        // "X-Forwarded-For :198.51.100.1 HTTP/1.1" is a valid request line.
        if (std::exchange(is_request_line, false)) {
            continue;
        }

        const auto colon = line.find(':');
        if (colon == std::string_view::npos) {
            continue;
        }

        // No whitespace is allowed around a header name, so don't trim it.
        if (equals_ignore_case(line.substr(0, colon), header_name)) {
            value = trim_ascii(line.substr(colon + 1));
        }
    }

    return value;
}

// X-Forwarded-For is a list that each proxy appends to. Only the last entry was
// written by the proxy that connected to us; a client can choose the others.
[[nodiscard]] std::string_view last_forwarded_for(std::string_view value) noexcept {
    if (const auto comma = value.rfind(','); comma != std::string_view::npos) {
        value.remove_prefix(comma + 1);
    }
    value = trim_ascii(value);

    // "[2001:db8::1]:443"
    if (value.starts_with('[')) {
        if (const auto closing_bracket = value.find(']'); closing_bracket != std::string_view::npos) {
            value = value.substr(1, closing_bracket - 1);
        }
    }

    return value;
}

enum class HttpStatus {
    Ok,
    BadRequest,
    RequestTimeout,
    RequestHeaderFieldsTooLarge,
    InternalServerError,
};

[[nodiscard]] constexpr std::string_view to_string(const HttpStatus status) noexcept {
    switch (status) {
    case HttpStatus::Ok:
        return "200 OK";
    case HttpStatus::BadRequest:
        return "400 Bad Request";
    case HttpStatus::RequestTimeout:
        return "408 Request Timeout";
    case HttpStatus::RequestHeaderFieldsTooLarge:
        return "431 Request Header Fields Too Large";
    case HttpStatus::InternalServerError:
        break;
    }
    return "500 Internal Server Error";
}

struct HttpReply {
    HttpStatus status;
    std::string body;
};

[[nodiscard]] HttpReply error_reply(const HttpStatus status) {
    std::string body{to_string(status)};
    body.push_back('\n');
    return {status, std::move(body)};
}

// Returns nothing if the client has gone and there is nobody to reply to.
[[nodiscard]] std::optional<HttpReply> make_http_reply(const ProgramOptions& options,
                                                       const sockaddr_storage& peer,
                                                       const HttpRequest& request) {
    switch (request.result) {
    case ReadResult::Complete:
        break;
    case ReadResult::TimedOut:
        return error_reply(HttpStatus::RequestTimeout);
    case ReadResult::TooLarge:
        return error_reply(HttpStatus::RequestHeaderFieldsTooLarge);
    case ReadResult::Closed:
        return {};
    }

    std::optional<std::string> ip;
    if (options.trust_xff_from_loopback && is_loopback_peer(peer)) {
        // The peer is the proxy. Its own address is never the answer, so a
        // request without a usable header fails instead of returning loopback.
        if (const auto forwarded = last_header_value(request.head, "x-forwarded-for"); forwarded) {
            ip = canonical_ip(last_forwarded_for(*forwarded), options.version);
        }
        if (!ip) {
            return error_reply(HttpStatus::BadRequest);
        }
    } else {
        ip = peer_ip(peer, options.version);
        if (!ip) {
            return error_reply(HttpStatus::InternalServerError);
        }
    }

    ip->push_back('\n');
    return HttpReply{HttpStatus::Ok, std::move(*ip)};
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

[[nodiscard]] bool send_http_response(const int fd, const HttpReply& reply) {
    std::string response;
    response.reserve(192 + reply.body.size());
    response += "HTTP/1.1 ";
    response += to_string(reply.status);
    response += "\r\n";
    response += "Content-Type: text/plain; charset=utf-8\r\n";
    response += "Content-Length: ";
    response += std::to_string(reply.body.size());
    response += "\r\n";
    // The body is one visitor's address: no cache may hand it to another.
    response += "Cache-Control: no-store\r\n";
    response += "Connection: close\r\n\r\n";
    response += reply.body;

    return send_all(fd, response);
}

int main(int argc, char* argv[]) {
    (void)::signal(SIGPIPE, SIG_IGN);

    const ProgramOptions options = parse_options(argc, argv);
    const int listen_fd = create_listening_socket(options);

    // endl, because stdout is block-buffered when it is not a terminal, and
    // this is the only thing written to it.
    std::cout << "Listening on "
              << (options.bind_address.empty()
                      ? ((options.version == IpVersion::v4) ? "0.0.0.0" : "::")
                      : options.bind_address)
              << ':' << options.port << " and returning "
              << ((options.version == IpVersion::v4) ? "IPv4" : "IPv6")
              << " peer addresses"
              << (options.http_mode ? " via HTTP" : " via raw TCP")
              << std::endl;

    while (true) {
        sockaddr_storage peer{};
        socklen_t peer_len = sizeof(peer);

        const int client_fd =
            ::accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (client_fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) {
                continue;
            }
            std::perror("accept");
            // Anything else (no descriptors, no memory) persists for a while:
            // wait instead of spinning and filling the log.
            std::this_thread::sleep_for(std::chrono::milliseconds{100});
            continue;
        }

        bool sent_ok = true;
        if (options.http_mode) {
            const auto reply = make_http_reply(options, peer, read_http_request(client_fd));
            if (reply) {
                sent_ok = send_http_response(client_fd, *reply);
            }
        } else {
            std::string line = peer_ip(peer, options.version).value_or("unknown");
            line.push_back('\n');
            sent_ok = send_all(client_fd, line);
        }
        if (!sent_ok) {
            std::perror("send");
        }

        if (::close(client_fd) < 0) {
            std::perror("close");
        }
    }
}
