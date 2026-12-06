#pragma once
/*
 * centroid_tracker (R14, R15): nearest-centroid tracking + line crossing.
 * Pure logic: no ESP-IDF, camera or Edge Impulse includes, no heap. Not
 * thread-safe: call all functions from one task (the vision task).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CT_MAX_TRACKS      8    /* fixed track array */
#define CT_MAX_DETECTIONS  16   /* centroids per update; extra ones ignored */

typedef struct { float x, y; } ct_point_t;

typedef struct {
    float   max_match_distance;  /* px */
    uint8_t max_disappeared;     /* missed frames before a track is dropped */
    float   line_y;              /* px */
    float   hysteresis;          /* half-width of the dead band, px */
    bool    invert_direction;    /* false: top->bottom = entry */
} ct_config_t;

typedef struct {
    uint32_t entries;     /* monotonic */
    uint32_t exits;       /* monotonic */
    uint32_t occupancy;   /* max(0, entries - exits) */
    uint8_t  active_tracks;
} ct_counts_t;

void centroid_tracker_init(const ct_config_t *cfg);   /* also resets counters */
void centroid_tracker_update(const ct_point_t *centroids, size_t n);
void centroid_tracker_get_counts(ct_counts_t *out);
