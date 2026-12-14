#!/bin/bash
# Usage: kstest_run.sh [-t basic|fwwrite|all] [-n] AMIGA...
#
# Run the scripted KickSmash tests on each named Amiga and report
# PASS/FAIL per step. See ../docs/test_plan.md.
#   -t basic    smash test, smashftp get/put, smash read/write/verify of a
#               scratch bank (default). OVERWRITES that bank (BANK, def 4).
#   -t fwwrite  smash -y fwwrite of KSTEST_FW_REMOTE, then check that the
#               KickSmash runs the build in KSTEST_FW_LOCAL.
#   -t all      basic, then fwwrite.
#   -n          dry run: show the Amiga commands without running them.
#
# Needs the hostsmash server running for each Amiga (smashftp), and the
# lab configuration (KSTEST_CONF, default ../local_hosts.conf; see
# ../sample_local_hosts.conf). The Amiga scripts, test data and results
# are in KSTEST_LOCAL_DIR, which the Amiga sees as KSTEST_REMOTE_DIR
# through smashftp. A summary is appended to <AMIGA>_summary.txt there.
# Exit status is 0 when every step passed.

usage() { sed -n '2,/^$/s/^# \{0,1\}//p' "$0"; exit 1; }
TESTS=basic
DRY=0
while getopts "t:n" o; do
    case $o in
        t) TESTS=$OPTARG ;;
        n) DRY=1 ;;
        *) usage ;;
    esac
done
shift $((OPTIND - 1))
[ $# -eq 0 ] && usage
[ "$TESTS" = all ] && TESTS="basic fwwrite"

BIN=$(dirname "$(readlink -f "$0")")
TOP=$(dirname "$BIN")
CONF=${KSTEST_CONF:-$TOP/local_hosts.conf}
[ -f "$CONF" ] || { echo "Missing $CONF (copy sample_local_hosts.conf)" >&2; exit 1; }
. "$CONF"
: "${KSTEST_LOCAL_DIR:?not set in $CONF}" "${KSTEST_REMOTE_DIR:?not set in $CONF}"

# hv AMIGA KEY [DEFAULT] - per-host configuration value
hv() {
    local v="$(echo "$1" | sed 's/[^A-Za-z0-9_]/_/g')_$2"
    echo "${!v:-$3}"
}

# Copy the Amiga scripts and the smashftp test file where the Amiga gets them
stage() {
    mkdir -p "$KSTEST_LOCAL_DIR" || exit 1
    cp "$TOP"/amiga/kstest_* "$KSTEST_LOCAL_DIR"/
    [ -s "$KSTEST_LOCAL_DIR/ftp_src.bin" ] ||
        head -c 300000 /dev/urandom > "$KSTEST_LOCAL_DIR/ftp_src.bin"
}

# send_cmds AMIGA TIMEOUT CONSOLE_LOG CMD... - run Amiga shell commands
send_cmds() {
    local m=$1 tmo=$2 log=$3; shift 3
    local access=$(hv "$m" ACCESS telnet)
    if [ $DRY -eq 1 ]; then
        local c
        for c in "$@"; do printf '  [%s] %s\n' "$access" "$c"; done
        return 0
    fi
    case $access in
        telnet)
            "$BIN"/amiga_telnet_cmd.py "$(hv "$m" TELNET "$m")" "$tmo" "$@" \
                >> "$log" 2>&1
            ;;
        pikvm)
            local kvm=$(hv "$m" KVM) args=() c
            [ -z "$kvm" ] && { echo "$m: ${m}_KVM not set" >&2; return 1; }
            for c in "$@"; do args+=("line:$c" "wait:2"); done
            "$BIN"/kvm_pikvm_ctl.sh "$kvm" "${args[@]}"
            ;;
        *)  echo "$m: unknown ACCESS '$access'" >&2; return 1 ;;
    esac
}

# wait_done FILE MARKER TIMEOUT - wait until FILE holds MARKER and stops growing
wait_done() {
    local f=$1 marker=$2 end=$((SECONDS + $3)) last=-1 size
    while [ $SECONDS -lt $end ]; do
        if grep -q "$marker" "$f" 2>/dev/null; then
            size=$(stat -c %s "$f")
            [ "$size" = "$last" ] && return 0
            last=$size
        fi
        sleep 3
    done
    return 1
}

# result NAME PASS|FAIL [DETAIL]
result() {
    printf '  %-24s %s %s\n' "$1" "$2" "$3" | tee -a "$SUMMARY"
    [ "$2" = PASS ] || FAILS=$((FAILS + 1))
}

# check_log AMIGA LOG MARKER - report the RESULT lines of an Amiga log
check_log() {
    if ! wait_done "$2" "$3" "$TIMEOUT"; then
        result "$4" FAIL "no complete log $2 within ${TIMEOUT}s"
        return 1
    fi
    tr -d '\r' < "$2" | awk '/^RESULT /{print $2, $3}' > "$2.res"
    while read -r name res; do result "$name" "$res"; done < "$2.res"
    rm -f "$2.res"
}

run_basic() {
    local m=$1 d=$KSTEST_LOCAL_DIR r=$KSTEST_REMOTE_DIR
    local tools=$(hv "$m" BIN SYS:Util/) cdir=$(hv "$m" CDIR C:)
    local rb=$(hv "$m" ROMBANK) bank=$(hv "$m" BANK 4)
    [ -z "$rb" ] && { result basic FAIL "${m}_ROMBANK not set"; return; }
    rm -f "$d/${m}_basic.txt" "$d/${m}_ftp_put.bin" "$d/${m}_romsrc.rom" \
          "$d/${m}_bank_orig.rom" "$d/${m}_bank_new.rom"
    send_cmds "$m" "$TIMEOUT" "$d/${m}_basic_console.txt" \
        "${tools}smashftp get $r/kstest_basic RAM:kstest_basic" \
        "execute RAM:kstest_basic $m $rb BANK=$bank BIN=$tools CDIR=$cdir DIR=$r" \
        "${cdir}Delete RAM:kstest_basic QUIET"
    [ $DRY -eq 1 ] && return
    check_log "$m" "$d/${m}_basic.txt" "kstest_basic done" basic || return
    if cmp -s "$d/ftp_src.bin" "$d/${m}_ftp_put.bin"; then
        result ftp_roundtrip_cmp PASS
    else
        result ftp_roundtrip_cmp FAIL "ftp_src.bin != ${m}_ftp_put.bin"
    fi
    if cmp -s "$d/${m}_romsrc.rom" "$d/${m}_bank_new.rom"; then
        result bank_readback_cmp PASS
    else
        result bank_readback_cmp FAIL "${m}_romsrc.rom != ${m}_bank_new.rom"
    fi
}

run_fwwrite() {
    local m=$1 d=$KSTEST_LOCAL_DIR r=$KSTEST_REMOTE_DIR
    local tools=$(hv "$m" BIN SYS:Util/) cdir=$(hv "$m" CDIR C:)
    : "${KSTEST_FW_REMOTE:?not set in $CONF}" "${KSTEST_FW_LOCAL:?not set in $CONF}"
    local want=$(strings "$KSTEST_FW_LOCAL" | grep -o 'built [0-9-]* [0-9:]*' | head -1)
    rm -f "$d/${m}_fwwrite.txt"
    send_cmds "$m" "$TIMEOUT" "$d/${m}_fwwrite_console.txt" \
        "${tools}smashftp get $r/kstest_fwwrite RAM:kstest_fwwrite" \
        "execute RAM:kstest_fwwrite $m $KSTEST_FW_REMOTE BIN=$tools CDIR=$cdir DIR=$r" \
        "${cdir}Delete RAM:kstest_fwwrite QUIET"
    [ $DRY -eq 1 ] && return
    check_log "$m" "$d/${m}_fwwrite.txt" "kstest_fwwrite done" fwwrite || return
    local got=$(tr -d '\r' < "$d/${m}_fwwrite.txt" |
                sed -n '/^--- smash_id_after/,$p' | grep -o 'built [0-9-]* [0-9:]*' | head -1)
    if [ -n "$want" ] && [ "$got" = "$want" ]; then
        result fw_version_match PASS "$got"
    else
        result fw_version_match FAIL "running '$got', file '$want'"
    fi
}

[ $DRY -eq 0 ] && stage
TOTAL_FAILS=0
for m in "$@"; do
    TIMEOUT=$(hv "$m" TIMEOUT 1800)
    SUMMARY=$KSTEST_LOCAL_DIR/${m}_summary.txt
    [ $DRY -eq 1 ] && SUMMARY=/dev/null
    FAILS=0
    echo "=== $m $(date '+%Y-%m-%d %H:%M:%S') tests: $TESTS" | tee -a "$SUMMARY"
    for t in $TESTS; do
        case $t in
            basic)   run_basic "$m" ;;
            fwwrite) run_fwwrite "$m" ;;
            *)       echo "unknown test $t" >&2; exit 1 ;;
        esac
    done
    echo "=== $m: $FAILS failure(s)" | tee -a "$SUMMARY"
    TOTAL_FAILS=$((TOTAL_FAILS + FAILS))
done
[ $TOTAL_FAILS -eq 0 ]
