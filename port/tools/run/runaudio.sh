#!/bin/sh
# Headless run that captures the sound instead of playing it.
# usage: runaudio.sh <outdir> [seconds] [gdbscript]   (build: $SOA_WORK/$SOA_BUILD)
#   writes <outdir>/mix.wav (SOA_AUDIO_WAV: the rendered mix) and <outdir>/device.raw (SDL disk
#   driver: what the device would get, S16LE stereo), <outdir>/run.log; private XDG_DATA_HOME.
#   SOA_PAD_SCRIPT passes through.  Then: port/tools/audiocheck.py rms <outdir>/mix.wav
# Keep SDL_AUDIO_DRIVER=disk: without it the run plays on the real sound device.
# No physical gamepads in this run: SDL hands their input to the Xvfb window, and a stray button would change the run.
# SOA_PAD_SCRIPT is Aurora's virtual pad and still works.  Set the variable to "" to let real pads through.
export SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="${SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT-0x0000/0x0000}"
O=${1:?outdir}; mkdir -p "$O/xdg"
. "$(dirname "$0")/version.sh"   # W, B, RVZ, REGION, S, SHOTS
rm -f "$O/mix.wav" "$O/device.raw"
if [ -n "$3" ]; then RUN="gdb -q -batch -x $3 --args"; else RUN=""; fi
env XDG_DATA_HOME="$O/xdg" SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE="$O/device.raw" \
  SOA_AUDIO_WAV="$O/mix.wav" VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json \
  timeout -s KILL ${2:-60} xvfb-run -a $RUN "$B/soa" "$RVZ" > "$O/run.log" 2>&1
# only our own process (private XDG dir), never a bare "$B/soa" match: another run may use the same build
for p in $(pgrep -f "$B/soa"); do tr "\0" "\n" < /proc/$p/environ 2>/dev/null | grep -qx "XDG_DATA_HOME=$O/xdg" && kill -9 $p; done
grep -a "soa: audio" "$O/run.log"
ls -la "$O/mix.wav" "$O/device.raw" 2>/dev/null
python3 "$(dirname "$0")/../audiocheck.py" underrun "$O/mix.wav" "$O/device.raw"
