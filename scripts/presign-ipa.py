# signs an unpacked copy of an IPA with UniXNU's own signer (the library the phone uses), checks it, zips it again. usage: presign.py IN.ipa WORK OUT.ipa
import ctypes,sys,zipfile,os,subprocess,time
from pathlib import Path
src,work,out=map(Path,sys.argv[1:4]); t0=time.time()
z=zipfile.ZipFile(src); names=z.namelist(); assert not any(n.startswith('/') or '..' in n.split('/') for n in names)
subprocess.run(['ditto','-x','-k',src,work],check=True)
app,=[p for p in (work/'Payload').iterdir() if p.suffix=='.app']
for p in [*app.rglob('embedded.mobileprovision'),*app.rglob('embedded.provisionprofile')]: p.unlink()   # as AppSync does
lib=[p for p in (Path.home()/'zeus-next/UniXNU/.cache/appsync-signer').glob('*/libunixnu-ldid.dylib') if b'x86_64' in subprocess.run(['file',p],capture_output=True).stdout][0]
f=ctypes.CDLL(str(lib)).unixnu_ldid_sign_bundle; f.argtypes=[ctypes.c_char_p,ctypes.c_char_p,ctypes.c_size_t]; f.restype=ctypes.c_int
m=ctypes.create_string_buffer(512); r=f(str(app).encode(),m,512); print('signer',r,m.value,f'{time.time()-t0:.0f} s'); assert r==0
bad=n=total=0
for p in app.rglob('*'):
    if p.is_file() and not p.is_symlink() and p.open('rb').read(4) in (b'\xcf\xfa\xed\xfe',b'\xca\xfe\xba\xbe'):
        n+=1; total+=p.stat().st_size; q=p.parent if p.parent.suffix in('.framework','.appex','.app') and p.stem==p.parent.stem else p
        c=subprocess.run(['codesign','--verify','--strict',q],capture_output=True,text=True)
        if c.returncode: bad+=1; print('BAD',p.relative_to(app),c.stderr[-160:])
print(n,'programs,',total>>20,'MB, bad',bad); assert not bad
out.unlink(missing_ok=True); subprocess.run(['/usr/bin/zip','-q','-r','-X','-y','-6',out.resolve(),*[p.name for p in work.iterdir()]],cwd=work,check=True); print('ipa',out.stat().st_size>>20,'MB',f'{time.time()-t0:.0f} s PRESIGN_OK')
