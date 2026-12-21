/* Host-side navigation graph built from the map's node_* entity lump.
 *
 * The retail client turns node_pathnode / node_cover_* entities into path
 * nodes and frees the gentity; the host filters those entities out of the
 * entity string so the engine's 2046-entity cap is not hit (see
 * ol_filter_node_entities).  This module keeps that information instead:
 * parse the same lump, keep every node origin, link nodes by distance, and
 * expose a nearest-node query plus a "next waypoint toward a target" step
 * for the host bot.
 */
#ifndef OL_NAV_H
#define OL_NAV_H

#define OL_NAV_MAX_NODES 4096

typedef struct {
    float origin[3];
    float yaw;          /* from the entity's "angles" when present */
    unsigned char kind; /* 0 pathnode, 1 cover_stand, 2 cover_left, 3 cover_right,
                           4 cover_crouch, 5 other node_* */
    unsigned char link_count;
    unsigned short link[8];   /* neighbour indices, nearest first */
} ol_nav_node_t;

void ol_nav_reset(void);
/* Parse the entity lump text and build nodes + links.  Returns node count. */
int ol_nav_build(const char *lump, int len);
int ol_nav_count(void);
const ol_nav_node_t *ol_nav_node(int i);
/* Nearest node to a point (<= max_dist), or -1. */
int ol_nav_nearest(const float p[3], float max_dist);
/* Next waypoint to steer at: if the point is already within reach of target,
 * returns the target itself; otherwise the neighbour of the nearest node that
 * is closest to target.  Returns 1 and fills out[] on success. */
int ol_nav_waypoint(const float from[3], const float target[3],
                    float reach, float out[3]);

/* Offline self-test (synthetic lump, no engine access).  Returns failures. */
int ol_nav_selftest(void);

#endif /* OL_NAV_H */
