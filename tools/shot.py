#!/usr/bin/env python3
"""Save the board's screen as PNG through the SHOT console command.

  python3 tools/shot.py screen.png
  python3 tools/shot.py screen.png --port /dev/ttyACM0
"""
import argparse
import glob
import struct
import sys
import time
import zlib

import serial


def find_port():
    ports = glob.glob('/dev/cu.usbmodem*') + glob.glob('/dev/ttyACM*')
    if not ports:
        sys.exit("board not found (/dev/cu.usbmodem*, /dev/ttyACM*)")
    return ports[0]


def write_png(path, w, h, rgb565):
    """Write little-endian RGB565 pixels as an 8-bit RGB PNG."""
    rows = bytearray()
    for y in range(h):
        rows.append(0)  # filter type: none
        for (p,) in struct.iter_unpack('<H', rgb565[y * w * 2:(y + 1) * w * 2]):
            r, g, b = (p >> 11) & 0x1F, (p >> 5) & 0x3F, p & 0x1F
            rows += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))

    def chunk(tag, data):
        body = tag + data
        return struct.pack('>I', len(data)) + body + struct.pack('>I', zlib.crc32(body))

    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n')
        f.write(chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b'IDAT', zlib.compress(bytes(rows), 6)))
        f.write(chunk(b'IEND', b''))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out', help='output PNG file')
    ap.add_argument('--port')
    args = ap.parse_args()

    port = args.port or find_port()
    with serial.Serial(port, 115200, timeout=5) as ser:
        time.sleep(0.3)
        ser.reset_input_buffer()
        ser.write(b'SHOT\n')
        end = time.time() + 10
        while time.time() < end:
            line = ser.readline().decode('ascii', 'replace').strip()
            if line.startswith('SHOT '):
                break
            if line.startswith('ERR'):
                sys.exit(line)
        else:
            sys.exit("no SHOT header from the board")
        w, h = (int(v) for v in line.split()[1:3])
        want = w * h * 2
        data = bytearray()
        while len(data) < want:
            part = ser.read(want - len(data))
            if not part:
                sys.exit(f"short read: {len(data)}/{want} bytes")
            data += part
    write_png(args.out, w, h, data)
    print(f"{args.out}: {w}x{h}")


if __name__ == '__main__':
    main()
