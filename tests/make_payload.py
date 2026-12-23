#!/usr/bin/env python3
"""Writes Android A/B update files (payload.bin) for run_smoke.sh:

    make_payload.py <outdir> [<image> for a partition named "vendor"]

payload.bin (a full update), damaged.bin (a changed byte in "boot"),
delta.bin (an incremental one: "system" needs the old partition), and each
partition as it should come out, <name>.want.
"""
import bz2, hashlib, lzma, random, struct, sys
def vi(n):
    o=b''
    while True:
        b=n&127; n>>=7
        if n: o+=bytes([b|128])
        else: return o+bytes([b])
def F(f,v):
    if isinstance(v,int): return vi(f<<3)+vi(v)
    if isinstance(v,str): v=v.encode()
    return vi(f<<3|2)+vi(len(v))+v
BS=4096
class P:
    def __init__(s): s.blob=b''; s.parts=b''
    def op(s,t,data,ext,extra=b''):
        m=F(1,t)
        if data is not None:
            m+=F(2,len(s.blob))+F(3,len(data)); s.blob+=data
        for a,n in ext: m+=F(6,(F(1,a) if a else b'')+F(2,n))
        if data is not None: m+=F(8,hashlib.sha256(data).digest())
        return F(8,m+extra)
    def part(s,name,img,ops,more=b''):
        s.parts+=F(13,F(1,name)+F(7,F(1,len(img))+F(2,hashlib.sha256(img).digest()))+ops+more)
    def write(s,path,minor=0,sig=b'S'*70,blob=None):
        blob=s.blob if blob is None else blob
        man=F(3,BS)+F(4,len(blob))+F(5,len(sig))+F(12,minor)+s.parts+F(14,1700000000)+F(18,'2026-11-05')
        ms=b'M'*33
        open(path,'wb').write(b'CrAU'+struct.pack('>QQI',2,len(man),len(ms))+man+ms+blob+sig)
xz=lambda d: lzma.compress(d,check=lzma.CHECK_CRC32)
def main(out, image=None):
    r=random.Random(5)
    noise=lambda n: bytes(r.getrandbits(8) for _ in range(n))
    text=lambda n: (b''.join(b'line %06d of the image\n'%i for i in range(n//20+1)))[:n]
    p=P()
    boot=text(3*BS)+noise(2*BS)+bytes(2*BS)+text(2*BS)[:BS+100].ljust(2*BS,b'\0')
    o=p.op(8,xz(boot[:3*BS]),[(0,3)])+p.op(0,boot[3*BS:5*BS],[(3,2)])+p.op(6,None,[(5,2)])+p.op(1,bz2.compress(boot[7*BS:8*BS+100]),[(7,2)])
    p.part('boot',boot,o)
    # out of order, one operation over three extents, and a hole nothing writes
    sy=bytearray(12*BS); d=text(6*BS); sy[8*BS:10*BS]=d[:2*BS]; sy[0:BS]=d[2*BS:3*BS]; sy[4*BS:7*BS]=d[3*BS:]
    e=noise(BS); sy[2*BS:3*BS]=e; sy=bytes(sy)
    o=p.op(8,xz(d),[(8,2),(0,1),(4,3)])+p.op(0,e,[(2,1)])+p.op(7,None,[(10,2)])
    p.part('system',sy,o)
    vb=noise(256)+bytes(BS-256)
    p.part('vbmeta',vb,p.op(0,vb[:256],[(0,1)]))
    imgs={'boot':boot,'system':sy,'vbmeta':vb}
    if image:
        # in 32 KB xz operations, as Android's are of 2 MB
        d=open(image,'rb').read(); d+=bytes(-len(d)%BS); n=8*BS; o=b''
        for i in range(0,len(d),n):
            c=d[i:i+n]; o+=p.op(8,xz(c),[(i//BS,len(c)//BS)])
        p.part('vendor',d,o); imgs['vendor']=d
    p.write(out+'/payload.bin')
    # damaged data in the stored part
    b=bytearray(p.blob); i=p.blob.index(boot[3*BS:3*BS+64]); b[i]^=1; p.write(out+'/damaged.bin',blob=bytes(b))
    q=P(); q.part('boot',boot,q.op(8,xz(boot),[(0,9)]))
    q.part('system',sy,q.op(4,None,[(0,4)],F(4,F(1,9)+F(2,4)))+q.op(5,b'patch'*9,[(4,8)],F(4,F(2,8))))
    q.write(out+'/delta.bin',minor=8)
    for k,v in imgs.items(): open(out+'/'+k+'.want','wb').write(v)
if __name__=='__main__': main(*sys.argv[1:])
