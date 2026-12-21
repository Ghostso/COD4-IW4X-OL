/* ol_net_host.h
 *
 * CODOL 3.19 战斗服网络宿主（UDP 28960）：外层握手/加密（ol_battle_host）+
 * OOB 文本命令 + netchan 上行帧 + usercmd 解码 + 快照下行封装。
 *
 * 协议链（与 319 参照一致，逐层）：
 *   UDP recvfrom
 *     -> ol_battle_on_packet：NAT 29B / DTLS init 16B -> cookie 38B /
 *        KX 219B -> 114B ack / 数据帧 06 02 ... （HMAC-SHA1[:8] + AES-128 流）
 *     -> 解密后的明文：
 *        (a) 0xFFFFFFFF 开头 = OOB 文本命令（getchallenge/connect/heartbeat/
 *            stats/gamestateupdate/cancelConnect），应答同样包在数据帧里；
 *        (b) 否则 = netchan 上行帧：13B 头 [head:4][serverId:1][ack:4][relAck:4]
 *            + body（掩码 (ack^1^serverId)&0xFF），FAT 分片（head bit31..29）先
 *            重组；body 交 ol_usercmd_parse(key=ack) 解出命令 → 回调。
 *   TX 快照：4B seq 前缀 + body（可选 (seq^1)&0xFF 掩码，OL_NET_MASK=1）→
 *            ol_battle_build_data -> sendto。
 *
 * 线程模型：单线程（宿主服务循环里 ol_net_poll 轮询；无阻塞 socket）。
 */
#ifndef OL_NET_HOST_H
#define OL_NET_HOST_H

#include <stdint.h>
#include <stddef.h>
#include "ol_usercmd.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OL_NET_MAX_CLIENTS 8

/* 创建 UDP socket 并绑定（0 = 临时端口，selftest 用）。
 * 返回 0 成功；非 0 失败。 */
int  ol_net_init(uint16_t port);

/* 关闭 socket 并释放 peer 状态。 */
void ol_net_shutdown(void);

/* 非阻塞收包并分发（握手/解密/OOB/netchan/usercmd 回调）。
 * now_ms：调用方时钟（毫秒，仅用于调度 gamestate 等定时任务）。 */
void ol_net_poll(uint32_t now_ms);

/* 向 client 发一帧快照：加 4B seq 前缀（掩码可选）后经 ol_battle_build_data
 * 加密发送。返回 0 成功。 */
int  ol_net_send_snapshot(int client, const uint8_t *buf, int len);

/* 设置/下发 gamestate 数据（供 OOB connect 触发的 200ms 定时发送）。
 * 传 NULL/0 清空。数据在发送时拷贝，调用后可释放。 */
int  ol_net_set_gamestate(const uint8_t *buf, int len);

/* 该 client 最近上行帧的 messageAck（17 位）；无则 0。 */
uint32_t ol_net_client_ack(int client);

/* client 是否已完成 OOB connect（收到过 connect 命令）。 */
int  ol_net_client_connected(int client);

/* 是否可以向该 client 发快照：已 connect 且 gamestate 已发出/加载中。
 * 参照实现（battle_server.py pump_gamestate）在 gamestate 之后才排程快照。 */
int  ol_net_client_can_snap(int client);

/* 当前活跃 peer 数（握手过或连接过）。 */
int  ol_net_peer_count(void);

/* usercmd 回调：解出的每条命令各调一次（client = peer index 0..7）。 */
void ol_net_set_usercmd_cb(void (*cb)(int client, const ol_ucmd_t *cmd, void *ctx),
                           void *ctx);

/* 回环自测：整条协议（NAT→init→cookie→KX→加密 OOB→netchan/usercmd→
 * 下行快照→stats）不依赖引擎。返回 0 = 通过。 */
int  ol_net_selftest(void);

#ifdef __cplusplus
}
#endif
#endif /* OL_NET_HOST_H */
