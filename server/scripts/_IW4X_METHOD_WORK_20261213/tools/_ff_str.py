import struct,sys
path=r"build\bin\codol_dedi.exe"
d=open(path,"rb").read()
pats=[b".ff\x00",b"fastfile",b"FastFile",b"zone",b"Zone",b"loadzone",b"LoadZone",b"main\\",b"main/",b"code_pre_gfx",b"common_mp",b"COULD NOT",b"Couldn't",b"loading",b"Loading",b"%s.ff",b"%s/%s",b"ff_load",b"DB_",b"assert",b"spawn"]
for p in pats:
    idx=[];i=0
    while True:
        j=d.find(p,i)
        if j<0:break
        idx.append(j);i=j+1
        if len(idx)>=12:break
    print("%-15r hits=%d"%(p,len(idx)), " ".join("%X"%x for x in idx[:12]))
