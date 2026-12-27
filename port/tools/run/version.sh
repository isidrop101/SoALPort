# version.sh -- sourced by the run scripts.  SOA_VERSION = us (default) | jp | eu, or GEAE8P | GEAJ8P | GEAP8P.
# Reads local.env (local.env.example), then sets W (builds, logs, shots: $SOA_WORK, else work/), B (the build folder: $SOA_BUILD in W,
# else build-us / -jp / -eu), RVZ (the disc: $SOA_DISC, else $SOA_DISC_US / _JP / _EU), REGION (Aurora's folder of the memory card),
# S (logs: $SOA_LOGDIR) and SHOTS.
_d=$(cd "$(dirname "$0")/../../.." && pwd)
if [ -f "$_d/local.env" ]; then
  while IFS='=' read -r _k _v; do
    case $_k in ''|\#*) continue ;; esac
    eval "[ -n \"\${$_k:-}\" ] || export $_k=\"\$_v\""
  done < "$_d/local.env"
fi
case "${SOA_VERSION:-us}" in
  GEAE8P|us) _b=build-us; REGION=USA; _r=${SOA_DISC_US:-} ;;
  GEAJ8P|jp) _b=build-jp; REGION=JAP; _r=${SOA_DISC_JP:-} ;;
  GEAP8P|eu) _b=build-eu; REGION=EUR; _r=${SOA_DISC_EU:-} ;;
  *) echo "SOA_VERSION=$SOA_VERSION: us, jp or eu" >&2; exit 1 ;;
esac
W=${SOA_WORK:-$_d/work}
B=$W/${SOA_BUILD:-$_b}
RVZ=${SOA_DISC:-$_r}
S=${SOA_LOGDIR:-$W/logs}
SHOTS=$W/shots
[ -n "$RVZ" ] || { echo "no disc: set SOA_DISC, or SOA_DISC_US / _JP / _EU in local.env" >&2; exit 1; }
[ -x "$B/soa" ] || { echo "no build at $B: README.md, 'Build'" >&2; exit 1; }
mkdir -p "$S" "$SHOTS"
