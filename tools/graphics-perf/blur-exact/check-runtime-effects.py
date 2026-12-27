#!/usr/bin/env python3
"""Exercise the verbatim Android SkSL effects with Skia raster or EGL/Ganesh."""
import argparse
import importlib.util
from pathlib import Path
import re

import numpy as np
import skia


COLOR = skia.ColorType.kRGBA_8888_ColorType
ALPHA = skia.AlphaType.kPremul_AlphaType
SPACE = skia.ColorSpace.MakeSRGB()
CONTEXT = None


def effect(source, declaration):
    code = re.search(rf'{re.escape(declaration)}\s*R"\((.*?)\)"', source, re.S)[1]
    return skia.RuntimeEffect.MakeForShader(code)


def shader(runtime_effect, children, uniforms=None):
    builder = skia.RuntimeShaderBuilder(runtime_effect)
    for name, child in children.items():
        builder.setChild(name, child)
    for name, uniform in (uniforms or {}).items():
        builder.setUniform(name, uniform)
    return builder.makeShader()


def draw(contents, width, height):
    info = skia.ImageInfo.Make(width, height, COLOR, ALPHA, SPACE)
    if CONTEXT:
        target = skia.Surface.MakeRenderTarget(CONTEXT, skia.Budgeted.kNo, info)
    else:
        target = skia.Surface.MakeRaster(info)
    paint = skia.Paint()
    paint.setBlendMode(skia.BlendMode.kSrc)
    paint.setShader(contents)
    target.getCanvas().drawRect(skia.Rect.MakeWH(width, height), paint)
    return target.makeImageSnapshot()


def raw_image(data):
    return skia.Image.fromarray(np.ascontiguousarray(data), COLOR, ALPHA, SPACE)


def nearest(image):
    return image.makeRawShader(skia.SamplingOptions(skia.FilterMode.kNearest))


def pixels(image):
    return image.toarray(colorType=COLOR, alphaType=ALPHA, colorSpace=SPACE)


def quarter(size):
    return (size + 3) // 4


def comparison_mask(compare, reduce, current, previous, width, height):
    first = shader(compare, {"current": nearest(current), "previous": nearest(previous)},
                   {"lastTexel": skia.V2(width - 0.5, height - 0.5)})
    width, height = quarter(width), quarter(height)
    mask = draw(first, width, height)
    while width > 1 or height > 1:
        stage = shader(reduce, {"equalityMask": nearest(mask)},
                       {"lastTexel": skia.V2(width - 0.5, height - 0.5)})
        width, height = quarter(width), quarter(height)
        mask = draw(stage, width, height)
    return mask


def upsample(upsample_effect, image):
    linear = skia.SamplingOptions(skia.FilterMode.kLinear)
    source = image.makeShader(linear, skia.Matrix.Scale(2.0, 2.0))
    return shader(upsample_effect, {"child": source}, {
        "in_blurOffset": 1.73, "in_crossFade": 1.0, "in_weightedCrossFade": 0.125,
    })


def check_selector_branches(compare, reduce, select):
    width, height = 19, 23
    input_data = np.full((height, width, 4), [7, 77, 121, 255], dtype=np.uint8)
    previous = raw_image(input_data)
    changed = input_data.copy()
    changed[-1, -1, 2] ^= 1
    output_shape = (height * 2, width * 2, 4)
    poison = np.full(output_shape, [255, 36, 0, 255], dtype=np.uint8)
    ordinary = np.full(output_shape, [1, 54, 255, 255], dtype=np.uint8)
    for current, equal, expected in [(previous, 255, poison), (raw_image(changed), 0, ordinary)]:
        mask = comparison_mask(compare, reduce, current, previous, width, height)
        assert pixels(mask)[0, 0, 0] == equal
        selected = shader(select, {"filtered": nearest(raw_image(ordinary)),
                                   "priorLag": nearest(raw_image(poison)),
                                   "equalityMask": nearest(mask)})
        np.testing.assert_array_equal(pixels(draw(selected, width * 2, height * 2)), expected)


def check(source):
    compare = effect(source, "const char kCompareFinalInput[] =")
    reduce = effect(source, "const char kReduceEquality[] =")
    select = effect(source, "const char kReuseFinalLag[] =")
    upsample_effect = effect(source, "const SkString kEffectSource_KawaseBlurDualFilterV2_UpSampleBlurEffect(")
    rng = np.random.default_rng(297453691)
    count = 0
    for width, height in [(1, 1), (7, 1), (20, 17), (73, 127), (128, 2)]:
        backing = rng.integers(0, 256, (height + 3, width + 5, 4), dtype=np.uint8)
        backing[:, :, 3] = 255
        prior_input = raw_image(backing)
        lag_size = (width * 2 + 2, height * 2 + 4)
        # The normal filter clamps at the logical image edges. Crop the control views to the
        # compared area and use linearly filtered clamp sampling in the unchanged upsample.
        previous_logical = raw_image(backing[:height, :width])
        prior_lag = draw(upsample(upsample_effect, previous_logical), *lag_size)
        changed = [(0, 0, 0), (height - 1, width - 1, 1), (height // 2, width // 2, 2)]
        for mutation in [None, *changed, (height, width, 0)]:
            current = backing.copy()
            if mutation:
                current[mutation] ^= 1
            equal = mutation is None or mutation[0] >= height or mutation[1] >= width
            mask = comparison_mask(compare, reduce, raw_image(current), prior_input, width, height)
            expected_flag = 255 if equal else 0
            assert pixels(mask)[0, 0].tolist() == [expected_flag] * 3 + [255], (width, height, mutation)

            current_logical = raw_image(current[:height, :width])
            filtered = upsample(upsample_effect, current_logical)
            selected = shader(select, {"filtered": filtered, "priorLag": nearest(prior_lag),
                                       "equalityMask": nearest(mask)})
            expected = pixels(draw(filtered, *lag_size))
            actual = pixels(draw(selected, *lag_size))
            np.testing.assert_array_equal(actual, expected, err_msg=str((width, height, mutation)))
            count += 1
    check_selector_branches(compare, reduce, select)
    backend = "EGL/Ganesh" if CONTEXT else "raster"
    print(f"PASS Skia {skia.__version__} {backend}: {count} verbatim SkSL mask and final lag cases"
          " plus two selector poison controls")


def make_egl_context(harness):
    spec = importlib.util.spec_from_file_location("host_egl", harness)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    module.context()
    interface = skia.GrGLInterface.MakeEGL()
    context = skia.GrDirectContext.MakeGL(interface)
    if not context:
        raise RuntimeError("Skia could not create a GL direct context from EGL")
    return context


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("implementation", type=Path, help="Path to KawaseBlurDualFilterV2.cpp")
    parser.add_argument("--egl-harness", type=Path, help="Path to kawase-v2-gles-host.py")
    args = parser.parse_args()
    if args.egl_harness:
        CONTEXT = make_egl_context(args.egl_harness)
    check(args.implementation.read_text())
