#!/bin/sh
# usage: shotat.sh <prefix> <frame[,frame...]> [extra env...]
# Runs soa headless (private Xvfb + lavapipe, dummy audio, private XDG dir), holds the
# game at each listed frame (SOA_HOLD_AT, port/sdk/pad_input.c) and screenshots it to
# $SOA_WORK/shots/<prefix>_<frame>.png.  Exits after the last frame.
# SOA_SHOT_CROP=WxH+0+0: the grab (default 660x520+0+0, a 640x480 window; wider for SOA_ASPECT runs).
# Build dir: $SOA_WORK/$SOA_BUILD (default: the one of $SOA_VERSION, version.sh).  Kills only its own
# processes (by PID), never other soa runs.
# SOA_GDB=1: run under gdb -batch, so a crash leaves a backtrace in the log;
# SOA_GDBX="-x cmdfile" replaces the default gdb commands (the file must `run`).
# No physical gamepads in this run: SDL hands their input to the Xvfb window, and a stray button would change the run.
# SOA_PAD_SCRIPT is Aurora's virtual pad and still works.  Set the variable to "" to let real pads through.
export SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT="${SDL_GAMECONTROLLER_IGNORE_DEVICES_EXCEPT-0x0000/0x0000}"
PFX=$1; FRAMES=$2; shift 2
. "$(dirname "$0")/version.sh"   # W, B, RVZ, REGION, S, SHOTS
LOG=$S/${PFX}_run.log
# a prefix may hold a slash (dir/name)
mkdir -p "$(dirname "$LOG")" "$SHOTS/$(dirname "$PFX")"
X=$(mktemp -d)
# Xvfb picks a free display itself, so runs can go side by side
DF=$X/displayfd
Xvfb -displayfd 1 -wr -screen 0 1280x960x24 >$DF 2>/dev/null &
XP=$!
# stop our Xvfb however the script ends
trap 'kill $XP 2>/dev/null' EXIT INT TERM
for i in 1 2 3 4 5 6 7 8 9 10; do [ -s $DF ] && break; sleep 0.5; done
D=:$(head -1 $DF)
# SOA_CARD_SRC=<dir> copies that dir's *.gci into this run's private Aurora card dir
# (<XDG>/Skies of Arcadia Legends/$REGION/Card A).  Unset = empty card.
# The source dir is only read.  SOA_CARD_KEEP=<dir> copies the (possibly rewritten) card dir back out at exit.
if [ -n "$SOA_CARD_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends/$REGION/Card A"
  cp "$SOA_CARD_SRC"/*.gci "$X/Skies of Arcadia Legends/$REGION/Card A/" 2>/dev/null
fi
# SOA_SETTINGS_SRC=<soa_settings.ini> starts the run with those Esc-menu settings; unset = defaults.
if [ -n "$SOA_SETTINGS_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends"
  cp "$SOA_SETTINGS_SRC" "$X/Skies of Arcadia Legends/soa_settings.ini"
fi
# SOA_PIPE_SRC=<pipeline_cache.db> starts the run with that Aurora pipeline cache (a warm start).  Unset = cold: every shader
# compiles on first use, and its draws are skipped until it is ready.
# SOA_PIPE_KEEP=<file> copies the grown cache back out at exit (with its -wal / -shm: the run is killed, never checkpointed).
if [ -n "$SOA_PIPE_SRC" ]; then
  mkdir -p "$X/Skies of Arcadia Legends"
  for e in "" -wal -shm; do [ -f "$SOA_PIPE_SRC$e" ] && cp "$SOA_PIPE_SRC$e" "$X/Skies of Arcadia Legends/pipeline_cache.db$e"; done
fi
LAST=$(echo $FRAMES | tr ',' '\n' | sort -n | tail -1)
env "$@" XDG_DATA_HOME=$X SOA_HOLD_AT=$FRAMES SOA_HOLD_SEC=${SOA_HOLD_SEC:-3} SDL_AUDIO_DRIVER=dummy \
  VK_ICD_FILENAMES=${SOA_VK_ICD:-/usr/share/vulkan/icd.d/lvp_icd.x86_64.json} DISPLAY=$D \
  timeout -s KILL ${SOA_TIMEOUT:-300} ${SOA_GDB:+gdb -q -batch ${SOA_GDBX:--ex "handle SIGPIPE nostop noprint" -ex run -ex "bt 30" -ex "thread apply 1 bt full 3"} --args} $B/soa "$RVZ" > $LOG 2>&1 &
P=$!
timeout ${SOA_TIMEOUT:-300} tail -n +1 -f $LOG 2>/dev/null | while read -r line; do
  case "$line" in
    "soa: hold frame "*)
      f=${line#soa: hold frame }
      sleep ${SOA_SHOT_DELAY:-0.5}
      DISPLAY=$D import -window root -crop ${SOA_SHOT_CROP:-660x520+0+0} "$SHOTS/${PFX}"_$f.png 2>/dev/null
      echo "shot $f"
      [ "$f" = "$LAST" ] && break ;;
  esac
  kill -0 $P 2>/dev/null || break
done
# everything that carries this run's private XDG dir (soa, and gdb's child under SOA_GDB)
for e in /proc/[0-9]*/environ; do
  grep -qz "^XDG_DATA_HOME=$X\$" $e 2>/dev/null && kill -9 $(basename $(dirname $e)) 2>/dev/null
done
pkill -9 -P $P 2>/dev/null; kill -9 $P 2>/dev/null
kill $XP 2>/dev/null
if [ -n "$SOA_CARD_KEEP" ]; then
  mkdir -p "$SOA_CARD_KEEP"; cp "$X/Skies of Arcadia Legends/$REGION/Card A/"* "$SOA_CARD_KEEP/" 2>/dev/null
fi
if [ -n "$SOA_PIPE_KEEP" ]; then
  for e in "" -wal -shm; do cp "$X/Skies of Arcadia Legends/pipeline_cache.db$e" "$SOA_PIPE_KEEP$e" 2>/dev/null; done
fi
rm -rf $X
grep -i "abort\|fault\|error\|assert\|received signal" $LOG | grep -v "aurora::card\|aurora::input" | head -5
