# TCP Gateway - Week 10 Day 2

## Dependencies
- Linux environment
- C++17-capable compiler (`g++` or `clang++`) with POSIX threads (`-pthread`)
- POSIX Sockets and C++ Standard Library
- Python 3.9 or higher (standard library only, for running `public/test_gateway.py`)

No external C++ libraries are required.

## Build Instructions
From `/workspace/tcp-proxy`, compile from source:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -pthread main.cpp -o gateway
```

Resulting executable path:

```sh
./gateway
```

## Execution
Run the gateway with two IPv4 `IP:port` arguments:

```sh
./gateway 0.0.0.0:8500 127.0.0.1:8600
```

- Argument 1: Listening IPv4 address and port (`listen_ip:port`).
- Argument 2: Authorizer IPv4 address and port (`authorizer_ip:port`).

The gateway validates both arguments before opening sockets and writes an error message to `stderr` with a non-zero exit code if invalid.


### Connection Ownership
- The main thread creates, binds, and listens on the listening socket and accepts incoming client connections.
- Each session opens its own dedicated outbound TCP connection to the authorizer (`connect_to_authorizer`), without sharing authorizer sockets across clients.
- When a session finishes or fails, both connected sockets (`client_fd` and `auth_fd`) are shut down and closed cleanly.

### Concurrency
- Each accepted client runs in its own session flow without blocking `accept()` for other clients.
- Within each session, two directional threads relay bytes concurrently (`client->authorizer` and `authorizer->client`), joining both threads before closing session sockets.
- No shared queue or mutex is used on the byte-forwarding path.


## Questions and Answers
1. Why can one `recv()` return only part of an ISO 8583 message?
  Because TCP sends data as a continuous stream of bytes rather than separate messages. A single ISO 8583 message can arrive in pieces across several `recv()` calls depending on how the network or socket buffer delivers the bytes at that moment.

2. What is the difference between the listening socket and an accepted socket?
   The listening socket waits for new clients to connect on the configured IP and port, while an accepted socket is created for a specific client connection so the gateway can still keep listening for others.

3. Why does a successful `send()` not always mean that all requested bytes were sent?
   Because `send()` can write only part of the bytes it returns how many bytes were actually accepted, so the program has to keep sending what is left

4. How can the gateway serve several long-lived client connections concurrently?
   By threads, accepting clients and handling each client session separately with its own connection

5. When one authorizer connection fails, what should happen to the other active clients?
   Only that affected session should close and clean up its sockets, while the gateway keeps running and other active clients continue working

## Public Tests
The public tests were executed from `/workspace/tcp-proxy` using:

```sh
python3 public/test_gateway.py --gateway-cmd './gateway {listen} {authorizer}'
```

### Test Results
All 5 public tests passed (`OK` in 1.454s).
![alt text]({3DB4B12E-88F2-41D1-A32D-E37754202B7F}.png)

## Structure
```text
tcp-proxy/
├── main.cpp
├── logger.hpp
├── README.md
├── .gitignore
└── public/
    └── test_gateway.py
