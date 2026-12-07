# Echo: async/await and cc_task

**English** | [简体中文](README.zh-CN.md)

This demo implements a TCP echo server and client. The server echoes every received byte unchanged, while clients establish connections concurrently, repeatedly send messages of a specified size, validate the echoed data, and report the byte count, elapsed time, throughput, and round-trip time.

`echo.js` is the JavaScript reference implementation. `echo.c` implements the same server and client using `cc_task + epoll (Linux) or kqueue (macOS)`. `echo.cpp` is the standard C++20 coroutine version, using the same backends directly with no third-party dependencies. All three use a single-threaded, highly concurrent model: an independent asynchronous task drives each connection and yields while waiting for IO, allowing one thread to handle many connections at once.

## Design

- After accepting a connection, the listener creates a connection task and registers it for read readiness (`EPOLLIN` / `EVFILT_READ`). The first IO event also starts the task, so no separate ready queue is needed.
- connect, read, and write are shared child tasks. Their parents use `CC_AWAIT` to wait for completion and obtain the result.
- read performs one non-blocking read. write handles complete writes, partial writes, and backpressure. The client loops with an offset until it has read a full message.
- Each C connection uses one aligned allocation: the first 64 bytes hold `io_mem`, followed by the data buffer. connect/read/write reuse `io_mem` through `cc_task_init()`, and the parent connection releases the allocation when it ends.
- The C implementation uses non-blocking sockets and level-triggered `epoll` / `kqueue`, focusing on clear concurrent asynchronous code rather than peak performance.
- In the C++ version, `Task<T>` is a lazy child task: `co_await` starts it and resumes its parent on completion. The listener and each connection are eager `DetachedTask`s. `Socket` uses RAII to close descriptors and remove event registrations.
- Every client message starts with an 8-byte send time (`CLOCK_MONOTONIC` in C, `std::chrono::steady_clock` in C++). The server never parses the payload, so the timestamp comes back unchanged and the client times each message against its own clock. `messageSize` includes this header, so it must be greater than 8.
- The client summarizes round-trip times as min/avg/p50/p99/max from an 1184-entry log histogram (32 buckets per power of two, error within 1/32), so both native implementations can be compared with the same run. In `verify` mode the echoed timestamp must match exactly as well, which also catches corruption of the first bytes.

## Round-trip time

Each native client prints a per-message latency summary for the whole run:

```sh
./examples/echo client 127.0.0.1 9000 100 1024 500 bench
connections=100 failed=0 echoed=51200000 bytes time=0.275s rate=177.3 MiB/s
rtt: samples=50000 min=11.2us avg=531.3us p50=524.3us p99=1048.6us max=1309.5us

./examples/echo_cpp client 127.0.0.1 9000 100 1024 500 bench
connections=100 failed=0 echoed=51200000 bytes time=0.278s rate=175.9 MiB/s
rtt: samples=50000 min=11.3us avg=538.5us p50=540.7us p99=1081.3us max=1406.2us
```

`min`, `avg` and `max` are exact; `p50` and `p99` are the upper bounds of log-histogram buckets, so they can be up to 1/32 above the real value. All of them cover the whole run, including the client's own write and read processing.

Measured on Linux x86-64 (Ubuntu 22.04, Clang 16, `-O2` for both versions), with the server pinned to one core and the client to another. With 100+ connections in flight, each single-threaded process services all of them, so a round trip mostly measures queueing behind the other connections, which is why `min` is far below `avg`. Use fewer connections to see idle-link latency; the top-level README has a multi-scenario `bench` comparison table.

`echo.js` is unaffected: the server only echoes bytes, so every client/server combination still interoperates. The JavaScript client sends no timestamp and prints no `rtt:` line.

## Code Mapping

| JavaScript | C / cc_task |
| --- | --- |
| `makeConnect()` | `make_connect()` |
| `makeRead()` / `makeWrite()` | `make_read()` / `make_write()` |
| `makeListener()` | `make_listener()` |
| `serveConnection()` | `serve_connection()` |
| `runConnection()` | `run_connection()` |
| `runServer()` / `runClient()` | `run_server()` / `run_client()` |
| `readExactly()` returned by `makeReader()` | The client's offset loop + `CC_AWAIT(make_read(...))` |
| `fillBuf()` / `checkBuf()` | `fill_buf()` / `check_buf()` |
| `Promise.all(jobs)` | Start all client tasks and drive them with `epoll` / `kqueue` and `CC_AWAIT` |
| Node.js event loop | `epoll_wait()` / `kevent()` + `cc_task_resume()` |

Start with `serveConnection()` and `runConnection()` in `echo.js`, then compare them with their C counterparts.

## Build and Run

The C version requires Linux or macOS, clang, and make:

```sh
make -C examples
./examples/echo server 9000
```

The C++20 coroutine version requires a C++20-capable clang++ and has no dependency on `cc_task` or a third-party networking library. The default target builds both native versions; to build and run only the C++ version:

```sh
make -C examples echo_cpp
./examples/echo_cpp server 9000
```

Run the client in another terminal (both native versions accept the same arguments):

```sh
./examples/echo client 127.0.0.1 9000 1000 1024 100
./examples/echo_cpp client 127.0.0.1 9000 1000 1024 100
```

On macOS the listen backlog is capped by `kern.ipc.somaxconn`, 128 by default, so a larger burst of simultaneous connections is reset instead of queued. The server prints a note at startup; raise the limit if you want deeper bursts:

```sh
sudo sysctl -w kern.ipc.somaxconn=1024
```

The JavaScript version requires only Node.js, with no additional packages:

```sh
node examples/echo.js server 9000
node examples/echo.js client 127.0.0.1 9000 1000 1024 100
```

The client parameters are the connection count, message size, and rounds per connection, in that order. For the native clients the message size includes the 8-byte timestamp header. An optional sixth parameter selects the mode:

* `verify` (default) refills and checks every echoed byte, so it catches corruption and reads like the reference example.
* `bench` fills the payload once and reads the echo without comparing it, so a timing run measures transport and event handling instead of payload generation. All implementations accept the same argument:

```sh
./examples/echo client 127.0.0.1 9000 100 16384 40 bench
./examples/echo_cpp client 127.0.0.1 9000 100 16384 40 bench
node examples/echo.js client 127.0.0.1 9000 100 16384 40 bench
```
