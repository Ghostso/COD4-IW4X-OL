/* ol_battle_host.h
 *
 * CODOL 3.19 战斗服“外层”：NAT 遍历 / DTLS init / cookie / KX（P-224 ECDH）/
 * 数据帧（AES-128 流 + HMAC-SHA1[:8]）—— 移植自冻结参考实现
 * CODOL_SERVER_319_20261021/src/battle/battle.c，算法本体复用同目录
 * ol_sha1.c / ol_aes128.c / ol_p224.c（逐字节与 319 参考一致）。
 *
 * 与 ol_net_host 的关系：
 *   ol_net_host  = UDP socket / OOB / 原始数据帧收发（P1 骨架）
 *   ol_battle_host = 握手与加密状态机：把这层套在 ol_net_host 的裸包之上。
 *   真实客户端的所有包先经 ol_battle_host 解析（NAT / init / KX / 数据帧），
 *   解出的明文再交给 OL 协议层（OOB 文本或 netchan 用户命令）。
 *
 * 身份/密钥：
 *   - securityKey(16B)：优先读 OL_BATTLE_SEC_KEY 环境变量（32 hex），其次
 *     cwd 下 battle_security_key.txt（32 hex），缺省 16×0x01（实机默认）。
 *   - 服务端 ECDH 密钥对：ol_battle_init 时生成（P-224），跨会话保持。
 *   - cookie(38B)：与 319 参考一致；session id 从 init[8..16] 原样取用并回填。
 *
 * 线程模型：单线程（宿主主/服务循环内调用）。不含 Winsock 依赖 —— 发送驱动由
 * 调用方提供 send 回调，便于离线回放测试。
 */
#ifndef OL_BATTLE_HOST_H
#define OL_BATTLE_HOST_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OL_BH_MAX_PEERS      8
#define OL_BH_COOKIE_LEN     38
#define OL_BH_INIT_LEN       16
#define OL_BH_KX_LEN         219
#define OL_BH_ACK_LEN        114
#define OL_BH_FRAME_HDR      16
#define OL_BH_MAX_PLAIN      1256
#define OL_BH_MAX_PKT        2048   /* 单 UDP 数据报上限（明文/密文） */

#define OL_BH_NONE           0
#define OL_BH_NEED_SEND      1
#define OL_BH_DATA           2
#define OL_BH_KEEPALIVE      3

typedef struct {
    int      in_use;
    uint32_t ip;                 /* network byte order */
    uint16_t port;               /* host order */
    uint8_t  cookie[OL_BH_COOKIE_LEN];
    uint16_t client_tag;
    uint16_t server_tag;
    uint64_t session_id;
    uint8_t  transport_key[24];
    uint32_t send_seq;           /* full 32-bit; wire carries low 16 */
    uint32_t recv_seq;
    int      key_ready;
} ol_bh_peer_t;

typedef struct {
    uint32_t     nonce;
    uint8_t      security_key[16];
    uint8_t      priv[28];
    uint8_t      pub_export[100];
    ol_bh_peer_t peers[OL_BH_MAX_PEERS];
    int          security_key_loaded;   /* 1 = 来自文件/env，0 = 默认 0x01*16 */
} ol_bh_t;

/* 初始化。sec_key_file 可为 NULL：先看 OL_BATTLE_SEC_KEY 环境变量，再看
 * sec_key_file（若给出），再试 cwd 下 battle_security_key.txt，最后默认
 * 0x01*16。返回 0 成功。 */
int  ol_battle_init(ol_bh_t *b, const char *sec_key_file);

/* 每 KX 前刷新 securityKey（客户端重连时大厅会写新 key）：读同一来源，
 * 读到 32 hex 即替换。返回 1 = 已更新，0 = 未变或不可读。 */
int  ol_battle_reload_key(ol_bh_t *b, const char *sec_key_file);

/* 查找/分配对端。 */
ol_bh_peer_t *ol_battle_find(ol_bh_t *b, uint32_t ip, uint16_t port);
ol_bh_peer_t *ol_battle_find_or_alloc(ol_bh_t *b, uint32_t ip, uint16_t port);

/* 收到一个 UDP 数据报后的总入口。
 *   out         应答包缓冲（用于 NAT/init/cookie/KX 直接回包）
 *   out_len     应答长度（0 = 无需回包）
 *   plain       当返回值 == OL_BH_DATA 时，明文写到这里
 *   plain_len   明文长度（*plain_len 输出）
 * 返回值：OL_BH_NONE / OL_BH_NEED_SEND（out/out_len 有效）/ OL_BH_DATA /
 *         OL_BH_KEEPALIVE（type-7 保活，仅推进 recv_seq）。 */
int  ol_battle_on_packet(ol_bh_t *b, uint32_t ip, uint16_t port,
                         const uint8_t *pkt, int len,
                         uint8_t *out, int out_cap, int *out_len,
                         uint8_t *plain, int plain_cap, int *plain_len);

/* 数据帧封装：把 plain 加密成 06 02 <tag> ... 帧，返回帧长（0=失败）。 */
int  ol_battle_build_data(ol_bh_peer_t *a, const uint8_t *plain, int len,
                          uint8_t *out, int out_cap);

/* 数据帧解析（供 on_packet 与离线测试共用）：成功返回明文长度（>=0）。 */
int  ol_battle_read_data(ol_bh_peer_t *a, const uint8_t *pkt, int len,
                         uint8_t *plain_out, int out_cap);

/* 离线自测（不依赖 socket/引擎）：NAT、init→cookie、KX（客户端侧独立派生
 * 密钥）、数据帧双向、篡改拒绝、type-7 保活。返回 0 = 通过。 */
int  ol_battle_selftest(void);

/* 取当前 securityKey 的 16 字节（调试/日志用）。 */
const uint8_t *ol_battle_security_key(const ol_bh_t *b);

/* 设置 securityKey 文件路径（32 hex 文本；如大厅导出的 battle_security_key.txt）。
 * 必须在 ol_battle_init 之前调用；之后每次 KX 会重读该文件。 */
void ol_battle_set_key_file(const char *path);

#ifdef __cplusplus
}
#endif
#endif /* OL_BATTLE_HOST_H */
