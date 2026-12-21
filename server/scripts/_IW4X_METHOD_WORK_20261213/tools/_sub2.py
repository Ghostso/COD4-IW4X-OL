d=open(r"build\bin\codol_dedi.exe","rb").read()
def dump(a,b,label):
    print("=== %s ==="%label)
    seg=d[a:b];cur=b"";start=a
    for i,c in enumerate(seg):
        if 32<=c<127:
            if not cur:start=a+i
            cur+=bytes([c])
        else:
            if len(cur)>=2: print("  0x%X (VA 0x%X): %r"%(start,start+0x400000,cur.decode()))
            cur=b""
    if len(cur)>=2: print("  0x%X (VA 0x%X): %r"%(start,start+0x400000,cur.decode()))
dump(0x9BD6C0,0x9BD7C0,"DBD6xx entries")
dump(0x9B5F40,0x9B5FA0,"DB5Fxx entries")
dump(0x9BDF40,0x9BDF90,"DBDF74 path")
