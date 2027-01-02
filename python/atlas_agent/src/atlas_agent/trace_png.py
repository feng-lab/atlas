"""Validate native Atlas captures without an image processing dependency."""

import struct
from zlib import crc32


def check_capture_png(png, width, height):
    # Check the PNG envelope and chunk integrity without decoding the raster.
    if (
        width <= 0
        or height <= 0
        or len(png) < 33
        or not png.startswith(b"\x89PNG\r\n\x1a\n\0\0\0\rIHDR")
        or struct.unpack_from(">II", png, 16) != (width, height)
    ):
        raise ValueError("Unexpected Atlas projection header or dimensions")
    data = memoryview(png)
    pos, has_pixels = 8, False
    while pos + 12 <= len(data):
        length, kind = struct.unpack_from(">I4s", data, pos)
        end = pos + 8 + length
        if end + 4 > len(data) or crc32(data[pos + 4 : end]) != int.from_bytes(
            data[end : end + 4], "big"
        ):
            raise ValueError("Corrupt Atlas projection PNG")
        pos = end + 4
        if kind == b"IEND":
            if not length and has_pixels and pos == len(data):
                return
            break
        if kind == b"IDAT" and length:
            has_pixels = True
    raise ValueError("Incomplete Atlas projection PNG")
