#!/bin/sh
# run.sh GAMEDIR|none [env...] -- runs build/revc-host on a fresh data folder:
#   build/data/reVC        the game folder (/data/reVC), the PC game's folders
#                          symlinked from GAMEDIR ("none": an empty folder)
#   build/data/app0        the PKG's gamefiles (the repository's)
# The window is offscreen (SDL "offscreen" driver: EGL pbuffer), the sound is
# written to build/data/sound.wav (OpenAL Soft's wave writer).
# Then: build/data/reVC/revc.log, the frames in build/shots.
set -e
binary=revc-host
# Zink needs a window-system EGL platform on this host.
if [ "${HOST_GNM:-0}" = 1 ]; then
	# the GNM build's driver over host_gnm.cpp (make HOST_GNM=1): draws nothing
	binary=revc-host-gnm
	video_driver=offscreen
elif [ "${HOST_NATIVE_VULKAN:-0}" = 1 ]; then
	binary=revc-host-vulkan
	video_driver=${SDL_VIDEODRIVER:-wayland}
elif [ "${HOST_ZINK:-0}" = 1 ]; then
	export MESA_LOADER_DRIVER_OVERRIDE=zink GALLIUM_DRIVER=zink
	video_driver=${SDL_VIDEODRIVER:-wayland}
else
	video_driver=offscreen
fi
HERE=$(cd "$(dirname "$0")" && pwd)
GAME=$1; shift
D=$HERE/build/data
rm -rf "$D" "$HERE/build/shots"
mkdir -p "$D/reVC" "$D/app0" "$HERE/build/shots"
# HOST_NO_BUNDLE=1: no app0/gamefiles (as a PS4 that can't read /app0)
[ -n "$HOST_NO_BUNDLE" ] || ln -s "$HERE/../../gamefiles" "$D/app0/gamefiles"
if [ "$GAME" != none ]; then
	for f in "$GAME"/*; do
		case "$(basename "$f" | tr A-Z a-z)" in
		anim|audio|data|models|txd|text|mp3) ln -s "$f" "$D/reVC/$(basename "$f")";;
		esac
	done
fi
cat > "$D/alsoft.conf" <<EOF
[general]
drivers = ${HOST_AL_DRIVER:-wave}
[wave]
file = $D/sound.wav
EOF
cd "$D/reVC"
# HOST_AUDIO_MARKER=1: the marker of a crashed start of this build (=old: of another build)
# the intro video only with HOST_INTRO=1
[ -n "$HOST_INTRO" ] || touch "$D/reVC/nointro.txt"
[ -z "$HOST_RENDER1080P" ] || touch "$D/reVC/render1080p.txt"
[ -z "$HOST_NOFXAA" ] || touch "$D/reVC/nofxaa.txt"
[ -n "$HOST_AUDIO_MARKER" ] && printf "crashed\n%s\n" "$([ "$HOST_AUDIO_MARKER" = old ] && echo other-build || echo hosttest)" > "$D/reVC/audio_start_crashed.txt"
exec env ALSOFT_CONF="$D/alsoft.conf" SDL_VIDEODRIVER="$video_driver" HOST_SHOTDIR="$HERE/build/shots" \
	ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 "$@" "$HERE/build/$binary"
