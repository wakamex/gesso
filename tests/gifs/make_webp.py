#!/usr/bin/env -S uv run --no-project --with pillow python3
"""Writes the WebP files tests/gif.c and tests/image.c read, and what each frame of anim.webp should look like.

anim.webp is 8 by 8, lossless, three frames with their own durations: red all over; a blue square
top left; a half-transparent green square bottom right. Pillow, through libwebp's own animation
decoder, composes the frames, and anim_webp.rgba holds them, 4 bytes a pixel, frame after frame.
still.webp is one lossless frame of 5 by 3."""
import os
from PIL import Image

here = os.path.dirname(os.path.abspath(__file__))
def frame(box, color):
    im = Image.new("RGBA", (8, 8), (255, 0, 0, 255))
    if box: im.paste(color, box)
    return im
frames = [frame(None, None), frame((0, 0, 4, 4), (0, 0, 255, 255)), frame((4, 4, 8, 8), (0, 200, 0, 128))]
path = os.path.join(here, "anim.webp")
frames[0].save(path, save_all=True, append_images=frames[1:], duration=[50, 30, 40], loop=0, lossless=True)
webp = Image.open(path)
with open(os.path.join(here, "anim_webp.rgba"), "wb") as f:
    for i in range(webp.n_frames):
        webp.seek(i)
        f.write(webp.convert("RGBA").tobytes())
Image.new("RGB", (5, 3), (10, 20, 30)).save(os.path.join(here, "still.webp"), lossless=True)
print(webp.n_frames, "frames in anim.webp")
