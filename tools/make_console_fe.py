import sys, struct
sys.path.insert(0,'/home/claude/upstream/FableDecomp/tools')
import parse_frontend as pf
from xfe import raw
SRC='/tmp/fe/pc/data/CompiledDefs/frontend.bin'
names,_=pf.read_names('/tmp/fe/pc/data/CompiledDefs/names.bin')
E,_=pf.read_bin(SRC,names)
idx={e['name']:i for i,e in enumerate(E)}
GI=struct.pack('<I',raw('GraphicIndex'))
def regraphic(name, old, new):
    p=bytearray(E[idx[name]]['payload']); pat=GI+struct.pack('<I',old)
    k=p.find(pat); assert k>=0,(name,old)
    p[k+4:k+8]=struct.pack('<I',new); E[idx[name]]['payload']=bytes(p); print('graphic',name,old,'->',new)
# Xbox ornate selection bar (FRONTEND_BUTTON_L/M/R_SPRITE = 11/13/12) instead of the PC's TS_BUTTON (364..366)
regraphic('UI_FRONTEND_BUTTON_L',364,11)
regraphic('UI_FRONTEND_BUTTON_M',365,13)
regraphic('UI_FRONTEND_BUTTON_R',366,12)
CH=struct.pack('<I',raw('Children'))
def rechildren(name, new):
    p=bytearray(E[idx[name]]['payload']); k=p.find(CH); assert k>=0
    n=struct.unpack_from('<I',p,k+4)[0]; old=list(struct.unpack_from('<%dI'%n,p,k+8))
    assert len(new)==n,(name,old,new)
    p[k+8:k+8+4*n]=struct.pack('<%dI'%n,*[idx[x] for x in new]); E[idx[name]]['payload']=bytes(p)
    print('children',name,[E[i]['name'] for i in old],'->',new)
# Console main menu order; the PC's Video Options button takes the Xbox Live slot; Quit kept for PC.
tail=['UI_FRONTEND_BUTTON_CHANGE_PROFILE','UI_FRONTEND_BUTTON_OPTIONS','UI_FRONTEND_BUTTON_AUDIO_OPTIONS',
      'UI_OPTIONS_BUTTON_VIDEO','UI_FRONTEND_BUTTON_CREDITS','UI_FRONTEND_BUTTON_QUIT']
rechildren('UI_FRONTEND_LIST_MAIN_MENU',['UI_FRONTEND_BUTTON_LOAD_GAME']+tail)
rechildren('UI_FRONTEND_LIST_MAIN_MENU_NO_CONTINUE',['UI_FRONTEND_BUTTON_NEW_GAME']+tail)
def reaction(name, field, old, new):
    p=bytearray(E[idx[name]]['payload']); pat=struct.pack('<I',raw(field))+struct.pack('<I',old)
    k=p.find(pat); assert k>=0,(name,field,old)
    p[k+4:k+8]=struct.pack('<I',new); E[idx[name]]['payload']=bytes(p); print('action',name,field,old,'->',new)
# Console Options opens the game options screen directly (Xbox action 9), not the PC's sub-menu (297).
reaction('UI_FRONTEND_BUTTON_OPTIONS','Action',297,9)
reaction('UI_FRONTEND_BUTTON_OPTIONS','ActionOnLeftUnclicked',297,9)

# ---- Console layout: copy the Xbox build's positions (xfrontend.bin) onto the PC definitions ----
from xfe import load as _load
from xdec import decode_xb_flex
_xb={x['name']:x for x in _load('xb')}
def xb_states(name): return [(s.get('PositionX',0.0),s.get('PositionY',0.0)) for s in decode_xb_flex(_xb[name]['payload'])[1]['States']]
PX=struct.pack('<I',raw('PositionX')); PY=struct.pack('<I',raw('PositionY'))
def set_positions(name, xbpos):
    p=bytearray(E[idx[name]]['payload'])
    xs=[]; k=0
    while True:
        k=p.find(PX,k)
        if k<0: break
        xs.append(k); k+=4
    old=[(struct.unpack_from('<f',p,k+4)[0], struct.unpack_from('<f',p,k+12)[0]) for k in xs]
    new=[]
    for i,k in enumerate(xs):
        assert p[k+8:k+12]==PY,(name,i)
        if i < len(xbpos): v=xbpos[i]
        else: v=xbpos[0] if old[i]==old[0] else old[i]
        struct.pack_into('<f',p,k+4,v[0]); struct.pack_into('<f',p,k+12,v[1]); new.append(v)
    E[idx[name]]['payload']=bytes(p)
    if old!=new: print('positions',name,old[:3],'->',new[:3])
def set_float(name, field, value):
    p=bytearray(E[idx[name]]['payload']); tag=struct.pack('<I',raw(field)); k=p.find(tag); assert k>=0,(name,field)
    old=struct.unpack_from('<f',p,k+4)[0]; struct.pack_into('<f',p,k+4,value); E[idx[name]]['payload']=bytes(p)
    if old!=value: print('field',name,field,old,'->',value)
# The PC list lays its items out by index (PositionOffsetY = row step), so the per-button Y
# values of the Xbox build are not used; only the selection bar geometry is taken from it.
for n in ['UI_BUTTON','UI_BUTTON_BIG']:
    set_positions(n, xb_states(n))
for n in ['UI_BUTTON','UI_BUTTON_BIG']:
    set_float(n,'Width',decode_xb_flex(_xb[n]['payload'])[1]['Width'])
out=sys.argv[1]
pf.save_bin(SRC,out,E)
E2,_=pf.read_bin(out,names)
assert [e['payload'] for e in E2]==[e['payload'] for e in E]
print('ok',out)
