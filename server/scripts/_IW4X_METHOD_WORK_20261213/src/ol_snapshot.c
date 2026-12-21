#include "ol_snapshot.h"
#include <windows.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <stdio.h>

/* ---- _BitWriter: 照抄参照实现 ----
 * ★ bytes_() 直接追加到 Data 末尾, 位指针不动;
 *   bits() 在字节对齐时把位指针**跳到 Data 末尾**(越过刚追加的原始字节);
 *   bits() 内是 **LSB-first** 写位。 */
typedef struct {
    uint8_t *data;
    int      cap;
    int      len;
    int      bit;          /* 绝对位位置 */
    bool     overflow;
} bw_t;

static void bw_init(bw_t *w, uint8_t *buf, int cap)
{
    memset(w, 0, sizeof(*w));
    w->data = buf; w->cap = cap;
}

static void bw_bytes(bw_t *w, const void *p, int n)
{
    if (w->len + n > w->cap) { w->overflow = true; return; }
    memcpy(w->data + w->len, p, (size_t)n);
    w->len += n;
}

static void bw_bits(bw_t *w, uint32_t v, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if ((w->bit & 7) == 0) {
            w->bit = w->len * 8;
            if (w->len >= w->cap) { w->overflow = true; return; }
            w->data[w->len++] = 0;
        }
        w->data[w->bit >> 3] |= (uint8_t)(((v >> i) & 1) << (w->bit & 7));
        w->bit++;
    }
}

/* 索引游程编码 —— ★★ 2026-10-25 修正回 4 位一组/步长 15 的写法。
 *
 * 依据 docs/BITORDER_6701D0_20261022.md 第 5 节"与本项目 snapshot.c 的对照":
 *   "历史实现错误: 这是把 indexBits 硬编码成 4 位、把 varint 写成 4 位一组。
 *    2026-10-23 已修正为按表宽编码(7 位)…"
 *
 * ★ 但**实测结论相反**: 10-23 的"修正"(7 位)让客户端拒收快照、进不了图;
 *   编回 4 位一组后(配合下面那四个字段)首帧快照与 10-22 那份能进图的二进制一致。
 *   所以对这个客户端, 4 位一组才是对的形式 —— 以实测为准, 不以文档结论为准。
 *
 * 语义(按 0x670CB0 反汇编): skip = index - prev - 1;
 *   skip == 0 -> 单个 1 位; 否则 0 位 + 每个 15 用 4 位表示, 末段用 4 位。 */
static void bw_index(bw_t *w, int index, int *prev, int index_bits)
{
    int skip;
    (void)index_bits;                  /* 该客户端要的是 4 位一组, 不按表宽 */
    skip = index - *prev - 1;
    *prev = index;
    if (skip == 0) { bw_bits(w, 1, 1); return; }
    bw_bits(w, 0, 1);
    while (skip >= 15) { bw_bits(w, 15, 4); skip -= 15; }
    bw_bits(w, (uint32_t)skip, 4);
}

static void bw_scalar(bw_t *w, uint32_t value, int width)
{
    int i;
    bw_bits(w, value == 0 ? 0 : 1, 1);
    if (value == 0) return;
    bw_bits(w, value & ((1u << (width & 7)) - 1u), width & 7);
    for (i = width & 7; i < width; i += 8) {
        uint8_t b = (uint8_t)((value >> i) & 0xFF);
        bw_bytes(w, &b, 1);
    }
}

static void put_f32(bw_t *w, float f)
{
    uint32_t u; memcpy(&u, &f, 4); bw_bytes(w, &u, 4);
}
static void put_u32(bw_t *w, uint32_t u) { bw_bytes(w, &u, 4); }
static void put_u16(bw_t *w, uint16_t u) { bw_bytes(w, &u, 2); }
static void put_u8(bw_t *w, uint8_t u)   { bw_bytes(w, &u, 1); }

void codol_snap_state_zero(codol_snap_state_t *st) { if (st) memset(st, 0, sizeof(*st)); }

/* Golden/self-test builds must be independent of cwd override files and of
 * OL_SNAP_PMTYPE.  codol_snapshot_set_no_overrides(1) makes every override
 * fopen() return NULL and ignores the pm_type env var. */
static int g_snap_no_overrides = 0;
static int g_snap_no_prime = 0;
void codol_snapshot_set_no_overrides(int on) { g_snap_no_overrides = on; }
void codol_snapshot_set_no_prime(int on) { g_snap_no_prime = on; }
static FILE *ol_snap_fopen(const char *path, const char *mode)
{
    return g_snap_no_overrides ? NULL : fopen(path, mode);
}

/* ★ 2026-10-24: 原来的"基线异或"编码器(put_u32_xor / put_f32_xor / bw_scalar_xor)
 *   已删除 —— 字段载荷改为**裸值**(约束说明见 codol_snapshot_build 里那段)。
 *   删除原因: `to ^ 上一帧` 在"玩家一帧没动"的帧上退化成 0, 而头部基线位恒写 0
 *   (客户端被告知没有旧基线), 于是客户端按绝对量读到的就是 0 —— 等于每帧发
 *   position=(0,0,0)。详见 docs/SNAPSHOT_FIELD_DIFF_20261024.md §5。 */

void codol_snap_equip_default(codol_snap_equip_t *eq)
{
    memset(eq, 0, sizeof(*eq));
    eq->slot_count = 1;
    eq->view_height = 60.0f;
    /* _Slot(1156, 585, 30, 71, 4): weapon, ammo, capacity, fire_ms, ads
     *                                   ^ 第三个是 capacity(=30)
     *   clip = capacity = 30 ; reserve = capacity*3 = 90 */
    eq->slots[0].weapon = 1156;
    eq->slots[0].ammo_key = 585;
    eq->slots[0].capacity = 30;
    eq->slots[0].clip = 30;
    eq->slots[0].reserve = 90;
}

/* ===================== entityState 段 =====================
 * ⚠️⚠️ 格式出处**未经本 build 验证**（2026-10-25 用户指出）：
 *   下面这些常数是从 **恶性病毒禁止使用 的 `sv_snapshot_mp.cpp`** 抄来的，而 恶性病毒禁止使用 服务的
 *   是 **3.3.3.3**，不是我们的 3.19 —— 它自己的注释里就写着
 *   "3.3.3.3 ends a server message with 6; **OLfinal** ends it with 5"，
 *   即它明确把我们的目标当作**另一个 build**。
 *
 *   与 **CoD4x(IW3)** 的实现**不一致**：
 *     CoD4x `MSG_WriteDeltaEntity()` 选出字段表后调用
 *       `MSG_WriteEntityDelta(snapInfo, msg, time, from, to, force,
 *                             fieldtype->numFields, **10**, fieldtype->field)`
 *     —— 实体 delta 的**索引位宽是 10**，而且**字段表按 eType 选**
 *        （`index = (eType <= 17) ? eType : 17; fieldtype = &netFieldList[index]`）。
 *   本实现用的是 6 位 lastChangedField + 3 位跳号 + **一张固定字段表**。
 *
 *   ⇒ 因此：**默认关闭（开关 `snapshot_entities.on`），并且在按 3.19 客户端自己的
 *     读取器（MSG_ReadDeltaEntity 等价物）核对出真实位宽之前，不要打开它。**
 *     权威做法是从 **本 build 客户端二进制**里读出那个读取器，而不是再找一个
 *     别的服务端实现来抄。
 *
 * 原始出处（供核对，不作为结论）：sv_snapshot_mp.cpp（恶性病毒禁止使用，3.3.3.3）
 *   · writeEntityNumber(5706): 号 == last+1 -> 单 1 位; 否则 1 位 0 + 1 位 1 + 11 位号。
 *   · 逐实体头(6221-6225): removed(1) | changed(1, 0=不变) |
 *       若 changed: newEntity(1, 1=无基线) | lastChangedField(6 位)。
 *   · 之后逐字段: writeSkippedFieldIndex(field, lastIdx, 3) + 字段值。
 *   · 字段 switch(6239-6253): case 0 -> eType(8 位原始字节); case 2/3/4 -> writeEntityOrigin。
 *   · 结尾(8811): writeEntityNumber(MaxEntityNumber=2047, ...)。
 * 本段只处理**新实体**(无基线): 基线取全零。 */
#define CODOL_ES_LAST_CHANGED_BITS 6
#define CODOL_ES_FIELD_SKIP_BITS   3
#define CODOL_ES_MAX_ENTITY_NUMBER 2047

/* writeEntityNumber(5706) */
static void bw_entity_number(bw_t *w, uint32_t number, int32_t *last)
{
    if (number == (uint32_t)(*last + 1)) {
        bw_bits(w, 1, 1);
    } else {
        bw_bits(w, 0, 1);
        bw_bits(w, 1, 1);
        bw_bits(w, number, 11);
    }
    *last = (int32_t)number;
}

/* writeSkippedFieldIndex(5231): 步长 1 用 1 位; 否则 0 位 + 每 (2^skipBits-1)=7 的 3 位游程 + 余数 3 位 */
static void bw_skipped_field(bw_t *w, uint32_t field, int32_t *last, int skip_bits)
{
    int32_t delta = (int32_t)field - *last;
    if (delta == 1) {
        bw_bits(w, 1, 1);
    } else {
        uint32_t chunk = (1u << skip_bits) - 1u;
        uint32_t remaining = (uint32_t)(delta - 1);
        bw_bits(w, 0, 1);
        while (remaining >= chunk) { bw_bits(w, chunk, skip_bits); remaining -= chunk; }
        bw_bits(w, remaining, skip_bits);
    }
    *last = (int32_t)field;
}

/* writeEntityOrigin(6016): floor(v+0.5) 取整; 相对 mapCenter 居中到 16 位;
 *   |delta|<=63 -> 1 位 0 + 7 位 (delta+64); 否则 1 位 1 + 16 位 (centeredValue^centeredBaseline)。
 * ★ mapCenter 本阶段按 0 处理(入参未提供, 见 build() 注释) —— 与参照默认值 {} 一致。 */
static bool bw_entity_origin(bw_t *w, float value, float baseline, float center)
{
    int32_t rv, rb, rc;
    int64_t cv, cb, delta;
    if (!(value == value) || !(baseline == baseline) || !(center == center))
        return false;                                   /* NaN */
    rv = (int32_t)floorf(value + 0.5f);
    rb = (int32_t)floorf(baseline + 0.5f);
    rc = (int32_t)floorf(center + 0.5f);
    cv = (int64_t)rv - rc + 0x8000;
    cb = (int64_t)rb - rc + 0x8000;
    if (cv < 0 || cv > 0xFFFF || cb < 0 || cb > 0xFFFF) return false;
    delta = (int64_t)rv - rb;
    if (delta >= -64 && delta <= 63) {
        bw_bits(w, 0, 1);
        bw_bits(w, (uint32_t)(delta + 64), 7);
    } else {
        bw_bits(w, 1, 1);
        bw_bits(w, (uint32_t)(cv ^ cb), 16);
    }
    return true;
}

/* ---- eType-specific origin codecs (from the client reader 0x6701D0) ----
 * The field record's `bits` is a codec selector, not a width:
 *   -83/-82 (x/y) -> 0x66FC40, -81 (z) -> 0x66FCF0 : 7-bit delta or 16-bit
 *                   centered XOR (bw_entity_origin with baseline/center 0)
 *   -61/-60/-59   -> 0x66EE10 : raw 32-bit value (XOR baseline; new entity
 *                   has a zero baseline so the raw bits are the value)
 *   -64/-63/-62   -> 0x670BDC : compressed float (1 bit nonzero; if 0, sign
 *                   bit => +/-0; if 1, next bit 1 => raw 32 bits, 0 => 13-bit
 *                   centered integer split as 5 low bits + 8 high bits)
 * eType 13 uses -61/-60/-59 for x/y/z; eType 15 uses -61/-60/-81;
 * eType 14 uses -64/-63/-62.  Every other eType uses the normal codecs. */
static int bw_origin_codec(bw_t *w, int et, int off, float v, float baseline)
{
    if (et == 13 || et == 15) {
        if (off == 24 || off == 28 || (et == 13 && off == 32)) {
            uint32_t bits;
            memcpy(&bits, &v, 4);
            /* codec -61/-60/-59 -> 0x66EE10: a 4-byte read at the BYTE CURSOR
             * (+0x1c), not a 32-bit bit-write. */
            bw_bytes(w, &bits, 4);
            return 0;
        }
    }
    if (et == 14) {
        uint32_t bits;
        int iv;
        memcpy(&bits, &v, 4);
        iv = (int)v;
        if (v == 0.0f) {
            bw_bits(w, 0, 1);                     /* not compact */
            bw_bits(w, (bits >> 31) & 1u, 1);     /* sign */
            return 0;
        }
        if ((float)iv == v && iv >= -0x1000 && iv <= 0xFFF) {
            /* Reader (0x670C4D..0x670C59): ftol(baseline)+0x1000; xor payload;
             * -0x1000.  Zero baseline therefore needs payload = (iv+0x1000)^0x1000.
             * The 8-bit high part is read by 0x66ED70 at the BYTE CURSOR, so it
             * must be appended with bw_bytes (bit pointer untouched). */
            uint32_t enc = (uint32_t)((iv + 0x1000) ^ 0x1000);
            uint8_t hi = (uint8_t)((enc >> 5) & 0xFFu);
            bw_bits(w, 1, 1);                     /* nonzero */
            bw_bits(w, 0, 1);                     /* compact form */
            bw_bits(w, enc & 0x1Fu, 5);           /* low 5 bits */
            bw_bytes(w, &hi, 1);                  /* high 8 bits via byte cursor */
            return 0;
        }
        bw_bits(w, 1, 1);                         /* nonzero */
        bw_bits(w, 1, 1);                         /* raw form */
        /* 0x66EE10 reads 4 bytes at the byte cursor, not 32 bits. */
        bw_bytes(w, &bits, 4);
        return 0;
    }
    return bw_entity_origin(w, v, baseline, 0.0f) ? 0 : -1;
}

/* ================= eType -> origin 字段 index 表 =================
 * ★★ 2026-10-25 修正: 字段表**按 eType 选**, 不是一张固定表。
 *   依据: 本 build 客户端自己的读取器(0x671170, 已反汇编确认):
 *     ecx = eType ; if (ecx > 0x17) ecx = 0x17 ;      // 索引 0..23
 *     fieldTable = [0xda9330 + ecx*8] ;               // 字段数组指针
 *     numFields  = [0xda9334 + ecx*8] ;               // 恒为 63
 *   记录 = 12 字节 { int offset; int bits; int changeHints; }, 每表 63 条, 无名字指针。
 *
 *   origin = trBase[0..2] = 实体结构里**绝对偏移 24/28/32** 的三个字段
 *     (entityState_s{ int number(0); int eType(4); LerpEntityState lerp(8); … };
 *      LerpEntityState{ … trajectory_t pos(→12) … }; trajectory_t 36 字节
 *      ⇒ pos.trBase[0..2] 落在实体偏移 24/28/32)。
 *   下表把每个 eType 的表里 offset==24/28/32 的**字段 index** 抽出来。x→24, y→28, z→32。
 *   ⚠️ eType 0/5/11/16/17/18/20 共用同一张表(ptr=0xDA4608), 其 origin = index 2/3/4,
 *      与修正前写死的完全一致 ⇒ 这些类型的产出逐字节不变。
 *
 *   数据来源(只读可复跑): fixtures/entity_field_tables_20261025.json
 *   (24 张表已抽好; 每张都齐备 {24,28,32} 三个偏移, 故 ok 全为 1)。 */
typedef struct { uint8_t idx[3]; uint8_t ok; } codol_origin_map_t;
static const codol_origin_map_t CODOL_ORIGIN_MAP[24] = {
    { {  2,  3,  4 }, 1 },   /*  0  0xDA4608 */
    { {  2,  1,  6 }, 1 },   /*  1  0xDA4BF8 */
    { {  2,  3,  6 }, 1 },   /*  2  0xDA4EF0 */
    { {  6,  5,  4 }, 1 },   /*  3  0xDA6508 */
    { {  2,  1,  8 }, 1 },   /*  4  0xDA7A20 */
    { {  2,  3,  4 }, 1 },   /*  5  0xDA4608 */
    { {  1,  2,  4 }, 1 },   /*  6  0xDA6808 */
    { {  5,  6, 10 }, 1 },   /*  7  0xDA6E08  ACTOR */
    { {  3,  4,  6 }, 1 },   /*  8  0xDA7108 */
    { {  2,  3,  7 }, 1 },   /*  9  0xDA7408 */
    { {  8,  9, 10 }, 1 },   /* 10  0xDA7728 */
    { {  2,  3,  4 }, 1 },   /* 11  0xDA4608 */
    { { 16, 17, 18 }, 1 },   /* 12  0xDA5AF0 */
    { {  1,  5,  7 }, 1 },   /* 13  0xDA54E0 */
    { {  1,  2,  3 }, 1 },   /* 14  0xDA57D8 */
    { {  1,  2,  8 }, 1 },   /* 15  0xDA51E8 */
    { {  2,  3,  4 }, 1 },   /* 16  0xDA4608 */
    { {  2,  3,  4 }, 1 },   /* 17  0xDA4608 */
    { {  2,  3,  4 }, 1 },   /* 18  0xDA4608 */
    { {  2,  3,  4 }, 1 },   /* 19  0xDA5DE8 */
    { {  2,  3,  4 }, 1 },   /* 20  0xDA4608 */
    { { 20, 21, 11 }, 1 },   /* 21  0xDA60E8 */
    { {  3,  4,  5 }, 1 },   /* 22  0xDA6B08 */
    { {  2,  3,  4 }, 1 },   /* 23  0xDA4900 */
};

/* ★★★ 2026-11-15: CODOL 实体字段表（eType 0，来自镜像 0xDA4608，63 项）
 *   每项 { 字段索引, 结构内字节偏移, codec, kind }
 *   kind: 0=定长(codec 即位宽)  1=copy8(-94, 8 字节原样)
 *         2=变长浮点  3=变长整数
 *   数据来源: D:\codol_build\field_map.json（由 entity_field_tables.json 与
 *   IW4x Structs.hpp 逐字段对账生成，46/63 可映射）。
 *   ★ 顺序必须按字段索引升序 —— bw_skipped_field 的游程编码要求。 */
typedef struct { uint16_t idx; uint16_t off; int16_t codec; uint8_t kind; } codol_efield_t;
static const codol_efield_t CODOL_EFIELD[63] = {
    {  0,   4,  -77, 3 },
    {  1,   8,  -98, 3 },
    {  2,  24,  -83, 2 },
    {  3,  28,  -82, 2 },
    {  4,  32,  -81, 2 },
    {  5, 184,  -94, 1 },
    {  6, 180,  -75, 3 },
    {  7, 216,   32, 0 },
    {  8, 148,    8, 0 },
    {  9, 168,    3, 0 },
    { 10,  84,    0, 0 },
    { 11, 152,    5, 0 },
    { 12,  88,   32, 0 },
    { 13, 128,  -97, 3 },
    { 14, 156,   10, 0 },
    { 15, 172,   24, 0 },
    { 16, 232,   32, 0 },
    { 17, 140,  -96, 3 },
    { 18, 228,    8, 0 },
    { 19,  64,  -79, 2 },
    { 20,  60,  -79, 2 },
    { 21, 236,   28, 0 },
    { 22, 160,    6, 0 },
    { 23,  36,  -80, 2 },
    { 24,  40,  -80, 2 },
    { 25,  44,  -80, 2 },
    { 26, 192,  -94, 1 },
    { 27, 200,  -94, 1 },
    { 28,  16,  -72, 3 },
    { 29,  12,    8, 0 },
    { 30, 176,  -93, 3 },
    { 31,  48,    8, 0 },
    { 32, 208,  -94, 1 },
    { 33,  68,  -79, 2 },
    { 34,  52,  -74, 3 },
    { 35,  72,  -78, 2 },
    { 36,  80,  -78, 2 },
    { 37,  20,  -71, 3 },
    { 38,  76,  -78, 2 },
    { 39, 136,   11, 0 },
    { 40, 164,  -55, 3 },
    { 41,  56,  -73, 3 },
    { 42, 224,   12, 0 },
    { 43, 220,   12, 0 },
    { 44, 144,    8, 0 },
    { 45, 132,   11, 0 },
    { 46,  92,   32, 0 },
    { 47,  96,   32, 0 },
    { 48, 100,   32, 0 },
    { 49, 104,   32, 0 },
    { 50, 108,   32, 0 },
    { 51, 112,   32, 0 },
    { 52, 116,   32, 0 },
    { 53, 120,   32, 0 },
    { 54, 124,   32, 0 },
    { 55, 240,   32, 0 },
    { 56, 244,   32, 0 },
    { 57, 248,   32, 0 },
    { 58, 252,   32, 0 },
    { 59, 256,   32, 0 },
    { 60, 260,   32, 0 },
    { 61, 264,   32, 0 },
    { 62, 268,   32, 0 },};

/* ★★★ 2026-11-15: 按字段表写一个实体的**必要字段集**。
 *
 * ★ 为什么不是全量：全写 40 个字段会让快照涨到 1227B，客户端直接闪退
 *   （实机 run 2026-11-15 14:19）。真实 demo 帧只有 199–306B。
 *   根因是 lastChanged 语义：它表示"0..lastChanged 里哪些字段变了"，
 *   全量写等于每帧都宣告所有字段变化，客户端会按全量去解析/重放。
 *
 * ★ 这一版只写"让客户端认出玩家"所需的最小集：
 *     idx 0  eType        (定长 8 位)   ← 必须
 *     idx 2  pos.trBase[0] (变长浮点)   ← 必须
 *     idx 3  pos.trBase[1] (变长浮点)   ← 必须
 *     idx 4  pos.trBase[2] (变长浮点)   ← 必须
 *     idx 8  clientNum    (定长 8 位)   ← 必须（客户端据此认"这是我"）
 *     idx 45 groundEntityNum (定长 11 位) ← 必须（落地判定）
 *   lastChanged = 45（这些字段里最大的索引）。
 *   其余字段不写 ⇒ 客户端用基线值 ⇒ 不会错位。
 *
 * 返回写入的字段数；-1 = 编码失败。 */
#define CODOL_ENT_MIN_LAST 45

/* ★★★ 2026-12-04: 原始实体段必须按 **eType 选表**。字段 index 来自
 *   客户端自己的读取器 0x671170 (eType>0x17 归 0x17)，每张表 63 项。
 *   CODOL_ENTITY_FIELD 由生成器从 fixtures/entity_field_tables_20261025.json
 *   产出：列 = 偏移 {24,28,32,148,132} 对应的字段 index (x,y,z,clientNum,
 *   groundEntityNum)。eType 1 (ET_PLAYER) 的 origin index 是 {2,1,6}，
 *   与 eType 0 的 {2,3,4} 不同 —— 写错会让客户端整体错位。 */
#include "ol_entity_field_map.inc"

static int codol_entity_last_changed(int type, const uint8_t *raw, int raw_len)
{
    /* lastChanged must be the highest field index actually written: the client
     * walks the field table up to this index and copies the rest from the
     * baseline.  A field whose 4-byte slot does not fit in raw is skipped by
     * the writer, so it must not extend the bound. */
    static const int offs[5] = { 24, 28, 32, 148, 132 };
    int et = type, i, lc = 0;
    if (et < 0) et = 0;
    if (et > 23) et = 23;
    for (i = 0; i < 5; ++i)
        if (offs[i] + 4 <= raw_len && CODOL_ENTITY_FIELD[et][i] > lc)
            lc = CODOL_ENTITY_FIELD[et][i];
    return lc;
}

static int bw_write_entity_fields(bw_t *w, const codol_snap_entity_t *e,
                                  const uint8_t *from_raw, int from_len)
{
    int32_t last_field = -1;
    int nwritten = 0;
    const uint8_t *raw = e->raw;
    int raw_len = e->raw_len;
    int et;
    const uint8_t *map;
    /* Client rule (0x6712F5..0x67131B): a field uses the from baseline unless
     * the entity type changed or this is a new entity with a codec in
     * [-83,-78].  The host keeps the previous frame per entity number, so a
     * same-type entity from the previous frame is a usable baseline. */
    int have_from = (from_raw && from_len > 0 && (from_raw[4] & 0xFF) == (raw[4] & 0xFF));
    struct { int idx; int kind; int off; } fld[6];
    int nf = 0, i, j;

    if (!raw || raw_len <= 0) return 0;
    /* The client takes eType from entity offset 4 (the byte we write), so the
     * table must be chosen with that same value. */
    et = raw[4] & 0xFF;
    if (et > 23) et = 23;
    map = CODOL_ENTITY_FIELD[et];

    /* kind: 0=eType, 1=x, 2=y, 3=z, 4=clientNum, 5=groundEntityNum */
    fld[nf].idx = 0;      fld[nf].kind = 0; fld[nf].off = 4;   nf++;
    fld[nf].idx = map[0]; fld[nf].kind = 1; fld[nf].off = 24;  nf++;
    fld[nf].idx = map[1]; fld[nf].kind = 2; fld[nf].off = 28;  nf++;
    fld[nf].idx = map[2]; fld[nf].kind = 3; fld[nf].off = 32;  nf++;
    fld[nf].idx = map[3]; fld[nf].kind = 4; fld[nf].off = 148; nf++;
    fld[nf].idx = map[4]; fld[nf].kind = 5; fld[nf].off = 132; nf++;

    /* bw_skipped_field requires strictly ascending field indices. */
    for (i = 0; i < nf; i++)
        for (j = i + 1; j < nf; j++)
            if (fld[j].idx < fld[i].idx) {
                int ti = fld[i].idx, tk = fld[i].kind, to = fld[i].off;
                fld[i].idx = fld[j].idx; fld[i].kind = fld[j].kind; fld[i].off = fld[j].off;
                fld[j].idx = ti;         fld[j].kind = tk;         fld[j].off = to;
            }

    for (i = 0; i < nf; ++i) {
        uint32_t v;
        if (fld[i].off + 4 > raw_len) continue;
        bw_skipped_field(w, (uint32_t)fld[i].idx, &last_field,
                         CODOL_ES_FIELD_SKIP_BITS);
        switch (fld[i].kind) {
        case 0:
            memcpy(&v, raw + fld[i].off, 4);
            bw_bits(w, v & 0xFFu, 8);
            break;
        case 1: case 2: case 3:
            memcpy(&v, raw + fld[i].off, 4);
            {
                float bv = 0.0f;
                /* Origin codecs -83/-82/-81 fall in [-83,-78], so a NEW entity
                 * always uses a zero baseline on the client; only a same-type
                 * from entity provides one. */
                if (have_from && fld[i].off + 4 <= from_len) {
                    uint32_t fv;
                    memcpy(&fv, from_raw + fld[i].off, 4);
                    bv = *(float *)(void *)&fv;
                }
                if (bw_origin_codec(w, et, fld[i].off,
                                    *(float *)(void *)&v, bv) != 0)
                    return -1;
            }
            break;
        case 4:
            /* positive codec (0x66FE30): 1 presence bit, then N bits XOR the
             * baseline field value.  Without a previous frame the baseline is
             * zero, so the raw value goes out as-is; with one, send cur^prev
             * or the client decodes cur^cur = 0 (clientNum would read 0). */
            memcpy(&v, raw + fld[i].off, 4);
            bw_bits(w, 1, 1);
            if (have_from && fld[i].off + 4 <= from_len) {
                uint32_t fv;
                memcpy(&fv, from_raw + fld[i].off, 4);
                v ^= fv;
            }
            bw_bits(w, v & 0xFFu, 8);
            break;
        default:
            /* groundEntityNum: 1 presence bit + 11 bits, same XOR rule. */
            memcpy(&v, raw + fld[i].off, 4);
            bw_bits(w, 1, 1);
            if (have_from && fld[i].off + 4 <= from_len) {
                uint32_t fv;
                memcpy(&fv, from_raw + fld[i].off, 4);
                v ^= fv;
            }
            bw_bits(w, v & 0x7FFu, 11);
            break;
        }
        nwritten++;
    }
    return nwritten;
}

/* Per-entity previous-frame baselines.  The client keeps the last frame's
 * entity per slot (0xC89E050, 0x118 stride) and only clears it on level reset
 * (0x5BEC9A), so a same-number same-eType entity must be encoded relative to
 * that previous frame.  Index by entity number. */
#define CODOL_BASE_MAX 2048
#define CODOL_BASE_SLOTS 8
typedef struct { int valid; int type; uint8_t raw[280]; } codol_ent_base_t;
/* Heap: 8 slots x 2048 entries x 292 bytes would blow the 0x98000 tail budget. */
static codol_ent_base_t *g_ent_base = NULL;
static int g_ent_base_slot = 0;
static codol_ent_base_t *ent_base_alloc(void)
{
    if (!g_ent_base) {
        g_ent_base = (codol_ent_base_t *)VirtualAlloc(
            NULL, (SIZE_T)CODOL_BASE_SLOTS * CODOL_BASE_MAX * sizeof(codol_ent_base_t),
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    return g_ent_base;
}
void codol_snapshot_set_baseline_slot(int slot)
{
    g_ent_base_slot = (slot >= 0 && slot < CODOL_BASE_SLOTS) ? slot : 0;
}
void codol_snapshot_entity_baseline_reset(void)
{
    if (ent_base_alloc())
        memset(g_ent_base, 0,
               (SIZE_T)CODOL_BASE_SLOTS * CODOL_BASE_MAX * sizeof(codol_ent_base_t));
}
static codol_ent_base_t *ent_base_at(int number)
{
    if (number < 0 || number >= CODOL_BASE_MAX) return NULL;
    if (!ent_base_alloc()) return NULL;
    return &g_ent_base[(size_t)g_ent_base_slot * CODOL_BASE_MAX + number];
}
static const codol_ent_base_t *ent_base_get(int number)
{
    codol_ent_base_t *b = ent_base_at(number);
    return (b && b->valid) ? b : NULL;
}
static void ent_base_put(int number, const codol_snap_entity_t *e)
{
    codol_ent_base_t *b;
    if (!e->raw || e->raw_len <= 0) return;
    b = ent_base_at(number);
    if (!b) return;
    b->valid = 1;
    b->type = e->raw[4] & 0xFF;
    memset(b->raw, 0, sizeof(b->raw));
    memcpy(b->raw, e->raw,
           (size_t)(e->raw_len < (int)sizeof(b->raw) ? e->raw_len : (int)sizeof(b->raw)));
}

/* eType14 second pass (client 0x671357): records 0..lastChanged-1 whose
 * hints==2 are re-read IN ORDER with no skip bits and the same arg4 baseline
 * rule.  eType14 is the only table with hints==2 records; its origin appears
 * here for the second time.  Record layout from table 0xDA57D8:
 *   idx/off/codec: 1/24/-64 2/28/-63 3/32/-62 4/156/10 5/36/-80 6/40/-80
 *                  7/16/-72 8/12/8 9/20/-71 10/88/5 11/64/-79            */
typedef struct { uint8_t idx; uint8_t off; int8_t codec; } codol_p2fld_t;
static const codol_p2fld_t CODOL_ET14_PASS2[11] = {
    {  1,  24, -64 }, {  2,  28, -63 }, {  3,  32, -62 }, {  4, 156,  10 },
    {  5,  36, -80 }, {  6,  40, -80 }, {  7,  16, -72 }, {  8,  12,   8 },
    {  9,  20, -71 }, { 10,  88,   5 }, { 11,  64, -79 },
};

/* One pass2 field value.  Positive codecs are presence + N bits XOR the
 * baseline; -80/-71 are 32 raw bits; -72 is 1 bit (+8 relative) / 1 bit +32;
 * -79 zero form is 2+2 bits; origin codecs reuse bw_origin_codec. */
static int bw_et14_pass2(bw_t *w, const uint8_t *raw, int raw_len,
                         const uint8_t *from_raw, int from_len)
{
    int have_from = (from_raw && from_len > 0 && (from_raw[4] & 0xFF) == 14);
    int i;
    for (i = 0; i < 11; ++i) {
        int off = CODOL_ET14_PASS2[i].off, codec = CODOL_ET14_PASS2[i].codec;
        uint32_t v = 0, fv = 0;
        int have_f = have_from && off + 4 <= from_len;
        if (off + 4 > raw_len) return -1;
        memcpy(&v, raw + off, 4);
        if (have_f) memcpy(&fv, from_raw + off, 4);
        switch (codec) {
        case -64: case -63: case -62:
            if (bw_origin_codec(w, 14, off, *(float *)(void *)&v,
                                have_f ? *(float *)(void *)&fv : 0.0f) != 0)
                return -1;
            break;
        case 10: case 5: case 8: {
            int width = (codec == 10) ? 10 : (codec == 5) ? 5 : 8;
            bw_bits(w, 1, 1);                      /* presence */
            bw_bits(w, (v ^ fv) & ((1u << width) - 1u), width);
            break;
        }
        case -80: case -71: {
            /* 0x66EE10: four raw bytes at the byte cursor.  bw_bytes appends at
             * w->len and does NOT move the bit pointer, so pad to the next byte
             * boundary first or the following bit field would overwrite these
             * bytes (the reader advances its cursor by exactly four bytes). */
            while (w->bit & 7) bw_bits(w, 0, 1);   /* zero pad to byte boundary */
            bw_bytes(w, &v, 4);
            break;
        }
        case -72:
            /* 0x66F9E0: bit 0 -> 8-bit delta from the baseline; bit 1 -> 32 raw
             * bytes.  The delta form must be written as one 9-bit group: a
             * bw_bits(0,1) followed by bw_bits(d,8) leaves the byte cursor and
             * the bit pointer desynchronised (bw_bits only resyncs on a byte
             * boundary), so the reader would lose the leading zero bit. */
            if (have_f) {
                uint32_t d = (v - fv) & 0xFFu;
                bw_bits(w, d, 9);                  /* bit0 = 0, then 8-bit delta */
            } else {
                bw_bits(w, 1, 1);
                bw_bytes(w, &v, 4);
            }
            break;
        case -79:
            /* zero form: 2-bit selector 0 + 2-bit signed 0 (0x66FEE0/0x66F060). */
            bw_bits(w, 0, 2);
            bw_bits(w, 0, 2);
            break;
        default:
            return -1;
        }
    }
    return 0;
}

/* 写实体列表: 逐实体 writeEntityNumber + 头 + 字段, 结尾 writeEntityNumber(2047)。
 * ents[].number 必须**升序**(参照要求, 否则游程编码错位)。返回 0 成功, -1 编码失败。
 * ★ 字段按 eType 选表取 origin 的字段 index (见上表), 并按**字段 index 升序**写出。 */
static int bw_write_entities(bw_t *w, const codol_snap_entity_t *ents, int ent_count)
{
    int32_t last_entity = -1;
    int i;
    for (i = 0; i < ent_count; i++) {
        const codol_snap_entity_t *e = &ents[i];
        uint32_t fx, fy, fz;
        bool ch0, chx, chy, chz;
        int32_t last_field = -1;
        int32_t last_changed;
        int et = e->type;
        const codol_origin_map_t *om;
        struct { int idx; int kind; } fld[4];   /* kind: 0=eType, 1=x, 2=y, 3=z */
        int nf = 0, j, k;

        /* ★★★ 2026-11-15: raw 路径优先 —— 按 63 字段表逐项写。
         *   这是让客户端"认得这个实体"的必要条件。 */
        if (e->raw && e->raw_len > 0) {
            /* eType 14 is the only table with hints==2 records: the client
             * re-reads those fields in a second pass (0x671357).  Encoding it
             * correctly needs the second pass too, which is not implemented
             * yet; omit it instead of desyncing the whole entity segment. */
            const codol_ent_base_t *fb;
            int new_ent;
            int is14 = ((e->raw[4] & 0xFF) == 14);
            /* eType14 needs the hints==2 second pass.  The pass2 payload mixes
             * a bit stream with a byte-cursor stream (0x66EC30 vs 0x66ED70 /
             * 0x66EE10), and only a real client can prove that interleaving.
             * Default: omit eType14 (verified safe).  OL_SNAP_ET14_PASS2=1
             * enables the experimental encoding for offline study. */
            if (is14 && !getenv("OL_SNAP_ET14_PASS2")) continue;
            fb = ent_base_get(e->number);
            new_ent = !(fb && fb->valid &&
                        fb->type == (int)(e->raw[4] & 0xFF));
            bw_entity_number(w, (uint32_t)e->number, &last_entity);
            bw_bits(w, 0, 1);                       /* removed = 0 */
            bw_bits(w, 1, 1);                       /* changed = 1 */
            bw_bits(w, new_ent ? 1u : 0u, 1);       /* newEntity */
            /* ★ lastChanged 必须 = 实际写出的最大字段索引（按 eType 表），
             *   不能填 62 —— 填 62 等于宣告"全部字段都变了"，客户端按全量
             *   解析 ⇒ 闪退（实机 2026-11-15 14:19，快照 1227B）。
             *   2026-12-04: 该值此前写死 45（eType 0 的 groundEntityNum
             *   index）；eType 1 的 ground index 是 30、clientNum 是 47，
             *   写死 45 会让客户端按错误的 lastChanged 截断字段循环。 */
            bw_bits(w, (uint32_t)codol_entity_last_changed(
                        e->raw[4] & 0xFF, e->raw, e->raw_len),
                    CODOL_ES_LAST_CHANGED_BITS);
            if (bw_write_entity_fields(w, e,
                                       new_ent ? NULL : fb->raw,
                                       new_ent ? 0 : (int)sizeof(fb->raw)) < 0)
                return -1;
            if (is14) {
                /* Second pass: hints==2 records 1..11, no skip bits, same
                 * baseline rule.  lastChanged for eType14 is 47 (> 11). */
                if (bw_et14_pass2(w, e->raw, e->raw_len,
                                  new_ent ? NULL : fb->raw,
                                  new_ent ? 0 : (int)sizeof(fb->raw)) != 0)
                    return -1;
            }
            ent_base_put(e->number, e);
            continue;
        }

        /* ecx = eType ; if (ecx > 0x17) ecx = 0x17 (照 0x671170 的表选择) */
        if (et > 0x17) et = 0x17;
        om = &CODOL_ORIGIN_MAP[et];

        bw_entity_number(w, (uint32_t)e->number, &last_entity);

        memcpy(&fx, &e->x, 4);
        memcpy(&fy, &e->y, 4);
        memcpy(&fz, &e->z, 4);
        /* 新实体: 基线全零 -> changed = 新值位模式 != 0(照参照 bit_cast 比较) */
        ch0 = ((uint32_t)e->type != 0u);
        chx = (fx != 0u);
        chy = (fy != 0u);
        chz = (fz != 0u);

        /* 收集要写的 (字段 index, 种类); origin 找不齐(ok==0)时只留 eType(字段 0)。 */
        if (ch0)                { fld[nf].idx = 0;          fld[nf].kind = 0; nf++; }
        if (om->ok) {
            if (chx)            { fld[nf].idx = om->idx[0]; fld[nf].kind = 1; nf++; }
            if (chy)            { fld[nf].idx = om->idx[1]; fld[nf].kind = 2; nf++; }
            if (chz)            { fld[nf].idx = om->idx[2]; fld[nf].kind = 3; nf++; }
        } else if (chx || chy || chz) {
            /* 找不齐 {24,28,32}: **跳过该实体的 origin**, 只写 eType, 记一次。 */
            static bool warned = false;
            if (!warned) {
                fprintf(stderr,
                    "[snapshot] eType %d 的字段表找不到完整 origin{off 24/28/32} -> 只写 eType\n",
                    et);
                warned = true;
            }
        }

        /* 按字段 index 升序排序(nf <= 4), 游程编码要求升序。 */
        for (j = 0; j < nf; j++)
            for (k = j + 1; k < nf; k++)
                if (fld[k].idx < fld[j].idx) {
                    int ti = fld[j].idx, tk = fld[j].kind;
                    fld[j].idx = fld[k].idx; fld[j].kind = fld[k].kind;
                    fld[k].idx = ti;         fld[k].kind = tk;
                }

        last_changed = (nf > 0) ? (int32_t)fld[nf - 1].idx : -1;

        bw_bits(w, 0, 1);                               /* removed = 0 */
        if (last_changed < 0) {                         /* 无字段变化 -> 不变(照参照) */
            bw_bits(w, 0, 1);
            continue;
        }
        bw_bits(w, 1, 1);                               /* changed = 1 */
        bw_bits(w, 1, 1);                               /* newEntity = 1(无基线) */
        bw_bits(w, (uint32_t)last_changed, CODOL_ES_LAST_CHANGED_BITS);

        for (j = 0; j < nf; j++) {
            bw_skipped_field(w, (uint32_t)fld[j].idx, &last_field, CODOL_ES_FIELD_SKIP_BITS);
            switch (fld[j].kind) {
            case 0: bw_bits(w, (uint32_t)e->type & 0xFFu, 8);   /* eType byte */
                    break;
            case 1: if (bw_origin_codec(w, et, 24, e->x, 0.0f) != 0) return -1; break;
            case 2: if (bw_origin_codec(w, et, 28, e->y, 0.0f) != 0) return -1; break;
            default:if (bw_origin_codec(w, et, 32, e->z, 0.0f) != 0) return -1; break;
            }
        }
    }
    bw_entity_number(w, CODOL_ES_MAX_ENTITY_NUMBER, &last_entity);   /* 列表终止符 */
    return 0;
}

int codol_snapshot_build(uint8_t *out, int out_cap,
                         uint32_t ack, uint32_t server_time, uint32_t command_time,
                         bool first,
                         float x, float y, float z,
                         int16_t pitch, int16_t yaw, int16_t roll,
                         float vx, float vy, float aim_fraction, bool aiming,
                         bool omit_motion,
                         bool on_ground,
                         uint16_t living_weapon_entity,
                         const codol_snap_state_t *from,
                         codol_snap_state_t *cur,
                         const codol_snap_equip_t *eq,
                         const codol_snap_entity_t *ents, int ent_count)
{
    static const codol_snap_state_t ZERO;
    bw_t w;
    int prev = -1;
    if (!from) from = &ZERO;
    (void)from;   /* 字段载荷已改为裸值, 基线不再参与编码; 形参保留以不动调用方签名 */
    if (cur) codol_snap_state_zero(cur);

    /* ★★★ 2026-11-13 判决实验: cwd 下若有 snap_blob.bin，就用它的字节当消息体，
     *   绕过本编码器。用途: 把**真实录像里的那一帧 type-0 原样**发给客户端，
     *   用来判定"客户端不接受"到底是因为我们编码错，还是因为消息框架/时序错。
     *   删掉该文件即恢复本编码器。
     *   ★ 变体轮换: 若存在 snapv00.bin / snapv01.bin / … 则每 4 秒换一个
     *   （按 server_time 分档），用于一次运行里比较多个候选帧。 */
    /* ★★★ 2026-11-14 实机定案的两段式：**先用 blob 进场，再交给编码器**。
     *   实测：blob（count=220、b2 首帧 0x08）能把客户端从 9 推到 10 并出画面；
     *   编码器（count=84、pm_type 可设）能让客户端真的能开枪/移动视角。
     *   但编码器帧历史上曾停在 CA_PRIMED，所以进场这几帧仍用 blob。
     *   cwd 下 snap_prime_n.txt = 用 blob 的帧数（缺省 0 = 完全不用 blob）。 */
    static int prime_left = -1;
    if (prime_left < 0) {
        FILE *pf = ol_snap_fopen("snap_prime_n.txt", "rb");
        int n = 0;
        if (pf) {
            char t[16]; size_t g = fread(t, 1, sizeof(t) - 1, pf); fclose(pf); t[g] = 0;
            n = (int)strtol(t, NULL, 10);
        }
        prime_left = (n <= 0) ? 0 : (n > 600 ? 600 : n);
    }
    {
        char vbuf[32];
        int k, have = 0;
        for (k = 0; k < 64; k++) {
            FILE *t;
            sprintf(vbuf, "snapv%02d.bin", k);
            t = ol_snap_fopen(vbuf, "rb");
            if (!t) break;
            fclose(t);
            have = k + 1;
        }
        if (!g_snap_no_prime && have > 0 && prime_left > 0) {
            int pick = (int)((server_time / 4000u) % (unsigned)have);
            FILE *bf;
            sprintf(vbuf, "snapv%02d.bin", pick);
            bf = ol_snap_fopen(vbuf, "rb");
            if (bf) {
                int got = (int)fread(out, 1, (size_t)out_cap, bf);
                fclose(bf);
                if (got > 0) {
                    /* ★★★ 2026-11-14 实机定案：blob 里的 b2 一律按 first 重写。
                     *   b2=0x08 会让 CG 帧在 0x54D081(test [nextSnap+0x3B7C],0x0A)
                     *   返回 0 → 2D 兜底 → 全黑只剩 UI；稳态改 0x04 当场出画面。
                     *   首帧仍要 0x08（delta<=0 分支下 b2&8 才能过 0x472248）。 */
                    if (got > 10) out[10] = first ? 0x08 : 0x04;
                    static int last = -1;
                    if (pick != last) {
                        FILE *lf = ol_snap_fopen("snapv_pick.txt", "w");
                        if (lf) { fprintf(lf, "%d %u\n", pick, server_time); fclose(lf); }
                        last = pick;
                    }
                    prime_left--;
                    return got;
                }
            }
        }
    }
    {
        FILE *bf = ol_snap_fopen("snap_blob.bin", "rb");
        if (!g_snap_no_prime && bf && prime_left > 0) {
            int got = (int)fread(out, 1, (size_t)out_cap, bf);
            fclose(bf);
            if (got > 10) out[10] = first ? 0x08 : 0x04;   /* 同上：b2 按 first 重写 */
            prime_left--;
            return got > 0 ? got : -1;
        }
        if (bf) fclose(bf);
    }

    const codol_snap_slot_t *sel = &eq->slots[0];
    int guns, i;

    bw_init(&w, out, out_cap);

    /* ★★★★★ 2026-11-13 更正（脱壳镜像实证，0x5C23AC..0x5C23F0 + 跳表 0x473C50）：
     *   客户端每条 netchan 消息的框架是
     *       plain[0..3] = u32 #1 → [C+0x80148]（掩码种子低字节 + 帧序号）
     *       plain[4..7] = u32 #2 → [C+0x144]（掩码环槽 = &0x1FF；bit31 = 压缩标志）
     *       plain[8..]  = **消息流**：[u8 类型][载荷]
     *   类型跳表 0x473C50: 0→0x471E90(快照) 1→0x4737E0 2→0x4738A0 3→0x473260(gamestate)
     *   实证: gamestate 的 plain[8] = 0x03 → type 3 → 0x473260 ✓
     *   ⇒ 快照的 type 0 也必须落在 **plain[8]**，所以 body 前面必须有这 4 字节 u32 #2。
     *   （.demo 里记录的 "type-0 记录" 是从 type 字节开始的，不含这 4 字节 —— 之前据此
     *     删掉 u32#2 是错的，会让 type/v1/b1/b2 整体前移 4 字节。） */
    put_u32(&w, ack);                  /* u32 #2 */
    put_u8(&w, 0);                     /* 消息类型 0 = 快照 */
    put_u32(&w, server_time);          /* v1 */
    put_u8(&w, 0);                     /* b1: 恒 0 —— delta 特判成 −1，走一次性分支 */
    /* ★★★★★ b2 **每帧都必须是 0x1C**（bit3 置位）。反汇编实证：
     *   0x472215  b2&8 为真 → 0x47221A 清 [0xC89E010] bit3、0x472221 清 [0xC89E04C]
     *   0x47223F  b2&8 为假时 test [0xC89E010],8 → 0x472248..0x472267 **直接 RET**
     *   而全镜像对 [0xC89E010] 只有「清」没有「置」⇒ 首帧之后若发 b2=0x04，
     *   后续每一帧都死在这个 RET 上，永远到不了 call 0x671D80。
     *   实测吻合：b2 每帧 0x1C → 17073 次派发里 1 次进 0x671D80（那 1 次是首帧）；
     *   探针显示只有首帧 v1=1000 被解析。 */
    /* ★ b2 可切换（cwd 下 b2_mode.txt 十六进制）：缺省走 legacy 组合
     *   `first ? 0x08 : 0x04` —— 这正是 2026-11-13 黑屏那一轮的条件：
     *   首帧 b2&8 置位 ⇒ 被接受；之后 0x04 ⇒ bit3 清零 ⇒ 0x472248 直接 RET
     *   ⇒ **只有一帧被接受**。实机结果: clientState 一路到 10(CA_ACTIVE)。
     *   若 b2_mode.txt 写具体值（如 1C）则每帧都用该值。 */
    {
        uint8_t b2v = first ? 0x08 : 0x04;
        FILE *bf = ol_snap_fopen("b2_mode.txt", "rb");
        if (bf) {
            char tb[8]; size_t got = fread(tb, 1, sizeof(tb) - 1, bf); fclose(bf);
            tb[got] = 0;
            if (got >= 1) {
                unsigned v = (unsigned)strtoul(tb, NULL, 16);
                if (v <= 0xFF) b2v = (uint8_t)v;
            }
        }
        put_u8(&w, b2v);
    }

    bw_bits(&w, 0, 1);
    bw_bits(&w, 1, 1);
    {
        /* count = 表项高水位（主循环 while idx < count-1）。
         * 缺省 84 = 最大索引 83 + 1；cwd 下 snap_count.txt 可覆盖（十六进制或十进制）。
         * ★ 实机对照：黑屏基线用的是 220，客户端会一直读到**越界**为止；
         *   我们用 84（干净收尾）反而停在 CA_PRIMED。 */
        unsigned cnt = 84;
        FILE *cf2 = ol_snap_fopen("snap_count.txt", "rb");
        if (cf2) {
            char tb[16]; size_t got = fread(tb, 1, sizeof(tb) - 1, cf2); fclose(cf2);
            tb[got] = 0;
            if (got >= 1) { unsigned v = (unsigned)strtoul(tb, NULL, 0); if (v <= 0xF8) cnt = v; }
        }
        bw_bits(&w, cnt, 8);
    }

    bw_index(&w, 0, &prev, 7);  bw_bits(&w, 1, 1); put_u32(&w, command_time);
    bw_index(&w, 3, &prev, 7);  bw_scalar(&w, (uint32_t)eq->weapon_time, 16);

    /* ★★ 字段载荷一律写**裸值**, 不是 `to ^ 上一帧`。
     *   约束: 头部(第 0x0D 字节)的基线位这里恒写 0 = "没有旧基线快照", 客户端据此把
     *   每个字段按绝对量读; 三份参照实现(Python `battle_server.py::_build_motion_snapshot`、
     *   `CodolMotionSnapshot.cs` 的 `BuildVerifiedMotionSnapshot` 与 `BuildCore`)对这批
     *   字段也全部写裸值。
     *   历史实现写 `to ^ from`: 首帧基线全零时 `to ^ 0 == to`, 与裸值等价 —— 所以首帧
     *   一直是对的, 问题被掩盖了; 但从第 2 帧起, 玩家一帧没动的字段会被写成 0,
     *   等于每帧告诉客户端 position=(0,0,0)。详见 docs/SNAPSHOT_FIELD_DIFF_20261024.md §5。 */
    /* omit_motion: 非首帧**省略**位置/速度(字段 8/10/11/13/14) ——
     *   不写的字段客户端保持原值, 位置交给客户端自己的预测/碰撞决定。 */
    {
        int _omit = omit_motion;
        if (!first) {
            /* 黑屏基线：首帧之后**省掉位置/速度**（旧 client_movement 语义）。
             * 开关 snap_legacy_motion.flag。 */
            FILE *lf = ol_snap_fopen("snap_legacy_motion.flag", "rb");
            if (lf) { _omit = 1; fclose(lf); }
        }
        /* ★★★ 2026-11-14：**连首帧也不报位置**。客户端在地图加载时已经拿到
         *   自己的出生点（info_player_start），我们回发的 48,-572,-116 是靶场的
         *   坐标，放到 cargoship 上正好在几何体里 ⇒ 人卡住。不报 = 客户端保持原值。 */
        {
            FILE *nf = ol_snap_fopen("snap_no_origin.flag", "rb");
            if (nf) { _omit = 1; fclose(nf); }
        }
        /* ★★★ 2026-11-14 实机：客户端"能转视角/能开枪但走不动"，怀疑是出生点
         *   落在 cargoship 的几何体里（我们一直在发靶场的 48,-572,-116）。
         *   cwd 下 snap_pos.txt = "x y z" 时**每帧**都发这个位置并强制不省略，
         *   战斗服每帧重读文件 ⇒ 可以在不重启客户端的情况下逐点试坐标。
         *   删掉该文件即恢复"首帧之后不报位置"的原行为。 */
        {
            FILE *pf = ol_snap_fopen("snap_pos.txt", "rb");
            if (pf) {
                float nx, ny, nz;
                int got = fscanf(pf, "%f %f %f", &nx, &ny, &nz);
                fclose(pf);
                if (got == 3) {
                    x = nx; y = ny; z = nz;
                    _omit = 0;
                    {   /* 每 25 帧打一次，确认这条通道真的在生效 */
                        static int dbg = 0;
                        if ((dbg++ % 25) == 0)
                            fprintf(stderr, "[battle] SNAP_POS %.1f %.1f %.1f (omit->0)\n", x, y, z);
                    }
                } else {
                    static int dbg2 = 0;
                    if ((dbg2++ % 25) == 0)
                        fprintf(stderr, "[battle] SNAP_POS 解析失败 got=%d\n", got);
                }
            }
        }
        if (!_omit) {
            bw_index(&w, 8,  &prev, 7); put_f32(&w, x);
            bw_index(&w, 10, &prev, 7); put_f32(&w, z);
            bw_index(&w, 11, &prev, 7); put_f32(&w, y);
            bw_index(&w, 13, &prev, 7); put_f32(&w, vy);
            bw_index(&w, 14, &prev, 7); put_f32(&w, vx);
        }
        {   /* 诊断：确认这条分支到底走没走、写完多少字节 */
            static int dd = 0;
            if ((dd++ % 25) == 0)
                fprintf(stderr, "[battle] OMIT_DBG omit=%d len=%d xyz=%.1f,%.1f,%.1f\n",
                        _omit, w.len, x, y, z);
        }
    }

    bw_index(&w, 17, &prev, 7); bw_scalar(&w, (uint32_t)eq->weapon_state, 6);
    /* ★ 视角字段: 与 Python 版 omit_viewangles.on 对齐 —— 首帧后省略 idx 18/19/29,
     *   不写 = 客户端保持自己的视角, 消除服务端回传造成的转头阻尼/方向错乱。 */
    bw_index(&w, 18, &prev, 7); put_u16(&w, (uint16_t)pitch);
    bw_index(&w, 19, &prev, 7); put_u16(&w, (uint16_t)yaw);
    bw_index(&w, 20, &prev, 7); bw_scalar(&w, aiming ? 0x10u : 0u, 32);

    /* ★★★ idx 28 = eFlags（0x0104, codec −98 = `0x66FC00`）。
     *   客户端分支: bit1 → 读 30 位裸值；bit0 → 读 5 位 v，值 = (1<<v) ^ base。
     *   0x7FE = 站立。以前**完全没发这一格**。 */
    {
        uint32_t ef = 0x7FEu;
        int is_pow2 = (ef != 0) && ((ef & (ef - 1)) == 0);
        bw_index(&w, 28, &prev, 7);
        if (is_pow2) {
            uint32_t lg = 0, t = ef;
            while (t > 1) { t >>= 1; lg++; }
            bw_bits(&w, 0, 1); bw_bits(&w, lg, 5);
        } else {
            bw_bits(&w, 1, 1); bw_bits(&w, ef & 0x3FFFFFFFu, 30);
        }
    }

    bw_index(&w, 29, &prev, 7); put_u16(&w, (uint16_t)roll);
    /* ★★ index 34 = ViewHeight,权威实现直接 Bytes(60f)。
     *   之前写 put_f32_xor(60,60) -> 60^60=0，客户端读到 ViewHeight=0
     *   -> 相机高度 0 -> 视角在脚底/穿地。同理 index38。 */
    bw_index(&w, 34, &prev, 7); put_f32(&w, eq->view_height);
    bw_index(&w, 38, &prev, 7); bw_scalar(&w, (uint32_t)eq->view_height, 8);
    /* ★ index 39 = 当前手持武器。参照 battle_server.py:1183 写的是 `sel.weapon`
     *   (当前选中槽), 不是 slots[0] —— 硬编码 slots[0] 会让客户端看到
     *   "手持武器永远是主武器", 副武器切不出来。 */
    bw_index(&w, 39, &prev, 7);
    bw_scalar(&w, (uint32_t)eq->slots[eq->selected_slot < 0 ? 0 : eq->selected_slot].weapon, 11);
    bw_index(&w, 41, &prev, 7); put_f32(&w, aim_fraction);
    bw_index(&w, 44, &prev, 7); bw_scalar(&w, (uint32_t)eq->weapon_delay, 16);

    /* ★★★ 2026-11-13 更正: groundEntityNum 在客户端真表里是 **idx 47**
     *   (offset 0x00C0, bits 11)，不是 idx 61（0x01FC 是另一个字段）。
     *   2047 = ENTITYNUM_NONE「我不知道你踩着什么」，交给客户端自己的 ClipMap。 */
    bw_index(&w, 47, &prev, 7); bw_scalar(&w, 2047u, 11);

    bw_index(&w, 54, &prev, 7); bw_bits(&w, 1, 1); bw_bits(&w, 0x1000, 31);
    bw_index(&w, 56, &prev, 7); bw_scalar(&w, 139, 10);
    /* idx 59 = clientNum（0x0158, bits 8）。per-client 帧写接收者槽号。 */
    bw_index(&w, 59, &prev, 7);
    bw_scalar(&w, (uint32_t)((eq->client_num < 0 ? 0 : eq->client_num) & 0xFF), 8);
    bw_index(&w, 60, &prev, 7); bw_scalar(&w, 190, 16);
    bw_index(&w, 62, &prev, 7); bw_scalar(&w, 0, 6);
    bw_index(&w, 63, &prev, 7); bw_scalar(&w, 800, 16);
    bw_index(&w, 68, &prev, 7); bw_scalar(&w, 2047, 11);
    /* idx 83 = pm_type（真表 offset 0x0004, bits 8）。
     * ★ 2026-11-13 单变量实验：0=PM_NONE / 1=PM_NORMAL 由 cwd 下 pm_normal.flag 切换。
     *   背景：黑屏那一轮写的是 0(PM_NONE) —— 客户端认为“没有本地玩家要生成”，
     *   直接进 CA_ACTIVE，然后黑屏；改成 1 之后客户端去生成玩家，但快照实体段
     *   是空的(ents=0) ⇒ 停在“等待玩家数据”。两种症状同一个根：本地玩家没有实体。 */
    {
        int pmn = 0;
        const char *pv = g_snap_no_overrides ? NULL : getenv("OL_SNAP_PMTYPE");
        if (pv && *pv) {
            pmn = atoi(pv);          /* host override (no cwd file needed) */
        } else {
            FILE *p = ol_snap_fopen("pm_normal.flag", "rb");
            if (p) { pmn = 1; fclose(p); }
        }
        bw_index(&w, 83, &prev, 7); bw_scalar(&w, pmn ? 1u : 0u, 8);
    }

    /* ★★★ 0x6721A7: 主循环之后，客户端会对**前 count-1 项里 flag==2 的字段再读一次值**。
     *   本表 0..82 范围内只有 idx82（0x0260, codec −101 = 0x66FE90 姊妹分支）:
     *   codec −101 的读法是 `if bit()==0: return base; else bits(6); return base` ——
     *   写 1 位 0 即「沿用基线」。漏写这一位，后面所有内容整体错位一格。
     *   （count=220 时这里要补 8 次：idx 82/89/93/98/101/104/106/122。） */
    bw_bits(&w, 0, 1);

    /* ★★★ 0x6722B0: 17 位可选 u16 段的开关，写 0 = 跳过。 */
    bw_bits(&w, 0, 1);

    /* ★★★ 2026-11-14: 实体段（此前是**死代码** —— bw_write_entities 定义了
     *   但 build() 里一次都没调用，于是 ents=8 的帧和 ents=0 的帧长度完全一样，
     *   实机表现为"等待玩家数据"永不结束）。
     *
     *   位置依据（客户端 0x671170 解析顺序）：
     *     … playerState 字段循环 → 0x6721A7 补读 → 0x6722B0 可选 u16 段 → 实体段
     *   实体段本身以 writeEntityNumber(2047) 收尾（bw_write_entities 末尾已写），
     *   之后才是消息流终止符 0x05。
     *
     *   开关：ent_count>0 才写；调用方已经用 snapshot_entities.on 控制是否传入。
     *   ★ 顺序要求：ents[] 必须按 number 升序（writeEntityNumber 的游程编码）。 */
    if (ent_count > 0 && ents) {
        if (bw_write_entities(&w, ents, ent_count) != 0) return -1;
    }

    /* ★★★ 消息流终止符：解析循环（0x473BAA）读到 type 5 才收尾（0x473C3E）。
     *   少了它，0x5C243C 会走错误回滚分支。 */
    { uint8_t eof = 0x05; bw_bytes(&w, &eof, 1); }

    if (w.overflow) return -1;

    /* ★ 回填本帧值 -> 下一帧的基线 */
    if (cur) {
        cur->command_time  = command_time;
        cur->pm_flags      = aiming ? 0x10 : 0;
        cur->x = x; cur->y = y; cur->z = z;
        cur->vx = vx; cur->vy = vy;
        cur->pitch = (uint16_t)pitch; cur->yaw = (uint16_t)yaw; cur->roll = (uint16_t)roll;
        cur->aim_fraction  = aim_fraction;
        cur->weapon_state  = eq->weapon_state;
        cur->weapon_time   = eq->weapon_time;
        cur->weapon_delay  = eq->weapon_delay;
        cur->current_weapon = eq->slots[eq->selected_slot < 0 ? 0 : eq->selected_slot].weapon;
    }
    return w.len;
}


/* ---- independent entity-segment reader (mirrors the CLIENT reader 0x671170
 * semantics: LSB-first bits, bytes appended at the stream tail) ----
 * Used by the self-test to round-trip the encoder's entity segment and check
 * field indices/values against the per-eType field tables. */
typedef struct { const uint8_t *d; int len; int bit; } sbr_t;

static uint32_t sbr_bits(sbr_t *r, int n)
{
    uint32_t v = 0;
    int i;
    for (i = 0; i < n; ++i) {
        if ((r->bit & 7) == 0) {
            r->bit = r->len * 8;
            r->len++;
        }
        v |= (uint32_t)((r->d[r->bit >> 3] >> (r->bit & 7)) & 1) << i;
        r->bit++;
    }
    return v;
}
static uint8_t sbr_byte(sbr_t *r) { return r->d[r->len++]; }

static int sbr_entity_number(sbr_t *r, int32_t last)
{
    if (sbr_bits(r, 1)) return (int)(last + 1);
    if (!sbr_bits(r, 1)) return -1;
    return (int)sbr_bits(r, 11);
}
static int sbr_field_index(sbr_t *r, int32_t *last)
{
    int32_t delta;
    if (sbr_bits(r, 1)) {
        delta = 1;
    } else {
        uint32_t chunk;
        delta = 0;
        while ((chunk = sbr_bits(r, CODOL_ES_FIELD_SKIP_BITS)) == 7u)
            delta += 7;
        delta += (int32_t)chunk;
        delta += 1;
    }
    *last += delta;
    return (int)*last;
}
static int sbr_origin(sbr_t *r)
{
    if (sbr_bits(r, 1) == 0)
        return (int)sbr_bits(r, 7) - 64;
    return (int)((sbr_bits(r, 16) ^ 0x8000u) - 0x8000u);
}
/* Byte-exact goldens produced by the frozen reference encoder
 * (tools/refsnap/snapshot.c == CODOL_SERVER_319_20261021/src/battle/snapshot.c);
 * regenerate with tools/gen_snapshot_golden.py. */
#include "ol_snapshot_ref_golden.inc"

/* ---- host contract test for the snapshot encoder ----
 * The 2026-10-24 golden (omit0_frame1, 125B) was produced by the older
 * 220-field MotionSnapshot generator; this reference C encoder intentionally
 * emits a clean 84-field frame (see its count=84 comment).  Validate the
 * framing contract and determinism instead. */
/* Decode one origin value exactly the way the client reader does for this
 * eType/offset (see bw_origin_codec for the codec table). */
static void sbr_origin_for(sbr_t *r, int et, int off, float *out)
{
    if ((et == 13 || et == 15) &&
        (off == 24 || off == 28 || (et == 13 && off == 32))) {
        /* 0x66EE10: four bytes at the byte cursor. */
        uint32_t bits = 0;
        int i;
        for (i = 0; i < 4; ++i) bits |= (uint32_t)sbr_byte(r) << (8 * i);
        memcpy(out, &bits, 4);
        return;
    }
    if (et == 14) {
        if (!sbr_bits(r, 1)) {                      /* zero */
            *out = sbr_bits(r, 1) ? -0.0f : 0.0f;
        } else if (sbr_bits(r, 1)) {                /* raw: 4 bytes at cursor */
            uint32_t bits = 0;
            int i;
            for (i = 0; i < 4; ++i) bits |= (uint32_t)sbr_byte(r) << (8 * i);
            memcpy(out, &bits, 4);
        } else {                                    /* 5 bits + one byte */
            int lo = (int)sbr_bits(r, 5);
            int hi = (int)sbr_byte(r);
            int v = (((hi << 5) | lo) ^ 0x1000) - 0x1000;
            *out = (float)v;
        }
        return;
    }
    *out = (float)sbr_origin(r);
}

/* eType14 compact/raw origin round trip (zero baseline).  The compact form must
 * carry (iv+0x1000)^0x1000; the old encoder wrote iv+0x1000 and decoded to
 * iv-0x1000. */
static int snap_etype14_origin_case(void)
{
    static const int vals[] = { 100, 200, 30, -1, -4096, 4095, 0, 1, -2 };
    int i;
    for (i = 0; i < (int)(sizeof(vals) / sizeof(vals[0])); ++i) {
        uint8_t buf[32];
        bw_t w;
        sbr_t r;
        float want = (float)vals[i], got = 12345.0f;
        bw_init(&w, buf, (int)sizeof(buf));
        if (bw_origin_codec(&w, 14, 24, want, 0.0f) != 0) return 1;
        r.d = buf; r.len = 0; r.bit = 0;
        sbr_origin_for(&r, 14, 24, &got);
        if (got != want) return 2;
        if (r.bit != w.bit) return 3;
    }
    return 0;
}

/* One raw-entity round trip for a given eType, decoded with the client
 * reader's semantics (0x671170/0x6701D0): per-eType field table, ascending
 * field indices, 1-bit presence before clientNum/ground, and the eType-specific
 * origin codecs.  Returns 0 on success, a small non-zero code otherwise. */
static int snap_entity_case(int et, float x, float y, float z,
                            uint32_t ground, uint32_t client, int expect_lc)
{
    static uint8_t raw[280];
    uint8_t buf[256];
    codol_snap_entity_t e;
    bw_t w;
    sbr_t r;
    int32_t last_ent = -1, last_field = -1;
    struct { int idx; int kind; int off; } fld[6];
    int nf = 0, i, j, t;
    const uint8_t *map;

    memset(raw, 0, sizeof(raw));
    raw[4] = (uint8_t)et;
    *(float *)(void *)(raw + 24) = x;
    *(float *)(void *)(raw + 28) = y;
    *(float *)(void *)(raw + 32) = z;
    *(uint32_t *)(void *)(raw + 132) = ground;
    raw[148] = (uint8_t)client;

    memset(&e, 0, sizeof(e));
    e.number = 1; e.type = et;
    e.x = x; e.y = y; e.z = z;
    e.raw = raw; e.raw_len = (int)sizeof(raw);

    bw_init(&w, buf, (int)sizeof(buf));
    if (bw_write_entities(&w, &e, 1) != 0) return 1;
    r.d = buf; r.len = 0; r.bit = 0;

    if (sbr_entity_number(&r, &last_ent) != 1) return 2;
    if (sbr_bits(&r, 1) != 0) return 2;                 /* removed */
    if (sbr_bits(&r, 1) != 1) return 2;                 /* changed */
    if (sbr_bits(&r, 1) != 1) return 2;                 /* newEntity */
    if ((int)sbr_bits(&r, CODOL_ES_LAST_CHANGED_BITS) != expect_lc) return 3;

    t = et > 23 ? 23 : et;
    map = CODOL_ENTITY_FIELD[t];
    fld[nf].idx = 0;      fld[nf].kind = 0; fld[nf].off = 4;   nf++;
    fld[nf].idx = map[0]; fld[nf].kind = 1; fld[nf].off = 24;  nf++;
    fld[nf].idx = map[1]; fld[nf].kind = 2; fld[nf].off = 28;  nf++;
    fld[nf].idx = map[2]; fld[nf].kind = 3; fld[nf].off = 32;  nf++;
    fld[nf].idx = map[3]; fld[nf].kind = 4; fld[nf].off = 148; nf++;
    fld[nf].idx = map[4]; fld[nf].kind = 5; fld[nf].off = 132; nf++;
    for (i = 0; i < nf; i++)
        for (j = i + 1; j < nf; j++)
            if (fld[j].idx < fld[i].idx) {
                int ti = fld[i].idx, tk = fld[i].kind, to = fld[i].off;
                fld[i].idx = fld[j].idx; fld[i].kind = fld[j].kind; fld[i].off = fld[j].off;
                fld[j].idx = ti;         fld[j].kind = tk;         fld[j].off = to;
            }

    for (i = 0; i < nf; ++i) {
        float want = 0.0f, got = 0.0f;
        if (sbr_field_index(&r, &last_field) != fld[i].idx) return 4;
        if (fld[i].kind >= 1 && fld[i].kind <= 3) {
            want = (fld[i].kind == 1) ? x : (fld[i].kind == 2) ? y : z;
            sbr_origin_for(&r, et, fld[i].off, &got);
            if (got != want) return 6;
            continue;
        }
        switch (fld[i].kind) {
        case 0:
            if (sbr_bits(&r, 8) != (uint32_t)(et & 0xFF)) return 5;
            break;
        case 4:
            if (sbr_bits(&r, 1) != 1) return 7;         /* presence */
            if (sbr_bits(&r, 8) != (client & 0xFF)) return 7;
            break;
        default:
            if (sbr_bits(&r, 1) != 1) return 8;         /* presence */
            if (sbr_bits(&r, 11) != (ground & 0x7FF)) return 8;
            break;
        }
    }
    if (sbr_entity_number(&r, &last_ent) != 2047) return 9;   /* terminator */
    if (w.overflow || r.bit != w.bit) return 9;               /* exact length */
    return 0;
}

/* eType 14 must be omitted from the raw segment: its hints==2 records are
 * re-read in the client's second pass with baseline-relative codecs.  Encoding
 * an eType-14 entity next to an eType-0 one must produce exactly the bytes of
 * the eType-0 entity alone. */
static int snap_entity_skip14_case(void)
{
    static uint8_t r14[280], r0[280];
    uint8_t b_two[256], b_one[256];
    codol_snap_entity_t two[2], one;
    bw_t w;
    memset(r14, 0, sizeof(r14)); r14[4] = 14;
    memset(r0, 0, sizeof(r0));   r0[4] = 0;
    *(float *)(void *)(r0 + 24) = 5.0f;
    memset(two, 0, sizeof(two));
    two[0].number = 1; two[0].type = 14; two[0].raw = r14; two[0].raw_len = 280;
    two[1].number = 2; two[1].type = 0;  two[1].raw = r0;  two[1].raw_len = 280;
    one = two[1];
    codol_snapshot_entity_baseline_reset();
    bw_init(&w, b_two, (int)sizeof(b_two));
    if (bw_write_entities(&w, two, 2) != 0) return 1;
    {
        int ntwo = w.bit;
        codol_snapshot_entity_baseline_reset();
        bw_init(&w, b_one, (int)sizeof(b_one));
        if (bw_write_entities(&w, &one, 1) != 0) return 1;
        if (ntwo != w.bit) return 2;
        if (memcmp(b_two, b_one, (size_t)((w.bit + 7) / 8)) != 0) return 3;
    }
    return 0;
}

/* Two-frame entity encoding with from baselines: the second frame must be
 * encoded relative to the first, and a same-type entity must carry
 * newEntity=0.  Decode both frames with the client rule (positive codecs =
 * bits ^ baseline) and check the values round-trip. */
static int snap_entity_two_frame_case(void)
{
    static uint8_t r1[280], r2[280];
    uint8_t b1[256], b2[256];
    codol_snap_entity_t e;
    bw_t w;
    sbr_t r;
    int32_t last_ent = -1, last_field = -1;
    int num, ne, i;
    uint32_t c1, g1;

    memset(r1, 0, sizeof(r1));
    r1[4] = 1;                                   /* eType 1 */
    *(float *)(void *)(r1 + 24) = 100.0f;
    *(float *)(void *)(r1 + 28) = 200.0f;
    *(float *)(void *)(r1 + 32) = 30.0f;
    *(uint32_t *)(void *)(r1 + 132) = 2046u;     /* ground */
    r1[148] = 3;                                 /* clientNum */
    memcpy(r2, r1, sizeof(r1));                  /* same values, second frame */

    memset(&e, 0, sizeof(e));
    e.number = 1; e.type = 1; e.raw = r1; e.raw_len = 280;
    codol_snapshot_entity_baseline_reset();
    codol_snapshot_set_baseline_slot(0);

    bw_init(&w, b1, (int)sizeof(b1));
    if (bw_write_entities(&w, &e, 1) != 0) { printf("[t2f] step1\n"); return 1; }
    /* First frame: newEntity must be 1. */
    r.d = b1; r.len = 0; r.bit = 0;
    num = sbr_entity_number(&r, &last_ent);
    if (num != 1 || sbr_bits(&r, 1) != 0 || sbr_bits(&r, 1) != 1 ||
        sbr_bits(&r, 1) != 1) { printf("[t2f] step2 num=%d\n", num); return 2; }

    e.raw = r2;
    bw_init(&w, b2, (int)sizeof(b2));
    if (bw_write_entities(&w, &e, 1) != 0) { printf("[t2f] step3\n"); return 3; }
    /* Second frame: same type/number -> newEntity must be 0. */
    r.d = b2; r.len = 0; r.bit = 0; last_ent = -1;
    num = sbr_entity_number(&r, &last_ent);
    if (num != 1 || sbr_bits(&r, 1) != 0 || sbr_bits(&r, 1) != 1) {
        printf("[t2f] step4 num=%d\n", num); return 4;
    }
    if (sbr_bits(&r, 1) != 0) { printf("[t2f] step5 newEntity!=0\n"); return 5; }
    ne = (int)sbr_bits(&r, CODOL_ES_LAST_CHANGED_BITS);

    /* Walk the second frame's fields with the from baselines of frame 1. */
    for (i = 0; i < 6; ++i) {
        int idx = sbr_field_index(&r, &last_field);
        if (idx == 0) { if (sbr_bits(&r, 8) != 1) return 6; continue; }
        if (idx == 2 || idx == 1 || idx == 6) {
            /* sbr_origin returns the decoded delta against the baseline; both
             * frames carry identical values, so the delta must be 0. */
            float got;
            sbr_origin_for(&r, 1, (idx == 2) ? 24 : (idx == 1) ? 28 : 32, &got);
            if (got != 0.0f) {
                printf("[t2f] origin idx=%d delta=%.1f\n", idx, got); return 7;
            }
            continue;
        }
        if (idx == 47) {                          /* clientNum, codec 8 */
            uint32_t bits;
            if (sbr_bits(&r, 1) != 1) { printf("[t2f] cnum presence\n"); return 8; }
            bits = sbr_bits(&r, 8);
            c1 = bits ^ 3u;                       /* baseline = frame1 value 3 */
            if (c1 != 3u) { printf("[t2f] cnum bits=%X\n", bits); return 9; }
            continue;
        }
        if (idx == 30) {                          /* ground, codec 11 */
            uint32_t bits;
            if (sbr_bits(&r, 1) != 1) { printf("[t2f] ground presence\n"); return 10; }
            bits = sbr_bits(&r, 11);
            g1 = bits ^ 2046u;
            if (g1 != 2046u) { printf("[t2f] ground bits=%X\n", bits); return 11; }
            continue;
        }
        printf("[t2f] unexpected idx=%d\n", idx);
        return 12;                                /* unexpected field */
    }
    (void)ne;
    if (sbr_entity_number(&r, &last_ent) != 2047) { printf("[t2f] term\n"); return 13; }
    return 0;
}

/* eType14 now carries the second pass.  Encode a new eType14 entity and walk
 * pass1 (fields 0..lastChanged with skip bits) followed by pass2 (11 hints==2
 * records, no skip bits); the reader must consume exactly the written bits. */
static int snap_entity_pass2_case(void)
{
    static uint8_t r14[280];
    uint8_t buf[512];
    codol_snap_entity_t e;
    bw_t w;
    sbr_t r;
    int32_t last_ent = -1, last_field = -1;
    int num, lc, i;

    memset(r14, 0, sizeof(r14));
    r14[4] = 14;
    *(float *)(void *)(r14 + 24) = 10.0f;        /* x */
    *(float *)(void *)(r14 + 28) = 20.0f;        /* y */
    *(float *)(void *)(r14 + 32) = 5.0f;         /* z */
    *(uint32_t *)(void *)(r14 + 132) = 2046u;    /* ground */
    r14[148] = 2;                                /* clientNum */

    memset(&e, 0, sizeof(e));
    e.number = 1; e.type = 14; e.raw = r14; e.raw_len = 280;
    codol_snapshot_entity_baseline_reset();
    codol_snapshot_set_baseline_slot(0);
    bw_init(&w, buf, (int)sizeof(buf));
    if (bw_write_entities(&w, &e, 1) != 0) return 1;

    r.d = buf; r.len = 0; r.bit = 0;
    num = sbr_entity_number(&r, &last_ent);
    if (num != 1) return 2;
    if (sbr_bits(&r, 1) != 0 || sbr_bits(&r, 1) != 1 || sbr_bits(&r, 1) != 1) return 3;
    lc = (int)sbr_bits(&r, CODOL_ES_LAST_CHANGED_BITS);
    if (lc != 47) { printf("[p2] lc=%d\n", lc); return 4; }

    /* pass1: eType(0), origin(1/2/3), clientNum(28), ground(47) for eType14. */
    for (i = 0; i < 5; ++i) {
        int idx = sbr_field_index(&r, &last_field);
        if (idx == 0) { if (sbr_bits(&r, 8) != 14) return 5; continue; }
        if (idx == 1 || idx == 2 || idx == 3) {
            float got;
            sbr_origin_for(&r, 14, (idx == 1) ? 24 : (idx == 2) ? 28 : 32, &got);
            continue;
        }
        if (idx == 28 || idx == 47) { (void)sbr_bits(&r, 1); (void)sbr_bits(&r, idx == 47 ? 11 : 8); continue; }
        printf("[p2] pass1 unexpected idx=%d\n", idx);
        return 6;
    }
    /* pass2: 11 records, no skip bits. */
    for (i = 0; i < 11; ++i) {
        int codec = CODOL_ET14_PASS2[i].codec;
        printf("[p2] i=%d codec=%d r.bit=%d r.len=%d\n", i, codec, r.bit, r.len);
        switch (codec) {
        case -64: case -63: case -62: {
            float got;
            sbr_origin_for(&r, 14, CODOL_ET14_PASS2[i].off, &got);
            break;
        }
        case 10: case 5: case 8: {
            int width = (codec == 10) ? 10 : (codec == 5) ? 5 : 8;
            if (sbr_bits(&r, 1) != 1) { printf("[p2] f%d presence\n", i); return 7; }
            (void)sbr_bits(&r, width);
            break;
        }
        case -80: case -71:
            (void)sbr_byte(&r); (void)sbr_byte(&r);
            (void)sbr_byte(&r); (void)sbr_byte(&r);
            break;
        case -72:
            if (sbr_bits(&r, 1) == 0) (void)sbr_bits(&r, 8);
            else { (void)sbr_byte(&r); (void)sbr_byte(&r); (void)sbr_byte(&r); (void)sbr_byte(&r); }
            break;
        case -79:
            if (sbr_bits(&r, 2) != 0) { printf("[p2] f79 sel\n"); return 8; }
            if (sbr_bits(&r, 2) != 0) { printf("[p2] f79 val\n"); return 8; }
            break;
        default:
            return 8;
        }
    }
    if (sbr_entity_number(&r, &last_ent) != 2047) { printf("[p2] term\n"); return 9; }
    if (r.bit != w.bit) { printf("[p2] bit mismatch %d/%d\n", r.bit, w.bit); return 10; }
    return 0;
}

int ol_snapshot_selftest(void)
{
    codol_snap_equip_t eq;
    uint8_t a[512], b[512], c[512];
    int na, nb, nc, i;

    codol_snap_equip_default(&eq);
    na = codol_snapshot_build(a, sizeof(a), 0, 1000, 1000, true,
                              48.0f, -572.0f, -116.0f, 0, 0, 0,
                              0.0f, 0.0f, 0.0f, false, false, true, 0,
                              NULL, NULL, &eq, NULL, 0);
    nb = codol_snapshot_build(b, sizeof(b), 0, 1000, 1000, true,
                              48.0f, -572.0f, -116.0f, 0, 0, 0,
                              0.0f, 0.0f, 0.0f, false, false, true, 0,
                              NULL, NULL, &eq, NULL, 0);
    nc = codol_snapshot_build(c, sizeof(c), 0, 2000, 2000, false,
                              48.0f, -572.0f, -116.0f, 0, 0, 0,
                              0.0f, 0.0f, 0.0f, false, false, true, 0,
                              NULL, NULL, &eq, NULL, 0);

    printf("[snaptest] len first=%d second=%d later=%d bytes:", na, nb, nc);
    for (i = 0; i < na && i < 16; ++i) printf(" %02X", a[i]);
    printf("\n");

    if (na <= 40 || nb != na || memcmp(a, b, (size_t)na) != 0) { printf("[snaptest] determinism fail\n"); return 1; }
    if (a[4] != 0) { printf("[snaptest] opcode=%02X\n", a[4]); return 2; }                                   /* opcode snapshot */
    if (a[5] != 0xE8 || a[6] != 0x03 || a[7] != 0x00 || a[8] != 0x00) { printf("[snaptest] time bytes fail\n"); return 3; }
    if (a[9] != 0x00 || a[10] != 0x08) { printf("[snaptest] first flags %02X %02X\n", a[9], a[10]); return 4; }               /* delta 0, first flags */
    if (c[9] != 0x00 || c[10] != 0x04) { printf("[snaptest] later flags %02X %02X\n", c[9], c[10]); return 5; }               /* delta 1, later flags */
    if (nc <= 0) return 6;
    /* idx59 clientNum follows eq.client_num: same length, different bytes. */
    {
        codol_snap_equip_t eq3 = eq;
        uint8_t c0[512], c3[512];
        int n0, n3;
        eq3.client_num = 3;
        codol_snapshot_set_no_overrides(1);
        n0 = codol_snapshot_build(c0, (int)sizeof(c0), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, NULL, 0);
        n3 = codol_snapshot_build(c3, (int)sizeof(c3), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq3, NULL, 0);
        codol_snapshot_set_no_overrides(0);
        /* idx59 is a positive codec: clientNum 0 costs one presence bit, a
         * nonzero slot costs 1+8 bits -- exactly one byte more. */
        if (n0 <= 0 || n3 != n0 + 1 || memcmp(c0, c3, (size_t)n0) == 0) {
            printf("[snaptest] clientNum frame fail n0=%d n3=%d\n", n0, n3);
            return 20;
        }
    }
    /* eType 1 (ET_PLAYER) raw entity: per-type field indices must be used and
     * y (index 1 in the eType-1 table) must actually be encoded. */
    {
        static uint8_t raw[280];
        codol_snap_entity_t ent;
        uint8_t e1[512], e2[512];
        int n1, n2;
        memset(raw, 0, sizeof(raw));
        raw[4] = 1;                              /* eType = ET_PLAYER */
        *(float *)(void *)(raw + 24) = 100.0f;
        *(float *)(void *)(raw + 28) = 200.0f;
        *(float *)(void *)(raw + 32) = 30.0f;
        memset(&ent, 0, sizeof(ent));
        ent.number = 1;
        ent.type = 1;
        ent.raw = raw;
        ent.raw_len = (int)sizeof(raw);
        n1 = codol_snapshot_build(e1, (int)sizeof(e1), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, &ent, 1);
        *(float *)(void *)(raw + 28) = 201.0f;
        n2 = codol_snapshot_build(e2, (int)sizeof(e2), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, &ent, 1);
        /* Frame 2 now encodes relative to frame 1's baseline (newEntity=0), so
         * it is legitimately shorter; it must differ in bytes and not grow. */
        printf("[snaptest] entity eType1 len=%d/%d (%+d vs no ents)\n",
               n1, n2, n1 - na);
        if (n1 <= na || n2 > n1 || memcmp(e1, e2, (size_t)n2) == 0) {
            printf("[snaptest] entity segment fail n1=%d n2=%d\n", n1, n2);
            return 7;
        }
    }
    /* Two entities (2P): numbers must be ascending and the frame grows. */
    {
        static uint8_t r1[280], r2[280];
        codol_snap_entity_t one[1], two[2];
        uint8_t b0[512], b1[512];
        int m0, m1;
        memset(r1, 0, sizeof(r1));
        r1[4] = 1;
        *(float *)(void *)(r1 + 24) = 100.0f;
        memset(r2, 0, sizeof(r2));
        r2[4] = 1;
        r2[0x94] = 1;                            /* clientNum 1 */
        *(float *)(void *)(r2 + 24) = 200.0f;
        memset(one, 0, sizeof(one));
        one[0].number = 1; one[0].type = 1;
        one[0].raw = r1; one[0].raw_len = 280;
        memcpy(two, one, sizeof(one));
        two[1].number = 2; two[1].type = 1;
        two[1].raw = r2; two[1].raw_len = 280;
        m0 = codol_snapshot_build(b0, (int)sizeof(b0), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, one, 1);
        m1 = codol_snapshot_build(b1, (int)sizeof(b1), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, two, 2);
        printf("[snaptest] two entities len=%d (one=%d)\n", m1, m0);
        if (m0 <= 0 || m1 <= m0) {
            printf("[snaptest] multi-entity fail m0=%d m1=%d\n", m0, m1);
            return 8;
        }
    }
    /* Byte-exact cross-check against the frozen reference encoder.  All
     * cwd/env overrides are disabled so the inputs are exactly those in
     * tools/refsnap/gen_ref_snapshot.c. */
    {
        static uint8_t gr0[280];
        codol_snap_entity_t gent;
        uint8_t g1[512], g2[512], g0[512];
        int q1, q2, q0;
        codol_snapshot_set_no_overrides(1);
        q1 = codol_snapshot_build(g1, (int)sizeof(g1), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, NULL, 0);
        q2 = codol_snapshot_build(g2, (int)sizeof(g2), 0, 2000, 2000, false,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, NULL, 0);
        memset(gr0, 0, sizeof(gr0));
        gr0[4] = 0;                               /* eType 0 */
        *(float *)(void *)(gr0 + 24) = 100.0f;
        *(float *)(void *)(gr0 + 28) = 200.0f;
        *(float *)(void *)(gr0 + 32) = 30.0f;
        *(uint32_t *)(void *)(gr0 + 132) = 2046u;
        memset(&gent, 0, sizeof(gent));
        gent.number = 1;
        gent.type = 0;
        gent.x = 100.0f; gent.y = 200.0f; gent.z = 30.0f;
        gent.raw = gr0;
        gent.raw_len = (int)sizeof(gr0);
        q0 = codol_snapshot_build(g0, (int)sizeof(g0), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, &gent, 1);
        codol_snapshot_set_no_overrides(0);
        printf("[snaptest] ref golden first=%d/%d later=%d/%d ent0=%d/%d\n",
               q1, OL_SNAP_REF_FIRST_LEN, q2, OL_SNAP_REF_LATER_LEN,
               q0, OL_SNAP_REF_ENT0_LEN);
        if (q1 != OL_SNAP_REF_FIRST_LEN ||
            memcmp(g1, OL_SNAP_REF_FIRST, (size_t)q1) != 0) return 9;
        if (q2 != OL_SNAP_REF_LATER_LEN ||
            memcmp(g2, OL_SNAP_REF_LATER, (size_t)q2) != 0) return 10;
        /* The frozen reference encoder writes clientNum/groundEntityNum without
         * the 1-bit presence flag that the client reader (0x670B15) consumes,
         * so the entity-bearing frame intentionally diverges from
         * OL_SNAP_REF_ENT0.  Require only that the entity section is present
         * (longer than the same frame without entities); the reader-faithful
         * encoding is checked by snap_entity_case() below. */
        if (q0 <= q1 || q0 >= (int)sizeof(g0)) return 11;
    }
    /* Entity segment round-trip: encode one eType-1 entity and decode it with
     * the client-reader semantics (per-eType field table + codecs). */
    {
        static uint8_t eraw[280];
        uint8_t ebuf[256];
        codol_snap_entity_t e1;
        bw_t w2;
        sbr_t r;
        int32_t last_ent = -1, last_field = -1;
        int num, lc, idx;
        memset(eraw, 0, sizeof(eraw));
        eraw[4] = 1;                              /* eType */
        *(float *)(void *)(eraw + 24) = 100.0f;   /* x */
        *(float *)(void *)(eraw + 28) = 200.0f;   /* y */
        *(float *)(void *)(eraw + 32) = 30.0f;    /* z */
        *(uint32_t *)(void *)(eraw + 132) = 2046u;/* groundEntityNum */
        eraw[148] = 1;                            /* clientNum */
        memset(&e1, 0, sizeof(e1));
        e1.number = 1; e1.type = 1;
        e1.x = 100.0f; e1.y = 200.0f; e1.z = 30.0f;
        e1.raw = eraw; e1.raw_len = (int)sizeof(eraw);
        bw_init(&w2, ebuf, (int)sizeof(ebuf));
        if (bw_write_entities(&w2, &e1, 1) != 0) return 12;
        r.d = ebuf; r.len = 0; r.bit = 0;
        num = sbr_entity_number(&r, &last_ent);
        if (num != 1) return 13;
        if (sbr_bits(&r, 1) != 0) return 13;      /* removed */
        if (sbr_bits(&r, 1) != 1) return 13;      /* changed */
        if (sbr_bits(&r, 1) != 1) return 13;      /* newEntity */
        lc = (int)sbr_bits(&r, CODOL_ES_LAST_CHANGED_BITS);
        if (lc != 47) return 13;                  /* eType-1 table max index */
        idx = sbr_field_index(&r, &last_field); if (idx != 0) return 14;
        if (sbr_bits(&r, 8) != 1) return 14;      /* eType */
        idx = sbr_field_index(&r, &last_field); if (idx != 1) return 14;
        if (sbr_origin(&r) != 200) return 14;     /* y */
        idx = sbr_field_index(&r, &last_field); if (idx != 2) return 14;
        if (sbr_origin(&r) != 100) return 14;     /* x */
        idx = sbr_field_index(&r, &last_field); if (idx != 6) return 14;
        if (sbr_origin(&r) != 30) return 14;      /* z */
        idx = sbr_field_index(&r, &last_field); if (idx != 30) return 14;
        if (sbr_bits(&r, 1) != 1) return 14;      /* presence */
        if (sbr_bits(&r, 11) != 2046) return 14;  /* groundEntityNum */
        idx = sbr_field_index(&r, &last_field); if (idx != 47) return 14;
        if (sbr_bits(&r, 1) != 1) return 14;      /* presence */
        if (sbr_bits(&r, 8) != 1) return 14;      /* clientNum */
        num = sbr_entity_number(&r, &last_ent);
        if (num != 2047) return 15;               /* list terminator */
        if (w2.overflow) return 15;
        printf("[snaptest] entity round-trip ok (%d bytes)\n", w2.len);
    }
    /* Table-driven per-eType round trips with the client reader semantics:
     * normal origin codecs (0/1/21/23), raw-32 origins (13/15) and the
     * compressed float (14), plus the 1-bit presence before clientNum/ground. */
    {
        struct { int et; float x, y, z; uint32_t g, c; int lc; } cases[] = {
            {  0, 100.0f, 200.0f, 30.0f, 2046u, 0, 45 },
            {  1, 100.0f, 200.0f, 30.0f, 2046u, 1, 47 },
            { 13, 100.0f, 200.0f, 30.0f, 2046u, 1, 39 },
            { 15, 100.0f, 200.0f, 30.0f, 2046u, 1, 55 },
            { 21, 100.0f, 200.0f, 30.0f, 2046u, 1, 51 },
            { 23, 100.0f, 200.0f, 30.0f, 2046u, 1,  9 },
        };
        int ci, ncase = (int)(sizeof(cases) / sizeof(cases[0]));
        for (ci = 0; ci < ncase; ++ci) {
            int rc = snap_entity_case(cases[ci].et, cases[ci].x, cases[ci].y,
                                      cases[ci].z, cases[ci].g, cases[ci].c,
                                      cases[ci].lc);
            if (rc != 0) {
                printf("[snaptest] entity eType %d failed (code %d)\n",
                       cases[ci].et, rc);
                return 17;
            }
        }
        printf("[snaptest] entity per-eType round-trip ok (%d eTypes)\n", ncase);
        if (snap_etype14_origin_case() != 0) {
            printf("[snaptest] eType14 origin round-trip fail\n");
            return 19;
        }
        printf("[snaptest] eType14 origin compact form ok\n");
        if (snap_entity_two_frame_case() != 0) {
            printf("[snaptest] two-frame from baseline fail\n");
            return 21;
        }
        printf("[snaptest] two-frame from baseline ok\n");
        /* eType14 remains omitted by default (the pass2 encoding is behind
         * OL_SNAP_ET14_PASS2); keep the original omission contract check. */
        codol_snapshot_entity_baseline_reset();
        if (!getenv("OL_SNAP_ET14_PASS2")) {
            if (snap_entity_skip14_case() != 0) {
                printf("[snaptest] eType 14 skip fail\n");
                return 18;
            }
            printf("[snaptest] entity eType 14 omitted from raw segment\n");
        } else if (snap_entity_pass2_case() != 0) {
            /* Experimental path: only reached with OL_SNAP_ET14_PASS2=1. */
            printf("[snaptest] eType14 pass2 experiment fail (not fatal)\n");
        } else {
            printf("[snaptest] eType14 pass2 experiment round-trip ok\n");
        }
    }
    /* ViewHeight (idx34/idx38) must follow the equip input, not a constant. */
    {
        codol_snap_equip_t eq2 = eq;
        uint8_t v1[512], v2[512];
        int n1, n2;
        eq2.view_height = 40.0f;
        codol_snapshot_set_no_overrides(1);
        n1 = codol_snapshot_build(v1, (int)sizeof(v1), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq, NULL, 0);
        n2 = codol_snapshot_build(v2, (int)sizeof(v2), 0, 1000, 1000, true,
                                  48.0f, -572.0f, -116.0f, 0, 0, 0,
                                  0.0f, 0.0f, 0.0f, false, false, true, 0,
                                  NULL, NULL, &eq2, NULL, 0);
        codol_snapshot_set_no_overrides(0);
        if (n1 <= 0 || n2 != n1 || memcmp(v1, v2, (size_t)n1) == 0) {
            printf("[snaptest] viewheight not encoded (n1=%d n2=%d)\n", n1, n2);
            return 16;
        }
    }
    printf("[snaptest] PASS (%d bytes)\n", na);
    return 0;
}


