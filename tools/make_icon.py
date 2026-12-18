"""Writes installer/kokoro.ico (PNG-in-ICO, sizes 256/48/32/16) with no third-party modules."""
import struct, zlib
from pathlib import Path

def png(size):
    rows = []
    r = size // 6                      # corner radius
    bars = [(0.30, 0.45), (0.46, 0.75), (0.62, 1.00)]   # (x center, height fraction)
    for y in range(size):
        row = bytearray([0])            # filter byte
        for x in range(size):
            # rounded square mask
            dx = max(r - x, x - (size - 1 - r), 0); dy = max(r - y, y - (size - 1 - r), 0)
            inside = dx * dx + dy * dy <= r * r
            if not inside:
                row += bytes((0, 0, 0, 0)); continue
            px, py = x / size, y / size
            bar = False
            for cx, h in bars:
                if abs(px - cx) < 0.07 and abs(py - 0.5) < h * 0.35:
                    bar = True
            row += bytes((255, 255, 255, 255)) if bar else bytes((31, 90, 166, 255))
        rows.append(bytes(row))
    raw = b"".join(rows)
    def chunk(tag, data): return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")

sizes = (256, 48, 32, 16)
images = [png(s) for s in sizes]
out = struct.pack("<HHH", 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
for s, img in zip(sizes, images):
    out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(img), offset)
    offset += len(img)
out += b"".join(images)
dest = Path(__file__).resolve().parent.parent / "installer" / "kokoro.ico"
dest.parent.mkdir(exist_ok=True)
dest.write_bytes(out)
print(f"wrote {dest} ({len(out)} bytes)")
