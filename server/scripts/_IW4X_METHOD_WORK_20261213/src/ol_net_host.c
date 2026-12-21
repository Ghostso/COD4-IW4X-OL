/* ol_net_host.c
 *
 * CODOL 3.19 战斗服网络宿主（UDP 28960）。
 *
 * 分层（自下而上，全部照 319 参考实现的实机定案字节）：
 *   1) ol_battle_host：NAT 29B / DTLS init 16B→cookie 38B / KX 219B→114B ack /
 *      数据帧 06 02 <tag> <seq> <hmac8> <len> <cipher>（AES-128 流 + HMAC-SHA1[:8]）。
 *   2) 明文层：
 *      - 0xFFFFFFFF 开头 → OOB 文本命令：
 *          getchallenge <a1> "<cli>" → challengeResponse <srv> <cli> 0 xproto 18
 *              （★ srv 低字节恒 0：客户端输入掩码 = longA 低字节，见 319 注释）
 *          connect ... → connectResponse，200ms 后调度 gamestate
 *          heartbeat → heartbeatresponse
 *          stats / index / total / chunk → statResponse <missing 位掩码>
 *          gamestateupdate N → 记录 stage；stage 6 置 Ready
 *          cancelConnect → 标记 cancelled（忽略；stage6 后客户端也会发）
 *      - netchan 上行帧：13B 头 [head:4][serverId:1][ack:4][relAck:4]；
 *          FAT 分片（head & 0x80000000）先经 codol_fat_receive 式重组；
 *          body 掩码 = (ack ^ 1 ^ serverId) & 0xFF；
 *          ol_usercmd_parse(body, blen, ack, base, &list)；
 *          基线查 input_baselines[ack % 513]（精确匹配，缺失且已发快照则拒绝）。
 *   3) 下行：快照 = [seq:4] + build 的 state，掩码 (seq^1)&0xFF（OL_NET_MASK=1 时）
 *      或按 319 参考掩码（仅当 longA 低字节为 0 才安全 —— 我们用裸 seq + RELIABLE
 *      混入语义照 battle_server.py:1379）；随后 ol_battle_build_data 加密。
 *      gamestate = [seq:4] + state，掩码 (seq^1)&0xFF 从 byte 8 起（REF 语义）。
 *
 * 发送/接收均为非阻塞; 单线程。peer 表 8 槽，与 ol_battle_host 的 peer 表一一对应
 * （按 ip:port 匹配分配同序号）。
 */
#include "ol_net_host.h"
#include "ol_battle_host.h"
#include "codol_crypto.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#pragma comment(lib, "ws2_32.lib")

typedef struct {
    uint32_t  seq;
    ol_ucmd_t cmd;
} ol_net_baseline_t;

typedef struct {
    int      in_use;
    uint32_t ip;             /* network order */
    uint16_t port;           /* host order */
    int      connected;      /* OOB connect 已收到 */
    int      ready;          /* 已解出 netchan 帧 */
    int      cancelled;
    int      gs_loading;     /* 收到 gamestateupdate 1..6 */
    int      gs_sent;
    uint32_t gs_due_ms;      /* 0 = 无调度 */
    uint32_t gs_attempts;
    int      snap_sent;
    uint32_t snap_due_ms;    /* 0 = 未排程 */
    uint32_t snap_epoch_ms;
    uint32_t last_rx_ms;
    uint32_t input_ack;      /* 最近 messageAck */
    ol_net_baseline_t *baselines;   /* heap: 513 entries, allocated lazily */
    /* FAT 重组（10B 头 + stride 1154） */
    uint32_t fat_seq;
    uint16_t fat_stride;
    uint8_t  fat_last;
    int      fat_in_use;
    uint32_t fat_bits[4];
    uint32_t fat_bytes;
    uint8_t *fat_buf;        /* heap: 4 + 32768, allocated on first FAT use */
    /* 客户端可靠命令（最近一条，供下行掩码混入） */
    char     rel_cmd[128];
    /* 最近一条已处理的 usercmd（作为下行快照 seq 的输入基线） */
    ol_ucmd_t last_cmd;
    int       have_last_cmd;
} ol_net_client_t;

static SOCKET             g_sock = INVALID_SOCKET;
static int                g_wsa = 0;
static ol_net_client_t    g_clients[OL_NET_MAX_CLIENTS];
static ol_bh_t            g_battle;
static int                g_battle_ready = 0;
static uint32_t           g_netchan_seq = 1;
static uint8_t           *g_gs_buf = NULL;
static int                g_gs_len = 0;
static void             (*g_cb)(int, const ol_ucmd_t *, void *) = NULL;
static void              *g_cb_ctx = NULL;

#define OL_NET_OOB_MAX 160
#define OL_NET_BUF_MAX 2048

static void ol_net_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)((v >> 24) & 0xFF);
}
static uint32_t ol_net_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int ol_net_find_slot(uint32_t ip, uint16_t port)
{
    int i;
    for (i = 0; i < OL_NET_MAX_CLIENTS; i++) {
        ol_net_client_t *c = &g_clients[i];
        if (c->in_use && c->ip == ip && c->port == port) return i;
    }
    return -1;
}

/* peer struct 索引与 client 槽保持同号（ol_battle_host peers[] 与 g_clients[] 都 8 槽）。
 * 这里通过 ip/port 在 ol_battle_host 里查到的指针与 g_clients 槽一致分配。 */
static int ol_net_add_slot(uint32_t ip, uint16_t port)
{
    ol_bh_peer_t *bp;
    int i;
    if (ol_net_find_slot(ip, port) >= 0) return ol_net_find_slot(ip, port);
    bp = ol_battle_find_or_alloc(&g_battle, ip, port);
    if (!bp) return -1;
    i = (int)(bp - &g_battle.peers[0]);
    if (i < 0 || i >= OL_NET_MAX_CLIENTS) return -1;
    if (!g_clients[i].in_use) {
        memset(&g_clients[i], 0, sizeof(g_clients[i]));
        g_clients[i].in_use = 1;
        g_clients[i].ip = ip;
        g_clients[i].port = port;
    }
    return i;
}

static void ol_net_send_frame_to(int client, const uint8_t *plain, int len)
{
    ol_bh_peer_t *a;
    uint8_t frame[OL_BH_MAX_PKT];
    int flen;
    if (client < 0 || client >= OL_NET_MAX_CLIENTS) return;
    a = ol_battle_find_or_alloc(&g_battle, g_clients[client].ip, g_clients[client].port);
    if (!a || !a->key_ready) return;
    flen = ol_battle_build_data(a, plain, len, frame, sizeof(frame));
    if (flen <= 0) return;
    {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = g_clients[client].ip;
        dst.sin_port = htons(g_clients[client].port);
        sendto(g_sock, (const char *)frame, flen, 0,
               (struct sockaddr *)&dst, sizeof(dst));
    }
}

/* FF FF FF FF + text + 00 */
static void ol_net_send_oob(int client, const char *text)
{
    uint8_t buf[OL_NET_OOB_MAX];
    size_t tl = strlen(text);
    if (tl > OL_NET_OOB_MAX - 6) return;
    buf[0] = buf[1] = buf[2] = buf[3] = 0xFF;
    memcpy(buf + 4, text, tl);
    buf[4 + tl] = 0;
    ol_net_send_frame_to(client, buf, (int)(5 + tl));
}

/* ---------- gamestate 下发（异步定时，由 ol_net_poll 驱动） ---------- */
static void ol_net_pump(int client, uint32_t now_ms)
{
    ol_net_client_t *c = &g_clients[client];
    if (!c->in_use) return;
    if (c->gs_due_ms && now_ms >= c->gs_due_ms && !c->gs_loading &&
        !c->cancelled && c->gs_attempts < 20 && g_gs_buf && g_gs_len > 0) {
        uint8_t payload[4 + 1100];
        uint32_t seq = g_netchan_seq++;
        int mask = (int)((seq ^ 1u) & 0xFFu);
        int i, total;
        if (g_gs_len > 1100) return;
        ol_net_put32(payload, seq);
        memcpy(payload + 4, g_gs_buf, (size_t)g_gs_len);
        for (i = 8; i < 4 + g_gs_len; i++) payload[i] ^= (uint8_t)mask;
        total = 4 + g_gs_len;
        ol_net_send_frame_to(client, payload, total);
        c->gs_sent = 1;
        c->gs_attempts++;
        /* 每 2s 重发直到客户端回 gamestateupdate (gs_loading) —— 参照
         * battle_server.py pump_gamestate 的 2.0s 周期。 */
        c->gs_due_ms = now_ms + 2000;
        if (c->gs_due_ms == 0) c->gs_due_ms = 1;
        printf("[net] TX_GAMESTATE seq=%u state=%dB (attempt %u) client=%d\n",
               (unsigned)seq, g_gs_len, (unsigned)c->gs_attempts, client);
        fflush(stdout);
        if (!c->snap_due_ms) {
            c->snap_due_ms = now_ms + 500;
            c->snap_epoch_ms = 0;
        }
    }
    /* 快照调度：gamestate 发出后 500ms 起（或 gamestateupdate 6），每 25ms 一帧；
     * 但真正的快照内容由 ol_probe 的 live 循环在 (g_live_idx%8)==1 时构建 ——
     * 这里只维护使能门。 */
}

static void ol_net_handle_oob(int client, const uint8_t *data, int len)
{
    ol_net_client_t *c = &g_clients[client];
    char cmd[256];
    int i;
    for (i = 0; i < (int)sizeof(cmd) - 1 && 4 + i < len && data[4 + i]; i++)
        cmd[i] = (char)data[4 + i];
    cmd[i] = 0;
    c->last_rx_ms = GetTickCount();

    if (strncmp(cmd, "getchallenge ", 13) == 0) {
        /* 回显客户端 challenge；srv 低字节恒为 0（输入掩码 = longA 低字节）。 */
        char arg1[32], cli[112], resp[192];
        const char *p = cmd + 13;
        size_t n = 0;
        uint32_t srv;
        while (*p == ' ') p++;
        while (*p && *p != ' ' && n < sizeof(arg1) - 1) arg1[n++] = *p++;
        arg1[n] = 0;
        while (*p == ' ') p++;
        if (*p == '"') p++;
        n = 0;
        while (*p && *p != '"' && *p != ' ' && n < sizeof(cli) - 1) cli[n++] = *p++;
        cli[n] = 0;
        /* ★ 必须回 "challengeResponse 1"：客户端把 arg1(=1) 写进 [C+0x138]，
         *   派发前掩码 = longA_low ^ [C+0x138]，即 (seq^1)&0xFF —— 与
         *   battle_server.py / C# 战斗服（实机到过 stage6/entered world）
         *   完全一致。srv 若取其它值，客户端掩码就与下行快照掩码对不上。 */
        srv = 1;
        snprintf(resp, sizeof(resp), "challengeResponse 1");
        ol_net_send_oob(client, resp);
        printf("[net] OOB getchallenge arg1='%s' echo='%s' -> '%s'\n",
               arg1, cli, resp);
        fflush(stdout);
    } else if (strncmp(cmd, "connect ", 8) == 0) {
        c->connected = 1;
        c->cancelled = 0;
        ol_net_send_oob(client, "connectResponse");
        if (!c->gs_sent && !c->gs_loading && !c->gs_due_ms) {
            uint32_t due = GetTickCount() + 200;
            c->gs_due_ms = due ? due : 1;   /* connect 应答后 200ms 发 gamestate */
        }
        printf("[net] OOB connect -> connectResponse client=%d\n", client);
        fflush(stdout);
    } else if (strcmp(cmd, "heartbeat") == 0) {
        ol_net_send_oob(client, "heartbeatresponse");
    } else if (strncmp(cmd, "stats", 5) == 0) {
        /* stats\0 index@10 total(u16 LE)@11 chunk@13 ; 1238B/chunk */
        if (len >= 13) {
            uint8_t index = data[10];
            uint16_t total = (uint16_t)(data[11] | (data[12] << 8));
            if (total >= 1 && total <= 32768) {
                int count = (total + 1237) / 1238;
                if (index < count) {
                    char resp[40];
                    uint32_t missing = 0xFFFFFFFFu;
                    /* 简化：单块就位即可回 0（真实统计内容不用于玩法） */
                    if (count <= 31) missing = 0;
                    snprintf(resp, sizeof(resp), "statResponse %u", (unsigned)missing);
                    ol_net_send_oob(client, resp);
                }
            }
        }
    } else if (strncmp(cmd, "gamestateupdate ", 16) == 0) {
        int stage = atoi(cmd + 16);
        printf("[net] RX_GAMESTATE_PROGRESS stage=%d client=%d\n", stage, client);
        fflush(stdout);
        if (stage >= 1 && stage <= 6) { c->gs_loading = 1; c->gs_due_ms = 0; }
        if (stage == 6) {
            c->ready = 1;
            if (!c->snap_due_ms) {
                c->snap_due_ms = 1;
                c->snap_epoch_ms = 0;
            }
        }
    } else if (strncmp(cmd, "cancelConnect", 13) == 0) {
        c->cancelled = 1;
        printf("[net] RX_CANCEL_CONNECT client=%d\n", client);
        fflush(stdout);
    }
}

/* ---------- FAT 重组（10B 头，stride 1154），返回 >0 为完整消息长度 ---------- */
static uint8_t *ol_net_fat_buf(ol_net_client_t *c)
{
    if (!c->fat_buf)
        c->fat_buf = (uint8_t *)malloc(4u + 32768u);
    return c->fat_buf;
}

static int ol_net_fat_receive(ol_net_client_t *c, const uint8_t *pkt, int len,
                              uint8_t *out_buf, int out_cap)
{
    uint32_t raw, seq, start, i;
    uint8_t idx, last;
    uint16_t stride, flen;
    uint8_t *fbuf;

    if (len < 10) return -1;
    fbuf = ol_net_fat_buf(c);
    if (!fbuf) return -1;
    raw = ol_net_get32(pkt);
    if (!(raw & 0x80000000u)) return -1;
    if (raw & 0x20000000u) return -1;           /* ack 包：忽略 */
    seq = raw & 0x1FFFFFFFu;
    idx = pkt[4]; last = pkt[5];
    stride = (uint16_t)(pkt[6] | (pkt[7] << 8));
    flen = (uint16_t)(pkt[8] | (pkt[9] << 8));
    if (seq == 0 || idx > last || last >= 128 || stride != 1154 ||
        flen > stride || len < 10 + (int)flen || (idx != last && flen != stride))
        return -1;
    if (c->fat_seq != seq) {
        if (c->fat_seq != 0 && seq < c->fat_seq) return -1;
        c->fat_seq = seq; c->fat_stride = stride; c->fat_last = last;
        c->fat_in_use = 1; c->fat_bytes = 0;
        memset(c->fat_bits, 0, sizeof(c->fat_bits));
        ol_net_put32(fbuf, seq);
    } else if (c->fat_last != last || c->fat_stride != stride) {
        return -1;
    }
    if (c->fat_bits[idx >> 5] & (1u << (idx & 31))) return 0;
    start = (uint32_t)idx * stride;
    if (start + flen > 32768) return -1;
    memcpy(fbuf + 4 + start, pkt + 10, flen);
    c->fat_bits[idx >> 5] |= (1u << (idx & 31));
    c->fat_bytes += flen;
    for (i = 0; i <= last; i++)
        if (!(c->fat_bits[i >> 5] & (1u << (i & 31)))) return 0;
    {
        int total = (int)(4 + c->fat_bytes);
        if (total > out_cap) return -1;
        memcpy(out_buf, fbuf, (size_t)total);
        c->fat_seq = 0; c->fat_in_use = 0;
        return total;
    }
}

/* ---------- netchan 明文帧处理 ---------- */
static void ol_net_handle_netchan(int client, const uint8_t *frame, int flen)
{
    ol_net_client_t *c = &g_clients[client];
    uint32_t head, ack;
    uint8_t body[4096];
    uint8_t m;
    int blen, i;
    ol_ucmd_list_t list;

    if (flen < 13) return;
    head = ol_net_get32(frame);
    ack = ol_net_get32(frame + 5) & 0x1FFFFFFFu;
    blen = flen - 13;
    if (blen > (int)sizeof(body)) return;
    m = (uint8_t)((ack ^ 1u ^ (uint32_t)frame[4]) & 0xFFu);
    for (i = 0; i < blen; i++) body[i] = (uint8_t)(frame[13 + i] ^ m);
    c->input_ack = ack;
    if (blen <= 0) return;

    /* baseline：精确匹配 baselines[ack%513]；无匹配且已发过快照 → 拒绝 */
    {
        const ol_ucmd_t *base = NULL;
        if (ack > 0 && c->baselines && c->baselines[ack % 513u].seq == ack)
            base = &c->baselines[ack % 513u].cmd;
        else if (c->snap_sent && ack > 0)
            return;
        if (!ol_usercmd_parse(body, blen, ack, base, &list))
            return;
    }
    if (list.reliable_count > 0) {
        for (i = 0; i < list.reliable_count; i++) {
            strncpy(c->rel_cmd, list.reliable[i], sizeof(c->rel_cmd) - 1);
            c->rel_cmd[sizeof(c->rel_cmd) - 1] = 0;
            printf("[net] RX_RELIABLE client=%d cmd='%s'\n", client, list.reliable[i]);
        }
    }
    for (i = 0; i < list.count; i++) {
        if (g_cb) g_cb(client, &list.cmds[i], g_cb_ctx);
    }
    if (list.count > 0) {
        c->last_cmd = list.cmds[list.count - 1];
        c->have_last_cmd = 1;
    }
    c->ready = 1;
}

static void ol_net_handle_plain(int client, const uint8_t *plain, int len)
{
    ol_net_client_t *c = &g_clients[client];
    if (len >= 4 && plain[0] == 0xFF && plain[1] == 0xFF &&
        plain[2] == 0xFF && plain[3] == 0xFF) {
        ol_net_handle_oob(client, plain, len);
        return;
    }
    if (len < 14) return;
    /* FAT 分片 */
    if (ol_net_get32(plain) & 0x80000000u) {
        static uint8_t *fax = NULL;
        int n;
        if (!fax) fax = (uint8_t *)malloc(4u + 32768u);
        if (!fax) return;
        n = ol_net_fat_receive(c, plain, len, fax, 4 + 32768);
        if (n > 0) ol_net_handle_netchan(client, fax, n);
        return;
    }
    ol_net_handle_netchan(client, plain, len);
}

static void ol_net_handle_packet(uint32_t ip, uint16_t port,
                                 const uint8_t *data, int len,
                                 uint32_t now_ms)
{
    uint8_t out[1024], plain[OL_BH_MAX_PKT];
    int out_len = 0, plain_len = 0;
    int rc, client;

    if (!g_battle_ready) return;
    client = ol_net_find_slot(ip, port);
    if (client < 0) client = ol_net_add_slot(ip, port);
    if (client < 0) { ol_battle_on_packet(&g_battle, ip, port, data, len,
                                           out, sizeof(out), &out_len,
                                           plain, sizeof(plain), &plain_len); return; }
    g_clients[client].last_rx_ms = now_ms;
    rc = ol_battle_on_packet(&g_battle, ip, port, data, len,
                             out, sizeof(out), &out_len,
                             plain, sizeof(plain), &plain_len);
    if (rc == OL_BH_NEED_SEND && out_len > 0) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_addr.s_addr = ip;
        dst.sin_port = htons(port);
        sendto(g_sock, (const char *)out, out_len, 0,
               (struct sockaddr *)&dst, sizeof(dst));
        return;
    }
    if (rc == OL_BH_DATA) {
        ol_net_handle_plain(client, plain, plain_len);
    }
    (void)now_ms;
}

void ol_net_poll(uint32_t now_ms)
{
    uint8_t buf[OL_NET_BUF_MAX];
    struct sockaddr_in peer;
    int peerlen, n, i;
    uint32_t ms = now_ms ? now_ms : GetTickCount();

    if (g_sock == INVALID_SOCKET) return;
    for (;;) {
        peerlen = sizeof(peer);
        n = (int)recvfrom(g_sock, (char *)buf, sizeof(buf), 0,
                          (struct sockaddr *)&peer, &peerlen);
        if (n <= 0) break;
        ol_net_handle_packet((uint32_t)peer.sin_addr.s_addr,
                             ntohs(peer.sin_port), buf, n, ms);
    }
    for (i = 0; i < OL_NET_MAX_CLIENTS; i++) {
        if (g_clients[i].in_use) ol_net_pump(i, ms);
    }
}

int ol_net_init(uint16_t port)
{
    struct sockaddr_in addr;
    WSADATA wsa;
    u_long nb = 1;
    int i;

    ol_net_shutdown();
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 1;
    g_wsa = 1;
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) { ol_net_shutdown(); return 2; }
    if (ioctlsocket(g_sock, FIONBIO, &nb) != 0) { ol_net_shutdown(); return 3; }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(g_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ol_net_shutdown(); return 4;
    }
    for (i = 0; i < OL_NET_MAX_CLIENTS; i++) {
        if (g_clients[i].fat_buf) free(g_clients[i].fat_buf);
        if (g_clients[i].baselines) free(g_clients[i].baselines);
        memset(&g_clients[i], 0, sizeof(g_clients[i]));
    }
    {
        const char *kf = getenv("OL_BATTLE_SEC_KEY_FILE");
        ol_battle_set_key_file(kf && *kf ? kf : NULL);
    }
    ol_battle_init(&g_battle, NULL);
    g_battle_ready = 1;
    g_netchan_seq = 1;
    return 0;
}

void ol_net_shutdown(void)
{
    if (g_sock != INVALID_SOCKET) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
    }
    if (g_wsa) { WSACleanup(); g_wsa = 0; }
    g_battle_ready = 0;
}

int ol_net_set_gamestate(const uint8_t *buf, int len)
{
    if (g_gs_buf) { free(g_gs_buf); g_gs_buf = NULL; g_gs_len = 0; }
    if (!buf || len <= 0 || len > 1100) return 0;
    g_gs_buf = (uint8_t *)malloc((size_t)len);
    if (!g_gs_buf) return 1;
    memcpy(g_gs_buf, buf, (size_t)len);
    g_gs_len = len;
    return 0;
}

uint32_t ol_net_client_ack(int client)
{
    if (client < 0 || client >= OL_NET_MAX_CLIENTS) return 0;
    if (!g_clients[client].in_use) return 0;
    return g_clients[client].input_ack;
}

int ol_net_client_connected(int client)
{
    if (client < 0 || client >= OL_NET_MAX_CLIENTS) return 0;
    return g_clients[client].in_use && g_clients[client].connected;
}

int ol_net_peer_count(void)
{
    int i, n = 0;
    for (i = 0; i < OL_NET_MAX_CLIENTS; i++) if (g_clients[i].in_use) n++;
    return n;
}

int ol_net_client_can_snap(int client)
{
    if (client < 0 || client >= OL_NET_MAX_CLIENTS) return 0;
    if (!g_clients[client].in_use || !g_clients[client].connected) return 0;
    return (g_clients[client].gs_sent || g_clients[client].gs_loading) ? 1 : 0;
}

int ol_net_send_snapshot(int client, const uint8_t *buf, int len)
{
    static uint8_t *payload = NULL;
    uint32_t seq;
    int i, mask, total;
    if (client < 0 || client >= OL_NET_MAX_CLIENTS) return 1;
    if (!g_clients[client].in_use) return 2;
    if (!buf || len <= 0 || 4 + len > 4 + 2048) return 3;
    if (!payload) payload = (uint8_t *)malloc(4u + 2048u);
    if (!payload) return 4;
    seq = g_netchan_seq++;
    ol_net_put32(payload, seq);
    memcpy(payload + 4, buf, (size_t)len);
    total = 4 + len;
    /* 掩码：与 battle_server.py:1379 同语义（(seq^1)&0xFF，混入可靠命令字符）。 */
    mask = (int)((seq ^ 1u) & 0xFFu);
    {
        const char *cmd = g_clients[client].rel_cmd;
        int cl = (int)strlen(cmd);
        for (i = 8; i < total; i++) {
            if (cl > 0)
                mask = (mask ^ (((unsigned char)cmd[(i - 8) % cl]) << ((i - 8) & 1)) & 0xFF) & 0xFF;
            payload[i] ^= (uint8_t)mask;
        }
    }
    ol_net_send_frame_to(client, payload, total);
    /* 记录本帧 seq 的输入基线（参照 battle_server.py:1367-1375）：客户端下一批
     * usercmd 会以该 seq 为 delta 基线。 */
    {
        ol_net_client_t *c = &g_clients[client];
        if (!c->baselines)
            c->baselines = (ol_net_baseline_t *)calloc(513u, sizeof(ol_net_baseline_t));
        if (c->baselines) {
            ol_net_baseline_t *b = &c->baselines[seq % 513u];
            memset(b, 0, sizeof(*b));
            b->seq = seq;
            if (c->have_last_cmd) b->cmd = c->last_cmd;
            b->cmd.word34 = 2047;
        }
    }
    g_clients[client].snap_sent = 1;
    return 0;
}

void ol_net_set_usercmd_cb(void (*cb)(int client, const ol_ucmd_t *cmd, void *ctx),
                           void *ctx)
{
    g_cb = cb;
    g_cb_ctx = ctx;
}

/* ------------------------------------------------------------------ */
/* 回环自测：完整协议链（无引擎）。返回 0 = 通过。 */
/* ------------------------------------------------------------------ */
static int g_st_hits;
static void ol_net_st_cb(int client, const ol_ucmd_t *cmd, void *ctx)
{
    (void)client; (void)ctx;
    if (cmd && cmd->time == 0x10u) g_st_hits++;
}

static int ol_net_st_recv(SOCKET c, uint8_t *buf, int cap)
{
    int n, wait;
    for (wait = 0; wait < 200; wait++) {
        struct sockaddr_in peer;
        int pl = sizeof(peer);
        n = (int)recvfrom(c, (char *)buf, cap, 0, (struct sockaddr *)&peer, &pl);
        if (n > 0) return n;
        Sleep(2);
    }
    return 0;
}

static uint16_t rd16_(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint64_t rd64_(const uint8_t *p)
{
    uint64_t v = 0;
    int i;
    for (i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
static void wr16_(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr64_(uint8_t *p, uint64_t v)
{
    int i;
    for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (i * 8));
}

int ol_net_selftest(void)
{
    int rc = 1;
    SOCKET c = INVALID_SOCKET;
    struct sockaddr_in srv;
    uint8_t buf[OL_NET_BUF_MAX], dec[OL_NET_BUF_MAX], frame[OL_NET_BUF_MAX];
    int n, i;
    uint8_t cpriv[28], ckey[24];
    codol_p224_point_t cpub, spub;
    uint16_t ctag = 0x1234, stag = 0;
    uint64_t sid = 0x1122334455667788ULL;
    uint8_t cookie[38];

    g_st_hits = 0;
    _putenv_s("OL_BATTLE_SEC_KEY", "0102030405060708090a0b0c0d0e0f10");
    ol_net_set_usercmd_cb(ol_net_st_cb, NULL);
    if (ol_net_init(0) != 0) goto done;
    {
        int alen = sizeof(srv);
        if (getsockname(g_sock, (struct sockaddr *)&srv, &alen) != 0) goto done;
        srv.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        srv.sin_port = srv.sin_port;   /* already bound port */
    }
    {
        /* 注意：ol_net_init 里 bind 到 INADDR_ANY，目标用回环 + 实际端口 */
    }
    c = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (c == INVALID_SOCKET) goto done;

    /* ① DTLS init 16B -> cookie 38B */
    {
        uint8_t init[16];
        memset(init, 0, sizeof(init));
        init[0] = 1; init[1] = 2;
        wr16_(init + 6, ctag);
        wr64_(init + 8, sid);
        if (sendto(c, (const char *)init, 16, 0, (struct sockaddr *)&srv, sizeof(srv)) <= 0) goto done;
        ol_net_poll(0);
        n = ol_net_st_recv(c, buf, sizeof(buf));
        if (n != 38) goto done;
        memcpy(cookie, buf, 38);
        stag = rd16_(cookie + 14);
        if (cookie[0] != 2 || cookie[1] != 2 || rd16_(cookie + 2) != ctag ||
            stag == 0 || rd64_(cookie + 30) != sid) goto done;
    }

    /* ② KX 219B -> 114B ack；客户端侧派生传输密钥 */
    {
        uint8_t kx[219], ack[114];
        uint8_t shared[28];
        memset(cpriv, 0, sizeof(cpriv)); cpriv[27] = 1;
        codol_p224_pubkey_from_priv(cpriv, &cpub);
        memset(kx, 0, sizeof(kx));
        kx[0] = 3; kx[1] = 2;
        wr16_(kx + 2, stag);
        memcpy(kx + 6, cookie, 38);
        wr64_(kx + 111, sid);
        codol_p224_export_pubkey(&cpub, kx + 119);
        if (sendto(c, (const char *)kx, 219, 0, (struct sockaddr *)&srv, sizeof(srv)) <= 0) goto done;
        ol_net_poll(0);
        n = ol_net_st_recv(c, buf, sizeof(buf));
        if (n != 114) goto done;
        memcpy(ack, buf, 114);
        if (ack[0] != 4 || ack[1] != 2 || ack[2] != cookie[2] || ack[3] != cookie[3]) goto done;
        if (rd64_(ack + 106) != sid) goto done;
        if (!codol_p224_import_pubkey(ack + 6, &spub)) goto done;
        if (!codol_p224_ecdh(cpriv, &spub, shared)) goto done;
        {
            /* 客户端侧 transport key（与服务器共用的 key 推导） */
            uint8_t kb[16];
            memcpy(kb, "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f\x10", 16);
            codol_derive_transport_key(shared, kb, ckey);
        }
    }

    /* ③ 加密数据帧：构造 06 02 <server_tag> <seq> ... 内层为 OOB getchallenge */
    {
        uint8_t plain[128], frame_u[256];
        const char *gc = "getchallenge 0 \"selftest\"";
        int plen, flen;
        uint16_t seq = 1;
        uint8_t seed[6], mac[20], auth[64];
        plain[0] = plain[1] = plain[2] = plain[3] = 0xFF;
        memcpy(plain + 4, gc, strlen(gc) + 1);
        plen = 4 + (int)strlen(gc) + 1;
        memset(frame_u, 0, sizeof(frame_u));
        frame_u[0] = 6; frame_u[1] = 2;
        frame_u[2] = cookie[14]; frame_u[3] = cookie[15];
        wr16_(frame_u + 4, seq);
        wr16_(frame_u + 14, (uint16_t)plen);
        seed[0] = (uint8_t)(seq & 0xFF); seed[1] = (uint8_t)(seq >> 8);
        seed[2] = 0; seed[3] = 0; seed[4] = frame_u[2]; seed[5] = frame_u[3];
        codol_keystream_xor(ckey, seed, plain, (size_t)plen, frame_u + 16);
        memcpy(auth, frame_u, 6);
        memcpy(auth + 6, frame_u + 14, (size_t)(2 + plen));
        codol_hmac_sha1(ckey, 24, auth, (size_t)(6 + 2 + plen), mac);
        memcpy(frame_u + 6, mac, 8);
        flen = 16 + plen;
        if (sendto(c, (const char *)frame_u, flen, 0, (struct sockaddr *)&srv, sizeof(srv)) <= 0) goto done;
        ol_net_poll(0);
        n = ol_net_st_recv(c, buf, sizeof(buf));
        if (n < 16) goto done;
        /* 解密响应帧：tag = client_tag (cookie[2..3]) */
        {
            uint16_t rseq = rd16_(buf + 4);
            uint16_t rlen = rd16_(buf + 14);
            uint8_t rseed[6];
            if (buf[0] != 6 || buf[1] != 2 || buf[2] != cookie[2] || buf[3] != cookie[3]) goto done;
            if (rseq != 0) goto done;   /* 服务器 send_seq 从 0 开始 */
            rseed[0] = (uint8_t)(rseq & 0xFF); rseed[1] = (uint8_t)(rseq >> 8);
            rseed[2] = 0; rseed[3] = 0; rseed[4] = buf[2]; rseed[5] = buf[3];
            codol_keystream_xor(ckey, rseed, buf + 16, rlen, dec);
            if (rlen < 5 + 11 || memcmp(dec, "\xFF\xFF\xFF\xFF", 4) != 0 ||
                strncmp((const char *)dec + 4, "challengeResponse ", 18) != 0)
                goto done;
        }
    }

    /* ④ 加密数据帧：OOB connect -> connectResponse */
    {
        uint8_t plain[128], fu[256];
        const char *cn = "connect \\connect\\selftest";
        int plen, flen, n2;
        uint16_t seq = 2;
        uint8_t seed[6], mac[20], auth[64];
        plain[0] = plain[1] = plain[2] = plain[3] = 0xFF;
        memcpy(plain + 4, cn, strlen(cn) + 1);
        plen = 4 + (int)strlen(cn) + 1;
        memset(fu, 0, sizeof(fu));
        fu[0] = 6; fu[1] = 2; fu[2] = cookie[14]; fu[3] = cookie[15];
        wr16_(fu + 4, seq); wr16_(fu + 14, (uint16_t)plen);
        seed[0] = (uint8_t)(seq & 0xFF); seed[1] = (uint8_t)(seq >> 8);
        seed[2] = 0; seed[3] = 0; seed[4] = fu[2]; seed[5] = fu[3];
        codol_keystream_xor(ckey, seed, plain, (size_t)plen, fu + 16);
        memcpy(auth, fu, 6); memcpy(auth + 6, fu + 14, (size_t)(2 + plen));
        codol_hmac_sha1(ckey, 24, auth, (size_t)(6 + 2 + plen), mac);
        memcpy(fu + 6, mac, 8);
        flen = 16 + plen;
        if (sendto(c, (const char *)fu, flen, 0, (struct sockaddr *)&srv, sizeof(srv)) <= 0) goto done;
        ol_net_poll(0);
        n2 = ol_net_st_recv(c, buf, sizeof(buf));
        if (n2 < 16) goto done;
        if (!ol_net_client_connected(0)) goto done;
        {
            uint16_t rseq = rd16_(buf + 4), rlen = rd16_(buf + 14);
            uint8_t rseed[6];
            rseed[0] = (uint8_t)(rseq & 0xFF); rseed[1] = (uint8_t)(rseq >> 8);
            rseed[2] = 0; rseed[3] = 0; rseed[4] = buf[2]; rseed[5] = buf[3];
            codol_keystream_xor(ckey, rseed, buf + 16, rlen, dec);
            if (strncmp((const char *)dec + 4, "connectResponse", 15) != 0) goto done;
        }
    }

    /* ⑤ 下行快照：ol_net_send_snapshot -> 加密帧；客户端侧解密验证前缀 */
    {
        static const uint8_t snap[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
        uint16_t rseq;
        uint16_t rlen;
        uint8_t rseed[6];
        if (ol_net_send_snapshot(0, snap, 4) != 0) goto done;
        n = ol_net_st_recv(c, buf, sizeof(buf));
        if (n != 16 + 4 + 4) goto done;
        rseq = rd16_(buf + 4); rlen = rd16_(buf + 14);
        rseed[0] = (uint8_t)(rseq & 0xFF); rseed[1] = (uint8_t)(rseq >> 8);
        rseed[2] = 0; rseed[3] = 0; rseed[4] = buf[2]; rseed[5] = buf[3];
        codol_keystream_xor(ckey, rseed, buf + 16, rlen, dec);
        if (memcmp(dec + 4, snap, 4) != 0) goto done;
    }

    /* ⑥ 上行 netchan usercmd：13B 头 + 合成 body（opcode 0xE0 模式）→ callback */
    {
        uint8_t fu[128], body[32], msg[64];
        uint16_t seq = 3;
        uint32_t ack = 0;
        uint8_t seed[6], mac[20], auth[64];
        int blen = 14, flen, mlen, i;
        uint8_t m;
        memset(body, 0, sizeof(body));
        body[0] = 0xE0;
        memcpy(body + 1, "\x01\x10\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00", 13);
        /* msg = 13B 头 + body： head=seq(3), serverId=0, ack=0, relAck=0 */
        memset(msg, 0, sizeof(msg));
        msg[0] = (uint8_t)seq;
        m = (uint8_t)((ack ^ 1u ^ msg[4]) & 0xFFu);
        for (i = 0; i < blen; i++) msg[13 + i] = (uint8_t)(body[i] ^ m);
        mlen = 13 + blen;
        memset(fu, 0, sizeof(fu));
        fu[0] = 6; fu[1] = 2; fu[2] = cookie[14]; fu[3] = cookie[15];
        wr16_(fu + 4, seq); wr16_(fu + 14, (uint16_t)mlen);
        seed[0] = (uint8_t)(seq & 0xFF); seed[1] = (uint8_t)(seq >> 8);
        seed[2] = 0; seed[3] = 0; seed[4] = fu[2]; seed[5] = fu[3];
        codol_keystream_xor(ckey, seed, msg, (size_t)mlen, fu + 16);
        memcpy(auth, fu, 6); memcpy(auth + 6, fu + 14, (size_t)(2 + mlen));
        codol_hmac_sha1(ckey, 24, auth, (size_t)(6 + 2 + mlen), mac);
        memcpy(fu + 6, mac, 8);
        flen = 16 + mlen;
        if (sendto(c, (const char *)fu, flen, 0, (struct sockaddr *)&srv, sizeof(srv)) <= 0) goto done;
        ol_net_poll(0);
        if (g_st_hits != 1) goto done;
    }

    rc = 0;
done:
    if (c != INVALID_SOCKET) { closesocket(c); c = INVALID_SOCKET; }
    for (i = 0; i < OL_NET_MAX_CLIENTS; i++) memset(&g_clients[i], 0, sizeof(g_clients[i]));
    ol_net_shutdown();
    ol_net_set_usercmd_cb(NULL, NULL);
    _putenv_s("OL_BATTLE_SEC_KEY", "");
    if (rc != 0) printf("[ol_net_selftest] FAIL rc=%d\n", rc);
    return rc;
}
