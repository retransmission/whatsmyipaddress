# whatsmyipaddress

A tiny C++20 TCP server that returns the remote peer IP address as plain text.

- Port number is fixed at compile time via a CMake option.
- IP version is selected at runtime with a command-line flag.

## Build

```bash
cmake -S . -B build -DLISTEN_PORT=9000
cmake --build build
```

## Run

IPv4 mode:

```bash
./build/whatsmyip --ip-version 4
```

IPv6 mode:

```bash
./build/whatsmyip --ip-version 6
```

## Behavior

For each incoming TCP connection, the server writes one line containing the
peer IP address observed by the socket and then closes that connection.
