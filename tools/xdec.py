import struct, json
from xfe import raw, SCHEMA
def tagb(n): return raw(n) & 0xff
class R:
    def __init__(s,b,p=0): s.b=b; s.p=p
    def u32(s): v=struct.unpack_from('<I',s.b,s.p)[0]; s.p+=4; return v
    def i32(s): v=struct.unpack_from('<i',s.b,s.p)[0]; s.p+=4; return v
    def f32(s): v=struct.unpack_from('<f',s.b,s.p)[0]; s.p+=4; return v
    def u8(s): v=s.b[s.p]; s.p+=1; return v
    def cstr(s): e=s.b.index(b'\0',s.p); v=s.b[s.p:e].decode('latin1'); s.p=e+1; return v
    def wstr(s):
        e=s.p
        while s.b[e:e+2]!=b'\0\0': e+=2
        v=s.b[s.p:e].decode('utf-16-le','replace'); s.p=e+2; return v
def val(r,typ,tagsize):
    if typ=='bool' or typ=='uint8': return r.u8()
    if typ=='float': return r.f32()
    if typ in ('int32','CDefIndex'): return r.i32()
    if typ in ('uint32','CDefString') or typ.startswith('enum'): return r.u32()
    if typ=='CWideString': return r.wstr()
    if typ=='CCharString': return r.cstr()
    if typ.startswith('Vector_CUIStateDef'):
        n=r.u32(); return [fields(r,SCHEMA['CUIStateDef']['fields'],tagsize) for _ in range(n)]
    if typ in ('Vector_int32','Vector_uint32','Vector_float'):
        n=r.u32(); f={'Vector_int32':r.i32,'Vector_uint32':r.u32,'Vector_float':r.f32}[typ]; return [f() for _ in range(n)]
    if typ=='Map_JW4ETableSprites_NUISystem__' or typ=='Map_KK':
        n=r.u32(); return [(r.u32(),r.u32()) for _ in range(n)]
    if typ=='Map_VCCharString__K':
        n=r.u32(); return [(r.cstr(),r.u32()) for _ in range(n)]
    raise ValueError(typ)
def fields(r,flds,tagsize):
    out={}
    for f in flds:
        n=f.get('name')
        if not n: continue
        if tagsize==1:
            if r.p>=len(r.b) or r.b[r.p]!=tagb(n): continue
            r.p+=1
        else:
            if r.b[r.p:r.p+4]!=struct.pack('<I',raw(n)): continue
            r.p+=4
        out[n]=val(r,f['type'],tagsize)
    return out
def decode_xb(payload, stype='CUIDef'):
    r=R(payload); name=r.cstr()
    # prefix up to first tag
    first=tagb('Type'); start=r.p
    while r.b[r.p]!=first: r.p+=1
    prefix=payload[start:r.p]
    d=fields(r,SCHEMA[stype]['fields'],1)
    return name,prefix,d,len(payload)-r.p
def decode_pc(payload, stype='CUIDef'):
    t=struct.pack('<I',raw('Type')); p=payload.find(t)
    r=R(payload,p); d=fields(r,SCHEMA[stype]['fields'],4)
    return payload[:p],d,len(payload)-r.p

def fields_flex(r, flds, end=None):
    """Xbox 1-byte tags, order not guaranteed; unknown tags assumed bool."""
    end = len(r.b) if end is None else end
    remaining=[f for f in flds if f.get('name')]
    out={}; unknown=[]
    while r.p < end:
        b=r.b[r.p]
        cand=[f for f in remaining if tagb(f['name'])==b]
        if not cand:
            unknown.append((hex(b), r.b[r.p+1])); r.p+=2; continue
        f=cand[0]; r.p+=1
        if f['type'].startswith('Vector_CUIStateDef'):
            n=r.u32(); sts=[]
            for _ in range(n):
                sts.append(state_flex(r))
            out[f['name']]=sts
        else:
            out[f['name']]=val(r,f['type'],1)
        remaining.remove(f)
    return out, unknown
def state_flex(r):
    sf=[f for f in SCHEMA['CUIStateDef']['fields']]
    out={}
    order=[f['name'] for f in sf]
    # states are sequential; read in schema order, allowing missing
    for f in sf:
        if r.b[r.p]==tagb(f['name']):
            r.p+=1; out[f['name']]=val(r,f['type'],1)
    return out
def decode_xb_flex(payload, stype='CUIDef'):
    r=R(payload); name=r.cstr()
    first=tagb('Type')
    while r.b[r.p]!=first: r.p+=1
    d,unk=fields_flex(r,SCHEMA[stype]['fields'])
    return name,d,unk
