#!/usr/bin/env python3
#
# Builds the GBK -> Unicode table the text reader uses (res/gbk2uni.bin): for every two byte GBK
# code (lead 0x81..0xFE, trail 0x40..0xFE) the Unicode code point as a little-endian u16, 0 when
# the code is not assigned. 126 * 191 entries (47KB). Bundled compressed in the firmware.
#
# Usage: gbk-table.py <output file>

import struct, sys

out = bytearray()
for lead in range(0x81, 0xFF):
    for trail in range(0x40, 0xFF):
        try:
            c = bytes([lead, trail]).decode("gbk")
            cp = ord(c) if len(c) == 1 and ord(c) <= 0xFFFF else 0
        except UnicodeDecodeError:
            cp = 0
        out += struct.pack("<H", cp)
open(sys.argv[1], "wb").write(out)
