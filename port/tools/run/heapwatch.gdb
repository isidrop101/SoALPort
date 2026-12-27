# Catch the WRITER of a heap word that SOA_HEAP_CHECK=1 / SOA_MEM_POISON=1 reported as broken.
# usage: WATCH_ADDR=0x... WATCH_FROM=<a retrace after the free and before the first broken one> SOA_GDB=1 SOA_GDBX="-x port/tools/run/heapwatch.gdb" \
#        sh port/tools/run/evrun.sh <prefix> <area> <events> <hold> <card> ...      (same events / pad script as the run that reported it)
# The addresses repeat from run to run under gdb (no ASLR, the MEM1 arena sits in the brk heap) as long as the run is the same.  The
# hardware watchpoint is armed at retrace WATCH_FROM (soa_heapwalk_poll runs once per retrace, so the game thread is between two
# frames); every hit prints the backtrace and the old / new value, and the run continues.  The LAST hit before the report is the writer.
# WATCH_LEN = 8 (default) or 4 / 2 / 1.
handle SIGPIPE nostop noprint
set pagination off
set breakpoint pending on
python import os
python gdb.execute("break soa_heapwalk_poll if frame >= %s" % os.environ["WATCH_FROM"])
run
delete
python gdb.execute("watch -l *(unsigned %s*)%s" % ({"8": "long", "4": "int", "2": "short", "1": "char"}[os.environ.get("WATCH_LEN", "8")], os.environ["WATCH_ADDR"]))
commands
  silent
  printf "WATCH HIT at retrace %u\n", 'pad_input.c'::s_frame
  bt 16
  continue
end
continue
bt 30
