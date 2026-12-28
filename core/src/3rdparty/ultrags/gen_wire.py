# SPDX-License-Identifier: GPL-2.0-or-later
# Writes generated/ug_wire.h from the upstream tools/ultrags/wire-schema.json (the C header output of the upstream
# tools/ultrags/gen-wire.mjs, without running it). The schema is read as data only.
# Usage: python3 -I gen_wire.py <picogus>/tools/ultrags/wire-schema.json generated/ug_wire.h
import json,re,sys
s=json.load(open(sys.argv[1]))
def num(v): return v if isinstance(v,int) else int(v,0)
def cnum(v): return '0x%X'%v if v>9 else str(v)
TS={'u8':1,'u16':2,'u24le':3,'u32':4,'u64':8}
cache={}
def fsize(f):
    t=f['type']
    if t in TS: return TS[t]
    if t.startswith('bytes:'): return int(t[6:])
    if t.startswith('struct:'): return ssize(t[7:])['size']
    if t.startswith('array:'):
        _,n,n2=t.split(':'); return int(n)*ssize(n2)['size']
    if t.startswith('varray:'): return 0
    raise SystemExit('type '+t)
def ssize(name):
    if name in cache: return cache[name]
    st=s['structs'][name]; off=0; fields=[]
    for f in st.get('fields',[]):
        sz=fsize(f); fields.append((f,off,sz)); off+=sz
    r={'vsize':off,'size':off-sum(sz for f,_,sz in fields if f.get('verifiedOnly')),'fields':fields,
       'varray':any(f['type'].startswith('varray:') for f,_,_ in fields)}
    cache[name]=r; return r
H=['/* SPDX-License-Identifier: GPL-2.0-or-later',
 ' * Derived from tools/ultrags/wire-schema.json of the upstream tree (see ../VENDORED.md), with the same',
 ' * output as its generator tools/ultrags/gen-wire.mjs for the C header.',
 ' * Ultra GS EXT wire protocol per ultra-gs.md v%s. DO NOT EDIT. */'%s['meta']['specVersion'],
 '#ifndef UG_WIRE_H','#define UG_WIRE_H','','#include <stdint.h>','',
 '#ifdef __cplusplus','#define UG_STATIC_ASSERT static_assert','#else','#define UG_STATIC_ASSERT _Static_assert','#endif','']
seen=set()
def e(n,v):
    assert n not in seen,n; seen.add(n); H.append('#define %s %s'%(n,cnum(v)))
def sec(t): H.extend(['',  '/* %s */'%t])
H.append('/* limits */')
for k,v in s['limits'].items(): e('UG_'+k,num(v['value']))
sec('mode/api')
for k,v in s['modes'].items(): e('UG_'+k,num(v['value']))
sec('X_STATUS bit masks')
for k,v in s['xStatus'].items(): e('UG_XS_'+k,1<<v['bit'])
sec('X_CONTROL values')
for k,v in s['xControl'].items(): e('UG_XC_'+k,num(v['value']))
sec('transport field values')
for k,v in s['transport'].items(): e('UG_TRANSPORT_'+k,num(v['value']))
sec('error/status codes (response byte 0, X_ERROR, GS_ERROR mapping)')
for x in s['errors']: e('UG_ERR_'+x['name'],num(x['value']))
sec('object kinds / states')
for x in s['objects']['kinds']: e('UG_KIND_'+x['name'],x['value'])
for x in s['objects']['states']: e('UG_STATE_'+x['name'],x['value'])
sec('register offsets within BASE window')
for r in s['registers']: e('UG_REG_'+r['name'],num(r['off']))
sec('config ports/selectors (shared PicoGUS protocol4)')
for k,v in s['configPorts'].items():
    if k!='selectors': e('UG_CFG_'+k,num(v['value']))
for k,v in s['configPorts']['selectors'].items(): e('UG_CFG_SEL_'+k,num(v['value']))
sec('EXT opcodes')
for o in s['opcodes']: e('UG_OP_'+o['name'],num(o['hex']))
sec('GS (legacy profile) commands')
for g in s['gsCommands']: e('UG_GS_'+g['name'],num(g['hex']))
sec('CRC-32/ISO-HDLC parameters')
e('UG_CRC_POLY',num(s['crc']['poly']));e('UG_CRC_INIT',num(s['crc']['init']));e('UG_CRC_XOROUT',num(s['crc']['xorout']))
e('UG_FRAME_CRC_BIT',0x80);e('UG_MAX_FRAME',s['limits']['MAX_PAYLOAD']['value']+6)
sec('per-opcode payload lengths: _LEN=FAST, _VLEN=VERIFIED')
def lens(o,d):
    st=o.get(d+'Struct')
    if st: r=ssize(st); return r['size'],r['vsize']
    fs=o.get(d,[]); n=sum(fsize(f) for f in fs); return n, n+sum(fsize(f) for f in fs if f.get('verifiedOnly'))
for o in s['opcodes']:
    for d,D in (('req','REQ'),('resp','RESP')):
        a,b=lens(o,d); e('UG_OP_%s_%s_LEN'%(o['name'],D),a)
        if a!=b: e('UG_OP_%s_%s_VLEN'%(o['name'],D),b)
H+=['','/* payload struct offsets/sizes (packed, LE) */','#pragma pack(push,1)','']
ct={'u8':'uint8_t','u16':'uint16_t','u24le':'uint8_t','u32':'uint32_t','u64':'uint64_t'}
for name in s['structs']:
    st=ssize(name); up=name.upper(); e('UG_%s_LEN'%up,st['size'])
    if st['vsize']!=st['size']: e('UG_%s_VLEN'%up,st['vsize'])
    H.append('typedef struct {')
    for f,off,sz in st['fields']:
        e('UG_%s_%s_OFF'%(up,f['name'].upper()),off); t=f['type']; suf=''
        if t in ct: c=ct[t]; suf='[3]' if t=='u24le' else ''
        elif t.startswith('bytes:'): c='uint8_t'; suf='[%s]'%t[6:]
        elif t.startswith('struct:'): c='ug_%s_t'%t[7:].lower()
        elif t.startswith('array:'): _,n,n2=t.split(':'); c='ug_%s_t'%n2.lower(); suf='[%s]'%n
        elif t.startswith('varray:'): c='ug_%s_t'%t[7:].lower(); suf='[] /* variable */'
        H.append('    %s %s%s;'%(c,f['name'],suf))
    H.append('} ug_%s_t;'%name.lower())
    if not st['varray']: H.append('UG_STATIC_ASSERT(sizeof(ug_%s_t) == %d, "ug_%s_t size");'%(name.lower(),st['vsize'],name.lower()))
    H.append('')
H+=['#pragma pack(pop)','','#endif /* UG_WIRE_H */','']
open(sys.argv[2],'w').write('\n'.join(H))
print(len(H))
