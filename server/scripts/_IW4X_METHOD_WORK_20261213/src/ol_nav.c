#include "ol_nav.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* Heap: 4096 nodes x ~64 bytes would add ~256 KB to the merged tail. */
static ol_nav_node_t *g_nav = 0;
static int g_nav_n = 0;

#define OL_NAV_LINK_DIST 320.0f   /* path nodes in CoD maps are ~64-256 apart */
#define OL_NAV_MAX_LINKS 8

static ol_nav_node_t *nav_alloc(void)
{
    if (!g_nav)
        g_nav = (ol_nav_node_t *)VirtualAlloc(NULL,
            (SIZE_T)OL_NAV_MAX_NODES * sizeof(ol_nav_node_t),
            MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return g_nav;
}

void ol_nav_reset(void) { g_nav_n = 0; }
int ol_nav_count(void) { return g_nav_n; }
const ol_nav_node_t *ol_nav_node(int i)
{
    if (i < 0 || i >= g_nav_n || !g_nav) return NULL;
    return &g_nav[i];
}

static float dist3(const float a[3], const float b[3])
{
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

/* Read the quoted value of a key from [p, end).  Returns pointer/length. */
static int kv_lookup(const char *p, const char *end, const char *key,
                     const char **val, int *vlen)
{
    int klen = (int)strlen(key);
    while (p < end) {
        const char *q;
        while (p < end && *p != '"') ++p;
        if (p >= end) break;
        q = p + 1;
        while (q < end && *q != '"') ++q;
        if (q >= end) break;
        if ((int)(q - (p + 1)) == klen && !strncmp(p + 1, key, (size_t)klen)) {
            const char *v = q + 1;
            const char *v2;
            while (v < end && (*v == ' ' || *v == '\t' ||
                               *v == '\r' || *v == '\n')) ++v;
            if (v >= end || *v != '"') return 0;
            v2 = v + 1;
            while (v2 < end && *v2 != '"') ++v2;
            if (v2 >= end) return 0;
            *val = v + 1;
            *vlen = (int)(v2 - (v + 1));
            return 1;
        }
        p = q + 1;
    }
    return 0;
}

static int parse_floats(const char *s, int n, float *out, int want)
{
    int got = 0, i = 0;
    while (got < want && i < n) {
        char buf[32];
        int j = 0;
        while (i < n && (s[i] == ' ' || s[i] == '\t')) ++i;
        while (i < n && s[i] != ' ' && s[i] != '\t' && j < 31) buf[j++] = s[i++];
        buf[j] = 0;
        if (j) out[got++] = (float)atof(buf);
        if (i >= n) break;
    }
    return got;
}

static unsigned char kind_of(const char *s, int n)
{
    /* Exact-name matches (n is the quoted string length). */
    if (n == 13 && !strncmp(s, "node_pathnode", 13)) return 0;
    if (n == 16 && !strncmp(s, "node_cover_stand", 16)) return 1;
    if (n == 15 && !strncmp(s, "node_cover_left", 15)) return 2;
    if (n == 16 && !strncmp(s, "node_cover_right", 16)) return 3;
    if (n == 17 && !strncmp(s, "node_cover_crouch", 17)) return 4;
    if (n >= 5 && !strncmp(s, "node_", 5)) return 5;
    return 255;
}

static void link_nodes(void)
{
    int i, j;
    for (i = 0; i < g_nav_n; ++i) {
        ol_nav_node_t *a = &g_nav[i];
        a->link_count = 0;
        /* Keep the 8 NEAREST neighbours, not the first 8 in index order.
         * The previous loop stopped scanning at 8 links, so the graph was
         * biased by lump order and asymmetric (A->B but not B->A).  Now every
         * candidate is considered and only the nearest 8 are kept, which makes
         * the relation symmetric when both nodes see each other. */
        for (j = 0; j < g_nav_n; ++j) {
            float d;
            int k, pos;
            if (j == i) continue;
            d = dist3(a->origin, g_nav[j].origin);
            if (d > OL_NAV_LINK_DIST) continue;
            pos = a->link_count;
            for (k = 0; k < a->link_count; ++k)
                if (d < dist3(a->origin, g_nav[a->link[k]].origin)) { pos = k; break; }
            if (pos >= OL_NAV_MAX_LINKS) continue;
            if (a->link_count < OL_NAV_MAX_LINKS) a->link_count++;
            memmove(&a->link[pos + 1], &a->link[pos],
                    (size_t)(a->link_count - 1 - pos) * sizeof(a->link[0]));
            a->link[pos] = (unsigned short)j;
        }
    }
}

int ol_nav_build(const char *lump, int len)
{
    const char *p = lump, *end = lump + len;
    ol_nav_reset();
    if (!nav_alloc()) return 0;
    while (p < end) {
        const char *s0, *e0, *cls = 0, *org = 0, *ang = 0;
        int clslen = 0, orglen = 0, anglen = 0, kind;
        float v[3];
        /* Find the next '{' and its matching '}'. */
        while (p < end && *p != '{') ++p;
        if (p >= end) break;
        s0 = p;
        {
            int depth = 0;
            e0 = p;
            while (e0 < end) {
                if (*e0 == '{') ++depth;
                else if (*e0 == '}' && --depth == 0) { ++e0; break; }
                ++e0;
            }
        }
        p = e0;
        if (!kv_lookup(s0, e0, "classname", &cls, &clslen)) continue;
        kind = kind_of(cls, clslen);
        if (kind == 255) continue;
        if (!kv_lookup(s0, e0, "origin", &org, &orglen)) continue;
        if (parse_floats(org, orglen, v, 3) != 3) continue;
        if (g_nav_n >= OL_NAV_MAX_NODES) break;
        g_nav[g_nav_n].origin[0] = v[0];
        g_nav[g_nav_n].origin[1] = v[1];
        g_nav[g_nav_n].origin[2] = v[2];
        g_nav[g_nav_n].yaw = 0.0f;
        if (kv_lookup(s0, e0, "angles", &ang, &anglen)) {
            float a[3];
            if (parse_floats(ang, anglen, a, 3) == 3) g_nav[g_nav_n].yaw = a[1];
        }
        g_nav[g_nav_n].kind = (unsigned char)kind;
        g_nav[g_nav_n].link_count = 0;
        ++g_nav_n;
    }
    link_nodes();
    return g_nav_n;
}

int ol_nav_nearest(const float p[3], float max_dist)
{
    int i, best = -1;
    float bd = max_dist;
    for (i = 0; i < g_nav_n; ++i) {
        float d = dist3(p, g_nav[i].origin);
        if (d <= bd) { bd = d; best = i; }
    }
    return best;
}

int ol_nav_waypoint(const float from[3], const float target[3],
                    float reach, float out[3])
{
    int nnear, i, best = -1;
    float bd;
    if (reach <= 0.0f) reach = 1.0f;
    if (dist3(from, target) <= reach) {
        out[0] = target[0]; out[1] = target[1]; out[2] = target[2];
        return 1;
    }
    if (g_nav_n <= 0) return 0;
    nnear = ol_nav_nearest(from, 1.0e9f);
    if (nnear < 0) return 0;
    /* Pick the neighbour (or the node itself) closest to the target.  If the
     * bot's own node IS the closest (target beyond the graph, or the graph is
     * a single node), returning it would make the caller steer to its feet and
     * stand still forever.  In that case aim straight at the target: the
     * caller still goes through PMoveSingle, so collision stays the engine's.
     * (HANDOFF §12.71, found by the nav audit.) */
    bd = dist3(g_nav[nnear].origin, target);
    best = nnear;
    for (i = 0; i < g_nav[nnear].link_count; ++i) {
        int n = g_nav[nnear].link[i];
        float d = dist3(g_nav[n].origin, target);
        if (d < bd - 1.0f) { bd = d; best = n; }
    }
    if (best == nnear) {
        out[0] = target[0]; out[1] = target[1]; out[2] = target[2];
        return 1;
    }
    out[0] = g_nav[best].origin[0];
    out[1] = g_nav[best].origin[1];
    out[2] = g_nav[best].origin[2];
    return 1;
}

/* Offline self-test: build from a small synthetic lump and check node count,
 * kinds, link creation and the waypoint step.  No engine access. */
int ol_nav_selftest(void)
{
    static const char lump[] =
        "{\n\"classname\" \"worldspawn\"\n}\n"
        "{\n\"classname\" \"node_pathnode\"\n\"origin\" \"0 0 0\"\n}\n"
        "{\n\"classname\" \"node_pathnode\"\n\"origin\" \"100 0 0\"\n}\n"
        "{\n\"classname\" \"node_pathnode\"\n\"origin\" \"200 0 0\"\n}\n"
        "{\n\"classname\" \"node_cover_left\"\n\"origin\" \"150 50 0\"\n"
        "\"angles\" \"0 90 0\"\n}\n"
        "{\n\"classname\" \"script_model\"\n\"origin\" \"500 500 500\"\n}\n";
    float from[3] = { 5.0f, 0.0f, 0.0f };
    float target[3] = { 190.0f, 0.0f, 0.0f };
    float wp[3];
    int fails = 0, n, nnear;
    n = ol_nav_build(lump, (int)sizeof(lump) - 1);
    printf("[navtest] build n=%d\n", n);
    if (n != 4) { printf("[navtest] node count %d (want 4)\n", n); fails++; }
    if (ol_nav_node(3) && ol_nav_node(3)->kind != 2) { printf("[navtest] kind3=%u\n", ol_nav_node(3)->kind); fails++; }
    if (ol_nav_node(3) && ol_nav_node(3)->yaw != 90.0f) { printf("[navtest] yaw3=%.1f\n", ol_nav_node(3)->yaw); fails++; }
    if (ol_nav_node(0) && ol_nav_node(0)->link_count == 0) {
        printf("[navtest] no links from node 0\n"); fails++;
    }
    nnear = ol_nav_nearest(from, 1000.0f);
    if (nnear != 0) { printf("[navtest] nearest=%d (want 0)\n", nnear); fails++; }
    /* One-hop greedy from node 0 (5,0,0): all four nodes are within the link
     * distance, and node 2 (200,0,0) is the closest to 190 -- so the waypoint
     * is exactly node 2.  The old test only rejected wp[0] < 95, which any
     * answer between 95 and 400 would have passed. */
    if (!ol_nav_waypoint(from, target, 20.0f, wp) || wp[0] != 200.0f) {
        printf("[navtest] waypoint %.1f (want 200) links0=%u\n", wp[0],
               ol_nav_node(0) ? ol_nav_node(0)->link_count : 0); fails++;
    }
    /* Target beyond the graph: the bot's own node is the closest, so the
     * waypoint must be the TARGET, not the node at its feet (standing-still
     * bug, HANDOFF §12.71). */
    {
        float far_t[3] = { 5000.0f, 0.0f, 0.0f };
        float p2[3] = { 200.0f, 0.0f, 0.0f };
        if (!ol_nav_waypoint(p2, far_t, 20.0f, wp) || wp[0] != 5000.0f) {
            printf("[navtest] beyond-graph waypoint %.1f (want 5000)\n", wp[0]); fails++;
        }
    }
    /* Links keep the NEAREST neighbour first: node 2's nearest is the
     * cover node 3 at (150,50) (70.7) before node 1 (100). */
    if (ol_nav_node(2) && ol_nav_node(2)->link_count >= 2 &&
        ol_nav_node(2)->link[0] != 3) {
        printf("[navtest] node2 link0=%u (want 3 = nearest)\n",
               ol_nav_node(2)->link[0]); fails++;
    }
    /* reach <= 0 must not loop forever on a node the bot is standing on. */
    {
        float same[3] = { 100.0f, 0.0f, 0.0f };
        if (!ol_nav_waypoint(same, same, 0.0f, wp) || wp[0] != 100.0f) {
            printf("[navtest] zero-reach waypoint %.1f (want 100)\n", wp[0]); fails++;
        }
    }
    /* Within reach -> the target itself. */
    {
        float t2[3] = { 10.0f, 0.0f, 0.0f };
        if (!ol_nav_waypoint(from, t2, 20.0f, wp) || wp[0] != 10.0f) {
            printf("[navtest] reach waypoint %.1f (want 10)\n", wp[0]); fails++;
        }
    }
    ol_nav_reset();
    if (ol_nav_count() != 0) fails++;
    printf("[navtest] %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}
