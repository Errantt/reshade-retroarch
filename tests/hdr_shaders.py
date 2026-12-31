"""Checks the HDR conversion shaders (src/capture_hdr.slang, src/output_hdr.slang), alone
and around Megatron and Adamant, on patches of known brightness. Needs no GPU.

    python tests/hdr_shaders.py --cli <librashader-cli> --shaders <slang-shaders checkout>

librashader-cli is built from librashader's source with its Vulkan renderer; a software
Vulkan driver is enough. As of librashader 0.12.1 that renderer ignores --color-space and
--brightness-nits: its frame options (librashader-cli/src/render/vk/mod.rs) need
color_space, brightness_nits and expand_gamut copied from the command's options, or the
Megatron v2 checks fail.

The tool reads and writes 8-bit PNG only, so results are compared in steps of 1/255 of the
PQ signal. A test-only first pass turns the picture into the HDR frame under test. Exits
with 0 when every check passes. Needs numpy and Pillow.
"""
import argparse
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "src")
PEAK, WHITE = 1000.0, 203.0
SIZE = 512       # the frame
NATIVE = 32      # the game's own picture in it
# Rec.709 to Rec.2020 (ITU-R BT.2087), linear light, for column vectors.
TO_2020 = np.array([[0.6274, 0.3293, 0.0433], [0.0691, 0.9195, 0.0114], [0.0164, 0.0880, 0.8956]])


def pq_encode(nits):
    p = np.power(np.clip(np.asarray(nits, float) / 10000, 0, 1), 0.1593017578125)
    return np.power((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375)


# The frame under test. "raw" passes 0..1 on; the others read the PNG as PQ of Rec.709 nits.
SOURCE = """#version 450
#pragma format R16G16B16A16_SFLOAT
layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; } global;
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;
void main() { gl_Position = global.MVP * Position; vTexCoord = TexCoord; }
#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;
vec3 nits(vec3 v)
{
    vec3 p = pow(v, vec3(1.0 / 78.84375));
    return 10000.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), vec3(1.0 / 0.1593017578125));
}
void main()
{
    vec3 c = texture(Source, vTexCoord).rgb;
    %s
    FragColor = vec4(c, 1.0);
}
"""
SOURCES = {
    "raw": "",
    "scrgb": "c = nits(c) / 80.0;",
    # Odd pixels: red marks -0.5, green marks not-a-number, blue marks 125.0 (10000 nits).
    "odd": "float zero = c.r * 0.0;"
           " if (c.r > 0.9 && c.g < 0.1) c = vec3(-0.5);"
           " else if (c.g > 0.9 && c.r < 0.1) c = vec3(sqrt(zero - 1.0));"
           " else if (c.b > 0.9 && c.r < 0.1) c = vec3(125.0);"
           " else c = nits(c) / 80.0;",
}


class Runner:
    def __init__(self, args, folder):
        self.cli, self.shaders, self.dir = args.cli, os.path.abspath(args.shaders), folder
        self.jobs = 0
        for name, code in SOURCES.items():
            with open(os.path.join(folder, f"source_{name}.slang"), "w") as f:
                f.write(SOURCE % code)

    def render(self, job, picture, passes, params, size=SIZE, hdr=True, white=WHITE):
        """Renders `picture` (SIZE x SIZE x 3, 0..1) through `passes`, a list of
        (shader path, output size in pixels or 0 for the final size)."""
        base = os.path.join(self.dir, job)
        lines = [f"shaders = {len(passes)}"]
        for i, p in enumerate(passes):
            lines += [f'shader{i} = "{p[0]}"', f"filter_linear{i} = false", f"wrap_mode{i} = clamp_to_border"]
            lines += p[2] if len(p) > 2 else []
            if i < len(passes) - 1:
                lines += [f"scale_type{i} = absolute", f"scale{i} = {p[1]}", f"float_framebuffer{i} = true"]
        lines += [f"{k} = {v}" for k, v in params.items()]
        with open(base + ".slangp", "w") as f:
            f.write("\n".join(lines) + "\n")
        Image.fromarray(np.round(np.clip(picture, 0, 1) * 255).astype(np.uint8)).save(base + "_in.png")
        cmd = [self.cli, "render", "-p", base + ".slangp", "-i", base + "_in.png", "-o", base + "_out.png", "-r",
               "vulkan", "-d", f"{size}x{size}", "--color-space", "hdr10" if hdr else "sdr", "--brightness-nits",
               str(white)]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if r.returncode != 0:
            raise RuntimeError((r.stderr or r.stdout).strip()[-400:])
        return np.asarray(Image.open(base + "_out.png").convert("RGB")).astype(float)


def capture_pass():
    return (os.path.join(SRC, "capture_hdr.slang"), NATIVE)


def output_pass():
    return (os.path.join(SRC, "output_hdr.slang"), SIZE)


def capture_params(source, fit, gamma, white=WHITE):
    return {"rra_rect_x": 0, "rra_rect_y": 0, "rra_rect_w": SIZE, "rra_rect_h": SIZE, "rra_native_w": NATIVE,
            "rra_native_h": NATIVE, "rra_input": source, "rra_fit": fit, "rra_peak": PEAK, "rra_white": white,
            "rra_gamma": gamma}


def output_params(fit, from_pq=0, to_scrgb=0, white=WHITE, scale=PEAK, gamma=2.4):
    return {"rra_from_pq": from_pq, "rra_to_scrgb": to_scrgb, "rra_unfit": fit, "rra_unfit_peak": PEAK,
            "rra_unfit_white": white, "rra_scale": scale, "rra_out_gamma": gamma}


def flat(colour):
    return np.zeros((SIZE, SIZE, 3)) + np.asarray(colour, float)


def steps(got, want):
    """Largest difference between two pictures or colours, in 8-bit steps."""
    return float(np.abs(got - np.asarray(want, float)).max())


GREYS = [5, 50, 203, 600, 1000]
COLOURS = {"red": (1, 0, 0), "green": (0, 1, 0), "blue": (0, 0, 1)}


def checks(run):
    """Yields (name, function); the function returns (passed, detail)."""
    # Capture then output, on its own: the frame must come back.
    for fit, fit_name in ((1, "Linear"), (2, "Curve")):
        patches = [(f"{n} nits", (n, n, n)) for n in GREYS]
        patches += [(f"{c} 400 nits", tuple(400 * v for v in rgb)) for c, rgb in COLOURS.items()]
        for label, nits in patches:
            for enc in ("hdr10", "scrgb"):
                def there_and_back(fit=fit, nits=nits, enc=enc):
                    job = f"rt_{fit}_{enc}_{'_'.join(str(int(v)) for v in nits)}"
                    want = pq_encode(TO_2020 @ np.array(nits, float)) * 255
                    # HDR10 frames are PQ in Rec.2020; the scRGB source pass takes PQ of Rec.709 nits.
                    frame = flat(want / 255) if enc == "hdr10" else flat(pq_encode(nits))
                    source = ("source_raw.slang", SIZE) if enc == "hdr10" else ("source_scrgb.slang", SIZE)
                    got = run.render(job, frame, [source, capture_pass(), output_pass()],
                                     {**capture_params(0 if enc == "hdr10" else 1, fit, 2.4), **output_params(fit)})
                    return steps(got, want) <= 2, f"off by {steps(got, want):.0f} steps"
                yield f"{fit_name}, {enc}, {label}: returned unchanged", there_and_back

    # scRGB output holds 1.0 = 80 nits; a PNG shows it up to 1.0.
    for name, passes, params, want in (
            ("SDR shader to scRGB, 40 nits", [("source_raw.slang", SIZE), output_pass()],
             output_params(1, to_scrgb=1), 0.5),
            ("HDR10 shader to scRGB, 40 nits", [("source_raw.slang", SIZE), output_pass()],
             output_params(1, from_pq=1, to_scrgb=1), 0.5)):
        def to_scrgb(name=name, passes=passes, params=params, want=want):
            signal = pq_encode(40) if params["rra_from_pq"] else (40 / PEAK) ** (1 / 2.4)
            got = run.render("scrgb_" + str(params["rra_from_pq"]), flat(signal), passes, params)
            return steps(got, want * 255) <= 3, f"{got[0, 0]}"
        yield name, to_scrgb

    # SDR pictures: the way in leaves them alone, or only adds the gamma.
    def sdr_picture():
        got = run.render("sdr", flat(0.5), [("source_raw.slang", SIZE), capture_pass(), output_pass()],
                         {**capture_params(2, 0, 2.4), **output_params(1, scale=WHITE)})
        want = pq_encode(WHITE * 0.5 ** 2.4) * 255
        return steps(got, want) <= 2, f"{got[0, 0, 0]:.0f}, expected {want:.0f}"
    yield "SDR picture at 50% signal: 38 nits", sdr_picture

    def sdr_linear():
        got = run.render("sdr_linear", flat(0.5), [("source_raw.slang", SIZE), capture_pass(), output_pass()],
                         {**capture_params(3, 0, 2.4), **output_params(1, scale=WHITE)})
        want = pq_encode(WHITE * 0.5) * 255
        return steps(got, want) <= 2, f"{got[0, 0, 0]:.0f}, expected {want:.0f}"
    yield "Linear SDR picture at 50% light: 101 nits", sdr_linear

    def raised_white():
        out = []
        for n, want in ((50, 100), (1000, 1000)):
            got = run.render(f"raised_{n}", flat(pq_encode(n)), [("source_raw.slang", SIZE), capture_pass(), output_pass()],
                             {**capture_params(0, 1, 2.4), **output_params(1, white=406, scale=2 * PEAK)})
            out.append(steps(got, pq_encode(want) * 255))
        return max(out) <= 2, f"off by {out} steps"
    yield "Output white doubled: 50 nits becomes 100, 1000 stays", raised_white

    # The capture reads the centre of each cell, and nothing else.
    def cells():
        frame = np.zeros((SIZE, SIZE, 3)) + 1.0
        rng = np.random.default_rng(1)
        native = np.repeat(rng.integers(20, 180, (NATIVE, NATIVE, 1)) / 255.0, 3, 2)
        cell = SIZE // NATIVE
        frame[cell // 2::cell, cell // 2::cell] = native
        got = run.render("cells", frame, [("source_raw.slang", SIZE), capture_pass(), output_pass()],
                         {**capture_params(0, 1, 2.4), **output_params(1)})
        want = np.repeat(np.repeat(native * 255, cell, 0), cell, 1)
        return steps(got, want) <= 2, f"off by {steps(got, want):.0f} steps"
    yield "Capture reads the centre of each game pixel", cells

    # Values HDR mods really produce: negative, not a number, far above the peak.
    def odd_pixels():
        grey = float(pq_encode(203))
        cell = SIZE // NATIVE
        frame = flat(grey)
        marks = {(4, 4): (1, 0, 0), (4, 12): (0, 1, 0), (12, 4): (0, 0, 1)}
        for (y, x), colour in marks.items():
            frame[y * cell:(y + 1) * cell, x * cell:(x + 1) * cell] = colour
        got = run.render("odd", frame, [("source_odd.slang", SIZE), capture_pass(), output_pass()],
                         {**capture_params(1, 1, 2.4), **output_params(1)})
        want = np.zeros((SIZE, SIZE, 3)) + grey * 255
        for (y, x), nits in zip(marks, (0, 0, PEAK)):
            want[y * cell:(y + 1) * cell, x * cell:(x + 1) * cell] = pq_encode(nits) * 255
        return steps(got, want) <= 2, f"off by {steps(got, want):.0f} steps"
    yield "Negative, NaN and too bright pixels are limited and stay where they are", odd_pixels

    # The real HDR shaders: the brightest line of the picture has the game's brightness.
    hdr = os.path.join(run.shaders, "hdr", "shaders")
    alias = lambda i, n: [f"alias{i} = {n}"]
    neutral = {"hcrt_phosphor_set": 0, "hcrt_colour_system": 0, "hcrt_gamma_in": 2.22, "hcrt_max_nits": PEAK,
               "hcrt_paper_white_nits": WHITE}
    v2 = [(f"{hdr}/crt-sony-megatron-source-pass-v2.slang", NATIVE, alias(2, "SourceSDR")),
          (f"{hdr}/crt-sony-megatron-v2.slang", 0)]
    v1 = [(f"{hdr}/crt-sony-megatron-source-pass.slang", NATIVE, alias(2, "SourceSDR")),
          (f"{hdr}/crt-sony-megatron-hdr-pass.slang", NATIVE, alias(3, "SourceHDR")),
          (f"{hdr}/crt-sony-megatron.slang", 0)]
    adamant = [(f"{hdr}/adamant/crt-adamant-source-pass.slang", NATIVE, alias(2, "SourceSDR")),
               (f"{hdr}/adamant/crt-adamant-hdr-pass.slang", NATIVE, alias(3, "SourceHDR")),
               (f"{hdr}/adamant/crt-adamant.slang", 0)]
    # Shaders that split white over the subpixels give each its share of Rec.709 white.
    split = np.diag(TO_2020)
    for name, passes, fit, extra, share in (
            ("Megatron v2", v2, 3, {}, np.ones(3)),
            ("Megatron v1, not colour accurate", v1, 4, {"hcrt_colour_accurate": 0}, np.ones(3)),
            ("Megatron v1", v1, 4, {}, split),
            ("Adamant", adamant, 2, {}, split)):
        for nits in (50, 203, 1000):
            def megatron(name=name, passes=passes, fit=fit, extra=extra, share=share, nits=nits):
                got = run.render(f"{name}_{nits}".replace(" ", "_").replace(",", ""), flat(pq_encode(nits)),
                                 [("source_raw.slang", SIZE), capture_pass()] + passes,
                                 {**capture_params(0, fit, 2.22), **neutral, **extra}, size=2048)
                got, want = got.reshape(-1, 3).max(0), pq_encode(nits * share) * 255
                return steps(got, want) <= 2, f"{got}, expected {np.round(want)}"
            yield f"{name}, {nits} nits", megatron

    # Colours through Megatron v2 keep their brightness too (its mask works in Rec.2020).
    for colour, rgb in COLOURS.items():
        def saturated(colour=colour, rgb=rgb):
            nits = TO_2020 @ (400.0 * np.array(rgb))
            got = run.render(f"v2_{colour}", flat(pq_encode(nits)), [("source_raw.slang", SIZE), capture_pass()] + v2,
                             {**capture_params(0, 3, 2.22), **neutral}, size=2048)
            got, want = got.reshape(-1, 3).max(0), pq_encode(nits) * 255
            return steps(got, want) <= 3, f"{got}, expected {np.round(want)}"
        yield f"Megatron v2, {colour} 400 nits", saturated


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cli", required=True, help="librashader-cli program")
    ap.add_argument("--shaders", required=True, help="slang-shaders checkout")
    args = ap.parse_args()
    args.cli = os.path.abspath(args.cli)
    failed = total = 0
    with tempfile.TemporaryDirectory() as folder, ThreadPoolExecutor(min(3, os.cpu_count() or 1)) as pool:
        run = Runner(args, folder)

        def one(item):
            name, check = item
            try:
                return name, *check()
            except (RuntimeError, OSError, subprocess.TimeoutExpired) as e:
                return name, False, str(e)
        for name, ok, detail in pool.map(one, checks(run)):
            print(f"{'pass' if ok else 'FAIL'}  {name}: {detail}", flush=True)
            total += 1
            failed += not ok
    print(f"{total - failed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
