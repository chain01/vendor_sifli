#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Render the measurements as an offline, dependency-free report."""
import csv
import json
from pathlib import Path
import sys

source, target = map(Path, sys.argv[1:])
with source.open(encoding="utf-8-sig",newline="") as f:
    data = [{k: (v if k in ("build","route","panel") else float(v)) for k,v in row.items()}
            for row in csv.DictReader(f)]
assert {r["build"] for r in data} == {"raw","jsc","fast"}
for route in {r["route"] for r in data}:
    assert {r["build"] for r in data if r["route"]==route} == {"raw","jsc","fast"}
    assert len({r["panel"] for r in data if r["route"]==route})==1
payload = json.dumps(data,ensure_ascii=False,separators=(",",":")).replace("<",r"\u003c")
target.write_text("""<!DOCTYPE html>
<html lang="zh-CN"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>SF57 LCD · 快应用换页耗时</title>
<style>
:root{font-family:system-ui,-apple-system,'PingFang SC',sans-serif;color:#18323b;background:#f4f6f6;--teal:#007a71;--navy:#123540}
*{box-sizing:border-box}body{margin:0;font-variant-numeric:tabular-nums}
main,header>div{width:min(1060px,94%);margin:auto}header{background:var(--navy);color:white;padding:34px 0 38px;border-top:5px solid #50cdb9}
small{font-size:13px;letter-spacing:.04em}header small{color:#88e7d5}h1{margin:8px 0 6px;font-weight:640;font-size:clamp(24px,5vw,38px)}h2{font-size:20px;margin:0 0 10px}
p{font-size:14px;line-height:1.75;color:#48616b;margin:8px 0}header p{color:#c7dadf}section{margin:20px 0;background:white;border:1px solid #d9e4e4;padding:22px 24px;border-radius:12px}
#tabs{display:flex;gap:6px;flex-wrap:wrap;margin:20px 0 12px}
button,select{padding:8px 12px;border:1px solid #d3dfe1;border-radius:7px;font:inherit;font-size:14px;color:inherit;background:white;cursor:pointer}
button:hover,select:hover{background:#f2fbfa}button[aria-pressed=true]{background:#00756d;color:white;border-color:#00756d}
button:focus-visible,select:focus-visible{outline:3px solid #cc8822;outline-offset:2px}
.scroll{overflow-x:auto}table{border-collapse:collapse;width:100%;min-width:680px;text-align:right;white-space:nowrap;font-size:14px}
th,td{padding:12px 9px;border-bottom:1px solid #e4ecee}th{font-size:13px;color:#425f69;background:#f2f6f6;font-weight:600}th:first-child,td:first-child{text-align:left}tr:last-child td{border-bottom:0}td:nth-child(4){color:var(--teal);font-weight:650}
td.bars{width:34%;min-width:150px}i{height:5px;border-radius:1px;display:block;margin:3px 0;background:#a1b2bb}i:nth-child(2){background:#cb873c}i:nth-child(3){background:#008478}
.row{display:flex;justify-content:space-between;align-items:baseline;gap:10px;flex-wrap:wrap}.pos{color:#00756d}.neg{color:#a64e20}
span.dot{display:inline-block;width:9px;height:9px;border-radius:50%;margin:0 5px 0 12px}
label{font-size:14px}summary{cursor:pointer;color:#005f57;font-weight:600}#trials{margin-top:14px}footer{margin:15px 0 32px;color:#5f747d;font-size:12px}
@media(max-width:620px){section{padding:17px 12px}header{padding:20px 0}button{padding:8px}th,td{padding:9px 6px}table{font-size:13px;min-width:490px}th.bars,td.bars{display:none}}
</style>
<header><div><small>SF32LB57 · CO5300 LCD &nbsp; / &nbsp; 390 × 450 &nbsp; / &nbsp; 2026-12-12</small>
<h1>快应用页面加载耗时</h1><p>同一块开发板，同一组操作。三种构建均保留了换页时防止空帧刷屏的处理。</p></div></header>
<main>
<section>
<div class="row"><h2>三组实测对比</h2><small>各组中位数，单位 ms</small></div>
<div id="tabs"></div><p id="explain"></p>
<div class="scroll"><table><thead><tr><th>页面</th><th>原版</th><th>仅预编译</th><th>综合优化</th><th>耗时降幅</th><th class="bars">同列等比例</th></tr></thead><tbody id="compare"></tbody></table></div>
<p><span class="dot" style="background:#a1b2bb"></span>原版 JS <span class="dot" style="background:#cb873c"></span>仅预编译 <span class="dot" style="background:#008478"></span>综合优化，含样式精简、首屏初始化调整及内置字体直接映射</p>
</section>
<section><div class="row"><h2>每次测量的明细</h2><label>查看页面 <select id="choose"></select></label></div>
<p id="note"></p>
<div class="scroll"><table id="trials"><thead><tr><th>组别 / 轮次</th><th>JS 载入</th><th>样式</th><th>绘制前</th><th>首帧绘制</th><th>首帧后</th><th>稳定</th><th>帧数</th></tr></thead><tbody id="detail"></tbody></table></div>
<p>单次稳定耗时等于绘制前、首帧绘制、首帧后三段之和。JS 载入和样式属于绘制前的部分工作，各列中位数不能直接相加。</p>
</section>
<section><details open><summary>计时口径与限制</summary>
<p>冷启动从开机菜单调用 vapp 开始，页面切换从 LVGL 接收合成触摸释放开始。函数图像每轮在从计算器返回后首次打开。每轮重启，使用板上单调时钟，记录在内存中，待页面稳定后读取。每一组都检查 90 点 LCD RAMRD 签名。</p>
<p>写屏完成以 LCDC 完成最后一块传输为准，包含实际提交等待。绘制和异步传输存在重叠。未计入手指动作、触控芯片轮询或面板扫描发光。测试用诊断固件含相同阶段计时，正式固件去除了记录代码。样本量有限，结果用于比较这组操作。</p>
</details></section>
<footer>SF57 QuickApp · 数据嵌入本文件，可离线查看</footer></main>
<script>
const rows=PAYLOAD, labels={raw:'原版',jsc:'预编译',fast:'综合优化'}, sets=Object.keys(labels)
const metrics={
settled:['稳定显示','计时起点到下一次操作前最后一帧写屏完成。默认展示这一列。'],
first:['首帧','计时起点到第一帧写完。部分页面之后还会补充列表内容或再次更新布局。'],
js:['JS 载入','源码模式统计 JS_Eval 编译，预编译模式统计 JS_ReadObject 解码。冷启动包含 app 与首页模块。返回缓存页时通常为零。'],
css:['样式','记录 loadPageStyle 的用时，包含条件规则处理和相关日志。'],
before_draw:['绘制前','到第一次 RENDER_START，包括模块、页面初始化、控件创建、样式、布局及调度。'],
draw_first:['首帧绘制','从第一次 RENDER_START 到该帧最后一块写完，包含与绘制重叠的 LCD 传输。'],
after_first:['首帧后','首帧写完到最后一帧写完，包含等待回调、布局和后续绘制。'],
bundle:['文件读取','记录资源加载函数 Bundle::Load，可能包括查询不存在的字节码文件。']
}
const routes=['数学首页','计算器','函数图像','计算器返回','任务列表','任务详情','详情返回','骰子首页','骰子历史']
const $=id=>document.getElementById(id),fmt=x=>x.toFixed(1)
function median(a){a.sort((a,b)=>a-b);const i=Math.floor(a.length/2);return a.length%2?a[i]:(a[i-1]+a[i])/2}
rows.forEach(r=>r.js=r.compile+r.decode)
function draw(key){
  const lines=routes.map(route=>sets.map(s=>median(rows.filter(r=>r.route===route&&r.build===s).map(r=>r[key]))))
  const max=Math.max(.001,...lines.flat())
  $('explain').textContent=metrics[key][1]
  $('tabs').querySelectorAll('button').forEach(b=>b.setAttribute('aria-pressed',b.value===key))
  $('compare').innerHTML=lines.map((a,i)=>{
    const delta=a[0]?(1-a[2]/a[0])*100:null
    return '<tr><td>'+routes[i]+'</td>'+a.map(v=>'<td>'+fmt(v)+'</td>').join('')+
      '<td class="'+(delta>=0?'pos':'neg')+'">'+(delta===null?'—':fmt(delta)+'%')+'</td>'+
      '<td class="bars">'+a.map(v=>'<i style="width:'+v/max*100+'%"></i>').join('')+'</td></tr>'
  }).join('')
}
function detail(){
  const a=rows.filter(r=>r.route===$('choose').value).sort((a,b)=>sets.indexOf(a.build)-sets.indexOf(b.build)||a.trial-b.trial)
  $('note').textContent='共 '+a.length+' 次记录，三组稳定后面板采样一致，签名 '+a[0].panel+'。'
  $('detail').innerHTML=a.map(r=>'<tr><td>'+labels[r.build]+' / '+r.trial+'</td>'+['js','css','before_draw','draw_first','after_first','settled'].map(k=>'<td>'+fmt(r[k])+'</td>').join('')+'<td>'+r.frames+'</td></tr>').join('')
}
for(const k in metrics){const b=document.createElement('button');b.value=k;b.textContent=metrics[k][0];b.onclick=()=>draw(k);$('tabs').appendChild(b)}
routes.forEach(r=>$('choose').add(new Option(r,r)));$('choose').value='计算器';$('choose').onchange=detail;draw('settled');detail()
</script></html>""".replace('PAYLOAD',payload),encoding="utf-8")
