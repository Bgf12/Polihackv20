/**
 * @file    json_mini.h
 * @brief   Minimal, allocation-free JSON reader for small telemetry packets.
 *
 * Two layers:
 *  1. jm_for_each_record(): walks a buffer and invokes a callback for every
 *     "record" object: one that carries an id key (it may contain nested
 *     objects such as "sensors":{...}), or a flat object without one (so the
 *     caller can report "missing id"). Containers without an id are searched.
 *     This accepts all of these shapes from the ESP mesh without extra code:
 *         {"v":1,"id":"node-a1b2c3","ble_count":3,"sensors":{"temp_c":21.4}}
 *         {"room_id":101,...}
 *         [{"room_id":101,...},{"room_id":102,...}]
 *         {"rooms":[{"room_id":101,...},{"room_id":102,...}]}
 *  2. jm_obj_next(): iterates the key/value pairs of one flat object, decoding
 *     strings (with escapes) into a caller-provided buffer.
 *
 * Nothing is ever allocated; input is never modified.
 */
#ifndef JSON_MINI_H
#define JSON_MINI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    JM_STRING,
    JM_NUMBER,
    JM_TRUE,
    JM_FALSE,
    JM_NULL,
    JM_OTHER /* array or nested object: raw/raw_len span it */
} jm_type_t;

typedef struct {
    jm_type_t type;
    const char *raw;     /* points at the value in the source buffer */
    size_t      raw_len;
    int64_t     num;     /* integer part for JM_NUMBER (fractions truncated) */
    double      numf;    /* full value for JM_NUMBER (fraction + exponent) */
    bool        num_ok;  /* JM_NUMBER was parsed successfully */
    size_t      str_len; /* decoded length for JM_STRING (in caller's buffer) */
    bool        str_truncated;
} jm_value_t;

typedef struct {
    const char *p;
    const char *end;
    bool        error;
} jm_iter_t;

/** Callback for each leaf object; return false to stop walking. */
typedef bool (*jm_object_cb_t)(const char *obj, size_t len, void *ctx);

/**
 * @param id_keys  NULL-terminated list of key names that mark a record.
 * @return number of records visited; 0 if buf holds no object/array;
 *         negative if the JSON is malformed: -1 - (records visited before the error).
 */
int jm_for_each_record(const char *buf, size_t len, const char *const *id_keys,
                       jm_object_cb_t cb, void *ctx);

/** Begin iterating a flat object; obj must start with '{'. */
bool jm_obj_begin(jm_iter_t *it, const char *obj, size_t len);

/**
 * Fetch the next key/value pair.
 * @param key      receives the decoded key (NUL-terminated, truncated to key_cap-1)
 * @param strbuf   receives the decoded value when it is a string (NUL-terminated)
 * @return true if a pair was produced; false at end of object or on error
 *         (check it->error to distinguish).
 */
bool jm_obj_next(jm_iter_t *it, char *key, size_t key_cap,
                 jm_value_t *val, char *strbuf, size_t str_cap);

#ifdef __cplusplus
}
#endif

#endif /* JSON_MINI_H */
