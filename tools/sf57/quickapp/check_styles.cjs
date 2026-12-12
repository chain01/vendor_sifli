// SPDX-License-Identifier: Apache-2.0
const fs = require('node:fs'), path = require('node:path'), assert = require('assert').strict;
const tools=path.resolve(process.argv[2], 'offline/node_modules');
const acorn = require(path.join(tools, 'acorn'));
const walk = require(path.join(tools, 'acorn-walk'));
const json5 = require(path.join(tools, 'json5'));
const d = path.resolve(process.argv[3], 'apps');
const dest = path.resolve(process.argv[4], 'apps');
function parse(p) {
  const js = fs.readFileSync(p, 'utf8'), tree = acorn.parse(js,{ecmaVersion:'latest',sourceType:'module'});
  let arr = null;
  walk.simple(tree, {ArrayExpression(n){
    if(!n.elements.length || n.elements[0]?.type !== 'ArrayExpression') return;
    const first = n.elements[0].elements;
    if(first.length<2 || first.at(-1).type!=='ObjectExpression' || first.at(-2).type!=='ArrayExpression') return;
    if(first.at(-2).elements[0]?.type!=='ArrayExpression')return;
    assert(!arr);
    arr=n;
  }});
  assert(arr,p);
  const text = js.slice(arr.start,arr.end);
  const style = json5.parse(text);
  const classes=new Set();
  walk.simple(tree,{Property(n) {
    if (n.key.name!=='classList') return;
    walk.simple(n.value, {Literal(m) {if(typeof m.value==='string') m.value.split(/\s+/).forEach(c=>classes.add(c))}});
  }});
  for(const c of ['t-key','t-key-sm']) if(js.slice(arr.end).includes(JSON.stringify(c))) classes.add(c);
  return {classes,style, rest:js.slice(0,arr.start)+js.slice(arr.end), size:Buffer.byteLength(js)};
}
function matches([condition,...rest]) {
  if(Array.isArray(condition)) return true;
  assert(condition.condition);
  const s=condition.condition;
  if (s==='screen and (aspect-ratio < 0.5)' || s==='screen and (aspect-ratio >= 1)' ||
      s==='screen and (shape:circle)' || s==='screen and (width:212)') return false;
  assert(/^screen and \(aspect-ratio >=? 0\.5\) and \(aspect-ratio < 1\)$/.test(s),s);
  return true;
}
function used(classes,r) {
  const selectors=r.at(-2);
  return selectors.some(([type,name])=> type !== 0 || classes.has(name));
}
for(const pkg of ['com.byxz.mathassistant','com.vela.game.dice','com.todolist.watch.demo']) {
  for(const file of fs.readdirSync(d+'/'+pkg+'/pages',{recursive:true}).filter(n=>n.endsWith('.js'))) {
    const key = pkg+'/pages/'+file;
    const before=parse(d+'/'+key), after=parse(dest+'/'+key);
    assert.deepEqual(before.classes, after.classes);
    let kept = before.style.filter(matches);
    if (pkg.includes('mathassistant')) {
      kept = kept.filter(r => after.style.some(a=>JSON.stringify(a)===JSON.stringify(r)) || used(before.classes,r));
    }
    assert.deepEqual(kept,after.style);
    console.log('PASS',file, before.size,'->',after.size,'styles',before.style.length,'->',after.style.length)
  }
}
