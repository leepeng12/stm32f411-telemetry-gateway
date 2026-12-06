# STM32F411RE FreeRTOS 遥测网关

固件面向 NUCLEO-F411RE。外设通过 CMSIS 寄存器配置，CPU 和 AHB 为 100 MHz，APB1 为 50 MHz，APB2 为 100 MHz。USART2 通过 ST-Link 虚拟串口提供 921600 bps、8N1 通信，PA2 为 TX，PA3 为 RX，PA5 控制板载 LED，PC13 接收板载蓝色按键的 EXTI 事件。

项目采用 C11 和全静态分配的 FreeRTOS Kernel V11.2.0。四个任务分别负责协议解析、命令执行、周期遥测和看门狗监控。仓库内含构建所需的 FreeRTOS 和 CMSIS 源码。

## 数据路径

```mermaid
%%{init: {'theme': 'base', 'themeVariables': { 'primaryColor': '#f4f6f8', 'primaryBorderColor': '#475569', 'primaryTextColor': '#0f172a', 'lineColor': '#64748b'}, 'flowchart': {'nodeSpacing': 26, 'rankSpacing': 18, 'padding': 8, 'curve': 'linear'}}}%%
flowchart LR
    subgraph TX["TX · 遥测发送"]
        SENSOR["ADC1 内部温度<br/>PC13 计数"] --> TELEMETRY["遥测任务<br/>Telemetry Task"]
        TELEMETRY --> TX_BUFFER["静态发送<br/>缓冲区"] --> DMA_TX["DMA1<br/>Stream 6"]
        DMA_TX --> USART_TX["USART2<br/>TX"] --> PC_RX["PC 上位机"]
    end

    subgraph RX["RX · 指令接收"]
        PC_TX["PC 上位机"] --> USART_RX["USART2<br/>RX"] --> DMA_RX["DMA1<br/>Stream 5"]
        DMA_RX --> RX_BUFFER["512B DMA<br/>接收缓冲"] --> RING["1024B 环形队列<br/>Ring Buffer"]
        RING --> PARSER["协议解析任务<br/>FSM + CRC"]
    end

    %% 隐形连线仅用于布局，让 ACK 虚线从 RX 返回 TX。
    TX_BUFFER ~~~ PARSER
    PARSER -.->|指令响应 / ACK| TX_BUFFER

    classDef task fill:#dce8f3,stroke:#36566f,color:#0f172a,stroke-width:1.5px;
    classDef buffer fill:#f8fafc,stroke:#64748b,color:#0f172a,stroke-width:1px;
    classDef hardware fill:#e5eaf0,stroke:#475569,color:#0f172a,stroke-width:1px;
    classDef external fill:#ffffff,stroke:#334155,color:#0f172a,stroke-width:1.5px;
    class TELEMETRY,PARSER task;
    class TX_BUFFER,RX_BUFFER,RING buffer;
    class SENSOR,DMA_TX,USART_TX,USART_RX,DMA_RX hardware;
    class PC_TX,PC_RX external;
    style TX fill:#ffffff,stroke:#cbd5e1,color:#334155;
    style RX fill:#ffffff,stroke:#cbd5e1,color:#334155;
    linkStyle 11 stroke:#475569,stroke-width:1.6px,stroke-dasharray:5 4;
```

图中的两个 PC 节点对应同一台上位机。虚线表示解析任务校验通过后，由命令执行任务生成响应并提交到发送缓冲区。

## 构建和验收

构建需要 ARM GNU Toolchain（`arm-none-eabi-gcc`）、CMake 3.20 或更新版本，以及 Ninja。烧录需要 OpenOCD 和板载 ST-Link。将这些工具加入终端的 `PATH`，并从项目根目录运行。

```sh
cmake -S . -B build -G Ninja
cmake --build build
cmake --build build --target flash
```

使用 USB 连接开发板的 ST-Link 接口，关闭 VS Code 等应用中的串口监视器。Windows 下安装依赖并运行验收。

```powershell
py -3 -m pip install --index-url https://pypi.tuna.tsinghua.edu.cn/simple -r tools/requirements.txt
py -3 tools/gateway_tester.py
```

Linux 可使用对应的串口设备路径运行。

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r tools/requirements.txt
python tools/gateway_tester.py --port /dev/ttyACM0
```

脚本默认使用 COM13，其他串口可用 `--port COMx` 覆盖。使用 `--self-test` 可在无硬件和无 pyserial 时检查 CRC 与帧解码。

GitHub Actions 运行固件构建和离线协议自检。实板验收由串口脚本完成。

实板验收包含 PING、LED 命令应答、上报周期边界及实测间隔、统计查询和超长帧恢复。压测同时接收 10 ms 遥测，发送 10,000 个带序号的混合请求，其中 1,000 个 CRC 被故意篡改。结果通过序号、CRC 命中数、固件丢弃计数和遥测序号联合判定，失败时进程退出码为 1。LED 的光输出和按键的物理触发可以直接在板上观察。LED 命令测试结束时关闭 LED，成功读完压测报告后脚本将上报周期恢复为 100 ms。

在 NUCLEO-F411RE 上的一次实测中，10,000 帧总吞吐为 1,168.4 帧/秒，9,000 个合法帧全部应答，1,000 个 CRC 错帧全部拦截。同步接收 871 帧遥测，序号连续，RX 丢弃、RX 错误和 TX 错误均为 0。

## 源码导读

| 路径 | 内容 |
|---|---|
| [core/startup.c](core/startup.c)、[linker.ld](linker.ld) | 时钟、启动流程、中断向量和内存布局 |
| [src/uart_dma.c](src/uart_dma.c)、[src/ring_buffer.c](src/ring_buffer.c) | USART2 双路 DMA、接收环形队列和发送缓冲区所有权 |
| [src/protocol.c](src/protocol.c) | 协议状态机、Modbus CRC 和响应组帧 |
| [src/main.c](src/main.c)、[src/board.c](src/board.c) | 四个 RTOS 任务、ADC、按键、LED 和 IWDG |
| [tools/gateway_tester.py](tools/gateway_tester.py) | 上位机协议实现和串口验收 |

## 线协议

帧结构为 `AA 55 CMD LEN PAYLOAD CRC_L CRC_H`。载荷为 0–64 字节，CRC-16/MODBUS 覆盖 `CMD LEN PAYLOAD`。多字节数值均为小端序。

| 请求 ID | 请求载荷 | 响应载荷 |
|---|---|---|
| `0x01` PING | 可选序号或填充 | ASCII `PONG`，后接请求载荷前 0–4 字节 |
| `0x02` LED 控制 | 单字节模式 0 灭、1 亮、2 翻转，或模式 3 加 `uint16` 闪烁频率（1–50 Hz） | 单字节状态 |
| `0x03` 查询统计 | 空 | 状态字节和 15 个 `uint32` |
| `0x04` 设置周期 | `uint16` 周期（10–5000 ms） | 状态字节，成功时附带 `uint16` 周期 |

响应命令为请求命令按位或 `0x80`。状态 0 表示成功，1 表示载荷无效，2 表示命令未知。查询统计的 15 项依次为合法帧、CRC 错误、长度错误、RX 环形队列峰值字节数、命令队列峰值帧数、解析任务栈余量、执行任务栈余量、遥测任务栈余量、监控任务栈余量、RX 丢弃字节、RX 错误、TX 错误、跳过的遥测帧、监控心跳和复位时 RCC CSR。任务栈值为历史最小剩余量，单位为 32 位字。统计请求自身计入合法帧。

设备主动上报命令 `0x40` 的 18 字节载荷，依次为采样时的毫秒 tick（`uint32`）、芯片温度（IEEE 754 `float32`）、消抖后的 PC13 触发计数（`uint32`）、上报周期毫秒数（`uint16`）和遥测序号（`uint32`）。温度使用工厂校准值和 VREFINT 补偿。

## 缓冲区所有权

RX DMA 写入 512 字节循环缓冲区，DMA 半传输、全传输和 USART 空闲中断将新字节批量复制到 1024 字节 SPSC 环形队列。解析任务直接遍历环形队列，将载荷写入静态帧池，并通过队列交接帧指针。命令和遥测任务在静态 TX 缓冲区内直接组包，DMA 完成后由中断归还缓冲区。FreeRTOS 的任务、队列和信号量全部静态分配。

## 第三方源码

FreeRTOS 和 CMSIS 的来源及各自许可见 [第三方软件声明](THIRD_PARTY_NOTICES.md)。
