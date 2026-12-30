# whatsmyipaddress

A tiny C++20 server that returns the remote peer IP address as plain text.

- Port number is selected at runtime with a command-line flag.
- IP version is selected at runtime with a command-line flag.
- Can speak either raw TCP text or HTTP/1.1 text/plain.

## Build

```bash
git submodule update --init --recursive
cmake -S . -B build
cmake --build build
```

## Run

IPv4 mode:

```bash
./build/whatsmyip --ip-version 4 --port 9000
```

IPv6 mode:

```bash
./build/whatsmyip --ip-version 6 --port 9000
```

HTTP mode (reverse-proxy friendly):

```bash
./build/whatsmyip --ip-version 4 --port 9000 --http
```

Loopback-only bind + trusted `X-Forwarded-For` (recommended behind a local proxy):

```bash
./build/whatsmyip \
	--ip-version 4 \
	--port 9000 \
	--bind-address 127.0.0.1 \
	--http \
	--trust-x-forwarded-for-from-loopback
```

For IPv6, use `--ip-version 6` and typically `--bind-address ::1`.

### Why `--trust-x-forwarded-for-from-loopback`?

When the server is behind a local reverse proxy (for example Caddy on the same host),
the direct TCP peer is loopback. With this flag enabled, a request from loopback is
answered from `X-Forwarded-For` and never with the proxy's own address. The server
uses the last entry of the last `X-Forwarded-For` header, which is the one the proxy
wrote, and replies `400 Bad Request` if that is not an address of the configured IP
version. The header is ignored when the direct peer is not loopback.

The proxy must put the client's address last. Caddy and nginx
(`$proxy_add_x_forwarded_for`) do.

## Behavior

For each incoming connection, the server returns one line containing the
detected peer IP address and then closes that connection. It handles one
connection at a time.

- Raw mode: writes plain text directly on the TCP stream.
- HTTP mode: returns `HTTP/1.1 200 OK` with a text/plain body. The request line
  and headers must arrive within 500 ms and fit in 16 KiB; otherwise the reply
  is `408` or `431`. On Linux a connection that has sent nothing yet waits in
  the kernel and holds up nobody.
