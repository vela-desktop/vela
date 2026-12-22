# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Bounded, dependency-free PNG decoding for capture audits."""
from functools import lru_cache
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


def _unfilter(mode, channels, residual, above, left):
    # One pixel of context precedes each row segment. The prediction is the
    # same at segment boundaries as when traversing the entire row at once.
    if mode in (2, 4) and (mode == 2 or left == above[:channels]) and residual.count(0) == len(residual):
        # Up copies the preceding row. Paeth does too as long as left equals
        # the upper-left pixel, an invariant preserved by each zero residual.
        return above[channels:]
    row = bytearray(left + residual)
    if mode == 1:
        for x in range(channels, len(row)):
            row[x] = (row[x] + row[x - channels]) & 255
    elif mode == 2:
        for x in range(channels, len(row)):
            row[x] = (row[x] + above[x]) & 255
    elif mode == 3:
        for x in range(channels, len(row)):
            row[x] = (row[x] + ((row[x - channels] + above[x]) >> 1)) & 255
    else:
        for x in range(channels, len(row)):
            a, b, c = row[x - channels], above[x], above[x - channels]
            if a == c:
                predictor = b
            elif b == c or a == b:
                predictor = a
            else:
                pa, pb, pc = abs(b-c), abs(a-c), abs(a+b-2*c)
                predictor = a if pa <= pb and pa <= pc else b if pb <= pc else c
            row[x] = (row[x] + predictor) & 255
    return bytes(row[channels:])


class PNGRowCache:
    """Reuse unchanged parts of successive captures inside one offline audit.

    Compare exact filtered bytes and all predictor inputs, including alpha.
    At 256 pixels per entry the three byte strings (residual, upper row and
    output) retain at most about 48 MiB, plus keys and cache bookkeeping.
    """
    def __init__(self):
        self.decode = lru_cache(maxsize=16384)(_unfilter)

    def row(self, mode, channels, residual, above):
        result = bytearray()
        step = channels * 256
        left = bytes(channels)
        for start in range(0, len(residual), step):
            part = self.decode(mode, channels, residual[start:start+step],
                               above[start:start+step+channels] if mode != 1 else b'',
                               left if mode != 2 else bytes(channels))
            result.extend(part)
            left = part[-channels:]
        return bytes(result)


def png_rgb(path, *, raw=None, row_cache=None):
    if raw is None:
        raw = image_bytes(path)
    elif len(raw) > 64 * 1024 * 1024:
        raise BenchError('PNG exceeds the evidence size limit')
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
    try:
        decoded = decoder.decompress(compressed, (stride+1)*height+1)
    except zlib.error as exc:
        raise BenchError(f'Invalid PNG zlib stream in {path}: {exc}') from exc
    if len(decoded) != (stride+1)*height or not decoder.eof or decoder.unused_data or decoder.unconsumed_tail:
        raise BenchError('PNG decompression length changed')
    previous, rgb = bytes(stride), bytearray(width*height*3)
    zero = bytes(channels)
    row_bytes = width * 3
    for y in range(height):
        begin = y * (stride+1)
        mode = decoded[begin]
        if mode > 4:
            raise BenchError('Unknown PNG filter')
        row = decoded[begin+1:begin+1+stride]
        if mode:
            row = (row_cache.row(mode, channels, row, zero + previous) if row_cache is not None
                   else _unfilter(mode, channels, row, zero + previous, zero))
        destination = y * row_bytes
        if channels == 3:
            rgb[destination:destination + row_bytes] = row
        else:
            rgb[destination:destination + row_bytes:3] = row[0::4]
            rgb[destination + 1:destination + row_bytes:3] = row[1::4]
            rgb[destination + 2:destination + row_bytes:3] = row[2::4]
        previous = row
    return width, height, rgb


def png_bytes(width,height,rgb):
    if (type(width) is not int or type(height) is not int or not 0<width<=8192 or not 0<height<=8192
            or width*height>16777216 or len(rgb)!=width*height*3):
        raise BenchError('Invalid unscaled RGB crop dimensions')
    def chunk(kind,data):
        return struct.pack('!I',len(data))+kind+data+struct.pack('!I',zlib.crc32(kind+data)&0xffffffff)
    rows=b''.join(b'\0'+bytes(rgb[y*width*3:(y+1)*width*3]) for y in range(height))
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('!IIBBBBB',width,height,8,2,0,0,0))
            +chunk(b'IDAT',zlib.compress(rows,3))+chunk(b'IEND',b''))
