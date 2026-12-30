#include "main/protocol.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    ReceiverState state = {0};
    uint8_t seq;
    uint8_t bf[] = {0xbf, 150, 30, 160, 100, 0, 50};
    uint8_t b0[] = {0xb0, 0x1f, 160, 200, 10, 10, 20, 240, 0, 5, 10, 100,
                    10, 10, 20, 30, 0, 5, 10, 101};

    // Initial limits are zero. The two channels are clamped independently.
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && seq == 1);
    assert(!state.strength[0] && !state.strength[1]);
    assert(ApplyCommand(&state, bf, sizeof(bf), &seq) && !seq);
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && seq == 1);
    assert(state.strength[0] == 150 && state.strength[1] == 30);
    assert(state.waveValid[0] && !state.waveValid[1]);

    bf[1] = 201;
    bf[2] = 10;
    assert(ApplyCommand(&state, bf, sizeof(bf), &seq) && !seq);
    assert(state.limit[0] == 150 && state.strength[1] == 10);
    b0[1] = 0x0f;
    b0[2] = 10;
    b0[3] = 201;
    b0[6] = 9;
    b0[19] = 100;
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && !seq);
    assert(state.strength[0] == 10 && !state.strength[1]);
    assert(!state.waveValid[0] && state.waveValid[1]);

    // A value above 200 is treated as zero even for relative updates.
    b0[1] = 0xf5;
    b0[2] = 201;
    b0[3] = 5;
    b0[6] = 241;
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && seq == 15);
    assert(state.strength[0] == 10 && state.strength[1] == 5 && !state.waveValid[0]);
    b0[1] = 0x16;
    b0[2] = 5;
    b0[3] = 8;
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && seq == 1);
    assert(state.strength[0] == 15 && !state.strength[1]);
    b0[1] = 0x00;
    assert(ApplyCommand(&state, b0, sizeof(b0), &seq) && !seq);
    assert(state.strength[0] == 15 && !state.strength[1]);

    for (size_t len = 0; len < sizeof(b0); ++len) {
        assert(!ApplyCommand(&state, b0, len, &seq));
    }
    b0[0] = 0xb1;
    assert(!ApplyCommand(&state, b0, sizeof(b0), &seq));
    assert(!ApplyCommand(&state, bf, sizeof(bf) - 1, &seq));
    assert(state.strength[0] == 15 && !state.strength[1]);
    puts("V3 receiver protocol OK");
    return 0;
}
