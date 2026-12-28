#!/usr/bin/env python3
"""Build the console port (ARM Linux: glibc 2.29, hard-float, Cortex-A7) with zig cc.

    python3 tools/arm/build.py --rom ROM.z64 [--rom OTHER.z64] [--jobs N] [--check] [--sdl DIR]
    python3 tools/arm/build.py --version v77|v80         (again, once a ROM's files are made)

Output: build/arm/dkr_v77.arm (USA 1.0) and build/arm/dkr_v80.arm (USA 1.1); each ROM's own data next to them, in data_v77/ and data_v80/. Nothing of that is
ever committed (build/ is ignored).

The game is compiled per ROM version, with the numbers of that ROM's assets (include/asset_enums.h), which the decompilation's asset tool makes from the ROM.
Needs `pip install ziglang`, a static SDL2 built for ARM (--sdl: libSDL2.a, SDL2/, EGL headers), and g++ with pcre2 for the asset tool."""
import argparse, hashlib, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "xbox"))
import xbconfig  # noqa: E402

OUT = os.path.join(ROOT, "build", "arm")
ZIG = [sys.executable, "-m", "ziglang", "cc", "-target", "arm-linux-gnueabihf.2.29", "-mcpu=cortex_a7"]
ROMS = {"0cb115d8716dbbc2922fda38e533b9fe63bb9670": "v77", "6d96743d46f8c0cd0edb0ec5600b003c89b93755": "v80"}
SLICES = {"v77": (0xECB60, 0xECC30, 0xAC9630), "v80": (0xED0E0, 0xED1B0, 0xB8CFD0)}      # the asset table, the assets
NAMES = {"v77": "USA 1.0", "v80": "USA 1.1"}

HOST = ["Platform/xbox/dkr_audio.c", "Platform/xbox/dkr_boot.c", "Platform/xbox/dkr_host.c", "Platform/xbox/dkr_menu.c", "Platform/xbox/dkr_overlay.c",
        "Platform/xbox/dkr_scene.c", "Platform/xbox/dkr_settings.c", "dreamcast/frame_interp.c"]
ARM = ["Platform/arm/" + f for f in ("gfx_arm.c", "gpu_draw_arm.c", "arm_sys.c", "arm_window.c", "arm_pads.c", "arm_audio.c", "arm_save.c", "gl_shim.c", "drm_shim.c", "audio_arm.c")]
PLATFORM = ("gpu_draw_arm.c", "arm_sys.c", "arm_window.c", "arm_pads.c", "arm_audio.c", "arm_save.c", "gl_shim.c", "drm_shim.c", "audio_arm.c", "dkr_audio.c",
            "dkr_menu.c", "dkr_overlay.c", "dkr_settings.c")                             # (the C library's headers, not the game's own)
CFLAGS = ["-std=gnu23", "-O2", "-g1", "-ffp-contract=off", "-fno-strict-aliasing", "-fwrapv", "-funsigned-char", "-fno-common", "-mfloat-abi=hard", "-mfpu=neon-vfpv4",
          "-ffunction-sections", "-fdata-sections", "-fno-math-errno", "-w",
          "-Wno-error=int-conversion", "-Wno-error=incompatible-pointer-types", "-Wno-error=implicit-function-declaration", "-Wno-error=implicit-int",
          "-Wno-error=incompatible-function-pointer-types", "-Wno-error=return-mismatch"]


def defines(version):
    drop = ("VERSION_", "PC_MAIN_POOL")
    d = [x for x in xbconfig.defines() if not x.startswith(drop)]
    return d + ["TARGET_ARM=1", "VERSION_us_" + version, "PC_MAIN_POOL_BYTES=8388608", "_GNU_SOURCE", 'DKR_NAME="%s"' % NAMES[version]]


def asset_tool():
    exe = os.path.join(ROOT, "build", "tools", "dkr_assets_tool")
    if os.path.isfile(exe):
        return exe
    src, obj = os.path.join(ROOT, "tools", "dkr_assets_tool_src"), os.path.join(ROOT, "build", "tools", "obj")
    os.makedirs(obj, exist_ok=True)
    files = [os.path.join(d, f) for d, _, fs in os.walk(src) for f in fs if f.endswith((".c", ".cpp"))]
    print("building the asset tool (%d files)" % len(files))

    def comp(f):
        o = os.path.join(obj, os.path.relpath(f, src).replace(os.sep, "_") + ".o")
        cc = ["gcc", "-std=gnu11"] if f.endswith(".c") else ["g++", "-std=c++17"]
        subprocess.run(cc + ["-O1", "-w", "-I" + os.path.join(ROOT, "tools"), "-I" + src, "-c", f, "-o", o], check=True)
        return o
    with ThreadPoolExecutor(os.cpu_count() or 2) as ex:
        objs = list(ex.map(comp, files))
    subprocess.run(["g++"] + objs + ["-o", exe, "-lpthread", "-ldl", "-lpcre2-8"], check=True)
    shutil.rmtree(obj)
    return exe


def from_rom(path):
    """a ROM's version; its data and its asset numbers, made once"""
    rom = open(path, "rb").read()
    v = ROMS.get(hashlib.sha1(rom).hexdigest())
    if v is None:
        sys.exit("%s is not a Diddy Kong Racing (USA) 1.0 or 1.1 ROM in .z64 order" % path)
    gen, data = os.path.join(OUT, "gen_" + v), os.path.join(OUT, "data_" + v)
    a, b, c = SLICES[v]
    os.makedirs(gen, exist_ok=True)
    os.makedirs(data, exist_ok=True)
    open(os.path.join(data, "assets.lut.bin"), "wb").write(rom[a:b])
    open(os.path.join(data, "assets.bin"), "wb").write(rom[b:c])
    enums = os.path.join(gen, "asset_enums.h")
    if not os.path.isfile(enums):
        exe = asset_tool()
        base = os.path.join(ROOT, "baseroms", "baserom.us.%s.z64" % v)
        if not os.path.isfile(base):
            shutil.copy(path, base)
        made, built = os.path.join(ROOT, "include", "asset_enums.h"), os.path.join(ROOT, "assets", "assets.bin")
        subprocess.run([exe, "extract", "-dkrv", "us." + v], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        subprocess.run([exe, "build", "-o", "assets/assets.bin", "-dkrv", "us." + v], cwd=ROOT, check=True, stdout=subprocess.DEVNULL)
        if open(built, "rb").read() != rom[b:c]:
            sys.exit("the asset tool's output is not the ROM's")
        shutil.move(made, enums)
        shutil.rmtree(os.path.join(ROOT, "assets", ".vanilla", "us." + v), ignore_errors=True)
    return v


def build(version, jobs, sdl, check, extra=(), out=OUT):
    gen = os.path.join(OUT, "gen_" + version)
    if not os.path.isfile(os.path.join(gen, "asset_enums.h")):
        sys.exit("no %s: give its ROM first (--rom)" % gen)
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "xbox", "gen_font.py")], check=True, stdout=subprocess.DEVNULL)
    obj = os.path.join(out, "obj_" + version)
    os.makedirs(obj, exist_ok=True)
    srcs = xbconfig.GAME_SOURCES + xbconfig.LIBULTRA_SOURCES + HOST + ARM
    base = ZIG + CFLAGS + ["-D" + d for d in defines(version)] + list(extra)
    game = ["-iquote", "include/PR", "-iquote", "src", "-I" + gen] + ["-I" + os.path.join(ROOT, p) for p in xbconfig.INCLUDE_PATHS] + \
           ["-I" + os.path.join(ROOT, "Platform/arm"), "-I" + os.path.join(ROOT, "Platform/arm/gl")]
    plat = ["-I" + os.path.join(ROOT, p) for p in ("Platform/arm", "Platform/arm/gl", "Platform/xbox")] + ["-I" + sdl]

    def comp(s):
        o = os.path.join(obj, s.replace("/", "__") + ".o")
        r = subprocess.run(base + (plat if os.path.basename(s) in PLATFORM else game) + ["-c", s, "-o", o], capture_output=True, text=True, cwd=ROOT)
        return s, o, r.returncode, r.stderr
    bad, objs = 0, []
    with ThreadPoolExecutor(jobs) as ex:
        for s, o, rc, err in ex.map(comp, srcs):
            objs.append(o)
            if rc:
                bad += 1
                print("FAIL", s)
                print("\n".join(err.splitlines()[:12]))
    if bad or check:
        print("%s: compiled %d, failed %d" % (version, len(srcs) - bad, bad))
        return None if bad else objs
    exe = os.path.join(out, "dkr_%s.arm" % version)
    # SDL's KMS/DRM driver calls libdrm, gbm and EGL; on the console all of those come from libmali.so.1. The program names it as a library it needs; for the
    # link, a stand-in of that name exports whatever the first link found undefined (the real one is used at run time).
    stub = os.path.join(out, "stub")
    os.makedirs(stub, exist_ok=True)

    def link(names):
        with open(os.path.join(stub, "stub.c"), "w") as f:
            f.write("int dkr_mali_stub;\n" + "".join("void %s(void){}\n" % n for n in names))
        subprocess.run(ZIG + ["-shared", "-Wl,-soname,libmali.so.1", "-o", os.path.join(stub, "libmali.so.1"), os.path.join(stub, "stub.c")], check=True)
        return subprocess.run(ZIG + ["-o", exe] + objs + [os.path.join(sdl, "libSDL2.a"), "-Wl,--image-base=0x20000000", "-Wl,--gc-sections", "-L" + stub,
                              "-Wl,--no-as-needed", "-l:libmali.so.1", "-lm", "-lpthread", "-ldl", "-lrt"], capture_output=True, text=True)
    r = link([])
    if r.returncode:
        names = sorted(set(re.findall(r"undefined symbol: (\w+)", r.stderr)))
        if names and all(re.match(r"(drm|gbm_|egl|EGL)", n) for n in names):
            r = link(names)
    if r.returncode:
        print("\n".join(r.stderr.splitlines()[:40]))
        return None
    print("linked %s, %d bytes" % (exe, os.path.getsize(exe)))
    return objs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom", action="append", default=[])
    ap.add_argument("--version", action="append", default=[], choices=["v77", "v80"])
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    ap.add_argument("--check", action="store_true", help="compile only")
    ap.add_argument("--sdl", default=os.environ.get("DKR_SDL", os.path.expanduser("~/arm/sdl")))
    a = ap.parse_args()
    versions = sorted(set([from_rom(r) for r in a.rom] + a.version))
    if not versions:
        ap.error("give a ROM (--rom)")
    if not all([build(v, a.jobs, a.sdl, a.check) for v in versions]):
        sys.exit(1)


if __name__ == "__main__":
    main()
