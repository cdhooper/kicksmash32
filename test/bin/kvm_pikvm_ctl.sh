#!/bin/bash
# Usage: kvm_pikvm_ctl.sh <pikvm-host> <cmd>...
#
# Drive an Amiga through a PiKVM's HTTP API. Commands run in order:
#   shot:FILE.jpg        save a screenshot (JPEG from the PiKVM streamer)
#   type:TEXT            type TEXT (no Enter)
#   line:TEXT            type TEXT, then press Enter (run a shell command)
#   key:KEY              tap one key, PiKVM/JS key names: Enter Escape
#                        ArrowLeft F1 KeyA Digit1 ShiftLeft AltLeft MetaLeft ...
#   combo:A+B+KEY[*N]    hold A, B, tap KEY N times, release
#                        (combo:MetaLeft+ArrowRight*10 = keyboard mouse;
#                        on a BEC that swaps Alt and Amiga use AltLeft)
#   wait:SECS            pause
# Example:
#   kvm_pikvm_ctl.sh pikvm1 line:'smash -i' wait:5 shot:/tmp/a.jpg
#
# Credentials: <host>_USER and <host>_PASS from the lab configuration
# (KSTEST_CONF, default ../local_hosts.conf), else PIKVM_USER/PIKVM_PASS.
H=$1; shift
[ -z "$H" ] && { sed -n '2,/^$/s/^# \{0,1\}//p' "$0"; exit 1; }
CONF=${KSTEST_CONF:-$(dirname "$(readlink -f "$0")")/../local_hosts.conf}
[ -f "$CONF" ] && . "$CONF"
hk=$(echo "$H" | sed 's/[^A-Za-z0-9_]/_/g')
u=${hk}_USER; p=${hk}_PASS
USER_=${!u:-$PIKVM_USER}; PASS_=${!p:-$PIKVM_PASS}
[ -z "$USER_" ] && { echo "$H: set ${hk}_USER and ${hk}_PASS in $CONF" >&2; exit 1; }
C() { curl -sk -u "$USER_:$PASS_" "$@"; }
K() { C -X POST "https://$H/api/hid/events/send_key?key=$1&state=$2" >/dev/null; }
T() { C -X POST --data-binary "$1" "https://$H/api/hid/print?limit=0&slow=true" >/dev/null; }
for c in "$@"; do
  case "$c" in
    combo:*) a=${c#combo:}; n=1; [[ $a == *\** ]] && { n=${a##*\*}; a=${a%\**}; }
      IFS=+ read -ra ks <<< "$a"; last=${ks[-1]}; unset 'ks[-1]'
      for m in "${ks[@]}"; do K "$m" true; done
      for ((i=0;i<n;i++)); do K "$last" true; K "$last" false; done
      for m in "${ks[@]}"; do K "$m" false; done ;;
    key:*) K "${c#key:}" true; K "${c#key:}" false ;;
    type:*) T "${c#type:}" ;;
    line:*) T "${c#line:}"; sleep 0.5; K Enter true; K Enter false ;;
    wait:*) sleep "${c#wait:}" ;;
    shot:*) f=${c#shot:}
      for i in 1 2 3; do
        C -o "$f" "https://$H/api/streamer/snapshot"
        file "$f" | grep -q JPEG && break; sleep 2
      done ;;
    *) echo "unknown command: $c" >&2; exit 1 ;;
  esac
done
