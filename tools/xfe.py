import sys, struct, re, json
sys.path.insert(0,'/home/claude/upstream/FableDecomp/tools')
import parse_frontend as pf
SCHEMA=json.load(open('/home/claude/upstream/FableDecomp/ghidra_out/def_schema.json'))
def raw(s,seed=0):
    c=seed
    for ch in s.encode():
        c^=ch
        for _ in range(8): c=(c>>1)^0xEDB88320 if c&1 else c>>1
    return c
pcnames,_=pf.read_names('/tmp/fe/pc/data/CompiledDefs/names.bin')
allnames=set(pcnames.values())
b=open('/tmp/fe/xb/data/CompiledDefs/names.bin','rb').read()
for m in re.finditer(rb'[A-Z][A-Z0-9_]{3,}',b): allnames.add(m.group().decode())
crcmap={raw(n):n for n in allnames}
def load(which):
    if which=='pc':
        e,_=pf.read_bin('/tmp/fe/pc/data/CompiledDefs/frontend.bin',pcnames)
        for x in e: x['_names']=pcnames
        return e
    xn,_=pf.read_names('/tmp/fe/xb/data/CompiledDefs/names.bin')
    f=open('/tmp/fe/xb/data/CompiledDefs/frontend.bin','rb').read()
    e,_=pf.read_bin('/tmp/fe/xb/data/CompiledDefs/frontend.bin',xn)
    cnt,=struct.unpack_from('<I',f,9)
    for i,x in enumerate(e):
        no=struct.unpack_from('<iii',f,13+12*x['index'])[1]&0xffffffff
        x['name']=crcmap.get(no,'#%08X'%no); x['_names']=pcnames
    return e
def decode(x):
    try: return pf.decode_entry(x,SCHEMA)
    except Exception as ex: return {'error':str(ex)}
if __name__=='__main__':
    pc={x['name']:x for x in load('pc')}; xb={x['name']:x for x in load('xb')}
    for n in sys.argv[1:]:
        print('=====',n)
        for tag,d in (('PC',pc),('XB',xb)):
            x=d.get(n)
            print('--',tag, None if x is None else len(x['payload']))
            if x: print(json.dumps(decode(x),default=str)[:3000])
