d=open(r"build\bin\codol_dedi.exe","rb").read()
import struct
# search for stores to 0x82C3B58 and 0x82C3B5C
for name,imm in [("82C3B58",0x082C3B58),("82C3B5C",0x082C3B5C)]:
    pat=struct.pack("<I",imm)
    print("=== stores/refs to 0x%s ==="%name)
    i=0;cnt=0
    while True:
        j=d.find(pat,i)
        if j<0:break
        # check preceding bytes for store opcodes
        pre=d[max(0,j-2):j]
        tag=""
        if pre==b"\x89\x05": tag="mov [imm],eax"
        elif pre==b"\x89\x0d": tag="mov [imm],ecx"
        elif pre==b"\x89\x15": tag="mov [imm],edx"
        elif pre==b"\x89\x1d": tag="mov [imm],ebx"
        elif pre==b"\x89\x35": tag="mov [imm],esi"
        elif pre==b"\x89\x3d": tag="mov [imm],edi"
        elif d[j-2:j]==b"\xa3": tag="mov [imm],eax(a3)"
        elif d[j-6:j]==b"\xc7\x05"[:2] and False: pass
        if tag:
            print("  file/RVA 0x%X  VA 0x%X  %s"%(j-2,j-2+0x400000,tag))
            cnt+=1
            if cnt>20: break
        i=j+1
    print("  (stores found: %d)"%cnt)
