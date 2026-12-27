#!/bin/sh
# usage: evrun.sh <prefix> <area> <frame:eventid[,..]> <hold-frames> <card-dir> [extra env NAME=value ...]
# Headless "load a save, warp to AREA, run field script events by frame, screenshot at the hold frames" on top of shotat.sh.
#   env: SOA_BUILD (default build-us), WARPAT (retrace of the warp, default 4500; the Continue load needs ~3700), SOA_TIMEOUT, SOA_GDBX
#   (a gdb -x file, e.g. a breakpoint on fldActKillList; the file must `run`), SOA_DVD_LOG=1 (drive-model read log, dvd_timing.c).
# The card dir holds the .gci files; the pad script loads the newest save.  It is only read.
# Shots: $SOA_WORK/shots/<prefix>_<frame>.png, log: $SOA_LOGDIR (default $SOA_WORK/logs)/<prefix>_run.log.
R=$(cd "$(dirname "$0")/../../.." && pwd)
LOAD1="1300:START,1360:START,1420:START,1480:START,1850:A,2400:A,3560:A,3700:A"
P=$1; A=$2; E=$3; F=$4; C=$5; shift 5
export SOA_GDB=${SOA_GDB:-1} SOA_TIMEOUT=${SOA_TIMEOUT:-1800} SOA_HOLD_SEC=${SOA_HOLD_SEC:-1} SOA_CARD_SRC=$C
exec sh "$R/port/tools/run/shotat.sh" "$P" "$F" SOA_QOL=noenc SOA_FAST=1 SOA_PAD_SCRIPT=$LOAD1 SOA_WARP=$A SOA_WARP_AT=${WARPAT:-4500} SOA_EVENT=$E "$@"
