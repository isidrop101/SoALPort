#!/bin/sh
# Headless run that captures the rendered mix (SOA_AUDIO_WAV) with the Space speed on, for the speed-audio modes.
# usage: audiospeed.sh <outdir> <seconds> [VAR=value ...]     (extra env passes to soa; SOA_PAD_SCRIPT, SOA_FAST, SOA_AUDIO_SPEED_MODE ...)
#   build and disc: version.sh; SOA_BIN: another binary (default: soa of that build)
#   SOA_CARD_SRC=<dir with *.gci> puts those saves on the memory card.
#   SOA_GDB=1 [SOA_GDBX="-x script"] runs under gdb; SOA_PIPE_SRC / SOA_PIPE_KEEP: the Aurora pipeline cache (warm start).
#   SOA_KILLSIG=TERM ends the run with SIGTERM (SDL turns it into a window close: the clean-shutdown path); default KILL.
#   writes <outdir>/mix.wav (what was rendered, after the speed processing) and <outdir>/run.log.  SDL's dummy audio driver, never the real device.
export SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="${SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT-0x0000/0x0000}"
O=${1:?outdir}; SEC=${2:?seconds}; shift 2
mkdir -p "$O"
. "$(dirname "$0")/version.sh"   # W, B, RVZ, REGION, S, SHOTS
BIN=${SOA_BIN:-$B/soa}
X=$(mktemp -d)
DF=$X/displayfd
Xvfb -displayfd 1 -wr -screen 0 1280x960x24 >$DF 2>/dev/null &
XP=$!
trap 'kill $XP 2>/dev/null; rm -rf $X' EXIT INT TERM
for i in 1 2 3 4 5 6 7 8 9 10; do [ -s $DF ] && break; sleep 0.5; done
D=:$(head -1 $DF)
if [ -n "$SOA_CARD_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends/$REGION/Card A"
  cp "$SOA_CARD_SRC"/*.gci "$X/Skies of Arcadia Legends/$REGION/Card A/" 2>/dev/null
fi
# SOA_SETTINGS_SRC=<soa_settings.ini> starts with those Esc-menu settings.  window_scale = 1 and msaa = 1 let lavapipe draw a battle
# at the game's 30 fps.
if [ -n "$SOA_SETTINGS_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends"
  cp "$SOA_SETTINGS_SRC" "$X/Skies of Arcadia Legends/soa_settings.ini"
fi
# SOA_PIPE_SRC=<pipeline_cache.db> starts warm: a cold run compiles every shader on first use, which slows it down so much that the
# speed tests measure the host, not the audio.  SOA_PIPE_KEEP=<file> saves the grown cache at the end.
if [ -n "$SOA_PIPE_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends"
  for e in "" -wal -shm; do [ -f "$SOA_PIPE_SRC$e" ] && cp "$SOA_PIPE_SRC$e" "$X/Skies of Arcadia Legends/pipeline_cache.db$e"; done
fi
rm -f "$O/mix.wav"
env "$@" XDG_DATA_HOME=$X SOA_AUDIO_WAV="$O/mix.wav" SDL_AUDIO_DRIVER=${SOA_ADRIVER:-dummy} SOA_OVERLAY=0 \
  VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.x86_64.json DISPLAY=$D \
  timeout -k 20 -s ${SOA_KILLSIG:-KILL} $SEC ${SOA_GDB:+gdb -q -batch ${SOA_GDBX:--ex "handle SIGPIPE nostop noprint" -ex run -ex "bt 30"} --args} $BIN "$RVZ" > "$O/run.log" 2>&1
for e in /proc/[0-9]*/environ; do
  grep -qz "^XDG_DATA_HOME=$X\$" $e 2>/dev/null && kill -9 $(basename $(dirname $e)) 2>/dev/null
done
if [ -n "$SOA_PIPE_KEEP" ]; then
  for e in "" -wal -shm; do cp "$X/Skies of Arcadia Legends/pipeline_cache.db$e" "$SOA_PIPE_KEEP$e" 2>/dev/null; done
fi
grep -a "soa: audio\|soa: speed" "$O/run.log" | head -${SOA_LOGLINES:-8}
grep -ai "abort\|fault\|assert\|received signal" "$O/run.log" | grep -v "aurora::card\|aurora::input" | head -5
ls -la "$O/mix.wav"
