# SPDX-License-Identifier: Apache-2.0
"""Compare all entries and the boundaries between all 26 SF57 word files."""
from pathlib import Path
import sys
import zipfile
import json
import re
import string
import bisect

root = Path(sys.argv[1])
with zipfile.ZipFile(root/'candidates/com.dsh.banddict.debug.1.2.1.rpk') as z:
    js = z.read('pages/index/index.js').decode()
source = re.search(r'module.exports = ("a\|.*");', js)[1]
rows = json.loads(re.sub(r'\\x([0-9a-fA-F]{2})', lambda m:'\\u00'+m[1],source)).splitlines()
keys = [r.split('|')[0] for r in rows]
assert len(rows) == 6530
found = []
for c in string.ascii_lowercase:
    chunk = (root/'bundle/apps/com.dsh.banddict/common'/f'{c}.txt').read_text().splitlines()
    names = [r.split('|')[0] for r in chunk]
    for probe in [c,c+'z'*23]:
        a, b = bisect.bisect_left(keys,probe), bisect.bisect_left(names,probe)
        assert keys[max(a-1,0):a+1] == names[max(b-1,0):b+1]
    found.extend(r for r in chunk if r[0]==c)
assert rows == found
print('PASS all 6530 dictionary entries and 52 prefix boundaries')
