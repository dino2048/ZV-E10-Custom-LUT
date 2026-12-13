"""Read the eight verified Creative Style records for the local comparison PNG."""
import hashlib
import struct

STOCK_SHA = "e3cfe156aff1282cf64bcd33be433ed9f4323dd81ef96bacbcb4be398d680b10"
# In each row: Std., Vivid, Clear, Deep. The first row is unselected.
STOCK = (
    ((0x0205C7AD, 0xC6CC), (0x0205C7AE, 0xC6E0), (0x0205C7B0, 0xC708), (0x0205C7B1, 0xC71C)),
    ((0x0205C9EB, 0xF318), (0x0205C9ED, 0xF340), (0x0205C9E3, 0xF278), (0x0205C9E4, 0xF28C)),
)


def inflate(data):
    """Decode the bounded compressed blocks used by these eight records."""
    raw = bytearray()
    pos = 0
    for maximum in (4096, 1664):
        if data[pos] != 0xf0:
            raise ValueError("unexpected stock image block")
        pos += 1
        block = bytearray()
        end = False
        while not end and pos < len(data):
            flags = data[pos]
            pos += 1
            for bit in range(8):
                if flags & (1 << bit):
                    hi, lo = data[pos:pos + 2]
                    pos += 2
                    distance = (hi & 15) * 256 + lo
                    if not distance:
                        end = True
                        break
                    length = (*range(3, 17), 32, 64)[hi >> 4]
                    if distance > len(block):
                        raise ValueError("stock LZ77 distance escapes block")
                    for _ in range(length):
                        block.append(block[-distance])
                else:
                    block.append(data[pos])
                    pos += 1
                if len(block) > maximum:
                    raise ValueError("stock LZ77 output exceeds block size")
        if not end or len(block) != maximum:
            raise ValueError("incomplete stock LZ77 block")
        raw.extend(block)
    if pos != len(data):
        raise ValueError("unexpected bytes after stock image")
    return struct.unpack("<2880H", raw)


def read_image(data, resid, record):
    header, flags, wh, size, relative = struct.unpack_from("<5I", data, record + 4)
    if (header, flags, wh) != (0x1A000000 | (resid & 0xFFFFFF), 0xE0000000, 0x230046):
        raise ValueError(f"unexpected stock icon record {resid:#x}")
    start = record + relative + 8
    tiled = inflate(data[start:start + size])
    pixels = []
    for y in range(35):
        for x in range(70):
            morton = sum((((x >> bit) & 1) << (2 * bit)) | (((y >> bit) & 1) << (2 * bit + 1))
                         for bit in range(3))
            pixels.append(tiled[(y // 8 * 9 + x // 8) * 64 + morton])
    return pixels


def stock_rows(path):
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != STOCK_SHA:
        raise ValueError(f"unexpected stock icon container: {path}")
    return [[read_image(data, *record) for record in row] for row in STOCK]
