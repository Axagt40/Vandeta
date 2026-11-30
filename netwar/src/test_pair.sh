#!/usr/bin/env bash
# ===========================================================================
#  test_pair.sh - verify Netwar between two phones (X cuts Y, then Y cuts X)
#
#  Run from the laptop with both phones attached over adb:
#      ./test_pair.sh 5203fc594803a305 ZL7322F498
#
#  It uses --only <target> --solo so exactly one host is affected, checks that
#  the target really loses the gateway, then restores and checks it recovers.
# ===========================================================================
set -u

A="${1:?usage: test_pair.sh <attacker-serial> <target-serial>}"
B="${2:?usage: test_pair.sh <attacker-serial> <target-serial>}"

PY=/data/data/com.termux/files/usr/bin/python3
TOOL=/data/local/tmp/netwar.py
GW=192.168.1.1

c_g=$'\033[1;32m'; c_r=$'\033[1;31m'; c_b=$'\033[1;36m'; c_0=$'\033[0m'
step() { printf "\n${c_b}== %s ==${c_0}\n" "$*"; }
pass() { printf "   ${c_g}PASS${c_0} %s\n" "$*"; }
fail() { printf "   ${c_r}FAIL${c_0} %s\n" "$*"; }

dev_ip() {
    adb -s "$1" shell "ip -o -4 addr show dev wlan0" 2>/dev/null |
        sed -n 's/.*inet \([0-9.]*\)\/[0-9]*.*/\1/p' | head -1
}

ping_gw() {   # $1 serial -> 0 if the gateway answers
    adb -s "$1" shell "su -c 'ping -c 1 -W 1 $GW >/dev/null 2>&1 && echo UP || echo DOWN'" 2>/dev/null |
        tr -d '\r' | grep -q UP
}

kill_daemon() {
    adb -s "$1" shell "su -c '$PY $TOOL --restore'" >/dev/null 2>&1
    sleep 1
    adb -s "$1" shell "su -c 'pkill -f netwar.py'" >/dev/null 2>&1
}

run_case() {  # $1 = attacker serial, $2 = target serial
    local atk="$1" tgt="$2" atk_ip tgt_ip log ok_cut=0 ok_restore=0 i

    atk_ip=$(dev_ip "$atk"); tgt_ip=$(dev_ip "$tgt")
    step "attacker $atk ($atk_ip)  ->  target $tgt ($tgt_ip)"

    [ -n "$atk_ip" ] && [ -n "$tgt_ip" ] || { fail "could not read IPs"; return 1; }
    [ "$atk_ip" = "$tgt_ip" ] && { fail "both phones have the same IP"; return 1; }

    step "baseline: target must reach the gateway"
    if ping_gw "$tgt"; then pass "target online before the test"; else
        fail "target is already offline - fix that first"; return 1; fi

    step "starting Netwar on the attacker (--only $tgt_ip --solo)"
    kill_daemon "$atk"
    log=/data/local/tmp/nc_test.log
    adb -s "$atk" shell "su -c 'nohup $PY $TOOL --only $tgt_ip --solo --no-ui > $log 2>&1 &'" >/dev/null 2>&1
    sleep 8

    for i in 1 2 3; do
        if ! ping_gw "$tgt"; then ok_cut=$((ok_cut+1)); fi
        sleep 1
    done
    if [ "$ok_cut" -ge 2 ]; then pass "target lost the gateway ($ok_cut/3 probes)"; else
        fail "target still online ($ok_cut/3 blocked)"
        adb -s "$atk" shell "su -c 'tail -20 $log'" 2>/dev/null
        kill_daemon "$atk"; return 1
    fi

    step "restoring"
    kill_daemon "$atk"
    sleep 4
    for i in 1 2 3; do
        if ping_gw "$tgt"; then ok_restore=$((ok_restore+1)); fi
        sleep 1
    done
    if [ "$ok_restore" -ge 2 ]; then pass "target recovered ($ok_restore/3 probes)"; else
        fail "target did not recover ($ok_restore/3)"
        adb -s "$atk" shell "su -c 'cat /proc/sys/net/ipv4/ip_forward'"
        return 1
    fi
    return 0
}

echo "Netwar pair test"
run_case "$A" "$B" || echo "case A->B had problems"
run_case "$B" "$A" || echo "case B->A had problems"
step "done - check /data/local/tmp/nc_test.log on each phone for details"
