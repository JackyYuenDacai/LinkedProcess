# LinkedProcess

LinkedProcess 采用 [GNU 通用公共许可证第 2 版](LICENSE)（仅限第 2 版，`GPL-2.0-only`）。

将同一份 Linked 字节码和多组参数分发给 TCP 计算节点。每台装好运行环境的机器都可以接收任务，也可以向别的节点提交任务。每个任务在独立的解释器子进程中执行。节点只接受字节码和参数，解释器路径由节点管理员指定。

## 安装

需要 CMake、C11 和 C++17 编译器。下方 Windows 示例使用 CMake 3.21+ 和 Visual Studio 2022，网络和消息认证使用系统自带的 Winsock 与 CNG。POSIX 平台需要 OpenSSL 开发库。客户端需要本仓库构建的动态库。执行程序还需要单独获取兼容 Linked v1 的 interpreter。源码仓库互相独立。

在仓库根目录运行以下 PowerShell 命令。把第一行替换为已有的解释器路径。

```powershell
$vm = (Resolve-Path ..\linked\build\vs\Release\interpreter.exe).Path
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 "-DLINKED_INTERPRETER=$vm"
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
$lp = (Resolve-Path .\build\Release\lp.exe).Path
& $lp demo --interpreter $vm
```

未配置 LINKED_INTERPRETER 时可独立构建 C 库和 lp，测试只运行管道和协议部分。使用单配置生成器时可改用 `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release` 和 `cmake --build build`。请将 Windows 动态库 linkedprocess.dll 和 lp.exe 放在同一个目录。

演示会编译 [平方程序](examples/square.linked)，生成本次运行的随机密钥，启动两个独立的回环节点并向其发送 [8 组输入](examples/jobs.jsonl)。程序验证节点分布、每个结果和顺序，计算平方和 204，接着分 4 段求和得到 50005000。演示退出时自动关闭两个节点。

## 在局域网使用

使用运行包时先进入 bin 目录，设置 `$lp = (Resolve-Path .\lp.exe).Path` 和 `$vm = (Resolve-Path .\interpreter.exe).Path`。用 `& $lp keygen` 生成一次随机密钥。通过受保护的渠道把相同值配置到每个节点和客户端进程的环境变量 LP_KEY 中。不要把密钥写进仓库、命令行参数或日志。以下示例假设网络有两台主机，替换为各自的内网地址。

在每台节点上运行以下命令，第二台把绑定地址换成 192.168.1.22。

```powershell
& $lp serve --interpreter $vm --bind 192.168.1.21:9410 --slots 4 --timeout 10
```

默认只监听 127.0.0.1:9410。可用 LP_INTERPRETER 指定解释器。安装包中解释器与 lp.exe 同目录时可省略该选项。按 Ctrl+C 停止。节点只应在受信任的内网或加密隧道内运行。

客户端可以先检查连接，再执行单个任务或一批任务。

```powershell
& $vm compile examples/square.linked square.lbc
$peers = @("--peer", "192.168.1.21:9410", "--peer", "192.168.1.22:9410")
& $lp ping @peers
& $lp run @peers square.lbc 12
& $lp map @peers --parallel 4 square.lbc examples/jobs.jsonl
& $lp map @peers --sum square.lbc examples/jobs.jsonl
& $vm compile examples/range.linked range.lbc
& $lp map @peers --sum range.lbc examples/ranges.jsonl
```

最后两行把 1 到 10000 切成 4 个闭区间。每个节点只计算自己收到的区间，客户端把 4 个小计合为 50005000。

- 每行输入是一个 JSON 字符串数组，例如 `["12"]`。单个任务最多 128 个参数，编码合计不超过 8192 字节。单个字节码最多 4 MiB。
- map 按输入顺序输出 JSON 行，字段为 id、peer 和 output。单个任务输出一个整数时可以用 --sum 求和，输入值和累计值都必须在有符号 64 位整数范围内。
- 客户端按任务编号轮转节点。传输失败时依次尝试其他节点，每台最多一次。解释器报错直接返回，整批命令以非零状态退出，此时可能已有部分输出。网络断开可能导致同一计算重复执行，适合可重复的纯计算任务。
- --parallel 限制在途请求，--slots 限制单节点同时处理的连接，均默认 4。满载时新连接在系统队列中等待。客户端默认每次尝试等待 20 秒，节点默认每个进程可执行 10 秒。请根据节点容量设置并发数。
- 任务不共享进程内存。要拆分大计算，请由客户端生成不同分片参数，再按业务逻辑合并结果。

## 协议和 C 接口

客户端和节点各产生 32 字节随机数。节点先证明其持有密钥。随后双方使用方向标签、两侧随机数、帧头和正文计算 HMAC-SHA256。帧头为 LPN1 和 4 字节大端正文长度，后跟 32 字节校验值与正文。每个连接一个请求和一个响应。该协议不加密内容，密钥持有者均可提交任务。请只运行来自可信来源的字节码。需要隔离时在受限账户或容器中运行，并在系统级设置内存与 CPU 限额。

C 库提供帧头编解码、分段读取、线程局部写入回调和节点选择。原生 C++ 程序直接链接 C 库，并负责 TCP、认证、进程管理和任务汇总。嵌入 C 程序时参考 [pipeline.c](tests/pipeline.c)。linked_PourData 与 linked_PourByte 生成基础长度帧，调用前须在同一线程设置 linked_SetSink。网络认证层由 lp 的网络模块提供。
