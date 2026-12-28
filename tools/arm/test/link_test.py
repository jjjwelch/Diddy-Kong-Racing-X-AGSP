#!/usr/bin/env python3
"""link_test.py VERSION OUT [--ref] -- the console program with an off-screen Mesa context instead of SDL's video half (testsdl.c, testgame.c), from the
objects build.py made, for qemu-arm. --ref: with the Xbox port's display-list interpreter and its harness's software rasteriser instead of the console's
drawing (reference pictures; refglue.c). The EGL headers come from KHR (an SDL source's src/video/khronos)."""
import os, re, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, os.path.dirname(HERE))
import build as B
X = B.xbconfig; R = B.ROOT
v, out = sys.argv[1:3]; ref = "--ref" in sys.argv; D = os.environ.get("DKR_OUT", B.OUT); W = os.path.join(D, "test_" + v); os.makedirs(W, exist_ok=True)
SDL = os.environ.get("DKR_SDL", os.path.expanduser("~/arm/sdl"))
base = B.ZIG + B.CFLAGS + ["-D" + d for d in B.defines(v)]
plat = ["-I" + os.path.join(R, p) for p in ("Platform/arm", "Platform/arm/gl", "Platform/xbox")] + ["-I" + SDL]
game = ["-iquote", "include/PR", "-iquote", "src", "-I" + os.path.join(B.OUT, "gen_" + v)] + ["-I" + os.path.join(R, p) for p in X.INCLUDE_PATHS]
def cc(path, inc):
    o = os.path.join(W, os.path.basename(path) + ".o"); subprocess.check_call(base[:len(B.ZIG)] + inc[:0] + base[len(B.ZIG):] + inc + ["-c", path, "-o", o], cwd=R); return o
src = open(os.path.join(HERE, "testsdl.c")).read()
sdl = sum([["--redefine-sym", "SDL_%s=TS_%s" % (n, n)] for n in sorted(set(re.findall(r"\bTS_(\w+)\(", src)))], [])
objs = [cc(os.path.join(HERE, "testsdl.c"), ["-I", os.environ.get("KHR", "/tmp/sdl2/src/video/khronos")] + plat), cc(os.path.join(HERE, "testgame.c"), plat)]
if ref:
    subprocess.check_call(["arm-linux-gnueabihf-objcopy", "--redefine-sym", "gfx_draw_tris=R_gfx_draw_tris", "--redefine-sym", "gfx_frame_begin=R_gfx_frame_begin", cc("Platform/xbox/dkr_dl.c", game), os.path.join(W, "dl.o")])
    objs += [os.path.join(W, "dl.o"), cc("tools/xbox/hosttest/gfx_soft.c", plat), cc(os.path.join(HERE, "refglue.c"), plat)]
for s in X.GAME_SOURCES + X.LIBULTRA_SOURCES + B.HOST + B.ARM + os.environ.get("DKR_MORE", "").split():
    b = s.replace("/", "__") + ".o"; o = os.path.join(D, "obj_" + v, b); red = []
    if ref and s.endswith("gfx_arm.c"): continue
    if s.startswith("Platform/arm/"): red = list(sdl)
    if s.endswith("thread3_main.c"): red = ["--redefine-sym", "menu_loop=T_menu_loop"]
    if red: n = os.path.join(W, b); subprocess.check_call(["arm-linux-gnueabihf-objcopy"] + red + [o, n]); o = n
    objs.append(o)
r = subprocess.run(B.ZIG + ["-o", out] + objs + [os.path.join(SDL, "libSDL2.a"), "-Wl,--image-base=0x20000000", "-L" + os.path.join(D, "stub"), "-Wl,--no-as-needed", "-l:libmali.so.1", "-lm", "-lpthread", "-ldl", "-lrt"], capture_output=True, text=True)
if r.returncode: print(r.stderr[-4000:]); sys.exit(1)
print("linked", out)
