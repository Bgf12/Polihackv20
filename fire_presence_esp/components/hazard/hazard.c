#include "hazard.h"
#include "config.h"

#include <stdbool.h>
#include <string.h>

typedef struct {
    bool        enabled;
    const char *name;
    const char *key;     /* sensor value the rule watches */
    float       on;      /* raise at value >= on */
    float       off;     /* clear at value < off */
} hazard_rule_t;

#define HAZARD_RULE_ENTRY(en, nm, k, o, f) { (en), (nm), (k), (o), (f) },
static const hazard_rule_t s_rules[] = { HAZARD_RULES(HAZARD_RULE_ENTRY) };
#define RULE_COUNT (sizeof(s_rules) / sizeof(s_rules[0]))

static bool s_active[RULE_COUNT];   /* latched until the value drops below OFF */

static bool find(const sensor_value_t *v, size_t n, const char *key, float *out)
{
    for (size_t i = 0; i < n; i++) {
        if (v[i].key && strcmp(v[i].key, key) == 0) { *out = v[i].value; return true; }
    }
    return false;
}

/* commit = false: same answer, latches left untouched (preview) */
static const char *evaluate(const sensor_value_t *values, size_t n, bool commit)
{
    if (!HAZARD_ENABLED) return NULL;
    bool all_read = true, any_enabled = false;
    const char *first_active = NULL;

    for (size_t r = 0; r < RULE_COUNT; r++) {
        const hazard_rule_t *rule = &s_rules[r];
        bool active = s_active[r];
        if (!rule->enabled) {
            active = false;
        } else {
            any_enabled = true;
            float val;
            if (find(values, n, rule->key, &val)) {
                if (val >= rule->on)       active = true;
                else if (val < rule->off)  active = false;   /* between: unchanged */
            } else {
                /* no reading: keep the last state. An active alarm keeps being
                 * sent (a dead sensor never clears it), and SAFE is not allowed */
                all_read = false;
            }
        }
        if (commit) s_active[r] = active;
        if (active && !first_active) first_active = rule->name;
    }
    if (first_active) return first_active;
    return (any_enabled && all_read) ? HAZARD_SAFE_VALUE : NULL;
}

const char *hazard_evaluate(const sensor_value_t *values, size_t n)
{
    return evaluate(values, n, true);
}

const char *hazard_preview(const sensor_value_t *values, size_t n)
{
    return evaluate(values, n, false);
}
