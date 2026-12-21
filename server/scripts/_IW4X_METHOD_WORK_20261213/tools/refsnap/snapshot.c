#include "codol_snapshot.h"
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

/* ★ 2026-10-24: 原来的"基线异或"编码器(put_u32_xor / put_f32_xor / bw_scalar_xor)
 *   已删除 —— 字段载荷改为**裸值**(约束说明见 codol_snapshot_build 里那段)。
 *   删除原因: `to ^ 上一帧` 在"玩家一帧没动"的帧上退化成 0, 而头部基线位恒写 0
 *   (客户端被告知没有旧基线), 于是客户端按绝对量读到的就是 0 —— 等于每帧发
 *   position=(0,0,0)。详见 docs/SNAPSHOT_FIELD_DIFF_20261024.md §5。 */

void codol_snap_equip_default(codol_snap_equip_t *eq)
{
    memset(eq, 0, sizeof(*eq));
    eq->slot_count = 1;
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

static int bw_write_entity_fields(bw_t *w, const codol_snap_entity_t *e)
{
    int32_t last_field = -1;
    int nwritten = 0;
    const uint8_t *raw = e->raw;
    int raw_len = e->raw_len;

    if (!raw || raw_len <= 0) return 0;

    /* idx 0: eType（定长 8 位） */
    if (4 + 4 <= raw_len) {
        uint32_t v; memcpy(&v, raw + 4, 4);
        bw_skipped_field(w, 0, &last_field, CODOL_ES_FIELD_SKIP_BITS);
        bw_bits(w, v & 0xFFu, 8);
        nwritten++;
    }
    /* idx 2/3/4: origin 三分量（变长浮点，用已验证的 bw_entity_origin） */
    {
        static const uint16_t idxs[3] = { 2, 3, 4 };
        static const uint16_t offs[3] = { 24, 28, 32 };
        int k;
        for (k = 0; k < 3; k++) {
            float f;
            if (offs[k] + 4 > raw_len) continue;
            memcpy(&f, raw + offs[k], 4);
            bw_skipped_field(w, idxs[k], &last_field, CODOL_ES_FIELD_SKIP_BITS);
            if (!bw_entity_origin(w, f, 0.0f, 0.0f)) return -1;
            nwritten++;
        }
    }
    /* idx 8: clientNum（定长 8 位） */
    if (148 + 4 <= raw_len) {
        uint32_t v; memcpy(&v, raw + 148, 4);
        bw_skipped_field(w, 8, &last_field, CODOL_ES_FIELD_SKIP_BITS);
        bw_bits(w, v & 0xFFu, 8);
        nwritten++;
    }
    /* idx 45: groundEntityNum（定长 11 位） */
    if (132 + 4 <= raw_len) {
        uint32_t v; memcpy(&v, raw + 132, 4);
        bw_skipped_field(w, 45, &last_field, CODOL_ES_FIELD_SKIP_BITS);
        bw_bits(w, v & 0x7FFu, 11);
        nwritten++;
    }
    return nwritten;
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
            bw_entity_number(w, (uint32_t)e->number, &last_entity);
            bw_bits(w, 0, 1);                       /* removed = 0 */
            bw_bits(w, 1, 1);                       /* changed = 1 */
            bw_bits(w, 1, 1);                       /* newEntity = 1 */
            /* ★ lastChanged 必须 = 实际写出的最大字段索引，不能填 62 ——
             *   填 62 等于宣告"全部字段都变了"，客户端按全量解析 ⇒ 闪退
             *   （实机 2026-11-15 14:19，快照 1227B）。 */
            bw_bits(w, (uint32_t)CODOL_ENT_MIN_LAST, CODOL_ES_LAST_CHANGED_BITS);
            if (bw_write_entity_fields(w, e) < 0) return -1;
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
            case 0: put_u8(w, (uint8_t)(e->type & 0xFF));   /* case 0: MSG_WriteByte(eType) */
                    break;
            case 1: if (!bw_entity_origin(w, e->x, 0.0f, 0.0f)) return -1; break;
            case 2: if (!bw_entity_origin(w, e->y, 0.0f, 0.0f)) return -1; break;
            default:if (!bw_entity_origin(w, e->z, 0.0f, 0.0f)) return -1; break;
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
        FILE *pf = fopen("snap_prime_n.txt", "rb");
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
            t = fopen(vbuf, "rb");
            if (!t) break;
            fclose(t);
            have = k + 1;
        }
        if (have > 0 && prime_left > 0) {
            int pick = (int)((server_time / 4000u) % (unsigned)have);
            FILE *bf;
            sprintf(vbuf, "snapv%02d.bin", pick);
            bf = fopen(vbuf, "rb");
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
                        FILE *lf = fopen("snapv_pick.txt", "w");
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
        FILE *bf = fopen("snap_blob.bin", "rb");
        if (bf && prime_left > 0) {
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
        FILE *bf = fopen("b2_mode.txt", "rb");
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
        FILE *cf2 = fopen("snap_count.txt", "rb");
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
            FILE *lf = fopen("snap_legacy_motion.flag", "rb");
            if (lf) { _omit = 1; fclose(lf); }
        }
        /* ★★★ 2026-11-14：**连首帧也不报位置**。客户端在地图加载时已经拿到
         *   自己的出生点（info_player_start），我们回发的 48,-572,-116 是靶场的
         *   坐标，放到 cargoship 上正好在几何体里 ⇒ 人卡住。不报 = 客户端保持原值。 */
        {
            FILE *nf = fopen("snap_no_origin.flag", "rb");
            if (nf) { _omit = 1; fclose(nf); }
        }
        /* ★★★ 2026-11-14 实机：客户端"能转视角/能开枪但走不动"，怀疑是出生点
         *   落在 cargoship 的几何体里（我们一直在发靶场的 48,-572,-116）。
         *   cwd 下 snap_pos.txt = "x y z" 时**每帧**都发这个位置并强制不省略，
         *   战斗服每帧重读文件 ⇒ 可以在不重启客户端的情况下逐点试坐标。
         *   删掉该文件即恢复"首帧之后不报位置"的原行为。 */
        {
            FILE *pf = fopen("snap_pos.txt", "rb");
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
    bw_index(&w, 34, &prev, 7); put_f32(&w, 60.0f);
    bw_index(&w, 38, &prev, 7); bw_scalar(&w, 60, 8);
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
    /* idx 59 = clientNum（0x0158, bits 8）。单玩家 = 0。 */
    bw_index(&w, 59, &prev, 7); bw_scalar(&w, 0, 8);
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
        FILE *p = fopen("pm_normal.flag", "rb");
        if (p) { pmn = 1; fclose(p); }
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

