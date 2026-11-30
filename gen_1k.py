#!/usr/bin/env python3
"""gen_1k.py - 1kHz 帧流发生器，用于 M3 压测

帧格式：0xAA | LEN | SEQ | TYPE | DATA(LEN) | CRC8
CRC8 覆盖 LEN..DATA 末字节（不含 0xAA），poly=0x07，init=0x00
"""

import argparse
import errno
import os
import sys
import time

HEAD = 0xAA
TYPE_TH = 0x01
TYPE_HB = 0x02


def _make_crc8_table():
    table = []
    for i in range(256):
        crc = i
        for _ in range(8):
            if crc & 0x80:
                crc = ((crc << 1) ^ 0x07) & 0xFF
            else:
                crc = (crc << 1) & 0xFF
        table.append(crc)
    return table


CRC8_TABLE = _make_crc8_table()


def crc8(data):
    crc = 0x00
    for b in data:
        crc = CRC8_TABLE[crc ^ b]
    return crc


def build_frame(seq, ftype, payload):
    body = bytes([len(payload), seq & 0xFF, ftype]) + payload
    return bytes([HEAD]) + body + bytes([crc8(body)])


def open_out(path):
    if path == "-":
        return sys.stdout.buffer, False
    flags = os.O_WRONLY | os.O_CREAT | os.O_TRUNC
    if hasattr(os, "O_BINARY"):
        flags |= os.O_BINARY
    fd = os.open(path, flags, 0o644)
    return fd, True


def write_all(fd, data):
    view = memoryview(data)
    while view:
        try:
            n = os.write(fd, view)
        except OSError as e:
            if e.errno == errno.EINTR:
                continue
            raise
        if n <= 0:
            raise OSError("os.write returned 0")
        view = view[n:]


def main():
    ap = argparse.ArgumentParser(description="1kHz 帧流发生器")
    ap.add_argument("--out", default="-", help="输出文件或串口设备（- = stdout）")
    ap.add_argument("--rate", type=int, default=1000, help="帧率 (帧/秒)")
    ap.add_argument("--duration", type=float, default=10.0, help="持续秒数")
    ap.add_argument("--bps", type=int, default=115200, help="串口波特率（用于带宽告警）")
    ap.add_argument("--max-burst", type=int, default=200, help="一次最多补发多少帧")
    ap.add_argument("--stats", action="store_true", help="结束时打印统计")
    ap.add_argument("--quiet", action="store_true", help="不打印进度")
    args = ap.parse_args()

    if args.rate <= 0:
        sys.exit("--rate 必须 > 0")

    bytes_per_sec = args.rate * 9
    need_bps = bytes_per_sec * 10
    if need_bps > args.bps:
        sys.stderr.write(
            "⚠️  带宽不足：%d 帧/秒 × 9 字节 × 10 bit = %d bps > %d bps\n"
            % (args.rate, need_bps, args.bps))
    elif need_bps > args.bps * 0.9:
        sys.stderr.write("⚠️  带宽紧张：占用 %.0f%%（%d / %d bps）\n"
                         % (100.0 * need_bps / args.bps, need_bps, args.bps))
    elif not args.quiet:
        sys.stderr.write("带宽占用 %.0f%%（%d / %d bps）\n"
                         % (100.0 * need_bps / args.bps, need_bps, args.bps))

    fd, need_close = open_out(args.out)
    interval = 1.0 / args.rate

    start = time.monotonic()
    deadline = None if args.duration <= 0 else start + args.duration

    sent = 0
    seq = 0
    warn_count = 0
    last_report = start

    try:
        while True:
            now = time.monotonic()
            if deadline is not None and now >= deadline:
                break

            target = int((now - start) * args.rate)
            if target <= sent:
                remain = (sent + 1) * interval - (now - start)
                if remain > 0:
                    time.sleep(min(remain, 0.002))
                continue

            burst = target - sent
            if burst > args.max_burst:
                warn_count += 1
                burst = args.max_burst

            buf = bytearray()
            for _ in range(burst):
                payload = bytes(((seq * 7) & 0xFF, (seq * 13) & 0xFF,
                                 (seq * 29) & 0xFF, (seq * 31) & 0xFF))
                buf += build_frame(seq, TYPE_TH, payload)
                seq = (seq + 1) & 0xFF
            write_all(fd, bytes(buf))
            sent += burst

            if not args.quiet and now - last_report >= 5.0:
                el = now - start
                sys.stderr.write("  %6.1f s  %8d 帧  实测 %.1f 帧/秒\n"
                                 % (el, sent, sent / el if el > 0 else 0))
                last_report = now

    except KeyboardInterrupt:
        sys.stderr.write("\n中断，已发 %d 帧\n" % sent)
    finally:
        if need_close:
            os.close(fd)

    elapsed = time.monotonic() - start
    if args.stats or not args.quiet:
        sys.stderr.write(
            "完成：%d 帧，%d 字节，耗时 %.3f s，平均 %.1f 帧/秒\n"
            % (sent, sent * 9, elapsed, sent / elapsed if elapsed > 0 else 0))
        if warn_count:
            sys.stderr.write("⚠️  有 %d 次补齐撞到 max-burst 上限\n" % warn_count)


if __name__ == "__main__":
    main()
