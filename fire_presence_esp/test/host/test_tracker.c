/* Host test for centroid_tracker (no ESP-IDF). Build and run:
 *   gcc -std=c11 -Wall -Wextra -I components/centroid_tracker/include \
 *       components/centroid_tracker/centroid_tracker.c test/host/test_tracker.c \
 *       -o test/host/test_tracker && test/host/test_tracker
 */
#include <stdio.h>
#include "centroid_tracker.h"

static int fails;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static const ct_config_t CFG = { .max_match_distance = 20, .max_disappeared = 5,
                                 .line_y = 48, .hysteresis = 6, .invert_direction = false };

static ct_counts_t walk(float x, float y0, float y1, float step)
{
    for (float y = y0; step > 0 ? y <= y1 : y >= y1; y += step) {
        ct_point_t p = { x, y };
        centroid_tracker_update(&p, 1);
    }
    for (int i = 0; i < 10; i++) centroid_tracker_update(NULL, 0);   /* leave */
    ct_counts_t c;
    centroid_tracker_get_counts(&c);
    return c;
}

int main(void)
{
    ct_counts_t c;

    centroid_tracker_init(&CFG);
    c = walk(48, 5, 90, 8);                         /* top -> bottom */
    CHECK(c.entries == 1 && c.exits == 0 && c.occupancy == 1 && c.active_tracks == 0);
    c = walk(48, 90, 5, -8);                        /* bottom -> top */
    CHECK(c.entries == 1 && c.exits == 1 && c.occupancy == 0);
    c = walk(48, 90, 5, -8);                        /* exit with nobody in: clamp */
    CHECK(c.exits == 2 && c.occupancy == 0);

    centroid_tracker_init(&CFG);                    /* jitter inside band: no count */
    for (int i = 0; i < 50; i++) {
        ct_point_t p = { 40, (i & 1) ? 52.0f : 44.0f };
        centroid_tracker_update(&p, 1);
    }
    centroid_tracker_get_counts(&c);
    CHECK(c.entries == 0 && c.exits == 0);

    centroid_tracker_init(&CFG);                    /* two people side by side */
    for (float y = 5; y <= 90; y += 8) {
        ct_point_t p[2] = { { 20, y }, { 70, y } };
        centroid_tracker_update(p, 2);
    }
    centroid_tracker_get_counts(&c);
    CHECK(c.entries == 2 && c.active_tracks == 2);

    centroid_tracker_init(&CFG);                    /* jump > match distance: new track, no count */
    ct_point_t a = { 48, 10 }, b = { 48, 85 };
    centroid_tracker_update(&a, 1);
    centroid_tracker_update(&b, 1);
    centroid_tracker_get_counts(&c);
    CHECK(c.entries == 0 && c.active_tracks == 2);

    ct_config_t inv = CFG;                          /* inverted direction */
    inv.invert_direction = true;
    centroid_tracker_init(&inv);
    c = walk(48, 5, 90, 8);
    CHECK(c.entries == 0 && c.exits == 1);

    centroid_tracker_init(&CFG);                    /* more than 8 detections: capped */
    ct_point_t many[12];
    for (int i = 0; i < 12; i++) many[i] = (ct_point_t){ (float)(i * 8), 10 };
    centroid_tracker_update(many, 12);
    centroid_tracker_get_counts(&c);
    CHECK(c.active_tracks == CT_MAX_TRACKS);

    printf(fails ? "%d test(s) FAILED\n" : "all tracker tests passed\n", fails);
    return fails != 0;
}
