d=open(r"build\bin\codol_dedi.exe","rb").read()
for a,b in [(0x9B63F0,0x9B6420),(0x9B6170,0x9B6190),(0x9BDF68,0x9BDF90),(0x9BDF00,0x9BDF20)]:
    print("file 0x%X: %r"%(a,d[a:b]))
