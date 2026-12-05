#!/usr/bin/env python3
"""NUCLEO-F411RE 串口遥测网关功能与吞吐验收。"""

import argparse
from collections import Counter
from dataclasses import dataclass
import math
from queue import Empty, Queue
import struct
import sys
from threading import Event, Thread
import time


SOF = b"\xaa\x55"
PING, LED_CTRL, GET_STATS, SET_RATE = 0x01, 0x02, 0x03, 0x04
TELEMETRY, RESPONSE = 0x40, 0x80
MAX_PAYLOAD = 64
DEFAULT_RATE_MS = 100
STRESS_RATE_MS = 10
U32_MASK = 0xFFFFFFFF
TELEMETRY_FIELDS = struct.Struct("<IfIHI")
STATS_FIELDS = struct.Struct("<15I")
STATS_NAMES = (
    "valid_frames", "crc_errors", "length_errors", "rx_peak", "command_peak",
    "parser_stack", "exec_stack", "telemetry_stack", "monitor_stack",
    "rx_dropped_bytes", "rx_errors", "tx_errors", "telemetry_dropped",
    "heartbeat", "reset_flags",
)


def make_crc_table():
    table = []
    for byte in range(256):
        value = byte
        for _ in range(8):
            value = (value >> 1) ^ (0xA001 if value & 1 else 0)
        table.append(value)
    return table


CRC_TABLE = make_crc_table()


def crc16_modbus(data):
    value = 0xFFFF
    for byte in data:
        value = (value >> 8) ^ CRC_TABLE[(value ^ byte) & 0xFF]
    return value


def encode(cmd, payload=b""):
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("载荷必须为 0–64 字节")
    body = bytes((cmd, len(payload))) + payload
    return SOF + body + struct.pack("<H", crc16_modbus(body))


class FrameDecoder:
    def __init__(self):
        self.buffer = bytearray()
        self.crc_errors = 0
        self.length_errors = 0

    def feed(self, data):
        self.buffer.extend(data)
        while True:
            start = self.buffer.find(SOF)
            if start < 0:
                self.buffer[:] = self.buffer[-1:] if self.buffer.endswith(SOF[:1]) else b""
                return
            del self.buffer[:start]
            if len(self.buffer) < 4:
                return
            cmd, length = self.buffer[2:4]
            if length > MAX_PAYLOAD:
                self.length_errors += 1
                del self.buffer[:1]
                continue
            end = length + 4
            if len(self.buffer) < end + 2:
                return
            if crc16_modbus(self.buffer[2:end]) != int.from_bytes(self.buffer[end:end + 2], "little"):
                self.crc_errors += 1
                del self.buffer[:1]
                continue
            payload = bytes(self.buffer[4:end])
            del self.buffer[:end + 2]
            yield cmd, payload


@dataclass(frozen=True)
class Packet:
    cmd: int
    payload: bytes
    received_at: float


class Gateway:
    def __init__(self, port):
        self.port = port
        self.decoder = FrameDecoder()
        self.responses = Queue()
        self.telemetry = Queue()
        self.stop = Event()
        self.error = None
        self.reader = Thread(target=self._receive, name="gateway-serial-rx", daemon=True)

    def __enter__(self):
        self.port.reset_input_buffer()
        self.reader.start()
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.stop.set()
        self.reader.join(timeout=1.0)

    def _receive(self):
        try:
            while not self.stop.is_set():
                data = self.port.read(self.port.in_waiting or 1)
                stamp = time.perf_counter()
                for cmd, payload in self.decoder.feed(data):
                    packet = Packet(cmd, payload, stamp)
                    inbox = self.telemetry if cmd == TELEMETRY else self.responses
                    inbox.put(packet)
        except (OSError, ValueError) as error:
            self.error = error

    def send(self, data):
        if self.port.write(data) != len(data):
            raise RuntimeError("串口未写入全部字节")

    def get(self, inbox, deadline, description):
        wait = deadline - time.perf_counter()
        try:
            return inbox.get(timeout=max(0.0, wait))
        except Empty:
            if self.error is not None:
                raise RuntimeError(f"串口读取失败：{self.error}") from self.error
            raise RuntimeError(f"等待{description}超时") from None

    def query(self, cmd, payload=b"", timeout=3.0):
        self.send(encode(cmd, payload))
        packet = self.get(self.responses, time.perf_counter() + timeout, f" 0x{cmd:02X} 的响应")
        require(packet.cmd == (cmd | RESPONSE), f"收到意外响应 0x{packet.cmd:02X}")
        return packet

    def stats(self):
        return decode_stats(self.query(GET_STATS).payload)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def decode_stats(payload):
    require(len(payload) == STATS_FIELDS.size + 1 and payload[:1] == b"\0", "统计响应格式错误")
    return dict(zip(STATS_NAMES, STATS_FIELDS.unpack_from(payload, 1)))


def decode_telemetry(packet):
    require(len(packet.payload) == TELEMETRY_FIELDS.size, "遥测响应长度错误")
    tick, temperature, presses, period, sequence = TELEMETRY_FIELDS.unpack(packet.payload)
    require(math.isfinite(temperature), "ADC 温度无效")
    require(10 <= period <= 5000, f"遥测周期越界：{period} ms")
    return tick, temperature, presses, period, sequence


def delta(after, before):
    return (after - before) & U32_MASK


def set_rate(gateway, period):
    raw = struct.pack("<H", period)
    packet = gateway.query(SET_RATE, raw)
    require(packet.payload == b"\0" + raw, f"设置 {period} ms 周期失败")
    return packet.received_at


def check_telemetry_period(gateway, period, changed_at):
    deadline = time.perf_counter() + 3.0
    samples = []
    while len(samples) < 6:
        packet = gateway.get(gateway.telemetry, deadline, "遥测")
        sample = decode_telemetry(packet)
        if packet.received_at >= changed_at and sample[3] == period:
            samples.append(sample)
    intervals = [delta(new[0], old[0]) for old, new in zip(samples, samples[1:])]
    require(all(abs(interval - period) <= 2 for interval in intervals),
            f"遥测周期不符，目标 {period} ms，实测 {intervals}")
    require(all(delta(new[4], old[4]) == 1 for old, new in zip(samples, samples[1:])),
            "功能自检期间遥测序号不连续")
    return samples[-1]


def functional_checks(gateway):
    require(gateway.query(PING).payload == b"PONG", "PING 未收到 PONG")
    for led_mode in (b"\1", b"\2", b"\3" + struct.pack("<H", 5), b"\0"):
        require(gateway.query(LED_CTRL, led_mode).payload == b"\0", f"LED 指令失败：{led_mode[0]}")
        if led_mode[0] == 3:
            time.sleep(0.25)
    require(gateway.query(LED_CTRL, b"\3\0\0").payload == b"\1", "LED 闪烁频率校验失败")

    set_rate(gateway, 5000)
    for invalid in (9, 5001):
        require(gateway.query(SET_RATE, struct.pack("<H", invalid)).payload == b"\1",
                f"未拒绝非法周期 {invalid} ms")
    check_telemetry_period(gateway, 17, set_rate(gateway, 17))
    sample = check_telemetry_period(gateway, STRESS_RATE_MS, set_rate(gateway, STRESS_RATE_MS))

    before = gateway.stats()
    gateway.send(SOF + bytes((PING, MAX_PAYLOAD + 1)) + encode(PING))
    packet = gateway.get(gateway.responses, time.perf_counter() + 3.0, "超长帧后的 PONG")
    require(packet.cmd == (PING | RESPONSE) and packet.payload == b"PONG", "超长帧后未恢复解析")
    after = gateway.stats()
    require(delta(after["length_errors"], before["length_errors"]) == 1, "超长帧计数不正确")
    require(all(after[name] > 0 for name in STATS_NAMES[5:9]), "任务栈余量为 0")
    require(0 < after["rx_peak"] <= 1024 and 0 < after["command_peak"] <= 64, "队列水位线无效")
    print(f"功能自检通过。芯片温度 {sample[1]:.2f} °C，PC13 累计 {sample[2]} 次")
    return after


def send_burst(gateway, frame_count):
    invalid = set()
    batch = bytearray()
    sent_bytes = 0
    for sequence in range(frame_count):
        target_length = 24 + sequence % 41
        payload = struct.pack("<I", sequence) + (b"\xaa\x55\x31\x42" * 15)[:target_length - 4]
        wire = encode(PING, payload)
        if sequence % 10 == 9:
            wire = wire[:-1] + bytes((wire[-1] ^ 0x80,))
            invalid.add(sequence)
        sent_bytes += len(wire)
        if sequence % 101 == 7 or sequence == frame_count - 1:
            split = 1 + (sequence * 7) % (len(wire) - 1)
            gateway.send(batch + wire[:split])
            batch.clear()
            gateway.port.flush()
            time.sleep(0.003)
            batch.extend(wire[split:])
        else:
            batch.extend(wire)
        if len(batch) >= 2048:
            gateway.send(batch)
            batch.clear()
    if batch:
        gateway.send(batch)
    gateway.port.flush()
    return invalid, sent_bytes


def stress(gateway, frame_count, before, timeout):
    print(f"开始发送 {frame_count:,} 帧，混合连续字节流、分片和 CRC 错帧", flush=True)
    decoder_errors_before = gateway.decoder.crc_errors + gateway.decoder.length_errors
    started = time.perf_counter()
    invalid, sent_bytes = send_burst(gateway, frame_count)
    drained = time.perf_counter()
    gateway.send(encode(GET_STATS))

    deadline = drained + timeout
    replies = Counter()
    unexpected_responses = 0
    last_ping = started
    after = None
    while True:
        try:
            packet = gateway.get(gateway.responses, deadline, "压测结束统计")
        except RuntimeError as error:
            print(f"压测统计读取失败：{error}")
            break
        if packet.cmd == (GET_STATS | RESPONSE):
            after = decode_stats(packet.payload)
            break
        if packet.cmd == (PING | RESPONSE) and len(packet.payload) == 8 and packet.payload[:4] == b"PONG":
            sequence = struct.unpack_from("<I", packet.payload, 4)[0]
            replies[sequence] += 1
            last_ping = packet.received_at
        else:
            unexpected_responses += 1

    elapsed = max(drained, last_ping) - started
    expected = set(range(frame_count)) - invalid
    missing = expected - replies.keys()
    duplicates = sum(count - 1 for count in replies.values())
    accepted_invalid = invalid & replies.keys()
    unexpected_tags = replies.keys() - expected - invalid
    received = len(expected) - len(missing)
    crc_delta = delta(after["crc_errors"], before["crc_errors"]) if after else None
    decoder_errors = gateway.decoder.crc_errors + gateway.decoder.length_errors - decoder_errors_before

    telemetry = []
    while True:
        try:
            packet = gateway.telemetry.get_nowait()
        except Empty:
            break
        if started <= packet.received_at <= max(drained, last_ping):
            telemetry.append(decode_telemetry(packet))
    telemetry_gaps = sum(delta(new[4], old[4]) != 1 for old, new in zip(telemetry, telemetry[1:]))
    crc_passed = crc_delta == len(invalid) and not accepted_invalid
    zero_loss = False
    link_healthy = False
    telemetry_passed = False

    print(f"吞吐率 {frame_count / elapsed:,.1f} Frames/s，合法响应 {received / elapsed:,.1f} Frames/s")
    print(f"共发送 {sent_bytes:,} 字节，用时 {elapsed:.3f} s，合法帧 {received:,}/{len(expected):,}，"
          f"缺失 {len(missing)}，重复 {duplicates}，意外响应 {len(unexpected_tags) + unexpected_responses}")
    if missing:
        print(f"缺失序号（最多 12 个）{sorted(missing)[:12]}")
    if crc_delta is None:
        print(f"CRC 拦截率无法确认，故意篡改 {len(invalid)} 帧")
    else:
        blocked = len(invalid) - len(accepted_invalid)
        crc_rate = min(crc_delta, blocked) / len(invalid) * 100 if invalid else 100.0
        print(f"CRC 拦截率 {crc_rate:.2f}%，固件 CRC 错误增量 {crc_delta}/{len(invalid)}，"
              f"错帧获 ACK {len(accepted_invalid)}")
    print(f"接收遥测 {len(telemetry)} 帧，序号间断 {telemetry_gaps}，主机接收 CRC 或长度错误 {decoder_errors}")

    if after is not None:
        valid = delta(after["valid_frames"], before["valid_frames"])
        length_errors = delta(after["length_errors"], before["length_errors"])
        rx_drop = delta(after["rx_dropped_bytes"], before["rx_dropped_bytes"])
        rx_err = delta(after["rx_errors"], before["rx_errors"])
        tx_err = delta(after["tx_errors"], before["tx_errors"])
        telemetry_drop = delta(after["telemetry_dropped"], before["telemetry_dropped"])
        print(f"固件统计增量：合法帧 {valid}（含 1 帧统计请求），长度错误 {length_errors}，"
              f"RX 丢弃 {rx_drop} 字节，RX 错误 {rx_err}，TX 错误 {tx_err}，遥测跳过 {telemetry_drop}")
        print(f"峰值：RX 环形缓冲 {after['rx_peak']}/1024 字节，命令队列 {after['command_peak']}/64 帧")
        print("栈历史最小剩余（32 位字）"
              f" 解析 {after['parser_stack']}，执行 {after['exec_stack']}，"
              f"遥测 {after['telemetry_stack']}，监控 {after['monitor_stack']}")
        heartbeat = delta(after["heartbeat"], before["heartbeat"])
        print(f"监控心跳增量 {heartbeat}，复位寄存器快照 0x{after['reset_flags']:08X}")
        zero_loss = (valid == len(expected) + 1 and
                     not any((missing, duplicates, unexpected_tags, unexpected_responses)))
        link_healthy = not any((length_errors, rx_drop, rx_err, tx_err, decoder_errors))
        telemetry_passed = bool(telemetry) and not telemetry_gaps and not telemetry_drop

    print(f"合法请求零丢包：{'通过' if zero_loss else '失败'}")
    print(f"串口与 DMA 错误检查：{'通过' if link_healthy else '失败'}")
    passed = zero_loss and link_healthy and crc_passed and telemetry_passed
    print(f"压测验收：{'通过' if passed else '失败'}")
    return passed


def offline_self_test():
    require(crc16_modbus(b"123456789") == 0x4B37, "Modbus CRC 标准向量不匹配")
    decoder = FrameDecoder()
    ping = encode(PING)
    maximum_payload = bytes(range(MAX_PAYLOAD))
    full = encode(PING, maximum_payload)
    bad = ping[:-1] + bytes((ping[-1] ^ 1,))
    incoming = b"\x00\xaa" + ping + bad + SOF + bytes((PING, 65)) + full + ping
    output = []
    for byte in incoming:
        output.extend(decoder.feed(bytes((byte,))))
    require(output == [(PING, b""), (PING, maximum_payload), (PING, b"")], "分片解码自检失败")
    require(decoder.crc_errors == 1 and decoder.length_errors == 1, "错误分类自检失败")
    print("离线自检通过。CRC 标准向量、逐字节分片、最大载荷和错帧恢复均通过")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", default="COM13", help="串口名（默认 COM13）")
    parser.add_argument("--baud", type=int, default=921600, help="波特率（默认 921600）")
    parser.add_argument("--frames", type=int, default=10000, help="压测帧数（默认 10000）")
    parser.add_argument("--timeout", type=float, default=8.0, help="发送完毕后等待统计的秒数")
    parser.add_argument("--self-test", action="store_true", help="运行离线协议自检")
    args = parser.parse_args()
    if args.self_test:
        offline_self_test()
        return 0
    if args.frames < 10 or args.frames > U32_MASK or args.timeout <= 0:
        parser.error("帧数必须在 10–4294967295 之间，超时必须大于 0")
    try:
        import serial
    except ImportError:
        print("缺少 pyserial，请先运行 py -3 -m pip install pyserial", file=sys.stderr)
        return 2

    try:
        with serial.Serial(args.port, args.baud, timeout=0.05, write_timeout=5.0) as port:
            with Gateway(port) as gateway:
                print(f"已连接 {args.port}，{args.baud} bps，8N1")
                before = functional_checks(gateway)
                passed = stress(gateway, args.frames, before, args.timeout)
                set_rate(gateway, DEFAULT_RATE_MS)
                return 0 if passed else 1
    except (OSError, ValueError, RuntimeError) as error:
        print(f"验收失败：{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding='utf-8')
    sys.stderr.reconfigure(encoding='utf-8')
    sys.exit(main())
