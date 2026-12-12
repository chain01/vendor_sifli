#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the SF57 touch map and a compressed RGB565 boot screen."""
import json
from pathlib import Path
import sys
import zlib

from PIL import Image, ImageDraw, ImageFont

FONT = Path(__file__).resolve().parents[4] / 'openvela/boards/vela/resource/font/MiSans-Regular.ttf'
THEMES = {
    'com.dsh.banddict': ('查单词', '离线词典', '#72D9FF', 'dict'),
    'com.vela.game.dice': ('掷骰子', '点数与记录', '#FFB786', 'dice'),
    'com.todolist.watch.demo': ('今日任务', '列表与详情', '#9EDB94', 'todo'),
    'com.fenggu.periodreminder': ('峰谷', '时段倒计时', '#F3B6DE', 'peak'),
    'com.byxz.mathassistant': ('数学助手', '计算与方程', '#C3B3FF', 'calc'),
    'com.example.sf57.bench': ('性能实验室', 'API 与控件', '#57E4C0', 'bench')
}


def draw_menu(root):
    apps = {p.name: json.loads((p/'manifest.json').read_text()) for p in (root/'apps').iterdir()}
    keys = [k for k in THEMES if k in apps and k != 'com.example.sf57.bench']
    keys += sorted(set(apps).difference(THEMES))
    keys.append('com.example.sf57.bench')
    if not 2 <= len(keys) <= 7 or keys[-1] not in apps:
        raise ValueError('Expected a benchmark and 1–6 additional apps')
    scale = 3
    im = Image.new('RGB', (390*scale, 450*scale), '#0B1220')
    pen = ImageDraw.Draw(im)
    def coords(*points):
        return tuple(round(v * scale) for v in points)
    def text(x, y, s, size, color, anchor='lm', weight=0):
        f = ImageFont.truetype(str(FONT), size*scale)
        pen.text(coords(x,y),s,color,font=f,anchor=anchor,stroke_width=weight,stroke_fill=color)
    def box(x,y,w,h,r,c):
        pen.rounded_rectangle(coords(x,y,x+w,y+h), radius=r*scale, fill=c)
    def line(points, c, width=2):
        pen.line(coords(*points),fill=c,width=round(width*scale),joint='curve')
    def icon(kind, y, c):
        ink = '#102237'
        box(29,y-18,36,36,10,c)
        if kind == 'dice':
            for x,z in [(-7,-7),(7,-7),(0,0),(-7,7),(7,7)]:
                pen.ellipse(coords(45+x,y-2+z,49+x,y+2+z),fill=ink)
        elif kind == 'todo':
            for i in [-5,5]:
                line((36,y+i,39,y+i+3,43,y+i-3),ink,2.2)
                line((47,y+i,57,y+i),ink)
        elif kind == 'bench':
            for i,h in enumerate([10,20,15]):
                box(37+8*i,y+10-h,4,h,2,ink)
        elif kind == 'peak':
            line((34,y+6,41,y-7,48,y+4,55,y-4,60,y+5),ink,2.6)
        else:
            text(47,y-1,{'dict':'Aa','date':'日'}.get(kind,'±'),20,ink,'mm',1)
    text(21,33,'快应用',29,'#F4F8FF',weight=1)
    text(368,35,'SF57   /   LCD',16,'#7CDCCF','rm',1)
    rows = []
    for i, k in enumerate(keys):
        label, detail, color, symbol = THEMES.get(k,(apps[k]['name'],'','#C1B7FF','calc'))
        top = 65 + round(344*i/len(keys))
        bottom = 65 + round(344*(i+1)/len(keys))-7
        y = (top+bottom)//2
        box(16, top, 357, bottom-top, 15, '#192538')
        icon(symbol, y, color)
        text(80,y-1,label,22,'#F5F8FF',weight=1)
        text(326,y,detail,16,'#B7C8DE','rm')
        line((345,y-6,351,y,345,y+6),'#A9BDD6',2)
        rows.append(f'{top} {bottom} {k}\n')
    text(195,425,'轻触打开应用     ·     按 RESET 返回',16,'#92A6BF','mm')
    im = im.resize((390,450), Image.Resampling.LANCZOS)
    buf = bytearray()
    for r,g,b in im.get_flattened_data():
        buf += (((r>>3)<<11) | ((g>>2)<<5) | (b>>3)).to_bytes(2,'little')
    (root/'picker.rgb565.z').write_bytes(zlib.compress(buf,9))
    (root/'picker.txt').write_text(''.join(rows))
    im.save(root.parent/'preview.png')
    print(''.join(rows),end='')


if __name__ == '__main__':
    draw_menu(Path(sys.argv[1]))
