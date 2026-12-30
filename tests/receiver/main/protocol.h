#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t limit[2];
    uint8_t strength[2];
    bool waveValid[2];
} ReceiverState;

// One new state per connection. A valid BF is needed to raise each limit above zero.
bool ApplyCommand(ReceiverState *state, const uint8_t *data, size_t length, uint8_t *sequence);
