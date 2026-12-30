#include "protocol.h"

static uint8_t AdjustStrength(uint8_t current, uint8_t mode, uint8_t value, uint8_t limit)
{
    if (value > 200) value = 0;
    int next = current;
    switch (mode) {
    case 1: next += value; break;
    case 2: next -= value; break;
    case 3: next = value; break;
    }
    return next < 0 ? 0 : next > limit ? limit : next;
}

static bool WaveValid(const uint8_t *wave)
{
    for (int i = 0; i < 4; ++i) {
        if (wave[i] < 10 || wave[i] > 240 || wave[i + 4] > 100) return false;
    }
    return true;
}

bool ApplyCommand(ReceiverState *state, const uint8_t *data, size_t length, uint8_t *sequence)
{
    *sequence = 0;
    if (length == 7 && data[0] == 0xbf) {
        for (int i = 0; i < 2; ++i) {
            if (data[i + 1] <= 200) state->limit[i] = data[i + 1];
            if (state->strength[i] > state->limit[i]) state->strength[i] = state->limit[i];
        }
        return true;
    }
    if (length != 20 || data[0] != 0xb0) return false;
    *sequence = data[1] >> 4;
    for (int i = 0; i < 2; ++i) {
        uint8_t mode = (data[1] >> (i == 0 ? 2 : 0)) & 3;
        state->strength[i] = AdjustStrength(state->strength[i], mode, data[2 + i], state->limit[i]);
        state->waveValid[i] = WaveValid(&data[4 + i * 8]);
    }
    return true;
}
