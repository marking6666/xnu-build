#!/usr/bin/env python3
"""Look up which scanned image contains an address and, if so, read 8 bytes at it."""
import bisect
import sys

sys.path.insert(0, "/mnt/d/ai+/ios")
import dsc_dis as D  # noqa: E402

imgs = D.scan_images()
starts = [x[0] for x in imgs]


def find(canon):
    idx = bisect.bisect_right(starts, canon) - 1
    if idx < 0:
        return None
    lo, vmsize, name, path, segs = imgs[idx]
    if canon >= lo + vmsize:
        return None
    return imgs[idx]


def fileoff_of(img, canon):
    for seg_vm, seg_size, seg_off, _ in img[4]:
        if seg_vm <= canon < seg_vm + seg_size:
            return seg_off + (canon - seg_vm)
    return None


for arg in sys.argv[1:]:
    a = int(arg, 16)
    img = find(a)
    if not img:
        print("%#x  NOT IN SCANNED IMAGES" % a)
        continue
    fo = fileoff_of(img, a)
    print("%#x  %s + %#x  (%s file %#x)" % (a, img[2], a - img[0], img[3].split("/")[-1], fo or 0))
    if fo is not None:
        with open(img[3], "rb") as f:
            f.seek(fo)
            b = f.read(16)
        print("   bytes:", b.hex())
