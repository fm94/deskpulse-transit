#!/usr/bin/env python3
"""Host-side helper for the CYD serial console (macOS, CH340).

Usage:
  cyd_tool.py peek  <port> [seconds]          print text output
  cyd_tool.py cmd   <port> <command>           send a line + print 1.5 s output
  cyd_tool.py shot  <port> <out.bmp> [cmd]     send "shot" (or cmd) and save the BMP
"""
import os, sys, time, termios, select

BAUD = termios.B115200


def open_port(port):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0
    attrs[1] = 0
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0
    attrs[4] = attrs[5] = BAUD
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    # flush stale input
    while True:
        r, _, _ = select.select([fd], [], [], 0.05)
        if not r:
            break
        try:
            if not os.read(fd, 4096):
                break
        except BlockingIOError:
            break
    return fd


def read_for(fd, secs, quiet_after=None):
    out = bytearray()
    end = time.time() + secs
    last = time.time()
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if r:
            try:
                d = os.read(fd, 4096)
            except BlockingIOError:
                d = b""
            if d:
                out += d
                last = time.time()
        elif quiet_after is not None and out and time.time() - last > quiet_after:
            break
    return bytes(out)


def main():
    mode = sys.argv[1]
    port = sys.argv[2]
    fd = open_port(port)
    if mode == "peek":
        secs = float(sys.argv[3]) if len(sys.argv) > 3 else 4.0
        out = read_for(fd, secs)
        sys.stdout.write(out.decode("utf-8", "replace"))
    elif mode == "cmd":
        cmd = sys.argv[3]
        os.write(fd, (cmd + "\n").encode())
        out = read_for(fd, 2.0, quiet_after=0.4)
        sys.stdout.write(out.decode("utf-8", "replace"))
    elif mode == "shot":
        outfile = sys.argv[3]
        cmd = sys.argv[4] if len(sys.argv) > 4 else "shot"
        # drain a little so the command is not mixed with old output
        read_for(fd, 0.2)
        os.write(fd, (cmd + "\n").encode())
        marker = b"SHOT_BEGIN"
        buf = bytearray()
        deadline = time.time() + 60
        found = False
        while time.time() < deadline:
            r, _, _ = select.select([fd], [], [], 0.1)
            if r:
                try:
                    d = os.read(fd, 8192)
                except BlockingIOError:
                    d = b""
                if d:
                    buf += d
                    idx = buf.find(marker)
                    if idx >= 0:
                        # skip the rest of the marker line (handles \r\n or \n)
                        nl = buf.find(b"\n", idx + len(marker))
                        while nl < 0:
                            r2, _, _ = select.select([fd], [], [], 0.2)
                            if not r2:
                                break
                            buf += os.read(fd, 512)
                            nl = buf.find(b"\n", idx + len(marker))
                        if nl >= 0:
                            buf = buf[nl + 1:]
                            found = True
                            break
        if not found:
            print("no SHOT_BEGIN marker; got:", bytes(buf[:300]))
            sys.exit(1)
        size = 54 + 320 * 240 * 3
        deadline = time.time() + 90
        while len(buf) < size and time.time() < deadline:
            r, _, _ = select.select([fd], [], [], 0.2)
            if r:
                try:
                    d = os.read(fd, 8192)
                except BlockingIOError:
                    d = b""
                if d:
                    buf += d
        if len(buf) < size:
            print(f"short read: {len(buf)} of {size} bytes")
            sys.exit(1)
        data = bytes(buf[:size])
        with open(outfile, "wb") as f:
            f.write(data)
        print(f"saved {outfile} ({len(data)} bytes)")
        # drain the trailing SHOT_END
        tail = read_for(fd, 1.0, quiet_after=0.3)
        sys.stdout.write(tail.decode("utf-8", "replace"))
    os.close(fd)


if __name__ == "__main__":
    main()
