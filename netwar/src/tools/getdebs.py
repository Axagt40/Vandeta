"""Download the Termux package closure for `python` for one architecture.

Used by provision.sh when the phone cannot reach the Termux mirrors itself
(32-bit phones in particular have no Packages.xz, only Packages.gz).

    python3 tools/getdebs.py arm      -> ./tmp/debs/*.deb
"""
import gzip
import lzma
import os
import re
import sys
import urllib.request

BASE = "https://packages.termux.dev/apt/termux-main"


def fetch_index(arch):
    for ext in ("xz", "gz"):
        url = "%s/dists/stable/main/binary-%s/Packages.%s" % (BASE, arch, ext)
        try:
            data = urllib.request.urlopen(url, timeout=90).read()
            print("# index: %s" % ext)
            return lzma.decompress(data) if ext == "xz" else gzip.decompress(data)
        except Exception as e:
            print("# %s unusable: %s" % (ext, e))
    raise SystemExit("no package index for arch=%s" % arch)


def parse(raw):
    pkgs = {}
    for blk in raw.decode().split("\n\n"):
        d = {}
        for line in blk.splitlines():
            if ":" in line and not line.startswith((" ", "\t")):
                k, v = line.split(":", 1)
                d[k] = v.strip()
        if "Package" in d:
            pkgs[d["Package"]] = d
    return pkgs


def closure(pkgs, root):
    order = []

    def walk(n):
        if n in order or n not in pkgs:
            return
        order.append(n)
        for dep in pkgs[n].get("Depends", "").split(","):
            nm = re.sub(r"\s*\(.*?\)", "", dep.split("|")[0]).strip()
            if nm:
                walk(nm)

    walk(root)
    return order


def main():
    arch = sys.argv[1] if len(sys.argv) > 1 else "aarch64"
    pkgs = parse(fetch_index(arch))
    os.makedirs("tmp/debs", exist_ok=True)
    for name in closure(pkgs, "python"):
        fn = pkgs[name]["Filename"]
        out = os.path.join("tmp/debs", fn.split("/")[-1])
        if not os.path.exists(out) or os.path.getsize(out) == 0:
            urllib.request.urlretrieve("%s/%s" % (BASE, fn), out)
        print("%-26s %-16s %s" % (name, pkgs[name]["Version"],
                                  os.path.basename(out)))
    print("# %d packages in tmp/debs" % len(os.listdir("tmp/debs")))


if __name__ == "__main__":
    main()
