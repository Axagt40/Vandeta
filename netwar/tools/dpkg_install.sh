#!/system/bin/sh
# Install the debs pushed to $HOME/debs as the normal Termux user.
# Needed when the phone cannot reach the Termux mirrors (pkg install fails).
export HOME=/data/data/com.termux/files/home
export PREFIX=/data/data/com.termux/files/usr
export PATH=$PREFIX/bin:$PREFIX/bin/applets:/system/bin
export TMPDIR=$PREFIX/tmp
export LD_PRELOAD=
cd "$HOME" || exit 1
echo "--- dpkg -i ---"
"$PREFIX/bin/dpkg" -i --force-confold --force-confdef "$HOME"/debs/*.deb 2>&1 | tail -10
echo "--- configure -a ---"
"$PREFIX/bin/dpkg" --configure -a --force-confold --force-confdef 2>&1 | tail -4
echo "--- python ---"
"$PREFIX/bin/python3" --version 2>&1
