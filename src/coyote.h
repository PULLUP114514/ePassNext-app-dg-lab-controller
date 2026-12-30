#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    LEVEL_LIMIT = 200, FRAME_MS = 100, ACK_MS = 450,
    B0_SIZE = 20, MAX_RISE = 2, MAX_AHEAD = 4
};

extern const uint8_t limits[7];

typedef struct {
    uint8_t target, actual, requested;
    bool squeeze, high_next;
    int64_t started;
} coyote_channel_t;

typedef struct {
    coyote_channel_t ch[2];
    uint8_t sequence, pending;
    uint8_t identity[6];
    bool identifying;
    bool ready, stopping;
    int64_t deadline, next_frame;
} coyote_t;

void coyote_init(coyote_t *c, const uint8_t addr[6]);
void coyote_toggle(coyote_t *c, int index, int64_t now);
void coyote_step(coyote_t *c, int index, int step);
void coyote_wave(coyote_t *c, int index, bool squeeze);
bool coyote_active(const coyote_t *c);
void coyote_stop(coyote_t *c);
/* Returns a frame size, zero if idle, or negative errno on a fault. */
int coyote_frame(coyote_t *c, int64_t now, uint8_t frame[B0_SIZE]);
int coyote_notify(coyote_t *c, const uint8_t *data, size_t len);
