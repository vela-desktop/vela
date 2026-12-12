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


def _candidates(color):
    """Pixels within the markers' tolerance of `color`, as a byte pattern."""
    return re.compile(b'(?=' + b''.join(
        b'[' + re.escape(bytes(range(max(0, channel - 20), min(255, channel + 20) + 1))) + b']'
        for channel in color) + b')')


# The scenes' resize grips (vela-bench-scene), with their candidate patterns.
_GRIPS = tuple((identity, color, _candidates(color)) for identity, color in
               ((0x715000, (200, 80, 120)), (0x715002, (200, 120, 80))))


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
        if x+320>width or y+32>height:
            continue
        if (not close(pixel(x+15,y),(208,32,208)) or not close(pixel(x+16,y),(32,208,32))
                or not close(pixel(x+31,y),(32,208,32)) or y and close(pixel(x,y-1),(208,32,208))
                or not close(pixel(x,y+31),(208,32,208))):
            continue
        for stride in (17, 8):
            if x+64+32*stride>width:
                continue
            tail=x+48+32*stride
            if (not close(pixel(x+32+32*stride,y),(32,64,224))
                    or not close(pixel(tail,y),(224,128,32))
                    or not close(pixel(tail,y+31),(224,128,32))):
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
                break
    if len(found)>16:
        raise BenchError('Ambiguous desktop pixel markers')
    tiles=[]
    for y in range(18):
        for x in range(32):
            r,g,b=pixel((2*x+1)*width//64,(2*y+1)*height//36)
            tiles.append((r<<16)|(g<<8)|b)
    rectangles={}
    # Same rules as sceneRectangles() in vela-bench-desktop: one 16x16 square
    # of the identity colour whose top-left corner has no such pixel above or
    # to its left, within the markers' tolerance, and that lies below the
    # marker and not left of it, where a window's bottom-right corner can be.
    # A square elsewhere is not counted: it can neither make the rectangle
    # nor make it ambiguous.
    for identity,color,pattern in _GRIPS:
        headers=[m for m in found if m['frame']==identity]
        if len(headers)!=1:
            continue
        candidates=[]
        for match in pattern.finditer(rgb):
            if match.start()%3:
                continue
            p=match.start()//3
            x,y=p%width,p//width
            if (close(pixel(x-1,y),color) or close(pixel(x,y-1),color) or x+16>width or y+16>height
                    or x<headers[0]['x'] or y<headers[0]['y']+32
                    or any(not close(pixel(x+dx,y+dy),color) for dx,dy in ((15,0),(0,15),(15,15),(8,8)))):
                continue
            candidates.append((x+8,y+8))
        if len(candidates)==1:
            header=headers[0]
            x,y=header['x']-16,header['y']-16
            cx,cy=candidates[0]
            rectangles[str(identity)]=[x,y,cx-x+16,cy-y+16]
    return {'width':width,'height':height,'tiles':tiles,'markers':found,'rectangles':rectangles}
