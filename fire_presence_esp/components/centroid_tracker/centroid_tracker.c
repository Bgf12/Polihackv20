#include "centroid_tracker.h"
#include <string.h>

typedef enum { SIDE_UNKNOWN = 0, SIDE_TOP, SIDE_BOTTOM } side_t;

typedef struct {
    bool    active;
    float   x, y;
    uint8_t disappeared;
    side_t  side;          /* last side outside the hysteresis band */
} track_t;

static ct_config_t s_cfg;
static track_t     s_tracks[CT_MAX_TRACKS];
static uint32_t    s_entries, s_exits;

static side_t side_of(float y)
{
    if (y < s_cfg.line_y - s_cfg.hysteresis) return SIDE_TOP;
    if (y > s_cfg.line_y + s_cfg.hysteresis) return SIDE_BOTTOM;
    return SIDE_UNKNOWN;   /* inside the band: no decision */
}

/* Move a track and count a crossing exactly once per side change. */
static void track_move(track_t *t, float x, float y)
{
    t->x = x;
    t->y = y;
    t->disappeared = 0;
    side_t now = side_of(y);
    if (now == SIDE_UNKNOWN) return;
    if (t->side != SIDE_UNKNOWN && now != t->side) {
        bool down = (t->side == SIDE_TOP && now == SIDE_BOTTOM);
        if (down != s_cfg.invert_direction) s_entries++; else s_exits++;
    }
    t->side = now;
}

void centroid_tracker_init(const ct_config_t *cfg)
{
    s_cfg = *cfg;
    memset(s_tracks, 0, sizeof(s_tracks));
    s_entries = s_exits = 0;
}

void centroid_tracker_update(const ct_point_t *c, size_t n)
{
    if (n > CT_MAX_DETECTIONS) n = CT_MAX_DETECTIONS;
    bool det_used[CT_MAX_DETECTIONS] = { false };
    bool trk_used[CT_MAX_TRACKS] = { false };
    const float max_d2 = s_cfg.max_match_distance * s_cfg.max_match_distance;

    /* greedy global matching: repeatedly take the closest free pair */
    for (;;) {
        float best = max_d2;
        int bt = -1, bd = -1;
        for (int t = 0; t < CT_MAX_TRACKS; t++) {
            if (!s_tracks[t].active || trk_used[t]) continue;
            for (size_t d = 0; d < n; d++) {
                if (det_used[d]) continue;
                float dx = s_tracks[t].x - c[d].x, dy = s_tracks[t].y - c[d].y;
                float d2 = dx * dx + dy * dy;
                if (d2 <= best) { best = d2; bt = t; bd = (int)d; }
            }
        }
        if (bt < 0) break;
        trk_used[bt] = det_used[bd] = true;
        track_move(&s_tracks[bt], c[bd].x, c[bd].y);
    }

    /* unmatched tracks age out */
    for (int t = 0; t < CT_MAX_TRACKS; t++) {
        if (s_tracks[t].active && !trk_used[t] &&
            ++s_tracks[t].disappeared > s_cfg.max_disappeared) {
            s_tracks[t].active = false;
        }
    }

    /* unmatched detections become new tracks (if a slot is free) */
    for (size_t d = 0; d < n; d++) {
        if (det_used[d]) continue;
        for (int t = 0; t < CT_MAX_TRACKS; t++) {
            if (s_tracks[t].active) continue;
            s_tracks[t] = (track_t){ .active = true, .x = c[d].x, .y = c[d].y,
                                     .side = side_of(c[d].y) };
            break;
        }
    }
}

void centroid_tracker_get_counts(ct_counts_t *out)
{
    out->entries = s_entries;
    out->exits = s_exits;
    out->occupancy = s_entries > s_exits ? s_entries - s_exits : 0;
    uint8_t a = 0;
    for (int t = 0; t < CT_MAX_TRACKS; t++) a += s_tracks[t].active;
    out->active_tracks = a;
}
