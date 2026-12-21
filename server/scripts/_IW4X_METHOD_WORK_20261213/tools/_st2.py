d=open(r"build\bin\codol_dedi.exe","rb").read()
for p in [b"g_gametype",b"gametype",b"sv_mapname",b"ui_mapname",b"mapname",b"playlist",b"mp_playlists"]:
    i=d.find(p)
    print("%-14r first@%s"%(p, hex(i) if i>=0 else "NONE"))
