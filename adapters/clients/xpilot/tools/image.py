# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""image.py OUT: the official program laid out as in memory, for tests/ui_test.c."""
import sys
from xpe import *
open(sys.argv[1],'wb').write(bytes(Img().d))
