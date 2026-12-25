#!/usr/bin/env python3
"""Bench console client for the RaceBrick debug firmware.

Sends console commands over the ESP32-S3 USB Serial/JTAG port (/dev/cu.usbmodem*,
auto-detected when --port is omitted) and captures every framebuffer dump the
firmware emits ("SHOT <label> BEGIN <w> <h>" + raw RGB565 + "SHOT END") as PNG.
UART0 belongs to the ML307C module and is not used for the console.

Examples:
  dbgsnap.py --out /tmp/shots --cmd "shot"
  dbgsnap.py --out /tmp/shots --cmd "tour 150"
  dbgsnap.py --out /tmp/bench --cmd "benchall 1500"
"""
import argparse
import glob
import os
import sys
import time

import serial
from PIL import Image


def rgb565_to_png(data, w, h, path):
    out = bytearray(w * h * 3)
    j = 0
    for i in range(0, w * h * 2, 2):
        v = data[i] | (data[i + 1] << 8)
        r = (v >> 11) & 0x1F
        g = (v >> 5) & 0x3F
        b = v & 0x1F
        out[j] = (r * 255 + 15) // 31
        out[j + 1] = (g * 255 + 31) // 63
        out[j + 2] = (b * 255 + 15) // 31
        j += 3
    Image.frombytes("RGB", (w, h), bytes(out)).save(path)


class Parser:
    def __init__(self, outdir, quiet=False):
        self.buf = bytearray()
        self.pos = 0
        self.outdir = outdir
        self.quiet = quiet
        self.shots = []

    def feed(self, chunk):
        self.buf.extend(chunk)
        self.parse()

    def text(self, raw):
        if self.quiet:
            return
        for line in raw.split(b"\n"):
            s = line.decode("utf-8", "replace").strip("\r")
            if s:
                print(s, flush=True)

    def parse(self):
        while True:
            i = self.buf.find(b"SHOT ", self.pos)
            if i < 0:
                tail = self.buf[self.pos:]
                nl = tail.rfind(b"\n")
                if nl >= 0:
                    self.text(bytes(tail[:nl]))
                    self.pos += nl + 1
                return
            if i > self.pos:
                self.text(bytes(self.buf[self.pos:i]))
            nl = self.buf.find(b"\n", i)
            if nl < 0:
                self.pos = i
                return
            header = bytes(self.buf[i:nl]).decode("utf-8", "replace").split()
            if len(header) >= 5 and header[2] == "BEGIN":
                w, h = int(header[3]), int(header[4])
                start = nl + 1
                end = start + w * h * 2
                if len(self.buf) < end:
                    self.pos = i
                    return
                frame = bytes(self.buf[start:end])
                label = header[1]
                path = os.path.join(self.outdir, "%s.png" % label)
                rgb565_to_png(frame, w, h, path)
                self.shots.append(path)
                print("saved %s (%dx%d)" % (path, w, h), flush=True)
                self.pos = end
                t = self.buf.find(b"SHOT END", self.pos)
                if t != -1 and t - self.pos < 32:
                    self.pos = t + len(b"SHOT END")
            else:
                self.text(bytes(self.buf[i:nl]))
                self.pos = nl + 1


def detect_port():
    """Find the ESP32-S3 USB Serial/JTAG CDC port (number changes on re-enumeration)."""
    candidates = sorted(glob.glob("/dev/cu.usbmodem*"))
    if not candidates:
        candidates = sorted(glob.glob("/dev/ttyACM*"))
    return candidates[0] if candidates else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default=None,
                    help="serial port (default: auto-detect /dev/cu.usbmodem*)")
    ap.add_argument("--baud", type=int, default=115200,
                    help="placeholder baud (USB Serial/JTAG ignores it)")
    ap.add_argument("--out", default="/tmp/rb-shots")
    ap.add_argument("--idle", type=float, default=2.0,
                    help="seconds of silence that ends a command")
    ap.add_argument("--timeout", type=float, default=300.0)
    ap.add_argument("--boot", type=float, default=20.0,
                    help="seconds to wait for the console ready marker")
    ap.add_argument("--marker", default=b"dbgcon] ready",
                    help="bytes that mark the console coming up")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--reset", action="store_true",
                    help="pulse RTS to hard-reset the board, then wait for the marker")
    ap.add_argument("--cmd", action="append", default=[])
    args = ap.parse_args()

    port = args.port or detect_port()
    if not port:
        print("ERROR: no /dev/cu.usbmodem* port found; pass --port", file=sys.stderr)
        return 1
    if not args.port:
        print("port: %s (auto)" % port, flush=True)

    os.makedirs(args.out, exist_ok=True)
    ser = serial.Serial(port, args.baud, timeout=0.2)
    ser.dtr = False
    ser.rts = False
    parser = Parser(args.out, args.quiet)

    if args.reset:
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(0.12)
        ser.setRTS(False)
        time.sleep(0.05)

    if args.boot > 0:
        end = time.time() + args.boot
        seen = bytearray()
        while time.time() < end:
            chunk = ser.read(4096)
            if not chunk:
                continue
            seen.extend(chunk)
            if args.marker in seen:
                break
        else:
            print("WARN: console marker not seen", flush=True)
        print("console up after %.1fs (%d bytes)" % (args.boot - (end - time.time()),
                                                    len(seen)), flush=True)

    for cmd in args.cmd:
        print(">>> %s" % cmd, flush=True)
        ser.write((cmd + "\n").encode())
        ser.flush()
        name = cmd.split()[0]
        if name in ("tour", "benchall", "bench"):
            marker = b"TOUR END" if name == "tour" else b"BENCH END"
        else:
            marker = b"[dbgcon] done " + name.encode()
        deadline = time.time() + args.timeout
        seen = bytearray()
        while time.time() < deadline:
            chunk = ser.read(8192)
            if not chunk:
                continue
            parser.feed(chunk)
            seen.extend(chunk)
            if marker in seen:
                break
        else:
            print("WARN: no terminator for '%s'" % cmd, flush=True)
    ser.close()
    print("shots: %d" % len(parser.shots), flush=True)


if __name__ == "__main__":
    sys.exit(main())
