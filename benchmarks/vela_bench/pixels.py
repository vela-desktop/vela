# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Bounded, dependency-free PNG decoding and image hashing."""
import hashlib
from pathlib import Path
import struct
import zlib

from . import BenchError


def image_bytes(path):
    with Path(path).open('rb') as stream:
        raw = stream.read(64 * 1024 * 1024 + 1)
    if len(raw) > 64 * 1024 * 1024:
        raise BenchError('PNG exceeds the evidence size limit')
    return raw


def image_hash(path):
    return hashlib.sha256(image_bytes(path)).hexdigest()


def png_rgb(path):
    raw = image_bytes(path)
    if raw[:8] != b'\x89PNG\r\n\x1a\n':
        raise BenchError('Invalid pattern PNG')
    offset, compressed, header, ended = 8, bytearray(), None, False
    while offset + 12 <= len(raw):
        size = struct.unpack_from('!I', raw, offset)[0]
        kind = raw[offset+4:offset+8]
        data = raw[offset+8:offset+8+size]
        if offset + size + 12 > len(raw) or zlib.crc32(kind + data) & 0xffffffff != struct.unpack_from('!I', raw, offset+8+size)[0]:
            raise BenchError('Truncated PNG or invalid CRC')
        if kind == b'IHDR':
            if header is not None or offset != 8 or size != 13:
                raise BenchError('Invalid PNG header')
            header = struct.unpack('!IIBBBBB', data)
        elif kind == b'IDAT':
            compressed.extend(data)
        elif kind == b'IEND':
            ended = True
            if size or offset + 12 != len(raw):
                raise BenchError('Trailing PNG data')
            break
        elif kind[0] & 32 == 0:
            raise BenchError('Unsupported critical PNG chunk')
        offset += size + 12
    if not ended or not header:
        raise BenchError('Incomplete PNG')
    width, height, depth, color, compression, filtering, interlace = header
    if (not 0 < width <= 8192 or not 0 < height <= 8192 or width*height > 16777216
            or depth != 8 or color not in (2, 6) or compression or filtering or interlace):
        raise BenchError('Pattern capture needs bounded non-interlaced 8-bit RGB/RGBA PNG')
    channels = 3 if color == 2 else 4
    stride = width * channels
    decoder = zlib.decompressobj()
    decoded = decoder.decompress(compressed, (stride+1)*height+1)
    if len(decoded) != (stride+1)*height or not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
        raise BenchError('PNG decompression length changed')
    previous, rgb = bytearray(stride), bytearray(width*height*3)
    for y in range(height):
        begin = y * (stride+1)
        mode = decoded[begin]
        if mode > 4:
            raise BenchError('Unknown PNG filter')
        row = bytearray(decoded[begin+1:begin+1+stride])
        if mode:
            for x in range(stride):
                left = row[x-channels] if x >= channels else 0
                up = previous[x]
                corner = previous[x-channels] if x >= channels else 0
                if mode == 1:
                    value = left
                elif mode == 2:
                    value = up
                elif mode == 3:
                    value = (left+up)//2
                else:
                    p = left+up-corner
                    distances = (abs(p-left), abs(p-up), abs(p-corner))
                    value = (left,up,corner)[distances.index(min(distances))]
                row[x] = (row[x]+value) & 255
        destination = y*width*3
        if channels == 3:
            rgb[destination:destination+width*3] = row
        else:
            for component in range(3):
                rgb[destination+component:destination+width*3:3]=row[component::4]
        previous = row
    return width, height, rgb
