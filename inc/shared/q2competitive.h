/* Q2Competitive private, in-process game extension. GPL-2.0-or-later.
 * Include after the engine or game declarations for edict_t, trace_t and vec3_t.
 * No fields in this file are transmitted to clients. */
#pragma once

#include <stdint.h>

#define Q2C_RECONCILE_V1 "Q2C_RECONCILE_V1"

enum {
    Q2C_PRIMARY,
    Q2C_RECOVERED,
    Q2C_REPEATED
};

typedef struct {
    uint32_t sequence;       // received packet's netchan sequence
    uint32_t source;         // command group, see above
    uint32_t received;       // server monotonic ms at move dispatch
    uint32_t gap;            // ms since previous move packet
    uint32_t later;          // duration of subsequent commands in this packet
    uint32_t simulation;     // simulation ms at receipt
    uint32_t ack;            // checked client frame number
    uint32_t sent;           // monotonic ms at snapshot submission
    uint32_t snapshot;       // simulation ms of that snapshot
    uint32_t interval;       // negotiated period, zero if no verified ack
    uint32_t local;          // in-process or IPv4 loopback
} q2c_input_t;

enum {
    Q2C_CURRENT,
    Q2C_HISTORICAL,
    Q2C_SKIP
};

typedef struct {
    uint32_t mode;
    vec3_t   origin, mins, maxs;
} q2c_box_t;

typedef struct {
    vec3_t previous, current;
} q2c_pair_t;

typedef struct {
    uint32_t structsize;
    uint32_t (*Time)(void);
    qboolean (*Input)(const edict_t *player, q2c_input_t *out);
    // Point trace with optional client-slot overrides. Never relinks edicts.
    trace_t (*Trace)(const vec3_t start, const vec3_t end, edict_t *pass,
                     int mask, const q2c_box_t *boxes, unsigned count);
    // Optional tail. Only return positions actually present in both frames.
    qboolean (*SnapshotPair)(const edict_t *player, const edict_t *target,
                             const q2c_input_t *input, q2c_pair_t *out);
    // Clip an existing hit against one additional solid brush pose.
    void (*ClipBrush)(trace_t *hit, edict_t *brush, const vec3_t start, const vec3_t end,
                      const vec3_t origin, const vec3_t angles, int mask);
} q2c_reconcile_v1_t;
