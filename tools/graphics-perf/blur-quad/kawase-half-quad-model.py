#!/usr/bin/env python3
"""Exercise quad sample exchange with a bilinear, clamp-to-edge CPU model."""
import itertools

import numpy as np

rng = np.random.default_rng(1032)
offsets = ((0.5, 0.5), (0.5, -0.5), (-0.5, -0.5), (-0.5, 0.5))


def sample(image, x, y, scale, logical_width, logical_height):
    def clamped_pixel(xy, limit):
        inset = np.float32(0.5001)
        lo, hi = inset, np.float32(limit) - inset
        if lo > hi:
            lo = hi = np.float32(limit * 0.5)
        return np.clip(xy * scale, lo, hi) - np.float32(0.5)

    sx = clamped_pixel(x, logical_width)
    sy = clamped_pixel(y, logical_height)
    x0 = np.floor(sx).astype(np.int32)
    y0 = np.floor(sy).astype(np.int32)
    x1 = np.minimum(x0 + 1, image.shape[1] - 1)
    y1 = np.minimum(y0 + 1, image.shape[0] - 1)
    dx = (sx - x0).astype(np.float32)[..., None]
    dy = (sy - y0).astype(np.float32)[..., None]
    top = image[y0, x0] * (1 - dx) + image[y0, x1] * dx
    bottom = image[y1, x0] * (1 - dx) + image[y1, x1] * dx
    return top * (1 - dy) + bottom * dy


def accumulate(center, corners, dtype):
    total = center.astype(dtype) * dtype(4)
    for corner in corners:
        total += corner.astype(dtype)
    return total * dtype(0.125)


counts = dict.fromkeys(("float32", "float16", "rgba8", "broken"), 0)
cases = 0
for width, height, dx, dy in itertools.product((1, 2, 3, 5, 16, 37, 84, 170),
                                                (1, 3, 13, 33), (0, 1), (0, 1)):
    for content in ("noise", "checker", "gradient", "half-steps"):
        logical_width, logical_height = width * 2 + dx, height * 2 + dy
        shape = (logical_height + 2, logical_width + 2, 3)
        if content == "noise":
            image = rng.random(shape, dtype=np.float32)
        elif content == "checker":
            y_tex, x_tex = np.indices(shape[:2], dtype=np.int32)
            values = ((x_tex ^ y_tex) & 1).astype(np.float32)
            image = np.repeat(values[..., None], 3, axis=2)
        elif content == "gradient":
            image = np.linspace(0, 1, np.prod(shape), dtype=np.float32).reshape(shape)
        else:
            values = rng.random(shape, dtype=np.float32).astype(np.float16).astype(np.float32)
            image = (values + np.nextafter(values.astype(np.float16), np.float16(1))
                     .astype(np.float32)) * np.float32(0.5)
        # Scissor origin may be odd. Include the preceding lane and following helper.
        left_edge = dx
        right_edge = width + left_edge
        quad_start = -dy
        quad_end = right_edge + (right_edge - quad_start) % 2
        x = np.arange(quad_start, quad_end, dtype=np.float32) + np.float32(0.5)
        y = np.arange(dy, dy + height, dtype=np.float32)[:, None] + np.float32(0.5)
        x, y = np.broadcast_arrays(x, y)
        scale = np.float32(logical_width / width)

        def child(offset_x, offset_y):
            return sample(image, x + offset_x, y + offset_y, scale, logical_width, logical_height)

        center = child(0, 0)
        baseline = [child(*offset) for offset in offsets]
        left = np.arange(x.shape[1]) % 2 == 0
        inner = np.where(left, np.float32(0.5), np.float32(-0.5))
        outer_high, outer_low = child(-inner, 0.5), child(-inner, -0.5)
        own = child(inner, -inner)
        peer = own[:, np.arange(x.shape[1]) ^ 1, :]
        mask = left[None, :, None]
        exchanged = [np.where(mask, peer, outer_high), np.where(mask, own, outer_low),
                     np.where(mask, outer_low, peer), np.where(mask, outer_high, own)]
        visible = np.s_[:, left_edge - quad_start:right_edge - quad_start, :]
        for dtype in (np.float32, np.float16):
            expected = accumulate(center, baseline, dtype)[visible]
            actual = accumulate(center, exchanged, dtype)[visible]
            if not np.array_equal(expected, actual):
                raise AssertionError(f"{dtype} values diverged for {width}x{height} {content}")
            counts[dtype.__name__] += expected.size
            if dtype is np.float16:
                expected_byte = np.rint(expected.astype(np.float32) * 255).astype(np.uint8)
                actual_byte = np.rint(actual.astype(np.float32) * 255).astype(np.uint8)
                if not np.array_equal(expected_byte, actual_byte):
                    raise AssertionError("RGBA8 quantization diverged")
                counts["rgba8"] += expected_byte.size
        broken = [np.where(mask, own, outer_high), exchanged[1],
                  np.where(mask, outer_low, own), exchanged[3]]
        counts["broken"] += np.count_nonzero(
            accumulate(center, baseline, np.float32)[visible]
            != accumulate(center, broken, np.float32)[visible])
        cases += 1

assert counts["broken"] > 0
print(f"PASS {cases} geometry/pattern cases, zero differences in {counts['float32']:,} float32, "
      f"{counts['float16']:,} round-per-operation float16, and {counts['rgba8']:,} "
      "quantized RGB channel pairs")
print(f"Negative control, replacing exchange with local value: {counts['broken']:,} differences")
half = sum((63580, 16082, 4092))
total = 4 * 252824 + 5 * half + 8 * sum((16082, 63580, 559504))
print(f"1344x2992 frame, radius 60, +2 guard and 50% gate: "
      f"{half:,} fewer of {total:,} modeled shader texture requests ({100 * half / total:.3f}%)")
