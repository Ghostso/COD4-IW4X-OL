d=open(r"build\bin\codol_dedi.exe","rb").read()
# store at RVA 0x4B41F; scan back for prologue 55 8b ec
start=0x4B41F
for i in range(start,start-0x600,-1):
    if d[i]==0x55 and d[i+1]==0x8b and d[i+2]==0xec:
        print("prologue candidate file/RVA 0x%X VA 0x%X"%(i,i+0x400000))
        break
# store mode at 0x4B890
for i in range(0x4B890,0x4B890-0x600,-1):
    if d[i]==0x55 and d[i+1]==0x8b and d[i+2]==0xec:
        print("mode prologue candidate file/RVA 0x%X VA 0x%X"%(i,i+0x400000))
        break
