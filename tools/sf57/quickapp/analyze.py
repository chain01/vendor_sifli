#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Analyze matched LVGL and LCD worker events. All timestamps are board monotonic us."""
import argparse
import csv
import json
from pathlib import Path
import re
from statistics import median

ROUTES = {
    'math': ('数学首页', '计算器', '计算器返回', '函数图像'),
    'todo': ('任务列表', '任务详情', '详情返回'),
    'dice': ('骰子首页', '骰子历史'),
}


def read(file):
    label, app, trial = file.stem.split('-')
    rows = json.loads(file.read_text())
    log = file.with_suffix('.log').read_text()
    sigs = re.findall(r'90-point signature=(\w+)', log)
    cuts = [n for n,x in enumerate(rows) if x[1] in (1,2)] + [len(rows)]
    assert len(sigs) == len(ROUTES[app]) == len(cuts) - 1, file
    assert 'PASS ' in log and 'dump_task:' not in log and 'Application::onError' not in log, file
    assert log.count('recoveries=0 failed=0') == len(sigs) and len(rows) < 192
    for k,route in enumerate(ROUTES[app]):
        chunk = rows[cuts[k]:cuts[k+1]]
        start = chunk[0][0]
        def stamps(tag):
            return [t for t,code,arg in chunk if code == tag]
        def total(tag, end=None):
            begins, ends = stamps(tag), stamps(end or tag+1)
            assert len(begins) == len(ends) and all(y >= x for x,y in zip(begins,ends)), file
            return sum(y-x for x,y in zip(begins,ends))
        frames, writes = stamps(17), stamps(19)
        assert frames and len(frames) == len(stamps(18)) == len(writes), file
        assert all(arg == 0 for t,code,arg in chunk if code == 19)
        assert all(arg > 0 for t,code,arg in chunk if code == 17)
        assert all(t < w for t,w in zip(frames,writes))
        if label == 'raw':
            assert not stamps(11)
        else:
            assert not stamps(9), (file, route, stamps(9))
        if '返回' not in route:
            assert stamps(9) or stamps(11), (file, route)
        # render and LCD transfer overlap. Use render start -> last blit completion.
        r = dict(first=writes[0]-start, settled=writes[-1]-start, before_draw=frames[0]-start,
                 draw_first=writes[0]-frames[0], after_first=writes[-1]-writes[0],
                 compile=total(9), decode=total(11), module_eval=total(13),
                 bundle=total(23), css=total(21), create_inclusive=total(7),
                 refresh_callbacks=total(15), render_submit=total(17), draw_all=total(17,19))
        yield dict(build=label, route=route, trial=int(trial), panel=sigs[k],
                   frames=len(writes), pixels=sum(a for t,c,a in chunk if c==18),
                   js_bytes=sum(a for t,c,a in chunk if c in (9,11)),
                   **{name: val/1000 for name,val in r.items()})


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder',type=Path)
    parser.add_argument('--csv',type=Path)
    args=parser.parse_args()
    samples=[row for f in sorted(args.folder.glob('*-*-*.json')) if f.stem.split('-')[1] in ROUTES
             for row in read(f)]
    if not samples:
        parser.error("No timed .json and .log pairs found")
    if args.csv:
        with args.csv.open('w', newline='', encoding='utf-8-sig') as f:
            w=csv.DictWriter(f, fieldnames=list(samples[0]), lineterminator='\n')
            w.writeheader()
            w.writerows(samples)
    print('route / build   n    first settled  js_load css  bundle  pre-draw  draw1  tail  frames')
    for names in ROUTES.values():
        for route in names:
            group=[r for r in samples if r['route']==route]
            assert len(set(r['panel'] for r in group)) <= 1, route
            for build in ('raw','jsc','fast'):
                sub=[r for r in group if r['build']==build]
                if not sub: continue
                def med(key): return median(row[key] for row in sub)
                print(f"{route:5s} {build:5s} {len(sub)} {med('first'):7.1f} {med('settled'):7.1f}",
                      f"{med('compile')+med('decode'):6.1f} {med('css'):6.1f} {med('bundle'):5.1f}",
                      f"{med('before_draw'):7.1f} {med('draw_first'):6.1f} {med('after_first'):6.1f}",
                      sorted(set(r['frames'] for r in sub)))


if __name__=='__main__':
    main()
