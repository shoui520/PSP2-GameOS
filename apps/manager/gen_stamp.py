#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 shoui520
import hashlib
import sys

out_path = sys.argv[1]
h = hashlib.sha256()
for path in sys.argv[2:]:
    with open(path, "rb") as f:
        h.update(f.read())
with open(out_path, "w", encoding="utf-8") as f:
    f.write(h.hexdigest() + "\n")
