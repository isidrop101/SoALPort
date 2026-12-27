#!/bin/sh
# play.sh -- play the game under gdb, so that a crash always leaves a backtrace.
# usage: [SOA_VERSION=us|jp|eu] port/tools/run/play.sh [extra soa args]     (build and disc: version.sh; window: SOA_SCALE x 640x480, else the Esc menu's saved size, else 2)
# The full console output goes to $SOA_LOGDIR/play-<date>.log (default $SOA_WORK/logs); after a crash its backtrace is printed too.
# SOA_MEM_POISON=1 port/tools/run/play.sh: every block the game frees is filled with 0xDB (port/gameview/mempoison.c), so
# a read of freed memory crashes at once, where it happens, instead of now and then later (B001, B034).
. "$(dirname "$0")/version.sh"   # W, B, RVZ, REGION, S, SHOTS
LOG="$S/play-$(date +%Y%m%d-%H%M%S).log"
SOA_SCALE_DEFAULT=2 SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-x11} gdb -q -batch \
  -ex "handle SIGPIPE nostop noprint" -ex run -ex "thread apply all bt 15" \
  -ex "echo === crash detail: the crashing thread's locals (6 frames) and the faulting address\n" \
  -ex "bt full 6" -ex "p \$_siginfo._sifields._sigfault.si_addr" \
  --args "$B/soa" "$RVZ" "$@" 2>&1 | grep --line-buffered -v "^\[New Thread\|^\[Thread .* exited" | tee "$LOG"
if grep -q "received signal" "$LOG"; then
  echo; echo "=== CRASH -- backtrace saved in $LOG ==="
  grep -A2 'received signal' "$LOG" | head -3
  # the crashing thread's full stack: the "Thread 1 (...)" block that `thread apply all` prints LAST
  awk '/^Thread 1 \(/{f=1} f' "$LOG" | head -20
else
  echo; echo "=== exited normally; log: $LOG ==="
fi
