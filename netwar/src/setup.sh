#!/data/data/com.termux/files/usr/bin/bash
# ===========================================================================
#  Netwar installer for Termux (rooted or unrooted Android)
#  Educational wireless security testing tool.
#
#  Run once, inside Termux:      bash setup.sh
#  Safe to re-run (updates the tool and the widget shortcuts).
#  Installs everything it needs: python3, tsu (only if there is no su), and
#  the Termux:Widget shortcuts for one-tap READY / START / STOP.
# ===========================================================================
set -u

C_OK='\033[1;32m'; C_WARN='\033[1;33m'; C_ERR='\033[1;31m'; C_INFO='\033[1;36m'; C_OFF='\033[0m'
say()  { printf "${C_INFO}[netwar]${C_OFF} %s\n" "$*"; }
ok()   { printf "${C_OK}[  ok  ]${C_OFF} %s\n" "$*"; }
warn() { printf "${C_WARN}[ warn ]${C_OFF} %s\n" "$*"; }
die()  { printf "${C_ERR}[ fail ]${C_OFF} %s\n" "$*" >&2; exit 1; }

HERE="$(cd "$(dirname "${BASH_SOURCE[0]:-$0}")" 2>/dev/null && pwd)"

[ -d /data/data/com.termux/files/usr ] || die "Not Termux. Install Termux (F-Droid)."
[ "$(id -u)" = "0" ] && die "Run this as the normal Termux user, not root."
[ -f "$HERE/netwar.py" ] || die "netwar.py not found next to setup.sh"
command -v pkg >/dev/null 2>&1 || die "'pkg' missing - reinstall Termux."

# ------------------------------------------------------------------ python -
if command -v python3 >/dev/null 2>&1; then
    ok "python3 present ($(python3 -c 'import sys;print(sys.version.split()[0])' 2>/dev/null))"
else
    say "python3 missing -> installing"
    yes | pkg update >/dev/null 2>&1 || true
    yes | pkg install -y python >/dev/null 2>&1 || yes | pkg install -y python
    if ! command -v python3 >/dev/null 2>&1; then
        # 32-bit (arm) devices: the repo only ships Packages.gz for that arch,
        # so a normal update 404s on Packages.xz. Force gz and retry.
        say "retrying with the gzip package index (32-bit device) ..."
        apt-get -o Acquire::CompressionTypes::Order::=gz -y update >/dev/null 2>&1 || true
        apt-get -o Acquire::CompressionTypes::Order::=gz -y \
                -o Dpkg::Options::=--force-confold install python >/dev/null 2>&1 || true
    fi
    command -v python3 >/dev/null 2>&1 || die "python3 install failed. Run: pkg install python"
    ok "python3 installed"
fi

# -------------------------------------------------------------------- root -
# Note: 'su -c id' can fail purely because Magisk has not granted this app yet,
# so check for the binary rather than a successful escalation here.
# Magisk 27+ keeps su at /debug_ramdisk/su, older builds use /system/bin/su,
# so resolve it once and reuse it for the shortcuts and the self-test.
SU_BIN=""
for cand in /system/bin/su /debug_ramdisk/su /product/bin/su /sbin/su "$(command -v su 2>/dev/null)"; do
    [ -n "$cand" ] && [ -x "$cand" ] && { SU_BIN="$cand"; break; }
done
if [ -n "$SU_BIN" ]; then
    ok "su binary present ($SU_BIN)"
    warn "approve Magisk's superuser prompt for Termux when it appears"
elif command -v tsu >/dev/null 2>&1; then
    ok "root available via tsu"
else
    say "no su binary - installing tsu"
    yes | pkg install -y root-repo >/dev/null 2>&1 || true
    yes | pkg install -y tsu      >/dev/null 2>&1 || true
    if command -v tsu >/dev/null 2>&1 || [ -x /system/bin/su ]; then
        ok "root helper installed"
    else
        warn "no root helper found - ARP poisoning needs root"
        warn "install Magisk/KernelSU, then re-run this script"
    fi
fi

# ----------------------------------------------------------------- install -
say "installing Netwar ..."
mkdir -p "$PREFIX/bin" || die "cannot create $PREFIX/bin"
install -m 0755 "$HERE/netwar.py" "$PREFIX/bin/netwar.py" || die "copy failed"

# Termux has no /usr/bin/env, so '#!/usr/bin/env python3' cannot be executed
# directly. Wrap it in sh instead of rewriting the portable shebang.
# Unquoted heredocs on purpose: $PREFIX is baked in as a literal path now,
# because Magisk's 'su' resets both PATH and PREFIX. Only \$@ stays runtime.
cat > "$PREFIX/bin/netwar" <<NETWAR
#!/data/data/com.termux/files/usr/bin/sh
exec "$PREFIX/bin/python3" "$PREFIX/bin/netwar.py" "\$@"
NETWAR
chmod 0755 "$PREFIX/bin/netwar"

cat > "$PREFIX/bin/netwarctl" <<CTLW
#!/data/data/com.termux/files/usr/bin/sh
exec "$PREFIX/bin/python3" "$PREFIX/bin/netwar.py" ctl "\$@"
CTLW
chmod 0755 "$PREFIX/bin/netwarctl"

# Compatibility: older notes, widgets and wrappers say netcut.
cat > "$PREFIX/bin/netcut" <<NETCUT
#!/data/data/com.termux/files/usr/bin/sh
exec "$PREFIX/bin/python3" "$PREFIX/bin/netwar.py" "\$@"
NETCUT
chmod 0755 "$PREFIX/bin/netcut"

cat > "$PREFIX/bin/netcutctl" <<CTL
#!/data/data/com.termux/files/usr/bin/sh
exec "$PREFIX/bin/python3" "$PREFIX/bin/netwar.py" ctl "\$@"
CTL
chmod 0755 "$PREFIX/bin/netcutctl"

# Old widget buttons run "$PREFIX/bin/netcut.py" directly, so keep the old
# filename as a one-line launcher for the renamed engine.
cat > "$PREFIX/bin/netcut.py" <<'SHIM'
#!/usr/bin/env python3
import os
import sys
_here = os.path.dirname(os.path.abspath(__file__))
os.execv(sys.executable, [sys.executable,
                          os.path.join(_here, "netwar.py")] + sys.argv[1:])
SHIM
chmod 0644 "$PREFIX/bin/netcut.py"
ok "installed $(command -v netwar) and $(command -v netwarctl) (netcut kept as an alias)"

# ------------------------------------------------- widget shortcuts (1 tap) -
# Termux:Widget turns each script in ~/.shortcuts into a home-screen button.
say "creating one-tap shortcuts ..."
mkdir -p "$HOME/.shortcuts"
write_shortcut() {   # name, command
    printf '#!/data/data/com.termux/files/usr/bin/sh\n%s\n' "$2" \
        > "$HOME/.shortcuts/$1"
    chmod 0700 "$HOME/.shortcuts/$1"
}
# Absolute paths, and run through su: Termux:Widget executes the shortcut
# from dash with no Termux environment ($PREFIX would be empty), and the app
# domain is denied exec of python3, so the interpreter must start as root.
# The shortcut finds su itself, because Magisk 27+ has no /system/bin/su.
SU_EXEC='SU=/system/bin/su; [ -x "$SU" ] || SU=/debug_ramdisk/su; [ -x "$SU" ] || SU=/product/bin/su; [ -x "$SU" ] || SU=/sbin/su; [ -x "$SU" ] || SU=su; exec "$SU" -c'
write_shortcut "NETWAR READY" "$SU_EXEC \"$PREFIX/bin/python3 $PREFIX/bin/netwar.py --ready\""
write_shortcut "NETWAR START" "$SU_EXEC \"$PREFIX/bin/python3 $PREFIX/bin/netwar.py --start-all --attach\""
write_shortcut "NETWAR STOP"  "$SU_EXEC \"$PREFIX/bin/python3 $PREFIX/bin/netwar.py --stop\""
# Unrooted phones cannot cut, but they still join the lobby as a sensor and
# publish the hosts they find. No su here: this one is meant to run as the
# Termux user (Shizuku/rish works too, from a shell).
write_shortcut "NETWAR SENSOR" "$PREFIX/bin/python3 $PREFIX/bin/netwar.py --ready --sensor"
ok "shortcuts: ~/.shortcuts/{NETWAR READY,NETWAR START,NETWAR STOP,NETWAR SENSOR}"

# A phone may already have an old NETCUT button on its home screen. That file
# pointed at a $PREFIX path, which is empty when Termux:Widget runs it from
# dash. Point it at the same working command so the placed button comes back
# to life instead of staying dead.
for _a in READY START STOP; do
    if [ -f "$HOME/.shortcuts/NETCUT $_a" ]; then
        cp "$HOME/.shortcuts/NETWAR $_a" "$HOME/.shortcuts/NETCUT $_a"
        chmod 0700 "$HOME/.shortcuts/NETCUT $_a"
    fi
done

if ! pm list packages 2>/dev/null | grep -q com.termux.widget; then
    warn "Termux:Widget is not installed - the shortcuts exist but cannot be"
    warn "placed on the home screen until the addon is installed."
    warn "Get it from F-Droid: Termux:Widget (same signing key as Termux)."
else
    ok "Termux:Widget present"
fi

# ---------------------------------------------------------------- selftest -
say "running read-only self-test ..."
SELF_OUT="${TMPDIR:-/data/data/com.termux/files/usr/tmp}/netwar-selftest.$$"
# run through the wrapper (not 'python3 netcut'), and through su so the raw
# socket test is meaningful; keep the real exit status out of the pipe
if [ -n "$SU_BIN" ]; then
    timeout 90 "$SU_BIN" -c "$PREFIX/bin/netwar --selftest" >"$SELF_OUT" 2>&1
    SELF_RC=$?
elif command -v tsu >/dev/null 2>&1; then
    timeout 90 tsu -c "$PREFIX/bin/netwar --selftest" >"$SELF_OUT" 2>&1
    SELF_RC=$?
else
    timeout 90 "$PREFIX/bin/netwar" --selftest >"$SELF_OUT" 2>&1
    SELF_RC=$?
fi
sed 's/^/    /' "$SELF_OUT" 2>/dev/null
rm -f "$SELF_OUT"
if [ "$SELF_RC" = "0" ]; then
    ok "self-test passed"
else
    warn "self-test incomplete (rc=$SELF_RC) - Wi-Fi off, wrong iface, or AP isolation"
fi

cat <<EOF

$(printf "${C_OK}ready.${C_OFF}")   One-tap flow:

   1. long-press the home screen -> Widgets -> Termux:Widget
   2. drop three buttons: NETWAR READY, NETWAR START, NETWAR STOP
   3. tap READY on every phone you want in the attack
        -> each phone shows the lobby and how many targets it will take
   4. tap START on any one of them
        -> every ready phone starts at the same moment with that split

   CLI equivalents:  netwar --ready | --start-all | --stop | --status

 keep Termux alive:  Termux notification -> "Acquire wakelock"
EOF
