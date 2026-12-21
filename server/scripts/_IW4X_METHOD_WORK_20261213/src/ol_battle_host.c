/* ol_battle_host.c
 *
 * CODOL 3.19 战斗服外层协议（NAT / DTLS init-cookie / KX / 数据帧）—— 移植自
 * CODOL_SERVER_319_20261021/src/battle/battle.c，逐字节对齐其实机定案：
 *   NAT:      收 29B(0d 02 00 ...) -> 回 29B(首字节 0c, 其余原样)
 *   DTLS init:收 16B(01 02 0000 0000 clientTag u64 sessionId) -> 38B cookie
 *   KX:       收 219B(03 02 tag cookie38 ... u64 sid @111, 公钥100B @119)
 *              -> 114B ack(04 02 clientTag ... 公钥100B @6, sid @106)
 *   数据帧:   06 02 <tag:2> <seq:2> <hmac8> <len:2> <cipher>
 *             tag = cookie[14:16] = server_tag(收) / cookie[2:4] = client_tag(发)
 *             seed = le32(完整 32 位 seq) || tag ; AES-128 流 ; HMAC-SHA1[:8]
 *
 * 与 319 的差异（有意、均为安全方向）：
 *   - 不依赖 Winsock：收发由调用方驱动（ol_battle_on_packet / send 回调）。
 *   - 会话表固定 8 个 peer 槽；KX 成功会重置 seq。
 *   - 每次 KX 前重读 securityKey（客户端重连换 key 的实机教训）。
 */
#include "ol_battle_host.h"
#include "codol_crypto.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p)
{
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static uint32_t bh_rand(ol_bh_t *b)
{
    b->nonce = b->nonce * 1664525u + 1013904223u;
    return b->nonce >> 8;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* 解析 32 个 hex 字符为 16 字节。成功返回 1。 */
static int parse_key_hex(const char *s, uint8_t out16[16])
{
    int i;
    if (!s) return 0;
    for (i = 0; i < 16; i++) {
        int hi = hexval((unsigned char)s[i * 2]);
        int lo = hexval((unsigned char)s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return 0;
        out16[i] = (uint8_t)((hi << 4) | lo);
    }
    return 1;
}

/* 从文件读 32 hex（允许行尾 CR/LF/空白）。成功返回 1。 */
static int read_key_file(const char *path, uint8_t out16[16])
{
    FILE *fp;
    char buf[80];
    size_t n;
    if (!path || !*path) return 0;
    fp = fopen(path, "rb");
    if (!fp) return 0;
    n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = 0;
    if (n < 32) return 0;
    return parse_key_hex(buf, out16);
}

static char g_key_file[260];

void ol_battle_set_key_file(const char *path)
{
    if (path && *path) {
        strncpy(g_key_file, path, sizeof(g_key_file) - 1);
        g_key_file[sizeof(g_key_file) - 1] = 0;
    } else {
        g_key_file[0] = 0;
    }
}

/* 读 securityKey：OL_BATTLE_SEC_KEY 环境变量 -> 指定文件 -> g_key_file ->
 * cwd 下 battle_security_key.txt -> 默认 0x01×16。返回 1=读到显式 key。 */
static int load_security_key(const char *sec_key_file, uint8_t out16[16])
{
    const char *env = getenv("OL_BATTLE_SEC_KEY");
    if (env && strlen(env) >= 32 && parse_key_hex(env, out16)) return 1;
    if (read_key_file(sec_key_file, out16)) return 1;
    if (g_key_file[0] && read_key_file(g_key_file, out16)) return 1;
    if (read_key_file("battle_security_key.txt", out16)) return 1;
    return 0;
}

int ol_battle_reload_key(ol_bh_t *b, const char *sec_key_file)
{
    uint8_t fresh[16];
    if (!b) return 0;
    if (!load_security_key(sec_key_file, fresh)) return 0;
    if (memcmp(fresh, b->security_key, 16) == 0) return 0;
    memcpy(b->security_key, fresh, 16);
    b->security_key_loaded = 1;
    return 1;
}

int ol_battle_init(ol_bh_t *b, const char *sec_key_file)
{
    if (!b) return 1;
    memset(b, 0, sizeof(*b));
    if (load_security_key(sec_key_file, b->security_key)) {
        b->security_key_loaded = 1;
    } else {
        memset(b->security_key, 0x01, 16);
        b->security_key_loaded = 0;
    }
    b->nonce = (uint32_t)GetTickCount() | 1u;
    {
        codol_p224_point_t pt;
        codol_p224_gen_keypair(b->priv, &pt);
        codol_p224_export_pubkey(&pt, b->pub_export);
    }
    return 0;
}

ol_bh_peer_t *ol_battle_find(ol_bh_t *b, uint32_t ip, uint16_t port)
{
    int i;
    if (!b) return NULL;
    for (i = 0; i < OL_BH_MAX_PEERS; i++) {
        ol_bh_peer_t *a = &b->peers[i];
        if (!a->in_use) continue;
        if (a->ip == ip && a->port == port) return a;
    }
    return NULL;
}

ol_bh_peer_t *ol_battle_find_or_alloc(ol_bh_t *b, uint32_t ip, uint16_t port)
{
    ol_bh_peer_t *a = ol_battle_find(b, ip, port);
    int i;
    if (!b) return NULL;
    if (a) return a;
    for (i = 0; i < OL_BH_MAX_PEERS; i++) {
        if (!b->peers[i].in_use) {
            memset(&b->peers[i], 0, sizeof(b->peers[i]));
            b->peers[i].in_use = 1;
            b->peers[i].ip = ip;
            b->peers[i].port = port;
            return &b->peers[i];
        }
    }
    return NULL;
}

/* ① NAT 遍历：29B, pkt[0]==13(0D), pkt[1]==2, pkt[2]==0；尾 6B 必须是
 *    本机地址 127.0.0.1:28960 (0x20 0x71) —— 与 319 参考一致。 */
static int bh_try_nat(const uint8_t *pkt, int len, uint8_t *out, int out_cap)
{
    if (len != 29 || pkt[0] != 13 || pkt[1] != 2 || pkt[2] != 0) return 0;
    if (!(pkt[23] == 127 && pkt[24] == 0 && pkt[25] == 0 && pkt[26] == 1 &&
          pkt[27] == 0x20 && pkt[28] == 0x71)) return 0;
    if (out_cap < 29) return 0;
    memcpy(out, pkt, 29);
    out[0] = 12;
    return 29;
}

/* ② DTLS init: 16B -> 38B cookie */
static int bh_try_init(ol_bh_t *b, uint32_t ip, uint16_t port,
                       const uint8_t *pkt, int len, uint8_t *out, int out_cap)
{
    ol_bh_peer_t *a;
    uint16_t client_tag, server_tag;
    uint64_t session_id;
    int i;

    if (len != OL_BH_INIT_LEN || pkt[0] != 1 || pkt[1] != 2) return 0;
    if (rd16(pkt + 2) != 0) return 0;
    client_tag = rd16(pkt + 6);
    if (client_tag == 0) return 0;
    session_id = rd64(pkt + 8);
    if (session_id == 0) return 0;          /* 会话 id 不能为 0 */
    if (out_cap < OL_BH_COOKIE_LEN) return 0;

    a = ol_battle_find_or_alloc(b, ip, port);
    if (!a) return 0;
    if (a->cookie[0] == 0 || a->client_tag != client_tag ||
        a->session_id != session_id) {
        server_tag = (uint16_t)(bh_rand(b) & 0xFFFF);
        if (server_tag == 0) server_tag = 1;
        a->client_tag = client_tag;
        a->server_tag = server_tag;
        a->session_id = session_id;
        a->key_ready = 0;
        memset(a->cookie, 0, sizeof(a->cookie));
        a->cookie[0] = 2; a->cookie[1] = 2;
        wr16(a->cookie + 2, client_tag);
        wr16(a->cookie + 4, 0);
        wr32(a->cookie + 6, (uint32_t)GetTickCount());
        wr16(a->cookie + 14, server_tag);
        wr16(a->cookie + 16, server_tag);
        wr16(a->cookie + 18, client_tag);
        for (i = 0; i < 4; i++) a->cookie[24 + i] = (uint8_t)(ip >> (i * 8));
        wr16(a->cookie + 28, port);
        wr64(a->cookie + 30, session_id);
    }
    memcpy(out, a->cookie, OL_BH_COOKIE_LEN);
    return OL_BH_COOKIE_LEN;
}

/* ③ 密钥交换：219B -> 114B ack，并派生 transport key */
static int bh_try_kx(ol_bh_t *b, uint32_t ip, uint16_t port,
                     const uint8_t *pkt, int len, uint8_t *out, int out_cap,
                     const char *sec_key_file)
{
    ol_bh_peer_t *a;
    uint8_t shared[28];
    codol_p224_point_t peer_pub;
    uint64_t ksid;

    if (len != OL_BH_KX_LEN || pkt[0] != 3 || pkt[1] != 2) return 0;
    a = ol_battle_find(b, ip, port);
    if (!a || a->cookie[0] == 0) return 0;
    if (rd16(pkt + 2) != rd16(a->cookie + 14)) return 0;   /* 回显 server_tag */
    if (memcmp(pkt + 6, a->cookie, OL_BH_COOKIE_LEN) != 0) return 0;
    ksid = rd64(pkt + 111);
    if (ksid != a->session_id && ksid != 1) return 0;
    if (out_cap < OL_BH_ACK_LEN) return 0;

    /* 每次 KX 重读 securityKey（大厅在客户端 createSession 时可能写新 key） */
    ol_battle_reload_key(b, sec_key_file);

    if (!codol_p224_import_pubkey(pkt + 119, &peer_pub)) return 0;
    if (!codol_p224_ecdh(b->priv, &peer_pub, shared)) return 0;
    codol_derive_transport_key(shared, b->security_key, a->transport_key);
    a->key_ready = 1;
    a->send_seq = 0;
    a->recv_seq = 0;

    memset(out, 0, OL_BH_ACK_LEN);
    out[0] = 4; out[1] = 2;
    out[2] = a->cookie[2]; out[3] = a->cookie[3];   /* client_tag */
    memcpy(out + 6, b->pub_export, 100);
    wr64(out + 106, a->session_id);
    return OL_BH_ACK_LEN;
}

static uint32_t seq_extend(uint32_t last, uint16_t lo)
{
    uint32_t base = last & 0xFFFF0000u;
    int32_t delta = (int32_t)lo - (int32_t)(last & 0xFFFFu);
    if (delta < -32768) base += 0x10000u;
    else if (delta > 32767) { if (base >= 0x10000u) base -= 0x10000u; }
    return base | (uint32_t)lo;
}

int ol_battle_read_data(ol_bh_peer_t *a, const uint8_t *pkt, int len,
                        uint8_t *plain_out, int out_cap)
{
    uint8_t mac[20], seed[6], auth[6 + 2 + OL_BH_MAX_PLAIN];
    uint16_t enc_len;
    uint32_t seq;
    int auth_len;

    if (!a || !a->key_ready) return -1;
    if (len < OL_BH_FRAME_HDR) return -1;
    if (pkt[0] != 6 || pkt[1] != 2) return -1;
    if (pkt[2] != a->cookie[14] || pkt[3] != a->cookie[15]) return -1;
    enc_len = rd16(pkt + 14);
    if ((int)enc_len > len - OL_BH_FRAME_HDR) return -1;
    if ((int)enc_len > out_cap) return -1;
    if ((int)enc_len > OL_BH_MAX_PLAIN) return -1;

    memcpy(auth, pkt, 6);
    memcpy(auth + 6, pkt + 14, (size_t)(2 + enc_len));
    auth_len = 6 + 2 + enc_len;
    codol_hmac_sha1(a->transport_key, 24, auth, (size_t)auth_len, mac);
    if (memcmp(mac, pkt + 6, 8) != 0) return -1;

    a->recv_seq = seq_extend(a->recv_seq, rd16(pkt + 4));
    seq = a->recv_seq;
    seed[0] = (uint8_t)(seq & 0xFF);
    seed[1] = (uint8_t)((seq >> 8) & 0xFF);
    seed[2] = (uint8_t)((seq >> 16) & 0xFF);
    seed[3] = (uint8_t)((seq >> 24) & 0xFF);
    seed[4] = pkt[2]; seed[5] = pkt[3];
    codol_keystream_xor(a->transport_key, seed, pkt + 16, enc_len, plain_out);
    return (int)enc_len;
}

int ol_battle_build_data(ol_bh_peer_t *a, const uint8_t *plain, int len,
                         uint8_t *out, int out_cap)
{
    uint8_t seed[6], mac[20], auth[6 + 2 + OL_BH_MAX_PLAIN];
    uint32_t seq;
    int auth_len;

    if (!a || !a->key_ready || len < 0 || out_cap < OL_BH_FRAME_HDR + len) return 0;
    if (len > OL_BH_MAX_PLAIN) return 0;

    memset(out, 0, OL_BH_FRAME_HDR + (size_t)len);
    out[0] = 6; out[1] = 2;
    out[2] = a->cookie[2]; out[3] = a->cookie[3];        /* 发给客户端 -> client_tag */
    seq = a->send_seq++;
    wr16(out + 4, (uint16_t)seq);
    wr16(out + 14, (uint16_t)len);

    seed[0] = (uint8_t)(seq & 0xFF);
    seed[1] = (uint8_t)((seq >> 8) & 0xFF);
    seed[2] = (uint8_t)((seq >> 16) & 0xFF);
    seed[3] = (uint8_t)((seq >> 24) & 0xFF);
    seed[4] = out[2]; seed[5] = out[3];
    codol_keystream_xor(a->transport_key, seed, plain, (size_t)len, out + 16);

    memcpy(auth, out, 6);
    memcpy(auth + 6, out + 14, (size_t)(2 + len));
    auth_len = 6 + 2 + len;
    codol_hmac_sha1(a->transport_key, 24, auth, (size_t)auth_len, mac);
    memcpy(out + 6, mac, 8);
    return OL_BH_FRAME_HDR + len;
}

int ol_battle_on_packet(ol_bh_t *b, uint32_t ip, uint16_t port,
                        const uint8_t *pkt, int len,
                        uint8_t *out, int out_cap, int *out_len,
                        uint8_t *plain, int plain_cap, int *plain_len)
{
    ol_bh_peer_t *a;
    int n;

    if (out_len) *out_len = 0;
    if (plain_len) *plain_len = 0;
    if (!b || !pkt || len <= 0) return OL_BH_NONE;

    /* 已建立传输密钥的对端：数据帧优先（其首字节 06 不与握手冲突） */
    a = ol_battle_find(b, ip, port);
    if (a && a->key_ready && len >= OL_BH_FRAME_HDR && pkt[0] == 6 && pkt[1] == 2) {
        n = ol_battle_read_data(a, pkt, len, plain, plain_cap);
        if (n >= 0) {
            if (plain_len) *plain_len = n;
            return OL_BH_DATA;
        }
        /* MAC/长度不符：仍继续尝试握手分支（不会误命中） */
    }

    n = bh_try_nat(pkt, len, out, out_cap);
    if (n > 0) { if (out_len) *out_len = n; return OL_BH_NEED_SEND; }

    n = bh_try_init(b, ip, port, pkt, len, out, out_cap);
    if (n > 0) { if (out_len) *out_len = n; return OL_BH_NEED_SEND; }

    n = bh_try_kx(b, ip, port, pkt, len, out, out_cap, NULL);
    if (n > 0) { if (out_len) *out_len = n; return OL_BH_NEED_SEND; }

    /* type-7 保活：只推进收帧序号 */
    if (len >= 6 && pkt[0] == 7 && pkt[1] == 2) {
        a = ol_battle_find(b, ip, port);
        if (a && a->key_ready) a->recv_seq = seq_extend(a->recv_seq, rd16(pkt + 4));
        return OL_BH_KEEPALIVE;
    }
    return OL_BH_NONE;
}

const uint8_t *ol_battle_security_key(const ol_bh_t *b)
{
    return b ? b->security_key : NULL;
}

/* ------------------------------------------------------------------ */
/* 离线自测（无 socket 依赖） */
/* ------------------------------------------------------------------ */
static int bh_self_fails;
#define BCHK(cond, msg) do { if (!(cond)) { printf("[bh_selftest] FAIL %s\n", msg); bh_self_fails++; } } while (0)

int ol_battle_selftest(void)
{
    ol_bh_t b;
    uint8_t out[512], plain[512];
    int out_len = 0, plain_len = 0, n;
    uint32_t ip;
    uint16_t port = 22011;

    bh_self_fails = 0;
    ip = (uint32_t)0x0100007Fu;   /* 127.0.0.1 in memory (LE) */

    /* 固定 key，避免依赖 cwd 下的 key 文件 */
    _putenv_s("OL_BATTLE_SEC_KEY", "0102030405060708090a0b0c0d0e0f10");
    ol_battle_init(&b, NULL);

    /* ① NAT 29B */
    {
        uint8_t nat[29];
        memset(nat, 0, sizeof(nat));
        nat[0] = 13; nat[1] = 2; nat[2] = 0;
        nat[23] = 127; nat[24] = 0; nat[25] = 0; nat[26] = 1;
        nat[27] = 0x20; nat[28] = 0x71;
        n = ol_battle_on_packet(&b, ip, port, nat, 29, out, sizeof(out), &out_len,
                                plain, sizeof(plain), &plain_len);
        BCHK(n == OL_BH_NEED_SEND && out_len == 29 && out[0] == 12, "NAT reply 29B type 12");
    }

    /* ② DTLS init 16B -> cookie 38B */
    {
        uint8_t init[16];
        uint16_t ctag = 0x1234;
        memset(init, 0, sizeof(init));
        init[0] = 1; init[1] = 2;
        wr16(init + 6, ctag);
        wr64(init + 8, 0x1122334455667788ULL);
        n = ol_battle_on_packet(&b, ip, port, init, 16, out, sizeof(out), &out_len,
                                plain, sizeof(plain), &plain_len);
        BCHK(n == OL_BH_NEED_SEND && out_len == 38, "init -> cookie 38B");
        BCHK(out[0] == 2 && out[1] == 2 && rd16(out + 2) == ctag, "cookie header/tag");
        BCHK(rd16(out + 14) != 0 && rd16(out + 14) == rd16(out + 16), "cookie server_tag stable");
        BCHK(rd16(out + 18) == ctag, "cookie echoes client_tag");
        BCHK(rd64(out + 30) == 0x1122334455667788ULL, "cookie session id");
    }

    /* ③ KX：客户端侧自建密钥（固定 priv=1 → G 点） */
    {
        uint8_t cookie[38], kx[219], ack[114];
        uint8_t cpriv[28], shared[28], ckey[24];
        codol_p224_point_t cpub, spub;
        int i;

        memcpy(cookie, out, 38);
        memset(cpriv, 0, sizeof(cpriv));
        cpriv[27] = 1;
        codol_p224_pubkey_from_priv(cpriv, &cpub);

        memset(kx, 0, sizeof(kx));
        kx[0] = 3; kx[1] = 2;
        wr16(kx + 2, rd16(cookie + 14));
        memcpy(kx + 6, cookie, 38);
        wr64(kx + 111, 0x1122334455667788ULL);
        codol_p224_export_pubkey(&cpub, kx + 119);
        n = ol_battle_on_packet(&b, ip, port, kx, 219, out, sizeof(out), &out_len,
                                plain, sizeof(plain), &plain_len);
        BCHK(n == OL_BH_NEED_SEND && out_len == 114, "KX -> 114B ack");
        memcpy(ack, out, 114);
        BCHK(ack[0] == 4 && ack[1] == 2, "ack header");
        BCHK(ack[2] == cookie[2] && ack[3] == cookie[3], "ack echoes client_tag");
        BCHK(rd64(ack + 106) == 0x1122334455667788ULL, "ack session id");
        BCHK(codol_p224_import_pubkey(ack + 6, &spub), "ack pubkey importable");
        BCHK(codol_p224_ecdh(cpriv, &spub, shared), "client ecdh");
        codol_derive_transport_key(shared, b.security_key, ckey);
        {
            ol_bh_peer_t *a = ol_battle_find(&b, ip, port);
            BCHK(a && a->key_ready, "assoc key_ready");
            BCHK(a && memcmp(ckey, a->transport_key, 24) == 0, "transport keys agree");
            if (a) {
                /* ④ 出站数据帧：客户端侧独立验 HMAC/解密 */
                const char *msg = "hello-codol";
                uint8_t frame[128], dplain[128], seed[6], auth[64], mac[20];
                uint16_t fseq = 0;
                int flen = ol_battle_build_data(a, (const uint8_t *)msg, 11,
                                                frame, sizeof(frame));
                BCHK(flen == 16 + 11, "build_data length");
                BCHK(frame[0] == 6 && frame[1] == 2, "frame header");
                BCHK(frame[2] == cookie[2] && frame[3] == cookie[3], "frame tag = client_tag");
                BCHK(rd16(frame + 14) == 11, "frame len field");
                fseq = rd16(frame + 4);
                memcpy(auth, frame, 6);
                memcpy(auth + 6, frame + 14, 2 + 11);
                codol_hmac_sha1(ckey, 24, auth, 6 + 2 + 11, mac);
                BCHK(memcmp(mac, frame + 6, 8) == 0, "frame hmac");
                seed[0] = (uint8_t)(fseq & 0xFF); seed[1] = (uint8_t)(fseq >> 8);
                seed[2] = 0; seed[3] = 0; seed[4] = frame[2]; seed[5] = frame[3];
                codol_keystream_xor(ckey, seed, frame + 16, 11, dplain);
                BCHK(memcmp(dplain, msg, 11) == 0, "frame ciphertext decrypts");

                /* ⑤ 入站数据帧：按客户端口径构造（tag = server_tag = cookie[14..15]） */
                {
                    uint16_t cseq = 5;
                    uint8_t cmsg[11], cframe[64], cseed[6];
                    memcpy(cmsg, msg, 10); cmsg[10] = 0x42;
                    memset(cframe, 0, sizeof(cframe));
                    cframe[0] = 6; cframe[1] = 2;
                    cframe[2] = cookie[14]; cframe[3] = cookie[15];
                    wr16(cframe + 4, cseq);
                    wr16(cframe + 14, 11);
                    cseed[0] = (uint8_t)(cseq & 0xFF); cseed[1] = (uint8_t)(cseq >> 8);
                    cseed[2] = 0; cseed[3] = 0; cseed[4] = cframe[2]; cseed[5] = cframe[3];
                    codol_keystream_xor(ckey, cseed, cmsg, 11, cframe + 16);
                    memcpy(auth, cframe, 6);
                    memcpy(auth + 6, cframe + 14, 2 + 11);
                    codol_hmac_sha1(ckey, 24, auth, 6 + 2 + 11, mac);
                    memcpy(cframe + 6, mac, 8);
                    n = ol_battle_on_packet(&b, ip, port, cframe, 16 + 11,
                                            out, sizeof(out), &out_len,
                                            plain, sizeof(plain), &plain_len);
                    BCHK(n == OL_BH_DATA && plain_len == 11, "client frame -> DATA");
                    BCHK(memcmp(plain, cmsg, 11) == 0, "client frame plaintext");

                    /* 篡改拒绝 */
                    cframe[16] ^= 0x01;
                    n = ol_battle_on_packet(&b, ip, port, cframe, 16 + 11,
                                            out, sizeof(out), &out_len,
                                            plain, sizeof(plain), &plain_len);
                    BCHK(n != OL_BH_DATA, "tampered frame rejected");
                }

                /* ⑥ type-7 保活：只推进 recv_seq */
                {
                    uint8_t ka[6];
                    uint32_t before = a->recv_seq;
                    ka[0] = 7; ka[1] = 2; ka[2] = 0; ka[3] = 0;
                    wr16(ka + 4, (uint16_t)((before & 0xFFFF) + 3));
                    n = ol_battle_on_packet(&b, ip, port, ka, 6, out, sizeof(out),
                                            &out_len, plain, sizeof(plain), &plain_len);
                    BCHK(n == OL_BH_KEEPALIVE, "type7 -> KEEPALIVE");
                    BCHK(a->recv_seq == before + 3, "type7 advances recv_seq");
                }
            }
        }
    }

    _putenv_s("OL_BATTLE_SEC_KEY", "");
    printf("[bh_selftest] %s (%d failure%s)\n",
           bh_self_fails ? "FAIL" : "PASS", bh_self_fails,
           bh_self_fails == 1 ? "" : "s");
    return bh_self_fails;
}
