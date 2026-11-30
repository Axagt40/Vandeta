#!/usr/bin/env bash
# ===========================================================================
#  provision.sh - set Netwar up on a rooted Termux phone, over adb.
#
#      ./provision.sh <serial>            full install / repair
#      ./provision.sh <serial> --update   just push the latest netwar.py
#
#  Handles both 64-bit and 32-bit phones: if the phone's own `pkg install`
#  cannot reach the Termux mirrors (common on odd Wi-Fi), it fetches the
#  matching package closure here and installs it with dpkg instead.
#
#  Safe to re-run. Works for any LineageOS 20.1 / Android 13 device.
# ===========================================================================
set -u

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
S="${1:?usage: provision.sh <adb-serial> [--update]}"
MODE="${2:-full}"

PY=/data/data/com.termux/files/usr/bin/python3
H=/data/data/com.termux/files/home

say()  { printf '\033[1;36m[provision]\033[0m %s\n' "$*"; }
ok()   { printf '\033[1;32m[  ok  ]\033[0m %s\n' "$*"; }
warn() { printf '\033[1;33m[ warn ]\033[0m %s\n' "$*"; }
die()  { printf '\033[1;31m[ fail ]\033[0m %s\n' "$*" >&2; exit 1; }

d() { adb -s "$S" shell "$@" 2>/dev/null | tr -d '\r'; }

adb -s "$S" get-state >/dev/null 2>&1 || die "device $S not available to adb"

# ---------------------------------------------------------------- wait boot -
say "waiting for the device to finish booting"
for _ in $(seq 1 40); do
    [ "$(d getprop sys.boot_completed)" = "1" ] && break
    sleep 3
done
[ "$(d getprop sys.boot_completed)" = "1" ] || die "device did not finish booting"

MODEL=$(d getprop ro.product.model)
ABI=$(d getprop ro.product.cpu.abi)
case "$ABI" in
    arm64*)   DEBARCH=aarch64 ;;
    armeabi*) DEBARCH=arm ;;
    *)        die "unsupported abi: $ABI" ;;
esac
UID_T=$(d "pm list packages -U" | grep 'package:com.termux ' | sed 's/.*uid://')
[ -n "${UID_T:-}" ] || die "Termux is not installed on $MODEL"
ok "$MODEL  abi=$ABI  packages=$DEBARCH  termux uid=$UID_T"

# ------------------------------------------------------------------- stage --
say "staging files"
adb -s "$S" push "$HERE/netwar.py"               /data/local/tmp/netwar.py       >/dev/null
adb -s "$S" push "$HERE/setup.sh"                /data/local/tmp/setup.sh        >/dev/null
adb -s "$S" push "$HERE/tools/run_setup.sh"      /data/local/tmp/run_setup.sh    >/dev/null
adb -s "$S" push "$HERE/tools/dpkg_install.sh"   /data/local/tmp/dpkg_install.sh >/dev/null
adb -s "$S" shell "su -c 'mkdir -p $H/netwar; cp /data/local/tmp/netwar.py /data/local/tmp/setup.sh $H/netwar/; cp /data/local/tmp/run_setup.sh $H/run-setup.sh; cp /data/local/tmp/dpkg_install.sh $H/dpkg-install.sh; chmod 755 $H/run-setup.sh $H/dpkg-install.sh; chown -R $UID_T:$UID_T $H/netwar $H/run-setup.sh $H/dpkg-install.sh'"

# --------------------------------------------------------------- widget apk -
if [ -f "$HERE/tools/termux-widget.apk" ]; then
    if ! d "pm list packages" | grep -q com.termux.widget; then
        say "installing Termux:Widget"
        adb -s "$S" install -r "$HERE/tools/termux-widget.apk" >/dev/null 2>&1 \
            && ok "Termux:Widget installed" || warn "widget apk install failed"
    else
        ok "Termux:Widget already installed"
    fi
fi

if [ "$MODE" = "--update" ]; then
    say "update mode: pushing netwar.py only"
    adb -s "$S" shell "su -c 'cp $H/netwar/netwar.py /data/data/com.termux/files/usr/bin/netwar.py; chown $UID_T:$UID_T /data/data/com.termux/files/usr/bin/netwar.py; chmod 755 /data/data/com.termux/files/usr/bin/netwar.py; restorecon /data/data/com.termux/files/usr/bin/netwar.py'"
    ok "$(d "su -c '$PY /data/data/com.termux/files/usr/bin/netwar.py --version'")"
    exit 0
fi

# ------------------------------------------------------------------ python --
have_python() { adb -s "$S" shell "su -c 'test -x $PY && echo yes'" 2>/dev/null | grep -q yes; }

if have_python; then
    ok "python3 already present"
else
    say "running setup.sh (it will try pkg install python)"
    adb -s "$S" shell "su -c 'su $UID_T -c $H/run-setup.sh'" 2>&1 | grep -E '^\[|Error' | tail -8
fi

if ! have_python; then
    warn "the phone cannot reach the Termux mirrors - installing packages from here"
    ( cd "$HERE" && rm -rf tmp/debs && python3 tools/getdebs.py "$DEBARCH" ) \
        || die "could not fetch the $DEBARCH package closure"
    adb -s "$S" push "$HERE/tmp/debs" /data/local/tmp/ >/dev/null
    adb -s "$S" shell "su -c 'rm -rf $H/debs; cp -r /data/local/tmp/debs $H/debs; chown -R $UID_T:$UID_T $H/debs'"
    adb -s "$S" shell "su -c 'su $UID_T -c $H/dpkg-install.sh'" 2>&1 | tail -6
fi
have_python || die "python3 is still missing - inspect the output above"
ok "python3 ready"

# ------------------------------------------------------- Netwar + shortcuts --
say "installing Netwar"
adb -s "$S" shell "su -c 'su $UID_T -c $H/run-setup.sh'" 2>&1 \
    | grep -E 'installed|shortcuts|self-test|warn|fail' | tail -8

# ---------------------------------------------------------------- verify ----
say "verifying"
VER=$(d "su -c '$PY /data/data/com.termux/files/usr/bin/netwar.py --version'")
[ -n "$VER" ] || die "Netwar does not run"
ok "version: $VER"
SHORTCUTS=$(d "su -c 'ls $H/.shortcuts 2>/dev/null | wc -l'")
ok "widget shortcuts: ${SHORTCUTS:-0}"
SA=$(d "su -c 'cat /proc/sys/net/ipv4/ip_forward'")
ok "ip_forward=$SA"

say "done. On the phone: long-press home -> Widgets -> Termux:Widget,"
say "then drop NETWAR READY / START / STOP."
