# usage: zeus-native-addon.py BASE BUNDLE OUT: BASE with NativeAdrenoMetal.bundle replaced by the signed BUNDLE (shader cache included before signing); other files byte-identical.
import sys,struct,zlib,os
from pathlib import Path
base,bundle,out=map(Path,sys.argv[1:]); d=base.read_bytes(); pad=lambda b:b+bytes(-len(b)%8)
def read(d):
    n=struct.unpack('<I',d[8:12])[0]; o=24; r=[]
    for _ in range(n):
        pl,mode,size,cs=struct.unpack('<IIQQ',d[o:o+24]); o+=24; p=d[o:o+pl-1].decode(); o+=(pl+7)&~7; z=d[o:o+cs]; o+=(cs+7)&~7
        assert len(zlib.decompress(z))==size; r.append((p,mode,size,z))
    assert o==len(d); return r
P='addons/NativeAdrenoMetal.bundle/'; keep=[e for e in read(d) if not e[0].startswith(P)]; new=[]
def add(p,f,mode): b=f.read_bytes(); new.append((p,mode,len(b),zlib.compress(b,9)))
for f in sorted(bundle.rglob('*')):
    if f.is_file(): add(P+str(f.relative_to(bundle)),f,0o755 if f.name=='NativeAdrenoMetal' else 0o644)
e=new+keep; body=b''
for p,m,s,z in e:
    q=p.encode()+b'\0'; assert len(q)<=160; body+=struct.pack('<IIQQ',len(q),m,s,len(z))+pad(q)+pad(z)
r=b'NGPUADD2'+struct.pack('<IIQ',len(e),0,24+len(body))+body; assert [x[0] for x in read(r)]==[x[0] for x in e]; out.write_bytes(r)
print(len(e),'files',len(r),'bytes; kept',[k[0] for k in keep])
