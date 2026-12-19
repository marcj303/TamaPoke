#!/usr/bin/env python3
"""Set the board clock to the host time when it is off by more than a limit.

Reads rtc= from the STATS console command. Sends TIME <epoch> only when the
RTC is not valid or differs from the host by more than --max-skew seconds.
Waits for the board to boot, so it can run right after a flash.

  python3 tools/set_time.py
  python3 tools/set_time.py --port /dev/ttyACM0 --max-skew 120
"""
import argparse
import glob
import re
import sys
import time

import serial

RTC_RE = re.compile(r'\brtc=(\d+)')


def find_port():
    ports = glob.glob('/dev/cu.usbmodem*') + glob.glob('/dev/ttyACM*')
    if not ports:
        sys.exit("board not found (/dev/cu.usbmodem*, /dev/ttyACM*)")
    return ports[0]


def command_rtc(port, cmd, timeout):
    """Send cmd and return the rtc= value of its reply, or None."""
    with serial.Serial(port, 115200, timeout=0.5) as ser:
        time.sleep(0.3)
        ser.reset_input_buffer()
        ser.write(cmd.encode('ascii') + b'\n')
        rtc = None
        end = time.time() + timeout
        while time.time() < end:
            line = ser.readline().decode('ascii', 'replace').strip()
            m = RTC_RE.search(line)
            if m:
                rtc = int(m.group(1))
            if line == 'DONE':
                return rtc
    return None


def query(port, make_cmd, wait):
    """Retry make_cmd() until the board answers or wait seconds pass."""
    end = time.time() + wait
    while time.time() < end:
        cmd = make_cmd()
        try:
            rtc = command_rtc(port, cmd, 3)
            if rtc is not None:
                return rtc
        except (serial.SerialException, OSError):
            pass  # The port is gone while the board resets.
        time.sleep(0.5)
    sys.exit(f"no reply to {cmd.split()[0]} from {port} within {wait} s")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--port')
    ap.add_argument('--max-skew', type=int, default=120,
                    help='largest allowed difference in seconds (default 120)')
    ap.add_argument('--wait', type=int, default=30,
                    help='seconds to wait for the board to boot (default 30)')
    args = ap.parse_args()

    port = args.port or find_port()
    rtc = query(port, lambda: 'STATS', args.wait)
    skew = int(time.time()) - rtc
    if rtc != 0 and abs(skew) <= args.max_skew:
        print(f"clock ok: rtc={rtc}, off by {skew} s")
        return

    print(f"clock off: rtc={rtc}, off by {skew} s. Setting it.")
    rtc = query(port, lambda: f'TIME {int(time.time())}', 10)
    skew = int(time.time()) - rtc
    if abs(skew) > 2:
        sys.exit(f"TIME did not take: rtc={rtc}, off by {skew} s")
    print(f"clock set: rtc={rtc}")


if __name__ == '__main__':
    main()
