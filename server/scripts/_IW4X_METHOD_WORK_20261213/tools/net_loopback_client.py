# -*- coding: utf-8 -*-
"""P1b loopback client: exercises codol_dedi's new ol_battle_host/ol_net_host over real UDP.

Usage: python p1b_loopback_client.py [port] [keyhex]
  port  default 28960
  keyhex default 01010101010101010101010101010101 (matches server OL_BATTLE_SEC_KEY)
"""
import sys, os, socket, struct, time, hashlib, hmac, random

KIT = r"d:\BaiduNetdiskDownload\使命召唤OL\_KIT_SNAPFIX_20261211"
sys.path.insert(0, KIT)
import codol_crypto as cc

P224_P = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF000000000000000000000001
P224_A = P224_P - 3
P224_B = 0xB4050A850C04B3ABF54132565044B0B7D7BFD8BA270B39432355FFB4
P224_G = (0xB70E0CBD6BB4BF7F321390B94A03C1D356C21122343280D6115C1D21,
          0xBD376388B5F723FB4C22DFE6CD4375A05A07476444D5819985007E34)
P224_N = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFF16A2E0B8F03E13DD29455C5C2A3D

def pt_add(p1, p2):
    if p1 is None: return p2
    if p2 is None: return p1
    x1, y1 = p1; x2, y2 = p2
    if x1 == x2 and (y1 + y2) % P224_P == 0: return None
    if p1 == p2:
        if y1 == 0: return None
        lam = (3 * x1 * x1 + P224_A) * pow(2 * y1, P224_P - 2, P224_P) % P224_P
    else:
        lam = (y2 - y1) * pow((x2 - x1) % P224_P, P224_P - 2, P224_P) % P224_P
    x3 = (lam * lam - x1 - x2) % P224_P
    y3 = (lam * (x1 - x3) - y1) % P224_P
    return (x3, y3)

def pt_mul(k, p):
    r = None
    while k:
        if k & 1: r = pt_add(r, p)
        p = pt_add(p, p)
        k >>= 1
    return r

def der_uint(raw28):
    i = 0
    while i < len(raw28) - 1 and raw28[i] == 0: i += 1
    v = raw28[i:]
    body = (b"\x00" if (v[0] & 0x80) else b"") + v
    return b"\x02" + bytes([len(body)]) + body

def export_pubkey(pub):
    dx = der_uint(pub[0].to_bytes(28, "big"))
    dy = der_uint(pub[1].to_bytes(28, "big"))
    out = bytearray(100)
    out[0] = 0x30
    out[1] = 7 + len(dx) + len(dy)
    out[2:9] = bytes([3, 2, 7, 0, 2, 1, 28])
    out[9:9 + len(dx)] = dx
    out[9 + len(dx):9 + len(dx) + len(dy)] = dy
    return bytes(out)

def import_pubkey(b):
    if len(b) != 100 or b[0] != 0x30: raise ValueError("ECC input sizes")
    end = b[1] + 2
    if end > 100 or end < 9 or b[2:9] != bytes([3, 2, 7, 0, 2, 1, 28]):
        raise ValueError("ECC public key header")
    pos = 9
    def rd():
        nonlocal pos
        if pos + 2 > end or b[pos] != 2: raise ValueError("ECC integer tag")
        pos += 1
        ln = b[pos]; pos += 1
        if ln < 1 or ln > 29 or pos + ln > end or (b[pos] & 0x80):
            raise ValueError("ECC coordinate length/sign")
        skip = 1 if ln == 29 else 0
        if skip and b[pos] != 0: raise ValueError("ECC coordinate exceeds P224")
        seg = b[pos + skip:pos + ln]; pos += ln
        v = bytearray(28); v[28 - len(seg):] = seg
        return int.from_bytes(bytes(v), "big")
    x = rd(); y = rd()
    if pos != end: raise ValueError("ECC trailing fields")
    return x, y

def keystream_xor(key16, seed6, data):
    w = cc._expand_key(key16)
    counter = bytearray(hashlib.sha1(seed6).digest())
    out = bytearray(data)
    for off in range(0, len(out), 16):
        blk = cc._encrypt_block(w, bytes(counter))
        for j in range(min(16, len(out) - off)):
            out[off + j] ^= blk[j]
        for j in range(16):
            counter[j] = (counter[j] + 1) & 0xFF
            if counter[j]: break
    return bytes(out)

def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 28960
    keyhex = sys.argv[2] if len(sys.argv) > 2 else "01010101010101010101010101010101"
    seckey = bytes.fromhex(keyhex)
    host = "127.0.0.1"
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(1.0)
    dst = (host, port)
    ok = 0; fail = 0
    def chk(cond, msg):
        nonlocal ok, fail
        if cond: print("ok   " + msg); ok += 1
        else: print("FAIL " + msg); fail += 1

    # 1) NAT probe 29B
    nat = bytearray(29)
    nat[0] = 13; nat[1] = 2; nat[2] = 0
    nat[23] = 127; nat[24] = 0; nat[25] = 0; nat[26] = 1
    nat[27] = port & 0xFF; nat[28] = (port >> 8) & 0xFF   # little-endian 0x7120=28960
    s.sendto(bytes(nat), dst)
    try:
        rep, _ = s.recvfrom(2048)
        chk(len(rep) == 29 and rep[0] == 12 and rep[1:] == bytes(nat[1:]), "NAT 29B -> type 12 echo")
    except socket.timeout:
        chk(False, "NAT reply timeout")

    # 2) DTLS init 16B -> cookie 38B
    ctag = 0x1234; sid = 0x1122334455667788
    init = bytearray(16)
    init[0] = 1; init[1] = 2
    struct.pack_into("<H", init, 6, ctag)
    struct.pack_into("<Q", init, 8, sid)
    s.sendto(bytes(init), dst)
    try:
        cookie, _ = s.recvfrom(2048)
        chk(len(cookie) == 38 and cookie[0] == 2 and cookie[1] == 2, "DTLS init -> 38B cookie")
        chk(struct.unpack_from("<H", cookie, 2)[0] == ctag, "cookie client_tag")
        stag = struct.unpack_from("<H", cookie, 14)[0]
        chk(stag != 0, "cookie server_tag nonzero")
        chk(struct.unpack_from("<Q", cookie, 30)[0] == sid, "cookie session id")
    except socket.timeout:
        chk(False, "cookie timeout"); return

    # 3) KX 219B -> 114B ack
    cpriv = random.randrange(1, P224_N)
    cpub = pt_mul(cpriv, P224_G)
    kx = bytearray(219)
    kx[0] = 3; kx[1] = 2
    struct.pack_into("<H", kx, 2, stag)
    kx[6:6+38] = cookie
    struct.pack_into("<Q", kx, 111, sid)
    kx[119:219] = export_pubkey(cpub)
    s.sendto(bytes(kx), dst)
    try:
        ack, _ = s.recvfrom(2048)
        chk(len(ack) == 114 and ack[0] == 4 and ack[1] == 2, "KX -> 114B ack")
        chk(ack[2] == cookie[2] and ack[3] == cookie[3], "ack client_tag")
        chk(struct.unpack_from("<Q", ack, 106)[0] == sid, "ack session id")
        spub = import_pubkey(ack[6:106])
        shared = pt_mul(cpriv, spub)
        raw = shared[0].to_bytes(28, "big")
        ckey = hashlib.sha1(raw + seckey).digest() + b"\x00" * 4
    except socket.timeout:
        chk(False, "KX timeout"); return

    srv_send_seq = [0]   # server -> client frame seq (low16)
    def send_frame(plain, seq=None):
        if seq is None:
            seq = 0  # unused for rx path
        pkt = bytearray(16 + len(plain))
        pkt[0] = 6; pkt[1] = 2
        pkt[2] = cookie[14]; pkt[3] = cookie[15]   # tag = server_tag (client -> server)
        struct.pack_into("<H", pkt, 4, seq & 0xFFFF)
        struct.pack_into("<H", pkt, 14, len(plain))
        seed = bytes([seq & 0xFF, (seq >> 8) & 0xFF, 0, 0, pkt[2], pkt[3]])
        pkt[16:16+len(plain)] = keystream_xor(ckey[:16], seed, plain)
        auth = bytes(pkt[0:6]) + bytes(pkt[14:])
        pkt[6:14] = hmac.new(ckey[:24], auth, hashlib.sha1).digest()[:8]
        return bytes(pkt)

    def recv_plain(timeout=1.5):
        s.settimeout(timeout)
        try:
            pkt, _ = s.recvfrom(4096)
        except socket.timeout:
            return None, None
        if len(pkt) < 16 or pkt[0] != 6 or pkt[1] != 2:
            return None, None
        if pkt[2] != cookie[2] or pkt[3] != cookie[3]:
            return None, None
        seq = struct.unpack_from("<H", pkt, 4)[0]
        ln = struct.unpack_from("<H", pkt, 14)[0]
        seed = bytes([seq & 0xFF, (seq >> 8) & 0xFF, 0, 0, pkt[2], pkt[3]])
        plain = keystream_xor(ckey[:16], seed, pkt[16:16+ln])
        return seq, plain

    def netchan_plain(plain):
        if plain is None or len(plain) < 8: return None
        nseq = struct.unpack_from("<I", plain, 0)[0]
        mask = (nseq ^ 1) & 0xFF
        b = bytearray(plain)
        for i in range(8, len(b)):
            b[i] ^= mask
        return bytes(b)

    txseq = 0
    def send_oob(cmd):
        nonlocal txseq
        plain = b"\xff\xff\xff\xff" + cmd.encode("ascii") + b"\x00"
        s.sendto(send_frame(plain, txseq), dst)
        txseq += 1

    # 4) OOB getchallenge -> challengeResponse
    send_oob('getchallenge 0 "loopback"')
    seq, plain = recv_plain(1.5)
    chk(plain is not None and plain[:4] == b"\xff\xff\xff\xff" and
        plain[4:].startswith(b"challengeResponse "), "encrypted OOB getchallenge -> challengeResponse")
    if plain: print("     resp: %r" % plain[4:].split(b"\x00")[0])

    # 5) OOB connect -> connectResponse
    send_oob('connect \\connect\\loopback\\protocol\\3\\checksum\\0')
    seq, plain = recv_plain(1.5)
    chk(plain is not None and plain[4:].startswith(b"connectResponse"), "encrypted OOB connect -> connectResponse")

    # 6) gamestate arrives ~200ms later (netchan payload[8] == 3 after unmask)
    gs_ok = False; gs_len = 0
    t0 = time.time()
    while time.time() - t0 < 3.0:
        seq, plain = recv_plain(1.0)
        if plain is None: continue
        up = netchan_plain(plain)
        if up and len(up) > 8 and up[8] == 0x03:
            gs_ok = True; gs_len = len(up)
            print("     gamestate netchanSeq=%d total=%d type=3" %
                  (struct.unpack_from("<I", up, 0)[0], len(up)))
            break
    chk(gs_ok, "gamestate type-3 frame arrives after connect")
    if gs_ok:
        send_oob("gamestateupdate 6")

    # 7) netchan usercmd: 13B header + synthetic body (opcode 0xE0 idle cmd time=0x10)
    body = bytearray(14)
    body[0] = 0xE0
    body[1] = 0x01
    struct.pack_into("<I", body, 2, 0x10)   # time bytes 1..4? body[1]=count(1), bytes2..5 time=0x10
    # Actually encoding per ol_usercmd: bits(3)=opcode 0; bits(1)=0 full time; count byte=1; time u32 LE=0x10;
    # then bits(1)=0 (idle), bits(3)=7.  byte0 = 0b111_0_0_000 = 0xE0; byte1=count=1; bytes2..5=time.
    hdr = bytearray(13)
    struct.pack_into("<I", hdr, 0, txseq & 0x1FFFFFFF)   # head seq
    hdr[4] = 0                                             # serverId
    struct.pack_into("<I", hdr, 5, 0)                      # ack
    struct.pack_into("<I", hdr, 9, 0)                      # relAck
    mask = (0 ^ 1 ^ 0) & 0xFF
    enc_body = bytes(b ^ mask for b in body)
    frame = bytes(hdr) + enc_body
    s.sendto(send_frame(frame, txseq), dst)
    txseq += 1

    # 8) expect a snapshot (unmasked netchan payload[8] == 0) within a few seconds
    snap_ok = False; snap_len = 0
    t0 = time.time()
    while time.time() - t0 < 6.0:
        seq, plain = recv_plain(1.0)
        if plain is None: continue
        up = netchan_plain(plain)
        if up and len(up) > 8 and up[8] == 0x00:
            snap_ok = True; snap_len = len(up)
            print("     snapshot netchanSeq=%d total=%d type=0" %
                  (struct.unpack_from("<I", up, 0)[0], len(up)))
            break
    chk(snap_ok, "type-0 snapshot arrives after netchan usercmd (len=%d)" % snap_len)

    s.close()
    print("\nRESULT ok=%d fail=%d %s" % (ok, fail, "PASS" if fail == 0 else "FAIL"))
    return 0 if fail == 0 else 1

if __name__ == "__main__":
    sys.exit(main())
