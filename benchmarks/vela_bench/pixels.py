# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Bounded, dependency-free PNG decoding and coordinate-pattern pixel oracle."""
from collections import Counter
from functools import lru_cache
import hashlib
from pathlib import Path
import shutil
import struct
import zlib

from . import BenchError, native_pixels

CAPTURE_LIMIT = 12 * 1024 * 1024


def require_capture_space(directory, size=CAPTURE_LIMIT):
    # Keep one capture's worth of headroom for state, logs and recovery.
    # Check every write because crops vary in size and other writers can race.
    if shutil.disk_usage(directory).free < size + CAPTURE_LIMIT:
        raise BenchError('Insufficient space for capture evidence and recovery')


def save_capture(path, data, *, crop=False):
    if not crop and len(data) > CAPTURE_LIMIT:
        raise BenchError('Scaling image exceeds evidence limit')
    require_capture_space(path.parent, len(data))
    path.write_bytes(data)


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
    rgb = native_pixels.decode(decoded, width, height, channels)
    if rgb is not None:
        return width, height, rgb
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
    rows=b''.join(b'\0'+bytes(rgb[y*width*3:(y+1)*width*3]) for y in range(height))
    return _rgb_png(width, height, rows)


def desktop_png(width, height, rgb):
    """Use adaptive row filters only for newly captured P3 desktop evidence."""
    rows = native_pixels.filter_rows(rgb, width, height)
    if rows is None:
        return png_bytes(width, height, rgb)
    return _rgb_png(width, height, rows, level=5)


def _rgb_png(width, height, rows, *, level=3):
    def chunk(kind,data):
        return struct.pack('!I',len(data))+kind+data+struct.pack('!I',zlib.crc32(kind+data)&0xffffffff)
    return (b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('!IIBBBBB',width,height,8,2,0,0,0))
            +chunk(b'IDAT',zlib.compress(rows,level))+chunk(b'IEND',b''))


def pattern_size(metadata, output_size, scale):
    width, height = output_size
    keys = ('logical_width','logical_height','buffer_width','buffer_height','scale120','sequence')
    if any(type(metadata.get(k)) is not int or metadata[k] <= 0 for k in keys):
        raise BenchError('Invalid native pattern geometry')
    if (metadata.get('event') != 'pattern' or metadata.get('method') != 'coordinate-pattern-v1'
            or metadata.get('protocol') != 'wayland' or metadata.get('viewport') is not True
            or metadata['scale120'] != round(scale*120)):
        raise BenchError('Pattern did not receive the requested fractional scale')
    bw, bh = metadata['buffer_width'], metadata['buffer_height']
    if (bw != (metadata['logical_width']*metadata['scale120']+60)//120
            or bh != (metadata['logical_height']*metadata['scale120']+60)//120
            or bw > width+2 or bh > height+2):
        raise BenchError('Pattern buffer/viewport does not fit the physical output')
    return bw, bh


def _pattern_origin(rgb, width, height, bw, bh):
    native = native_pixels.pattern_origin(rgb, width, height, bw, bh)
    if native is not None:
        return native
    votes = Counter()
    # Voting only locates an unscaled coordinate field. The entire expected
    # buffer rectangle is checked below, never just its surviving good pixels.
    for y in range(0,height,4):
        for x in range(0,width,4):
            i=(y*width+x)*3
            r,g,b=rgb[i:i+3]
            px,py=r+256*(b>>4),g+256*(b&15)
            ox,oy=x-px,y-py
            if px < bw and py < bh and -2 <= ox <= width-bw+2 and -2 <= oy <= height-bh+2:
                votes[(ox,oy)]+=1
    if not votes:
        raise BenchError('No complete identified coordinate pattern')
    return votes.most_common(1)[0]


def _compare_pattern(rgb, width, height, bw, bh, ox, oy, corner):
    native = native_pixels.pattern_comparison(rgb, width, height, bw, bh, ox, oy, corner)
    if native is not None:
        return native
    bad, checked, offscreen = 0, 0, 0
    bounds=[bw,bh,-1,-1]
    for y in range(bh):
        for x in range(bw):
            if (x < corner or x >= bw-corner) and (y < corner or y >= bh-corner):
                continue
            if not (0<=ox+x<width and 0<=oy+y<height):
                offscreen+=1
                checked+=1
                continue
            i=((oy+y)*width+ox+x)*3
            expected=(x&255,y&255,((x>>8)&15)*16+((y>>8)&15))
            different=tuple(rgb[i:i+3]) != expected
            bad += different
            if not different:
                bounds=[min(bounds[0],x),min(bounds[1],y),max(bounds[2],x),max(bounds[3],y)]
            checked += 1
    return bad, checked, offscreen, bounds


def pattern_metrics(path, metadata, output_size, scale, *, row_cache=None):
    width, height, rgb = png_rgb(path, row_cache=row_cache)
    if [width,height] != list(output_size):
        raise BenchError('Pattern capture is not physical output size')
    bw, bh = pattern_size(metadata, output_size, scale)
    origin, count = _pattern_origin(rgb, width, height, bw, bh)
    if count < max(8,bw*bh//64):
        raise BenchError('Ambiguous or resampled coordinate pattern')
    corner = int(8*scale+1.999999)
    ox,oy=origin
    # Every smaller buffer is an exact prefix of a larger pattern. Check the
    # first column and row beyond the claimed extent for the same coordinates.
    # Repeated matches distinguish a stale frame from isolated background RGB.
    for edge in (((bw, y) for y in range(bh)), ((x, bh) for x in range(bw))):
        matches = 0
        for x, y in edge:
            if 0 <= ox+x < width and 0 <= oy+y < height:
                i = ((oy+y)*width+ox+x)*3
                if tuple(rgb[i:i+3]) == (x&255, y&255, ((x>>8)&15)*16+((y>>8)&15)):
                    matches += 1
                    if matches >= 8:
                        raise BenchError('Coordinate pattern continues beyond the reported buffer')
    bad, checked, offscreen, bounds = _compare_pattern(rgb, width, height, bw, bh, ox, oy, corner)
    if not checked:
        raise BenchError('Coordinate pattern has no pixels outside the excluded corners')
    return {'origin':list(origin),'buffer_size':[bw,bh],'checked_pixels':checked,
            'different_pixels':bad,'offscreen_pixels':offscreen,'excluded_corner_side_pixels':corner,
            'matching_coordinate_extent_pixels':[bounds[2]-bounds[0]+1,bounds[3]-bounds[1]+1],
            'geometry_verified':True,'pixel_equality':bad == 0 and offscreen == 0,
            'scope':'native-wayland-coordinate-pattern-only','capture_resampled_by_suite':False}
