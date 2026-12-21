d=open(r"build\bin\codol_dedi.exe","rb").read()
def dump(a,b,label):
    print("=== %s  file 0x%X ==="%(label,a))
    seg=d[a:b]
    # split printable runs
    cur=b"";start=a
    for i,c in enumerate(seg):
        if 32<=c<127 or c==9:
            if not cur:start=a+i
            cur+=bytes([c])
        else:
            if len(cur)>=3: print("  0x%X (VA 0x%X): %r"%(start,start+0x400000,cur.decode()))
            cur=b""
    if len(cur)>=3: print("  0x%X (VA 0x%X): %r"%(start,start+0x400000,cur.decode()))
dump(0x9B6100,0x9B6650,"ff-zone strings")
dump(0x9BDF00,0x9BE020,"ff strings 2")
dump(0x9C09C0,0x9C0B80,"main\\ strings")
