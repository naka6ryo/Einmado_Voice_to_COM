#!/usr/bin/env python3
import argparse
import struct
import sys
import time
from typing import Optional

try:
    import serial  # pyserial
except ImportError:
    print("This tool requires pyserial. Install with: pip install pyserial", file=sys.stderr)
    sys.exit(1)

try:
    import wave
except Exception:
    wave = None


HEADER = b"\xAA\x55"


def read_exact(ser: serial.Serial, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = ser.read(n - len(buf))
        if not chunk:
            raise TimeoutError("Serial read timeout")
        buf.extend(chunk)
    return bytes(buf)


def find_sync(ser: serial.Serial) -> None:
    # Find 0xAA 0x55 sync
    prev = b""
    while True:
        b1 = ser.read(1)
        if not b1:
            raise TimeoutError("Serial read timeout while searching sync")
        if prev == b"\xAA" and b1 == b"\x55":
            return
        prev = b1 if b1 != b"\xAA" else b"\xAA"


def receive(port: str, baud: int, seconds: Optional[float], out_wav: Optional[str]) -> None:
    ser = serial.Serial(port=port, baudrate=baud, timeout=1)
    print(f"Opened {port} @ {baud} bps")
    pcm = bytearray()
    start = time.time()

    if out_wav and wave is None:
        print("wave module not available; WAV output disabled", file=sys.stderr)
        out_wav = None

    frames = 0
    try:
        while True:
            # Stop by duration
            if seconds is not None and (time.time() - start) >= seconds:
                break

            find_sync(ser)
            # length LE16
            ln = read_exact(ser, 2)
            (n,) = struct.unpack('<H', ln)
            payload = read_exact(ser, n)
            pcm.extend(payload)
            frames += 1
            if frames % 100 == 0:
                print(f"Received frames: {frames}, bytes: {len(pcm)}")
    except KeyboardInterrupt:
        pass
    finally:
        ser.close()

    print(f"Done. Frames={frames}, bytes={len(pcm)}")

    if out_wav:
        with wave.open(out_wav, 'wb') as wf:
            wf.setnchannels(1)
            wf.setsampwidth(2)  # 16-bit
            wf.setframerate(16000)
            wf.writeframes(pcm)
        print(f"Wrote WAV: {out_wav}")


def main():
    ap = argparse.ArgumentParser(description="Receive UART PCM frames (0xAA 0x55 + LE16 + PCM) and optionally save to WAV.")
    ap.add_argument('-p', '--port', required=True, help='Serial port (e.g. COM4)')
    ap.add_argument('-b', '--baud', type=int, default=921600, help='Baud rate (default: 921600)')
    ap.add_argument('-s', '--seconds', type=float, default=None, help='Capture duration in seconds (optional)')
    ap.add_argument('-o', '--out-wav', default=None, help='Output WAV file path (optional)')
    args = ap.parse_args()

    receive(args.port, args.baud, args.seconds, args.out_wav)


if __name__ == '__main__':
    main()
