#!/bin/sh
# dump_revc_shaders.sh GAMEDIR -- regenerates ps4/gnm/revc (the GNM build's
# precompiled shaders) from the code as it is now:
#   1. builds the host test (ps4/hosttest) and runs it with REVC_SHADERDUMP,
#      four times to exercise common paths and cross-check the static recipes:
#        a) the game to gameplay (librw's 22 programs, postfx, FXAA present)
#        b) the intro video (its YUV shader)
#        c) no game files (the set-up screen's shader)
#        d) nofxaa.txt (the plain present shader)
#   2. revcshaders.py import: the <hash>.vert/.frag files into ps4/gnm/revc/src
#      (the old ones are removed first: only what the code uses now)
#   3. revcshaders.py compile: ps4/gnm/revc/sb (needs LLVM 19/20, see LLVM below)
# Then commit ps4/gnm/revc and rebuild: make -C ps4 GNM=1.
#
#   LLVM=<dir with bin/ and lib/ of LLVM 20>  (default: ~/reVC-Ps4/tools/llvm19/usr/lib/llvm20)
set -e
GAME=${1:?usage: dump_revc_shaders.sh GAMEDIR}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
LLVM=${LLVM:-$HOME/reVC-Ps4/tools/llvm19/usr/lib/llvm20}
OUT=$(mktemp -d)
PAD="12-13:0x4000,16-17:0x4000,20-21:0x4000,24-25:0x4000"

make -C "$ROOT/ps4/hosttest" -j"$(nproc)"
mkdir -p "$OUT/a" "$OUT/b" "$OUT/c" "$OUT/d"
run() { "$ROOT/ps4/hosttest/run.sh" "$@" > "$OUT/run.log" 2>&1 || { tail -20 "$OUT/run.log"; exit 1; }; }
echo "a) game"; run "$GAME" REVC_SHADERDUMP="$OUT/a" HOST_SECONDS=60 HOST_PAD="$PAD"
echo "b) intro"; HOST_INTRO=1 run "$GAME" REVC_SHADERDUMP="$OUT/b" HOST_SECONDS=10
echo "c) set-up screen"; run none REVC_SHADERDUMP="$OUT/c" HOST_SECONDS=5
echo "d) no FXAA"; HOST_NOFXAA=1 run "$GAME" REVC_SHADERDUMP="$OUT/d" HOST_SECONDS=15

rm -f "$ROOT/ps4/gnm/revc/src/"*.vert "$ROOT/ps4/gnm/revc/src/"*.frag
python3 "$HERE/revcshaders.py" import "$OUT/a" "$OUT/b" "$OUT/c" "$OUT/d"
PATH="$LLVM/bin:$PATH" LD_LIBRARY_PATH="$LLVM/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
	python3 "$HERE/revcshaders.py" compile
python3 "$HERE/revcshaders.py" check
rm -rf "$OUT"
