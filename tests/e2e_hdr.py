"""End-to-end tests of HDR output: the add-on inside real ReShade, on Direct3D 11 and 12.

    python tests/e2e_hdr.py --reshade <ReShade64.dll> --librashader <librashader.dll>
                            --shaders <slang-shaders checkout> [--apis d3d11,d3d12]
                            [--only <text in the case's name>] [--mark-hdr] [--jobs N]
                            [--dxc <folder>] [--build out/build] [--work out/e2e-hdr]

Like e2e.py, but the test host's output is HDR10 or scRGB, and the results are compared as
brightness in nits (Rec.2020 colours), from the unchanged frames TestCapture saves.

The host can only turn HDR on if the main display has it on in Windows. With --mark-hdr it
otherwise only pretends to (see testhost/main.cpp): enough for ReShade and the add-on.
Exits with 0 when every case passes.
"""
import argparse
import os
import subprocess
import sys
import traceback
from concurrent.futures import ThreadPoolExecutor

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import e2e  # noqa: E402
import make_synthetic as ms  # noqa: E402

SIZE = 1024  # frames are SIZE x SIZE unless a case says otherwise
CELLS = 16   # "Fixed" game resolution, so each game pixel is 64 x 64: room for the CRT mask
FORMAT = {"hdr10": ["--format", "rgb10a2", "--hdr10", "1"], "scrgb": ["--format", "rgba16f"], "sdr": []}
# Rec.709 to Rec.2020 (ITU-R BT.2087), linear light, for column vectors.
TO_2020 = np.array([[0.6274, 0.3293, 0.0433], [0.0691, 0.9195, 0.0114], [0.0164, 0.0880, 0.8956]])
PEAK, WHITE = 1000.0, 203.0  # the add-on's defaults
FIXED = {"NativeMode": 1, "NativeWidth": CELLS, "NativeHeight": CELLS}


def pq_decode(signal):
    p = np.asarray(signal, float) ** (1 / 78.84375)
    return 10000 * (np.maximum(p - 0.8359375, 0) / (18.8515625 - 18.6875 * p)) ** (1 / 0.1593017578125)


def shown_nits(value, encoding):
    """The brightness the host shows for a picture's 8-bit `value` (testhost/backend.h, encode)."""
    value = np.asarray(value)
    if encoding == "scrgb":
        return value / 255 * 1000.0
    return pq_decode((value * 1023 + 127) // 255 / 1023)


def value_for(nits, encoding):
    """The 8-bit picture value whose shown brightness is nearest to `nits`."""
    return int(np.abs(shown_nits(np.arange(256), encoding) - nits).argmin())


class Run:
    """One folder with the host, ReShade, the add-on and a preset; go() plays a scenario."""

    def __init__(self, args, api, name, preset, settings):
        self.args, self.api = args, api
        self.dir = os.path.join(args.work, api, name.replace(" ", "_").replace(",", ""))
        common = os.path.join(self.dir, "common")
        os.makedirs(common)
        with open(os.path.join(common, "A.slangp"), "w") as f:
            f.write(preset)
        self.work = os.path.join(self.dir, "run")
        self.env = e2e.install(args, api, self.work, common)
        with open(os.path.join(self.work, "ReShade.ini"), "a") as f:
            f.write("\n[RetroArchShaders]\n" + "".join(f"{k}={v}\n" for k, v in settings.items()))
        self.images = 0

    def image(self, picture):
        """Saves `picture` (an 8-bit value for a flat grey, or an array) and returns its path."""
        if np.ndim(picture) == 0:
            picture = np.full((SIZE, SIZE, 3), picture)
        self.images += 1
        path = os.path.join(self.dir, f"in{self.images}.png")
        Image.fromarray(np.asarray(picture, np.uint8)).save(path)
        return path

    def shot(self, name):
        return os.path.join(self.dir, name + ".png")

    def go(self, shots, *host_args, size=(SIZE, SIZE)):
        """Runs the host until after the last of `shots`, a dict of frame number to name."""
        script = ";".join(f"{frame}:shot={self.shot(name)}" for frame, name in shots.items())
        cmd = [os.path.join(self.work, "test_host.exe"), "--api", self.api, "--frames", str(max(shots) + 5), "--size",
               f"{size[0]}x{size[1]}", *host_args]
        if self.args.mark_hdr:
            cmd += ["--mark-hdr", "1"]
        r = subprocess.run(cmd, env=dict(os.environ, RRA_TEST_SCRIPT=script, **self.env), cwd=self.work,
                           capture_output=True, text=True, timeout=150)
        if r.returncode != 0:
            raise RuntimeError(f"test host exit {r.returncode}: {r.stderr.strip()[-300:]}")

    def nits(self, name, encoding="hdr10"):
        """The frame `name` in nits; scRGB frames are converted to Rec.2020 like HDR10 ones."""
        frame = e2e.read_raw(self.shot(name) + ".raw")
        return frame @ TO_2020.T if encoding == "scrgb" else frame

    def log(self):
        with open(os.path.join(self.work, "ReShade.log"), encoding="utf-8", errors="ignore") as f:
            return f.read()


def drawn(got):
    """Whether a CRT shader ran on the grey frames `got` (from patches()): it leaves dark gaps."""
    return all(out.min() < 0.5 * nits for nits, out in got.items())


def patches(run, encoding, nits, first=100, gap=8):
    """Shows one flat grey after the other; returns a dict of the brightness really shown
    to the frame that came out, in nits."""
    values = [value_for(n, encoding) for n in nits]
    args, shots = list(FORMAT[encoding]), {}
    for i, v in enumerate(values):
        start = 0 if i == 0 else first + (i - 1) * gap + 1
        args += ["--image", f"{start}:{run.image(v)}"]
        shots[first + i * gap] = f"p{i}"
    run.go(shots, *args)
    return {float(shown_nits(v, encoding)): run.nits(f"p{i}", encoding) for i, v in enumerate(values)}


def worst(pairs):
    """(passed, detail) for a list of (got, expected, allowed relative error)."""
    text = ", ".join(f"{np.round(got, 1)} for {np.round(want, 1)}" for got, want, _ in pairs)
    return all(np.all(np.abs(np.asarray(got) - want) <= tol * np.asarray(want)) for got, want, tol in pairs), text


def preset(args, path, **values):
    """A preset that references `path` in the shader checkout and sets `values`."""
    lines = ['#reference "{}"'.format(os.path.join(args.shaders, *path.split("/")).replace("\\", "/"))]
    return "\n".join(lines + [f"{k} = {v}" for k, v in values.items()]) + "\n"


def v1_curve(y, ratio=PEAK / WHITE):
    """Megatron v1's highlight expansion of luma (InverseTonemap in its inverse_tonemap.h)."""
    top = ratio + 1e-4
    elbow = top / (top - 1)
    offset = 1 - 0.5 * elbow / (elbow - 0.5)
    return y / (1 + 1e-4 - y) if y <= 0.5 else offset + y * elbow / (elbow - y)


def crt_white(shader, nits, gamma=2.22, peak=PEAK, white=WHITE):
    """What the brightest lines of `shader` (v2, v1, v1 accurate, adamant) show for a grey of
    `nits`. Its default white, 6500 K, is not quite neutral (WhiteBalance in Megatron's
    colour_grade.h), and its highlight curve makes that difference larger near the peak."""
    k, x, luma = 1 - white / peak, nits / white, np.array([0.2126, 0.7152, 0.0722])
    if shader.startswith("v1"):
        y = np.linspace(0, 1, 100001)  # the value the shader's curve expands to x
        dim = float(np.interp(x, [v1_curve(v, peak / white) for v in y], y))
    else:
        dim = x / (1 + k * x)
    tint = np.array([1.0, 1216.6168 / (6500 - 2173.1012) + 0.703812, -8257.7997 / (6500 + 2575.2828) + 1.899375])
    light = (dim ** (1 / gamma) * tint / (tint @ luma)) ** gamma
    if shader == "v2":
        light = TO_2020 @ light
        return white * light / (1 - k * light.max())
    light = np.minimum(light, 1)
    if shader.startswith("v1"):
        light = light * v1_curve(light @ luma, peak / white) / (light @ luma)
    else:
        light = light / (1 - k * light.max())
    # Shaders that split white over the subpixels in Rec.709 give each only its own share.
    return white * (TO_2020 @ light if shader == "v1" else np.diag(TO_2020) * light)


def cases(args):
    """Yields (name, function of (api, name) returning (passed, detail))."""
    neutral = {"hcrt_phosphor_set": 0, "hcrt_colour_system": 0}
    v2 = preset(args, "hdr/shaders/crt-sony-megatron-v2.slangp", **neutral)
    stock = "shaders = 1\nshader0 = \"{}\"\nfilter_linear0 = false\nscale_type0 = viewport\n".format(
        os.path.join(args.shaders, "stock.slang").replace("\\", "/"))
    v1 = "hdr/shaders/crt-sony-megatron-hdr.slangp"
    shaders = {"v2": ("Megatron v2", v2),
               "v1": ("Megatron v1 not colour accurate", preset(args, v1, hcrt_colour_accurate=0, **neutral)),
               "v1 accurate": ("Megatron v1", preset(args, v1, **neutral)),
               "adamant": ("Adamant", preset(args, "hdr/crt-adamant-default.slangp", **neutral))}

    for enc in ("hdr10", "scrgb"):
        for shader, (title, text) in shaders.items():
            def brightness(api, name, enc=enc, shader=shader, text=text):
                run = Run(args, api, name, text, FIXED)
                got = patches(run, enc, [50, 203, 990])
                ok, detail = worst([(out.reshape(-1, 3).max(0), crt_white(shader, nits), 0.03)
                                    for nits, out in got.items()])
                # An untouched frame could have the right brightness too.
                return ok and drawn(got), detail + ("" if drawn(got) else ", but the shader did not run")
            yield f"{title}, {enc}, brightness", brightness

        def borders(api, name, enc=enc):
            # A 4:3 picture with detailed side art, found automatically (to within a pixel).
            art = ms.hd_art(1080, 1920, 3) // 2
            game = ms.stretch(ms.procedural_native(320, 240) // 2, 1440, 1080)
            run = Run(args, api, name, v2, {})
            frame = ms.place(1920, 1080, game, 240, 0, art)
            run.go({600: "after"}, *FORMAT[enc], "--image", f"0:{run.image(frame)}", size=(1920, 1080))
            a, b = shown_nits(frame.astype(int), enc), e2e.read_raw(run.shot("after") + ".raw")
            sides, middle = np.r_[0:238, 1682:1920], np.r_[240:1680]
            same, changed = np.allclose(a[:, sides], b[:, sides], rtol=1e-3), \
                not np.allclose(a[:, middle], b[:, middle], rtol=0.1)
            return same and changed, f"sides {'unchanged' if same else 'CHANGED'}, picture " + \
                ("drawn" if changed else "NOT drawn")
        yield f"Megatron v2, {enc}, only the game picture changes", borders

        # The "config" v2 reads its paper white from a slider, the plain v2 from the frame options.
        for title, shader, text in (("Megatron v1", "v1", shaders["v1"][1]), ("Megatron v2", "v2", v2),
                                    ("Megatron v2 config", "v2", preset(
                                        args, "hdr/shaders/crt-sony-megatron-v2-config.slangp", **neutral))):
            def own_settings(api, name, enc=enc, shader=shader, text=text):
                run = Run(args, api, name, text, {**FIXED, "HdrPeak": 600, "HdrPaperWhite": 100})
                got = patches(run, enc, [50, 200, 590])
                ok, detail = worst([(out.reshape(-1, 3).max(0), crt_white(shader, nits, peak=600, white=100), 0.03)
                                    for nits, out in got.items()])
                return ok and drawn(got), detail
            yield f"{title}, {enc}, peak 600 and paper white 100", own_settings

        # Shaders made for SDR. "Stock" shows its input unchanged, so brightness must come
        # back; 10-bit PQ has steps of up to 1.2%.
        for title, settings, nits, want in (
                ("Linear", {}, [5, 50, 203, 600, 990], lambda n: n),
                ("Curve", {"HdrSdrCurve": 1}, [5, 50, 203, 600, 990], lambda n: n),
                ("Linear, output white 406", {"HdrOutputWhite": 406}, [50, 203, 990], lambda n: min(2 * n, PEAK)),
                ("Linear, gamma 2.2", {"HdrSdrGamma": 2.2}, [50, 600], lambda n: n),
                # Told that the shader writes HDR10, the add-on takes its result as PQ.
                ("told it is HDR10", {"HdrShaderOutput": 2}, [50, 600], lambda n: pq_decode((n / PEAK) ** (1 / 2.4)))):
            def sdr_shader(api, name, enc=enc, settings=settings, nits=nits, want=want):
                run = Run(args, api, name, stock, {**FIXED, **settings})
                got = patches(run, enc, nits)
                ok, detail = worst([(out.reshape(-1, 3).mean(0), want(n), 0.015) for n, out in got.items()])
                running = "not supported" not in run.log()
                return ok and running, detail + ("" if running else ", but the shader did not run")
            yield f"SDR shader, {enc}, {title}", sdr_shader

        for title, text, settings in (
                ("crt-1tap", preset(args, "crt/crt-1tap.slangp"), {}),
                ("Megatron v1 with its HDR off", preset(args, v1, hcrt_hdr=0, **neutral), {}),
                ("Megatron v2 told it is SDR", v2, {"HdrShaderOutput": 1})):
            def as_sdr(api, name, enc=enc, text=text, settings=settings):
                run = Run(args, api, name, text, {**FIXED, **settings})
                got = patches(run, enc, [50, 990])
                top = [float(out.max()) for out in got.values()]
                # Linear keeps the brightest line at most as bright as the game, give or take
                # the shader's own white and gamma (v2 writes Rec.709's curve, darker in shadows).
                ok = drawn(got) and all(0.4 * n < t < 1.3 * n for n, t in zip(got, top))
                detail = f"brightest {np.round(top)} for {np.round(list(got))}"
                return ok, detail + ("" if drawn(got) else ", but the shader did not run")
            yield f"{title}, {enc}, runs as an SDR shader", as_sdr

        # An SDR picture in an HDR output, as ReShade AutoHDR games have when the add-on runs.
        # The host's pictures hold values up to 12.5 in scRGB, so SDR white is about 20 there.
        def stored(value, enc=enc):
            return min(value / 255 * 12.5, 1) if enc == "scrgb" else (value * 1023 + 127) // 255 / 1023
        values = [10, 20, 60] if enc == "scrgb" else [64, 128, 255]
        for title, setting, light in (("SDR", 1, lambda s: s ** 2.4), ("linear SDR", 2, lambda s: s)):
            def sdr_picture(api, name, enc=enc, setting=setting, light=light, values=values, stored=stored):
                run = Run(args, api, name, stock, {**FIXED, "HdrPicture": setting})
                got = patches(run, enc, [float(shown_nits(v, enc)) for v in values])
                return worst([(out.reshape(-1, 3).mean(0), WHITE * light(stored(v)), 0.015)
                              for v, out in zip(values, got.values())])
            yield f"{title} picture, {enc}, SDR shader", sdr_picture

        def sdr_picture_megatron(api, name, enc=enc, value=values[-1]):
            run = Run(args, api, name, v2, {**FIXED, "HdrPicture": 1})
            got = patches(run, enc, [float(shown_nits(value, enc))])
            return worst([(out.reshape(-1, 3).max(0), crt_white("v2", PEAK), 0.03) for out in got.values()])
        yield f"SDR picture, {enc}, Megatron v2: white reaches the peak", sdr_picture_megatron

    def switching(api, name, text=v2):
        # The output changes while the game runs; each state must look like a fresh start in it.
        native = np.random.default_rng(5).integers(20, 200, (CELLS, CELLS, 3)).astype(np.uint8)
        big, small = ms.stretch(native, SIZE, SIZE), ms.stretch(native, SIZE // 2, SIZE // 2)
        run = Run(args, api, name, text, FIXED)
        run.go({100: "sdr1", 111: "hdr10", 122: "scrgb", 133: "small", 144: "sdr2"}, "--image", f"0:{run.image(big)}",
               "--output", "101:hdr10", "--output", "112:scrgb", "--resize", f"123:{SIZE // 2}x{SIZE // 2}",
               "--image", f"123:{run.image(small)}", "--output", "134:sdr")
        problems = []
        for state, picture, enc in (("sdr1", big, "sdr"), ("hdr10", big, "hdr10"), ("scrgb", big, "scrgb"),
                                    ("small", small, "scrgb"), ("sdr2", small, "sdr")):
            fresh = Run(args, api, f"{name} {state}", text, FIXED)
            fresh.go({100: "fresh"}, *FORMAT[enc], "--image", f"0:{fresh.image(picture)}",
                     size=(picture.shape[1], picture.shape[0]))
            read = (lambda r, n: e2e.load(r.shot(n))) if enc == "sdr" else (lambda r, n: r.nits(n))
            a, b = read(run, state), read(fresh, "fresh")
            if a.shape != b.shape or not np.array_equal(a, b):
                problems.append(state)
            if np.array_equal(e2e.load(run.shot(state)), picture):
                problems.append(state + " (shader not running)")
        return not problems, "differs from a fresh start: " + ", ".join(problems) if problems else "5 states"
    yield "Megatron v2, SDR, HDR10, scRGB, resize, SDR while running", switching

    # Megatron v1 also uses its brightness sliders in SDR, so the user's own values must be back.
    own = preset(args, v1, hcrt_max_nits=600, hcrt_paper_white_nits=150, **neutral)
    yield ("Megatron v1 with own slider values, SDR, HDR10, scRGB, resize, SDR while running",
           lambda api, name: switching(api, name, own))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--reshade", required=True)
    ap.add_argument("--librashader", required=True)
    ap.add_argument("--shaders", required=True, help="slang-shaders checkout")
    ap.add_argument("--apis", default="d3d11,d3d12")
    ap.add_argument("--only", default="", help="run only the cases with this text in their name")
    ap.add_argument("--mark-hdr", action="store_true", help="test without an HDR display")
    ap.add_argument("--jobs", type=int, default=2, help="cases to run side by side")
    ap.add_argument("--dxc", default=e2e.newest_dxc(), help="folder with dxcompiler.dll and dxil.dll (Direct3D 12)")
    ap.add_argument("--build", default=os.path.join(e2e.REPO, "out", "build"))
    ap.add_argument("--work", default=os.path.join(e2e.REPO, "out", "e2e-hdr"))
    args = ap.parse_args()
    args.work, args.shaders, args.vulkan_validation = os.path.abspath(args.work), os.path.abspath(args.shaders), None
    for api in args.apis.split(","):
        e2e.rmtree(os.path.join(args.work, api))

    def one(job):
        api, name, case = job
        try:
            return api, name, *case(api, name)
        except Exception as e:  # a crash of one case must not hide the others
            return api, name, False, f"{type(e).__name__}: {e} ({traceback.extract_tb(e.__traceback__)[-1].name})"

    jobs = [(api, name, case) for api in args.apis.split(",") for name, case in cases(args) if args.only in name]
    failed = 0
    with ThreadPoolExecutor(args.jobs) as pool:
        for api, name, ok, detail in pool.map(one, jobs):
            print(f"{'PASS' if ok else 'FAIL'}  {api}  {name} ({detail})", flush=True)
            failed += not ok
    print(f"\n{len(jobs) - failed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
