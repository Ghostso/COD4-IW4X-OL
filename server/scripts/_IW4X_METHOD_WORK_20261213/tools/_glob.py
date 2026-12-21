import struct
d=open(r"build\bin\codol_dedi.exe","rb").read()
def rd(va,n=8):
    fo=va-0x400000
    val=struct.unpack_from("<%dI"%n,d,fo)
    print("VA 0x%X file 0x%X: "%(va,fo)+" ".join("%08X"%v for v in val))
print("--- globals ---")
rd(0x82C3B58,8)
rd(0x82C3B5C,4)
rd(0x82C3B87,4)
print("--- table 0x1C1D188 first 16 dwords ---")
rd(0x1C1D188,16)
print("--- table around other index ---")
rd(0x1C1D188+4*0x10,8)
