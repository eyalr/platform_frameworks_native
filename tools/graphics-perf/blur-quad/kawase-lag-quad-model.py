#!/usr/bin/env python3
"""Differential for the padded final upsample's quad exchange."""
import itertools

import numpy as np

OFFSETS = np.array([
    (0, 0), (1, 0), (0.623489802, 0.781831482), (-0.222520934, 0.974927912),
    (-0.900968868, 0.433883739), (0.900968868, -0.433883739),
    (-0.222520934, -0.974927912), (-0.623489802, -0.781831482),
], dtype=np.float32)
RNG = np.random.default_rng(941)


def bounds(size):
    inset = np.float32(0.5001)
    high = np.float32(size) - inset
    if high < inset:
        return np.float32(size * 0.5), np.float32(size * 0.5)
    return inset, high


def average(taps, dtype):
    result = taps[0].astype(dtype)
    for tap in taps[1:]:
        result += tap.astype(dtype)
    return result * dtype(0.125)


def verify(width, height, source_w, source_h, dest_w, radius, axis, content, start=0):
    # Include helper lanes next to odd clipped extents.
    quad_start = -start
    x = np.arange(quad_start, width + (width - quad_start) % 2, dtype=np.float32) + np.float32(0.5)
    y = np.arange(quad_start, height + (height - quad_start) % 2, dtype=np.float32) + np.float32(0.5)
    x, y = np.meshgrid(x, y)
    lo_x, hi_x = bounds(source_w)
    lo_y, hi_y = bounds(source_h)
    scale = np.float32(1 / np.float32(dest_w / source_w))
    pixel = x if axis == 0 else y
    rows, cols = np.indices(x.shape, dtype=np.int32)
    first = (cols if axis == 0 else rows) % 2 == 0
    quad_min = pixel - np.where(first, np.float32(0), np.float32(1))
    edge = hi_x if axis == 0 else hi_y
    guarded = (quad_min - radius) * scale >= edge + np.float32(1)
    peer = (rows, cols ^ 1) if axis == 0 else (rows ^ 1, cols)
    assert np.array_equal(guarded, guarded[peer])

    shape = (source_h + 1, source_w + 1, 3)
    image = RNG.random(shape, dtype=np.float32)
    if content == "half-steps":
        rounded = image.astype(np.float16)
        upper = np.nextafter(rounded, np.float16(1)).astype(np.float32)
        image = (rounded.astype(np.float32) + upper) * np.float32(0.5)
    if content == "checker":
        row, col = np.indices(shape[:2])
        image = np.repeat(((row ^ col) & 1).astype(np.float32)[..., None], 3, axis=2)

    def child(tap):
        offset = OFFSETS[tap]
        sx = np.clip((x + offset[..., 0] * radius) * scale, lo_x, hi_x)
        sy = np.clip((y + offset[..., 1] * radius) * scale, lo_y, hi_y)
        assert np.all((sx if axis == 0 else sy)[guarded] == edge)
        sx -= np.float32(0.5)
        sy -= np.float32(0.5)
        lx, ly = sx.astype(np.int32), sy.astype(np.int32)
        a = (sx - lx).astype(np.float32)[..., None]
        b = (sy - ly).astype(np.float32)[..., None]
        top = image[ly, lx] * (1 - a) + image[ly, lx + 1] * a
        bottom = image[ly + 1, lx] * (1 - a) + image[ly + 1, lx + 1] * a
        return top * (1 - b) + bottom * b

    direct = [child(tap) for tap in range(8)]
    local = [child(np.where(first, 0, 4) + tap) for tap in range(4)]
    swapped = [tap[peer] for tap in local]
    shared = (
        [np.where(first[..., None], a, b) for a, b in zip(local, swapped)] +
        [np.where(first[..., None], b, a) for a, b in zip(local, swapped)]
    )
    selected = [np.where(guarded[..., None], a, b) for a, b in zip(shared, direct)]
    visible = np.s_[start - quad_start:height - quad_start,
                   start - quad_start:width - quad_start]
    for dtype in (np.float32, np.float16):
        baseline = average(direct, dtype)[visible]
        result = average(selected, dtype)[visible]
        assert np.array_equal(baseline, result), (width, height, dtype, radius, axis, content)
        if dtype is np.float16:
            assert np.array_equal(np.rint(baseline.astype(np.float32) * 255),
                                  np.rint(result.astype(np.float32) * 255))
    broken = np.count_nonzero(
        average(shared, np.float32)[visible] != average(direct, np.float32)[visible])
    eligible = np.count_nonzero(guarded[visible])
    return (width - start) * (height - start) * 3, broken, eligible


def filter_step_60():
    radius = np.float32(60) * np.float32(0.57735) * np.float32(0.25)
    return np.float32(np.sqrt((radius**2 - 10.5) / 21))


def main():
    cases, channels, broken, eligible = 0, 0, 0, 0
    geometries = ((15, 19, 1, 1, 1), (27, 29, 2, 3, 5), (31, 49, 7, 9, 15),
                  (117, 69, 18, 13, 37), (39, 57, 16, 7, 32), (7, 5, 4, 6, 7))
    for geometry, radius, axis, pattern, start in itertools.product(
        geometries, (0.1, 0.999, 1.75255, 9.375, 34.75), (0, 1),
        ("noise", "checker", "half-steps"), (0, 1)
    ):
        pairs, bad, shared = verify(*geometry, np.float32(radius), axis, pattern, start)
        cases += 1
        channels += pairs
        broken += bad
        eligible += shared
    assert broken and eligible
    print(f"PASS {cases} cases, {channels:,} equal channel pairs in each of float32, "
          f"round-per-operation float16, and RGB8, {eligible:,} guarded sharing fragments")
    print(f"Negative control without saturation guard: {broken:,} differing float32 channels")
    total_requests = 6_543_394
    for name, source_w, source_h, logical_w, axis in (
        ("1344x2992 portrait", 168, 374, 336, 0),
        ("2992x1344 landscape", 374, 168, 748, 1),
    ):
        pairs, _, covered = verify(748, 748, source_w, source_h, logical_w,
                                   filter_step_60(), axis, "noise")
        saved = 4 * covered
        print(f"{name}, radius 60: {pairs:,} equal channels, {covered:,} shared fragments, "
              f"{saved:,} fewer modeled samples of {total_requests:,} "
              f"({100 * saved / total_requests:.3f}%)")


if __name__ == "__main__":
    main()
