# SPDX-License-Identifier: Apache-2.0
import hashlib, json, shlex, subprocess, sys, re
entry = next(r for r in json.load(open(sys.argv[1])) if r['file'].endswith('/quickjs.c'))
target = shlex.split(entry['command'])
target = target[:target.index('-o')] + [entry['file']]
host = ['cc', '-std=gnu11','-include','sys/types.h','-DCONFIG_VERSION="2020-11-08"',entry['file']]
def get_defs(command):
    cwd=entry['directory']
    text = subprocess.check_output([*command,'-E','-P'],cwd=cwd,text=True)
    macros = subprocess.check_output([*command,'-E','-dM'],cwd=cwd,text=True)
    macros = sorted(re.findall(r'^#define (?:CONFIG_BIGNUM|CONFIG_ATOMICS|SHORT_OPCODES|CONFIG_VERSION|BC_BASE_VERSION|BC_OPTIMIZED_VERSION|BC_VERSION|JS_(?:READ|WRITE)_OBJ_BYTECODE|JS_EVAL_(?:TYPE_MODULE|FLAG_COMPILE_ONLY))\b.*$',macros,re.M))
    index = text.index('__JS_ATOM_NULL =')
    end = text.index('OP_TEMP_END,',index)
    body = re.sub(r'\s+','',text[index:end])
    return '\n'.join(macros)+'\n'+body
h,t=get_defs(host),get_defs(target)
assert h == t
print(h.rsplit('\n',1)[0])
print('PASS same QuickJS atoms, opcodes and bytecode constants in compiler and SF57',hashlib.sha256(h.encode()).hexdigest())
