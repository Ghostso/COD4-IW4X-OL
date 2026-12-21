import struct
d=open(r"build\bin\codol_dedi.exe","rb").read()
pe=struct.unpack_from("<I",d,0x3C)[0]
nsec=struct.unpack_from("<H",d,pe+6)[0]
optsz=struct.unpack_from("<H",d,pe+20)[0]
base=struct.unpack_from("<I",d,pe+24+28)[0]
print("ImageBase 0x%X nsec=%d"%(base,nsec))
off=pe+24+optsz
for k in range(nsec):
    name=d[off+k*40:off+k*40+8].rstrip(b"\0").decode("latin1")
    vs,va,rs,rp=struct.unpack_from("<IIII",d,off+k*40+8)
    print("%-10s VA(rva)=0x%08X vsize=0x%08X raw=0x%08X rsize=0x%08X  raw==rva:%s"%(name,va,vs,rp,rs,rp==va))
