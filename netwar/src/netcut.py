#!/usr/bin/env python3
import os
import sys
_here = os.path.dirname(os.path.abspath(__file__))
os.execv(sys.executable, [sys.executable,
                          os.path.join(_here, "netwar.py")] + sys.argv[1:])
