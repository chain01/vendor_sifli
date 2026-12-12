#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Prepare a local SF57 gallery build. Originals in upstream/ and candidates/ are read-only."""
from pathlib import Path
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tempfile

from menu import draw_menu
from worddata import split_dictionary

ROOT = Path(__file__).resolve().parents[3]
BOARD = ROOT/'boards/sf32lb57x/sf32lb57-lcd_n16r16_qspi'
if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "--optimize-lcd"):
    raise SystemExit("Usage: prepare.py WORK_DIR [--optimize-lcd]")
D = Path(sys.argv[1]).resolve()
TOOLS = D/'offline/node_modules/.bin'
MATH = D/'candidates/byxz-mathassistant'
UPSTREAM = D/'upstream'
DICT = D/'candidates/com.dsh.banddict.debug.1.2.1.rpk'
if hashlib.sha256(DICT.read_bytes()).hexdigest() != '2273eeffbdebdb6ca2d6106937cd536c3c8f647586bb6aac97f3ceccfd0d3fe4':
    raise ValueError('Unexpected dictionary package')


def adjust_math(src):
    # This LCD profile has no system.vibrator. Keep all five routes.
    mf = src/'manifest.json'
    config = json.loads(mf.read_text())
    config['features'] = [f for f in config['features'] if f['name'] != 'system.vibrator']
    mf.write_text(json.dumps(config, ensure_ascii=False, indent=2))
    storage = src/'common/core/util.js'
    storage.write_text(storage.read_text().replace('    key: key,', '    key: key,\n    complete() {},'))
    app = src/'app.ux'
    s = app.read_text().replace("import vibrator from '@system.vibrator'", '')
    s = re.sub(r"    loadKey\('ma_vib'.*\n", "", s).replace('let n = 3', 'let n = 2')
    s = s.replace('vib: true', 'vib: false').replace('vibrationEnabled: true','vibrationEnabled: false')
    s = re.sub(r'  tap\(\) \{.*?\n  \},', '  tap() {},', s, flags=re.S)
    s = s.replace('top: 30, bottom: 32, side: 18','top: 5, bottom: 5, side: 18')
    app.write_text(s)
    # Use the LCD preset immediately, including before storage returns ma_pad.
    # Otherwise a fast first paint uses the upstream 30/32 px margins.
    for page in src.rglob('*.ux'):
        text = page.read_text().replace('padTop: 30,', 'padTop: 5,')
        page.write_text(text.replace('padBottom: 32,', 'padBottom: 5,'))
    calc = src/'pages/calc/calc.ux'
    s = calc.read_text()
    sync = s[s.index('  syncPad()'):s.index('  onInit()')]
    # The upstream sinh key is wired to sin(). Avoid returning an incorrect answer.
    s = s.replace(", ['sinh', 'fx']", '')
    # MiSans-Regular on the board has the angle quotes but not the triangles.
    calc.write_text(s.replace("label: k,", "label: k === '◀' ? '‹' : k === '▶' ? '›' : k,"))
    for name in ('home','about'):
        f = src/f'pages/{name}/{name}.ux'
        s = f.read_text().replace('  onShow() {',sync+'  onShow() {')
        s = s.replace(" · 震动{{vib ? '开' : '关'}}", '').replace('上下各留 30/32px','上下各留 5px')
        if name == 'about':
            start = s.rindex('<div class="row">', 0, s.index('按键震动'))
            s = s[:start]+s[s.index('<div class="row">',s.index('按键震动')):]
            s = s.replace('    this.sync()\n  },\n\n  back()', '    this.syncPad()\n    this.sync()\n  },\n\n  back()')
        f.write_text(s)


def add_app(src, license_file, apps, compact=True):
    pkg = json.loads((src/'manifest.json').read_text())['package']
    dest = apps/pkg
    # The unpacked JS runtime does not use RPK signing metadata. The original
    # archives are retained unchanged, including their original signatures.
    shutil.copytree(src, dest, ignore=shutil.ignore_patterns('CERT'))
    shutil.copyfile(license_file, dest/'LICENSE')
    with (dest/'META-INF/build.txt').open('a') as f:
        f.write('\nprotobuf=false\n')
    if compact:
        for js in dest.rglob('*.js'):
            out = subprocess.check_output([TOOLS/'terser', js, '--module', '--mangle'])
            js.write_bytes(out)
    print(pkg, sum(p.stat().st_size for p in dest.rglob('*') if p.is_file()))


with tempfile.TemporaryDirectory(dir=D) as tmp:
    work = Path(tmp)
    (work/'node_modules').symlink_to(TOOLS.parent, target_is_directory=True)
    apps = work/'bundle/apps'
    apps.mkdir(parents=True)
    bench = 'com.example.sf57.bench'
    shutil.copytree(BOARD/'quickapp'/bench, apps/bench)
    shutil.unpack_archive(DICT,work/'dict','zip')
    split_dictionary(work/'dict')
    add_app(work/'dict', D/'candidates/xiaomi-band-dict.LICENSE', apps, False)
    for name in ('dice','multi_screen_todolist','math'):
        origin = MATH if name == 'math' else UPSTREAM/'wearable'/name
        project = work/name
        src = project/'src'
        shutil.copytree(origin/'src',src)
        shutil.copyfile(origin/'package.json',project/'package.json')
        if name == 'math':
            adjust_math(src)
        elif name == 'dice':
            index = src/'pages/index/index.ux'
            page = index.read_text().replace("key: 'DICE_HISTORY',", "key: 'DICE_HISTORY',\n      complete() {},")
            index.write_text(page.replace('list: this.history', 'list: JSON.stringify(this.history)'))
            # Show a roll number when the board clock has no valid date.
            history = src/'pages/history/history.ux'
            page = history.read_text().replace('for="{{history}}"','for="{{(idx, item) in history}}"')
            page = page.replace('$item.result', 'item.result')
            if '$item.result' in page or 'item.result' not in page:
                raise ValueError('Dice history must use the local loop variable')
            page = re.sub(r'<text class="date">.*?</text>', '<text class="date">{{item.time.slice(0,4) == "1970" ? "第 " + (history.length - idx) + " 次" : item.time}}</text>', page, flags=re.S)
            history.write_text(page)
            # Only 1..6 and 0-1..0-6 are referenced by the animation.
            for i in range(7,17):
                (src/f'common/{i}.png').unlink()
        elif name == 'multi_screen_todolist':
            # Reserve space for the fixed footer on the shorter LCD.
            task = src/'pages/task/radioMoreThanHalf.css'
            task.write_text(task.read_text().replace('126px','94px').replace('36px','16px')
                            .replace('46px','34px').replace('42px','29px').replace('28px','16px'))
            detail = src/'pages/detail/radioMoreThanHalf.css'
            detail.write_text(detail.read_text().replace('46px','32px').replace('123px','85px')
                              .replace('150px','82px').replace('28px','8px'))
        if "--optimize-lcd" in sys.argv[2:]:
            from lcd_styles import optimize_page
            optimize_page(name, src)
        for file in [*src.rglob('*.ux'),*src.rglob('*.css')]:
            file.write_text(file.read_text().replace('font-weight: bold;', 'font-weight: normal;'))
        with (D/f'{name}-compile.log').open('w') as log:
            subprocess.run([TOOLS/'aiot', 'build'], cwd=project, stdout=log, stderr=subprocess.STDOUT, check=True)
        add_app(project/'build', (MATH if name=='math' else UPSTREAM)/'LICENSE',apps)
        for rpk in (project/'dist').glob('*.rpk'):
            shutil.copyfile(rpk,D/rpk.name)
    draw_menu(work/'bundle')
    shutil.copyfile(work/'preview.png', D/'preview.png')
    # Publish only after a complete build. Preserve any previous output.
    if (D/'bundle').exists():
        (D/'bundle').rename(Path(tempfile.mkdtemp(prefix='previous-', dir=D))/'bundle')
    (work/'bundle').rename(D/'bundle')
