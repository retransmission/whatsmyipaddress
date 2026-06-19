# whatsmyipaddress

A tiny C++20 TCP server that returns the remote peer IP address as plain text.

- Port number is selected at runtime with a command-line flag.
- IP version is selected at runtime with a command-line flag.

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

## Behavior

For each incoming TCP connection, the server writes one line containing the
peer IP address observed by the socket and then closes that connection.
