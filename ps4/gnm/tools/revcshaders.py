#!/usr/bin/env python3
"""revcshaders.py -- reVC's shaders for the GNM build (no run-time compiler).

The GNM build (make -C ps4 GNM=1) can't compile GLSL on the console: every
shader source reVC passes to glShaderSource is compiled here, on the PC, and
embedded in the eboot, keyed by the FNV-1a 64 hash of the exact source text
(the parts concatenated). src/skel/ps4/ps4_gnm.cpp looks the hash up and calls
glShaderBinary; a missing source is dumped for diagnosis.

  ps4/gnm/revc/src/<hash>.vert|.frag   the sources, exactly as the game passes
                                       them (dumped by the host test)
  ps4/gnm/revc/sb/<hash>.vert|.frag.sb their PS4 shader binaries (shadersbC.py)

  revcshaders.py import DUMPDIR...     copy <hash>.vert/.frag from REVC_SHADERDUMP
                                       folders into src/ (hash checked)
  revcshaders.py compile [--force]     src/ -> sb/ (needs LLVM 19/20 on PATH;
                                       only what's missing or older than its source)
  revcshaders.py check                 all reachable GLES2 sources have matching blobs (no LLVM needed)
  revcshaders.py embed OUT.c           the C table the Makefile builds into the eboot

Regenerating everything: ps4/gnm/tools/dump_revc_shaders.sh (see ps4/gnm/README.md).
"""
from pathlib import Path
import sbformat
from shader_recipes import GL, literals, permutations, screen_sources
import glob
import os
import struct
import subprocess
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
GNM = os.path.dirname(HERE)
SRC = os.path.join(GNM, "revc", "src")
SB = os.path.join(GNM, "revc", "sb")


def fnv1a64(data):
    h = 0xcbf29ce484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def sources():
    out = []
    for path in sorted(glob.glob(os.path.join(SRC, "*.vert")) + glob.glob(os.path.join(SRC, "*.frag"))):
        name = os.path.basename(path)
        h, ext = name.split(".")
        data = open(path, "rb").read()
        if "%016x" % fnv1a64(data) != h:
            raise SystemExit("%s: the file's hash is %016x, not its name (edited?)" % (path, fnv1a64(data)))
        out.append((h, ext, path, data))
    return out


def cmd_import(dirs):
    os.makedirs(SRC, exist_ok=True)
    n = new = 0
    for d in dirs:
        for path in sorted(glob.glob(os.path.join(d, "*.vert")) + glob.glob(os.path.join(d, "*.frag"))):
            name = os.path.basename(path)
            stem = name.split(".")[0]
            if len(stem) != 16:
                continue        # librw's own N.vert/N.frag dump
            data = open(path, "rb").read()
            if "%016x" % fnv1a64(data) != stem:
                raise SystemExit("%s: hash mismatch" % path)
            dst = os.path.join(SRC, name)
            if not os.path.exists(dst):
                new += 1
            shutil.copyfile(path, dst)
            n += 1
    print("imported %d sources (%d new) into %s" % (n, new, SRC))


def sb_path(h, ext):
    return os.path.join(SB, "%s.%s.sb" % (h, ext))


def fallbacks():
    directory = Path(GNM) / "revc/fallback"
    return {"World": ("vert", (directory / "world.vert").read_bytes()),
            "Screen": ("vert", literals(GL / "gl3device.cpp")["blitVS"].encode()),
            "Flat": ("frag", (directory / "flat.frag").read_bytes())}


def cmd_compile(force):
    os.makedirs(SB, exist_ok=True)
    for ext, data in (*permutations(), *fallbacks().values()):
        path = Path(SRC) / ("%016x.%s" % (fnv1a64(data), ext))
        if not path.exists():
            path.write_bytes(data)
    srcs = sources()
    failed = []
    for h, ext, path, data in srcs:
        out = sb_path(h, ext)
        if not force and os.path.exists(out) and os.path.getmtime(out) >= os.path.getmtime(path):
            continue
        r = subprocess.run([sys.executable, os.path.join(HERE, "shadersbC.py"), path, "-o", out],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
        shutil.rmtree(out + ".work", ignore_errors=True)
        if r.returncode:
            failed.append(path)
            sys.stderr.write("FAILED %s:\n%s\n%s\n" % (path, r.stdout[-2000:], r.stderr[-2000:]))
        else:
            print("  %s.%s: %s" % (h, ext, (r.stdout.strip().splitlines() or [""])[0]))
    keep = set(os.path.basename(sb_path(h, e)) for h, e, _, _ in srcs)
    for f in glob.glob(os.path.join(SB, "*.sb")):
        if os.path.basename(f) not in keep:
            os.remove(f)
            print("  removed stale %s" % os.path.basename(f))
    if failed:
        raise SystemExit("%d of %d shaders failed" % (len(failed), len(srcs)))
    print("%d shaders compiled in %s" % (len(srcs), SB))


def cmd_check():
    required = set(permutations())
    catalog = sources()
    absent = (required | set(fallbacks().values())) - {(ext, data) for _, ext, _, data in catalog}
    if absent:
        raise SystemExit("missing reachable sources: " + ", ".join(
            "%016x.%s" % (fnv1a64(data), ext) for ext, data in sorted(absent)))
    # Check the actual GPU interface of every possible partner for a
    # substituted vertex stage (the driver matches varyings by name).
    interfaces = {}
    for h, ext, _, data in catalog:
        path = Path(sb_path(h, ext))
        try:
            raw = path.read_bytes()
            program_size, = struct.unpack_from("<I", raw, 16 + len(data))
            if len(raw) != 20 + len(data) + program_size:
                raise ValueError("incorrect binary length")
            blob = sbformat.parse_blob(raw + bytes(4))
            meta = blob["program"]["meta"]
            fields = meta["outs" if ext == "vert" else "ins"]
            interfaces[ext, data] = {(f["name"], f["raw"][0] & 255) for f in fields}
            if blob["src"] != data or blob["program"]["gnm"]["stype"] != (1 if ext == "vert" else 2):
                raise ValueError("wrong source or stage")
        except Exception as exc:
            raise SystemExit(f"{path}: invalid or missing binary ({exc}); run revcshaders.py compile --force")
    fallback = fallbacks()
    screen = set(screen_sources())
    for key in required:
        if key[0] == "frag":
            vertex = fallback["Screen" if key in screen else "World"]
            missing = interfaces[key] - interfaces[vertex]
            if missing:
                raise SystemExit(f"fallback vertex lacks {missing} for {fnv1a64(key[1]):016x}.frag")
    if interfaces[fallback["Flat"]]:
        raise SystemExit("flat fallback must accept any vertex stage without varying inputs")
    print(f"{len(required)} distinct reachable shader sources, {len(catalog)} embedded binaries")


def cmd_embed(out):
    cmd_check()
    srcs = sources()
    L = ["// generated by ps4/gnm/tools/revcshaders.py from ps4/gnm/revc: do not edit",
         "#include <stdint.h>", "#include <stddef.h>", ""]
    for i, (h, ext, path, data) in enumerate(srcs):
        blob = open(sb_path(h, ext), "rb").read()
        L.append("static const uint8_t s_sb%d[%d] __attribute__((aligned(16))) = {" % (i, len(blob)))
        for k in range(0, len(blob), 24):
            L.append("\t" + ",".join("0x%02x" % b for b in blob[k:k + 24]) + ",")
        L.append("};")
    L.append("")
    L.append("// sorted by hash; stage 0: vertex, 1: fragment")
    L.append('extern "C" const struct PS4GnmShaderBlob { uint64_t hash; int stage; const uint8_t *data; size_t size; } '
             "g_PS4GnmShaders[] = {")
    for i, (h, ext, path, data) in sorted(enumerate(srcs), key=lambda e: (int(e[1][0], 16), e[1][1] == "frag")):
        L.append("\t{ 0x%sULL, %d, s_sb%d, sizeof(s_sb%d) },\t// %s.%s, %d bytes of GLSL" %
                 (h, 1 if ext == "frag" else 0, i, i, h, ext, len(data)))
    L.append("};")
    L.append('extern "C" const int g_PS4GnmNumShaders = %d;' % len(srcs))
    for name, (_, data) in fallbacks().items():
        L.append('extern "C" const uint64_t g_PS4Fallback%s = 0x%016xULL;' % (name, fnv1a64(data)))
    tmp = out + ".tmp"
    with open(tmp, "w") as f:
        f.write("\n".join(L) + "\n")
    os.replace(tmp, out)


def main(argv):
    if len(argv) < 2:
        raise SystemExit(__doc__)
    cmd = argv[1]
    if cmd == "import" and len(argv) > 2:
        cmd_import(argv[2:])
    elif cmd == "compile":
        cmd_compile("--force" in argv[2:])
    elif cmd == "check":
        cmd_check()
    elif cmd == "embed" and len(argv) == 3:
        cmd_embed(argv[2])
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv)
