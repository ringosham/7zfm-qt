#!/usr/bin/env python3
"""Writes a small GameCube disc image for run_smoke.sh, the one the files in
tests/data/gamecube were made from:

    make_gcdisc.py <out.iso> [pad]    with Nintendo's padding, else zeros

and its files as they should come out, in <out.iso>.tree.
"""
import os,random,struct,sys
def junk(id4,num,sector,skip,n):   # Nintendo's padding, as nod's generate_seed documents it
    M=0xFFFFFFFF; a=id4
    s=((a[2]<<24)|(a[1]<<16)|(((a[3]+a[2])&255)<<8)|((a[0]+a[1])&255))^num
    x=((s*0x260BCD5)&M)^((sector*0x1EF29123)&M); b=[]
    for i in range(17):
        v=0
        for j in range(32): x=(x*0x5D588B65+1)&M; v=(v>>1)|(x&0x80000000)
        b.append(v)
    b[16]^=(b[0]>>9)^((b[16]<<23)&M)
    for i in range(17,521): b.append(((b[i-17]<<23)&M)^(b[i-16]>>9)^b[i-1])
    def fwd():
        for i in range(32): b[i]^=b[i+489]
        for i in range(32,521): b[i]^=b[i-32]
    for _ in range(4): fwd()
    o=bytearray()
    while len(o)<skip+n:
        for v in b: o+=bytes(((v>>24)&255,(v>>18)&255,(v>>8)&255,v&255))
        fwd()
    return bytes(o[skip:skip+n])
def build(size,gid=b'GTSE01',title=b'Test disc',pad=True,small=False):
    r=random.Random(3)
    text=lambda n,s: b''.join(b'line %d of %d\n'%(i,s) for i in range(n//10+1))[:n]
    jp='\u30c6\u30b9\u30c8.txt'
    files={'opening.bnr':r.randbytes(6496),'readme.txt':b'Hello from a GameCube disc\n','data/a.bin':text(100000,1),'data/deep/b.dat':r.randbytes(5001 if small else 50001),'data/deep/empty':b'','data/'+jp:text(300,2),'z/last.txt':text(70000,3)}
    tree={}
    for p in files:
        d=tree; *ds,f=p.split('/')
        for x in ds: d=d.setdefault(x,{})
        d[f]=p
    tree['emptydir']={}
    dol=bytearray(0x100+0x400); struct.pack_into('>I',dol,0,0x100); struct.pack_into('>I',dol,0x90,0x400); dol[0x100:]=r.randbytes(0x400)
    disc=bytearray()
    loader=b'2026/01/01'.ljust(16,b'\0')+struct.pack('>IIII',0x81200000,0x500,0x40,0)+r.randbytes(0x540)
    dolo=0x2C00; fsto=0x3400
    pos=0x8000; place={}
    for p in files:
        place[p]=pos; pos+=len(files[p])+3&~3
        if p=='data/a.bin': pos=0x60000          # a gap, for padding
    nodes=[]; names=b''
    def walk(d,parent):
        nonlocal names
        for n in sorted(d,key=str.lower):
            o=len(names); names+=n.encode('shift-jis')+b'\0'
            if isinstance(d[n],dict):
                i=len(nodes); nodes.append(None); walk(d[n],i); nodes[i]=struct.pack('>III',1<<24|o,parent,len(nodes))
            else: nodes.append(struct.pack('>III',o,place[d[n]],len(files[d[n]])))
    nodes.append(None); walk(tree,0); nodes[0]=struct.pack('>III',1<<24,0,len(nodes)); fst=b''.join(nodes)+names
    h=bytearray(0x440); h[0:6]=gid; h[0x1C:0x20]=bytes.fromhex('c2339f3d'); h[0x20:0x20+len(title)]=title
    struct.pack_into('>IIII',h,0x420,dolo,fsto,len(fst),len(fst))
    bi2=bytearray(0x2000); struct.pack_into('>I',bi2,0x18,1)
    out=bytearray(size)
    end=pos
    # padding everywhere but where something is
    for s in range(0x60000,size if pad else 0,0x8000): out[s:s+0x8000]=junk(gid[:4],0,s//0x8000,0,min(0x8000,size-s))
    for s in range(place['data/a.bin']+100000+0x7FFF&~0x7FFF,0x60000 if pad else 0,0x8000): out[s:s+0x8000]=junk(gid[:4],0,s//0x8000,0,0x8000)
    sysf={'boot.bin':(0,bytes(h)),'bi2.bin':(0x440,bytes(bi2)),'apploader.img':(0x2440,loader),'main.dol':(dolo,bytes(dol)),'fst.bin':(fsto,fst)}
    for o,b in sysf.values(): out[o:o+len(b)]=b
    for p in files: out[place[p]:place[p]+len(files[p])]=files[p]
    t={'files/'+p:files[p] for p in files}; t.update({'sys/'+n:b for n,(o,b) in sysf.items()})
    return bytes(out),t
if __name__ == '__main__':
    pad = len(sys.argv) > 2
    img, t = build(0x188000 if pad else 0xA0000, pad=pad, small=True)
    open(sys.argv[1], 'wb').write(img)
    root = sys.argv[1] + '.tree'
    for p, b in t.items():
        os.makedirs(os.path.dirname(root + '/' + p), exist_ok=True)
        open(root + '/' + p, 'wb').write(b)
    os.makedirs(root + '/files/emptydir', exist_ok=True)
