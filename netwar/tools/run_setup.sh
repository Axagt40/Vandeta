#!/system/bin/sh
# Run setup.sh as the normal Termux user, with the env that Magisk's su strips.
# Pushed by provision.sh into $HOME/run-setup.sh.
export HOME=/data/data/com.termux/files/home
export PREFIX=/data/data/com.termux/files/usr
export PATH=$PREFIX/bin:$PREFIX/bin/applets:/system/bin
export TMPDIR=$PREFIX/tmp
export LD_PRELOAD=
export TERM=xterm-256color
cd "$HOME" || exit 1
exec "$PREFIX/bin/bash" -lc 'bash "$HOME/netwar/setup.sh"' 2>&1
