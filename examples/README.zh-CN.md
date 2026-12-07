# Echo：async/await 与 cc_task

[English](README.md) | **简体中文**

这个 demo 实现 TCP echo server/client：server 原样发送收到的数据，client 并发建立连接，反复发送指定长度的消息并校验回显，最后输出字节数、耗时、吞吐和往返时延。

`echo.js` 是 JavaScript 参考实现，`echo.c` 使用 `cc_task + epoll（Linux）/ kqueue（macOS）` 实现相同的 server/client。`echo.cpp` 是无第三方依赖的标准 C++20 coroutine 版本，直接使用相同的 `epoll` / `kqueue` 后端。三者都是单线程多并发模型，每个连接由独立的异步任务推进，等待 IO 时让出执行权，因此可以同时进行大量连接。

## 设计

- listener 接收连接后创建 connection task 并注册读就绪（`EPOLLIN` / `EVFILT_READ`）；第一次 IO 事件同时负责首次启动，不需要额外的就绪队列。
- connect/read/write 是公共子任务，父任务通过 `CC_AWAIT` 等待完成并读取返回值。
- read 处理一次非阻塞读取，write 处理完整写入、部分写和背压；client 通过偏移循环读满一条消息。
- 每个 C 连接只做一次对齐分配：前 64B 是 `io_mem`，后面是数据 buffer。connect/read/write 通过 `cc_task_init()` 复用 `io_mem`，父连接结束时统一释放。
- C 使用非阻塞 socket 和 level-triggered `epoll` / `kqueue`，重点展示并发异步代码的结构，而不是极限性能。
- C++ 版的 `Task<T>` 是 lazy child task，`co_await` 会启动它并在完成时恢复父任务；listener 和每个连接则是 eager `DetachedTask`。`Socket` 通过 RAII 清理 fd 与事件注册。
- client 的每条消息以 8 字节发送时间开头（C 用 `CLOCK_MONOTONIC`，C++ 用 `std::chrono::steady_clock`）。server 不解析 payload，时间戳原样返回，client 用自己的时钟算出每条消息的往返时延；`messageSize` 包含这 8 字节头，因此必须大于 8。
- client 用一张 1184 项的对数直方图（每倍频程 32 个桶，误差不超过 1/32）统计 min/avg/p50/p99/max，两个原生实现可以用同一套命令直接对比。`verify` 模式还要求回显的时间戳逐字节相同，首字节被篡改也会被发现。

## 往返时延（RTT）

两个原生版本的 client 都会在结束时打印整轮运行的逐消息时延统计：

```sh
./examples/echo client 127.0.0.1 9000 100 1024 500 bench
connections=100 failed=0 echoed=51200000 bytes time=0.275s rate=177.3 MiB/s
rtt: samples=50000 min=11.2us avg=531.3us p50=524.3us p99=1048.6us max=1309.5us

./examples/echo_cpp client 127.0.0.1 9000 100 1024 500 bench
connections=100 failed=0 echoed=51200000 bytes time=0.278s rate=175.9 MiB/s
rtt: samples=50000 min=11.3us avg=538.5us p50=540.7us p99=1081.3us max=1406.2us
```

`min`、`avg`、`max` 是精确值，`p50` / `p99` 取的是对数直方图桶的上界，最多比真实值高 1/32。它们都统计整轮运行，包含 client 自身的写读处理时间。

数据来自 Linux x86-64（Ubuntu 22.04，Clang 16，两个版本都用 `-O2`），server 与 client 分别绑定到不同 CPU 核心。连接数达到 100 以上时，每个单线程进程都要服务所有连接，往返时间主要花在排队等其他连接上，所以 `min` 远低于 `avg`；想看空载时延就把连接数调小。顶层 README 里有多个典型场景的 `bench` 对比表格。

`echo.js` 不受影响：server 只是原样回显字节，任意 client/server 组合仍可互通；JS client 不发时间戳，也不打印 `rtt:` 行。

## 代码对应

| JavaScript | C / cc_task |
| --- | --- |
| `makeConnect()` | `make_connect()` |
| `makeRead()` / `makeWrite()` | `make_read()` / `make_write()` |
| `makeListener()` | `make_listener()` |
| `serveConnection()` | `serve_connection()` |
| `runConnection()` | `run_connection()` |
| `runServer()` / `runClient()` | `run_server()` / `run_client()` |
| `makeReader()` 返回的 `readExactly()` | client 的偏移循环 + `CC_AWAIT(make_read(...))` |
| `fillBuf()` / `checkBuf()` | `fill_buf()` / `check_buf()` |
| `Promise.all(jobs)` | 启动全部 client task，由 `epoll` / `kqueue` 和 `CC_AWAIT` 推进 |
| Node.js event loop | `epoll_wait()` / `kevent()` + `cc_task_resume()` |

建议先读 `echo.js` 的 `serveConnection()` 和 `runConnection()`，再对照 C 中的同名语义函数。

## 编译运行

C 版需要 Linux 或 macOS、clang 和 make：

```sh
make -C examples
./examples/echo server 9000
```

C++20 coroutine 版需要支持 C++20 的 clang++，不依赖 `cc_task` 或第三方网络库。默认目标会同时构建两个原生版本，也可以只构建并运行 C++ 版：

```sh
make -C examples echo_cpp
./examples/echo_cpp server 9000
```

运行 client（两个原生版本的命令行参数相同）：

```sh
./examples/echo client 127.0.0.1 9000 1000 1024 100
./examples/echo_cpp client 127.0.0.1 9000 1000 1024 100
```

macOS 的监听队列长度受 `kern.ipc.somaxconn` 限制（默认 128），同时建立超过该值的连接会被重置而不是排队。server 启动时会打印提示；需要更大并发可以先调高：

```sh
sudo sysctl -w kern.ipc.somaxconn=1024
```

JavaScript 版只需要 Node.js，无需安装依赖：

```sh
node examples/echo.js server 9000
node examples/echo.js client 127.0.0.1 9000 1000 1024 100
```

client 参数依次为连接数、消息长度和每连接轮次（原生版本的 `messageSize` 包含 8 字节时间戳头），可选的第 6 个参数用于选择模式：

* `verify`（默认）逐轮重新填充并校验回显，能发现数据错误，与参考示例一致。
* `bench` 只填充一次 payload，读取回显但不比对，因此计时反映的是传输和事件处理本身，而不是数据生成的开销。各实现接受相同的参数：

```sh
./examples/echo client 127.0.0.1 9000 100 16384 40 bench
./examples/echo_cpp client 127.0.0.1 9000 100 16384 40 bench
node examples/echo.js client 127.0.0.1 9000 100 16384 40 bench
```
