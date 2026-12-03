# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recompute the declared native marker/grid detector from original PNGs."""
import re
from . import BenchError
from .pixels import png_rgb

# These are binary RGB samples, including control-byte values in the green
# channel. List each accepted byte explicitly rather than using text ranges.
_MAGENTA_CANDIDATE = re.compile(b'(?=' + b''.join(
    b'[' + re.escape(bytes(range(channel - 20, channel + 21))) + b']'
    for channel in (208, 32, 208)) + b')')


def evidence(path):
    width,height,rgb=png_rgb(path)
    def pixel(x,y):
        if not 0<=x<width or not 0<=y<height:
            return (-999,)*3
        at=(y*width+x)*3
        return tuple(rgb[at:at+3])
    def close(value,color):return all(abs(a-b)<=20 for a,b in zip(value,color))
    found=[]
    for match in _MAGENTA_CANDIDATE.finditer(rgb):
        if match.start()%3:
            continue
        p=match.start()//3
        x,y=p%width,p//width
        stride = 17
        if x + 64 + 32 * stride > width or y + 32 > height:
            continue
        if not (close(pixel(x + 32 + 32 * stride, y), (32, 64, 224))
                and close(pixel(x + 48 + 32 * stride, y), (224, 128, 32))):
            continue
        tail=x+48+32*stride
        if (not close(pixel(x+15,y),(208,32,208)) or not close(pixel(x+16,y),(32,208,32))
                or not close(pixel(x+31,y),(32,208,32)) or y and close(pixel(x,y-1),(208,32,208))
                or not close(pixel(x,y+31),(208,32,208)) or not close(pixel(tail,y+31),(224,128,32))):
            continue
        frame=0
        for bit in range(32):
            color=pixel(x+32+bit*stride+stride//2,y+16)
            if all(v>200 for v in color):
                frame|=1<<bit
            elif not close(color,(32,40,48)):
                break
        else:
            found.append({'x':x,'y':y,'frame':frame,'marker':'vela-frame-id-v2'})
    if len(found)>16:
        raise BenchError('Ambiguous desktop pixel markers')
    return {'width':width,'height':height,'markers':found}
