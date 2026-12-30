#include "coyote.h"
#include "receiver/main/protocol.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* Exercise the transmitter against the independent S3 packet parser. */
static ReceiverState rx;
static uint8_t b0[B0_SIZE], seq;

enum { A_WAVE = 1, B_WAVE = 2, BOTH = A_WAVE | B_WAVE };

static void transmit(coyote_t *c, int64_t t, int a, int b, int waves)
{
    assert(coyote_frame(c, t, b0) == B0_SIZE);
    assert(ApplyCommand(&rx, b0, B0_SIZE, &seq));
    assert(rx.strength[0] == a && rx.strength[1] == b);
    for(int i = 0; i < 2; ++i) {
        assert(rx.waveValid[i] == !!(waves & (1 << i)));
        if(!rx.waveValid[i]) assert(b0[11 + 8 * i] == 101);
        if(!rx.strength[i]) assert(!rx.waveValid[i]);
    }
    if(seq) {
        assert(seq == c->pending && (b0[1] & 15) == 15);
        assert(b0[2] == a && b0[3] == b);
    } else {
        assert(!b0[1] && !b0[2] && !b0[3]);
    }
}

static void acknowledge(coyote_t *c, uint8_t order)
{
    uint8_t ack[] = {0xb1, order, rx.strength[0], rx.strength[1]};
    assert(order && !coyote_notify(c, ack, sizeof(ack)));
    assert(!c->pending && c->ready);
    for(int i = 0; i < 2; ++i) assert(c->ch[i].actual == rx.strength[i]);
}

static void deliver(coyote_t *c, int64_t t, int a, int b, int waves)
{
    transmit(c, t, a, b, waves);
    if(seq) acknowledge(c, seq);
}

static void single(coyote_t *c, int index, int64_t t, int level, bool wave)
{
    deliver(c, t, index ? 0 : level, index ? level : 0, wave ? 1 << index : 0);
}

static coyote_t startup(void)
{
    const uint8_t bf[] = {0xbf,200,200,0,0,0,0};
    assert(sizeof(limits) == sizeof(bf) && !memcmp(limits, bf, sizeof(bf)));
    coyote_t c;
    rx = (ReceiverState){0};
    assert(ApplyCommand(&rx, limits, sizeof(limits), &seq) && !seq);
    assert(rx.limit[0] == LEVEL_LIMIT && rx.limit[1] == LEVEL_LIMIT);
    coyote_init(&c, (uint8_t[6]){0});
    coyote_toggle(&c, 0, 0);
    coyote_toggle(&c, 1, 0);
    deliver(&c, 0, 0, 0, 0);
    assert(c.ready && seq == 1);
    for(int i = 0; i < 2; ++i) {
        coyote_step(&c, i, -1);
        assert(c.ch[i].squeeze && !c.ch[i].target);
    }
    assert(!coyote_frame(&c, 1, b0));
    return c;
}

static void presets(void)
{
    const uint8_t original[] = {0xb0,0,0,0, 100,100,100,100,10,10,10,10,
                                0,0,0,0, 0,0,0,101};
    coyote_t c = startup();
    coyote_wave(&c, 0, false);
    coyote_wave(&c, 0, false);
    assert(!c.ch[0].squeeze && c.ch[1].squeeze && c.ready);
    assert(!c.ch[0].target && !coyote_frame(&c, 3, b0));
    coyote_toggle(&c, 0, 4);
    deliver(&c, 4, 1, 0, 0);
    deliver(&c, 104, 1, 0, A_WAVE);
    assert(!memcmp(b0, original, sizeof(original)));
    coyote_step(&c, 0, 1);
    deliver(&c, 204, 2, 0, A_WAVE);
    coyote_step(&c, 0, -1);
    deliver(&c, 304, 1, 0, A_WAVE);
    assert(!c.ch[0].squeeze && !memcmp(b0 + 4, original + 4, 16));
    coyote_toggle(&c, 0, 305);
    coyote_wave(&c, 0, true);
    assert(!c.ch[0].squeeze);
    deliver(&c, 305, 0, 0, 0);
    coyote_wave(&c, 0, true);
    assert(c.ready && c.ch[0].squeeze && !c.ch[0].target && !coyote_frame(&c, 306, b0));
    coyote_wave(&c, 0, false);
    coyote_init(&c, (uint8_t[6]){0});
    deliver(&c, 1000, 0, 0, 0);
    assert(c.ch[0].squeeze && c.ch[1].squeeze && c.ready);
}

static void squeeze_and_swipe(int index)
{
    const uint8_t pattern[2][8] = {
        {10,10,10,10,0,0,0,0}, {10,10,10,10,100,100,100,100}
    };
    coyote_t c = startup();
    const uint8_t *wave = b0 + 4 + index * 8;
    coyote_toggle(&c, index, 10);
    coyote_wave(&c, index, false);
    assert(c.ch[index].squeeze);
    coyote_step(&c, index, 1);
    assert(c.ch[index].target == 1);
    single(&c, index, 10, 1, false);
    for(int i = 0; i < 8; ++i) {
        single(&c, index, 110 + 100*i, 1, true);
        assert(!seq && !memcmp(wave, pattern[i % 2], 8));
    }
    for(int i = 0; i < 100; ++i) coyote_step(&c, index, 1);
    assert(c.ch[index].target == 5);
    single(&c, index, 910, 3, true);
    single(&c, index, 1010, 5, true);
    for(int i = 0; i < 4; ++i) coyote_step(&c, index, 1);
    coyote_step(&c, index, -1);
    assert(c.ch[index].target == 5);
    single(&c, index, 1110, 5, true);
    assert(!seq);
    coyote_step(&c, index, 1);
    transmit(&c, 1210, index ? 0 : 6, index ? 6 : 0, 1 << index);
    assert(seq && !memcmp(wave, pattern[1], 8));
    uint8_t ack[] = {0xb1,seq,rx.strength[0],rx.strength[1]};
    ack[2 + !index] = 1;
    assert(coyote_notify(&c, ack, sizeof(ack)) == -ERANGE);
    ack[2 + !index] = 0;
    coyote_wave(&c, index, false);
    assert(c.ch[index].squeeze);
    coyote_step(&c, index, 1);
    single(&c, index, 1310, 6, true);
    assert(!seq && !memcmp(wave, pattern[0], 8));
    assert(c.ch[index].actual == 5 && c.ch[index].target == 7 && c.pending == ack[1]);
    assert(!coyote_notify(&c, ack, sizeof(ack)));
    single(&c, index, 1410, 7, true);
    assert(!memcmp(wave, pattern[1], 8));
    coyote_toggle(&c, index, 1411);
    single(&c, index, 1411, 0, false);
    coyote_toggle(&c, index, 1412);
    single(&c, index, 1412, 1, false);
    single(&c, index, 1512, 1, true);
    assert(!memcmp(wave, pattern[0], 8));
}

static void delayed_strength(int index, bool squeeze, bool stop_early)
{
    coyote_t c = startup();
    if(!squeeze) coyote_wave(&c, index, false);
    coyote_toggle(&c, index, 10);
    single(&c, index, 10, 1, false);
    coyote_step(&c, index, 1);
    single(&c, index, 110, 2, true);
    coyote_step(&c, index, -1);
    transmit(&c, 210, !index, index, 1 << index);
    assert(seq);
    const uint8_t pending = seq;
    for(int i = 1; i <= 4; ++i) {
        coyote_step(&c, index, 1);
        single(&c, index, 210 + i * FRAME_MS, 1, true);
        assert(!b0[1] && !b0[2] && !b0[3]);
        assert(c.pending == pending && c.sequence == pending && c.ch[index].requested == 1);
        assert(c.ch[index].actual == 2 && c.deadline == 210 + ACK_MS);
        for(int j = 0; j < 4; ++j) {
            assert(b0[4 + 8 * index + j] == (squeeze ? 10 : 100));
            assert(b0[8 + 8 * index + j] == (squeeze ? (i % 2 ? 0 : 100) : 10));
        }
    }
    if(stop_early) {
        coyote_toggle(&c, index, 611);
        single(&c, index, 611, 0, false);
        assert(seq && seq != pending && !c.ch[index].target && !c.ch[index].actual);
    } else {
        assert(coyote_frame(&c, 210 + ACK_MS, b0) == -ETIMEDOUT);
        coyote_stop(&c);
        single(&c, index, 210 + ACK_MS, 0, false);
    }
}

static void independent_channels(void)
{
    coyote_t c = startup();
    coyote_toggle(&c, 0, 10);
    deliver(&c, 10, 1, 0, 0);
    coyote_wave(&c, 1, false);
    assert(!c.ch[1].target && !c.ch[1].squeeze && c.ch[0].squeeze);
    assert(!coyote_frame(&c, 109, b0));
    coyote_toggle(&c, 1, 110);
    transmit(&c, 110, 1, 1, A_WAVE);
    uint8_t start_b = seq;
    assert(b0[8] == 0);
    /* A keeps running while B waits for the first positive acknowledgement. */
    deliver(&c, 210, 1, 1, A_WAVE);
    assert(!seq && b0[8] == 100 && !c.ch[1].actual);
    acknowledge(&c, start_b);
    coyote_step(&c, 1, 1);
    transmit(&c, 310, 1, 2, BOTH);
    assert(seq && b0[8] == 0 && b0[12] == 100 && b0[16] == 10);
    uint8_t late[] = {0xb1, seq, 1, 2};
    /* B's stop replaces the pending adjustment. Its old B1 cannot rearm B. */
    coyote_toggle(&c, 1, 410);
    transmit(&c, 410, 1, 0, A_WAVE);
    uint8_t stop_b = seq;
    assert(stop_b && stop_b != late[1] && !c.ready && b0[8] == 100);
    assert(!coyote_notify(&c, late, sizeof(late)) && c.pending == stop_b);
    coyote_wave(&c, 1, true);
    coyote_toggle(&c, 1, 411);
    assert(!c.ch[1].squeeze && !c.ch[1].target && !c.ready);
    deliver(&c, 510, 1, 0, A_WAVE);
    assert(!seq && b0[8] == 0 && c.pending == stop_b);
    acknowledge(&c, stop_b);
    coyote_wave(&c, 1, true);
    assert(c.ch[1].squeeze && !c.ch[1].target && !c.pending);
    deliver(&c, 610, 1, 0, A_WAVE);
    assert(!seq && b0[8] == 100);
    coyote_toggle(&c, 1, 710);
    deliver(&c, 710, 1, 1, A_WAVE);
    coyote_step(&c, 0, 1);
    deliver(&c, 810, 2, 1, BOTH);
    assert(b0[8] == 100 && b0[16] == 0);
    deliver(&c, 910, 2, 1, BOTH);
    assert(b0[8] == 0 && b0[16] == 100);
    coyote_toggle(&c, 0, 1010);
    deliver(&c, 1010, 0, 1, B_WAVE);
    assert(seq && b0[16] == 0);
    coyote_wave(&c, 0, false);
    coyote_toggle(&c, 0, 1110);
    deliver(&c, 1110, 1, 1, B_WAVE);
    assert(b0[16] == 100);
    deliver(&c, 1210, 1, 1, BOTH);
    assert(b0[4] == 100 && b0[8] == 10 && b0[16] == 0);
    /* A wheel change on either channel must stop both. */
    assert(!coyote_notify(&c, (uint8_t[]){0xb1,0,1,2}, 4));
    assert(!c.ready && !c.ch[0].target && !c.ch[1].target);
    deliver(&c, 1211, 0, 0, 0);
    assert(seq && c.ready && !c.ch[0].actual && !c.ch[1].actual);
}

static void stop_during_ramp(int stopped)
{
    coyote_t c = startup();
    coyote_toggle(&c, 0, 10);
    coyote_toggle(&c, 1, 10);
    deliver(&c, 10, 1, 1, 0);
    deliver(&c, 110, 1, 1, BOTH);
    coyote_step(&c, !stopped, 1);
    assert(c.ch[!stopped].target == 2);
    /* An immediate stop must not apply a queued increase on its peer. */
    coyote_step(&c, stopped, -1);
    transmit(&c, 111, stopped, !stopped, 1 << !stopped);
    assert(seq && !c.ready && b0[8 + 8 * !stopped] == 100);
    acknowledge(&c, seq);
    coyote_stop(&c);
    deliver(&c, 112, 0, 0, 0);
}

static void external_change_during_stop(bool sent)
{
    coyote_t c = startup();
    coyote_toggle(&c, 0, 10);
    coyote_toggle(&c, 1, 10);
    deliver(&c, 10, 1, 1, 0);
    deliver(&c, 110, 1, 1, BOTH);
    coyote_toggle(&c, 1, 111);
    if(sent) transmit(&c, 111, 1, 0, A_WAVE);
    /* A was turned off on the peripheral. A pending local stop of B must
     * never put A back at the old level, even before the write goes out. */
    assert(!coyote_notify(&c, (uint8_t[]){0xb1,0,0,!sent}, 4));
    assert(!coyote_active(&c) && !c.ready);
    deliver(&c, 112, 0, 0, 0);
    assert(seq && c.ready);
}

static void subscription(void)
{
    const uint8_t addr[] = {6, 5, 4, 3, 2, 1};
    const uint8_t id[] = {0x53, 0, 3, 4, 5, 6};
    coyote_t c;
    coyote_init(&c, addr);
    assert(coyote_notify(&c, id, sizeof(id) - 1) == -EPROTO);
    assert(coyote_notify(&c, (uint8_t[]){0x53, 0, 3, 4, 5, 7}, 6) == -EPROTO);
    assert(!coyote_notify(&c, id, sizeof(id)) && !c.ready);
    assert(coyote_notify(&c, id, sizeof(id)) == -EPROTO);
    single(&c, 0, 0, 0, false);
    assert(c.ready && !c.ch[0].actual && !c.ch[0].target);
    coyote_init(&c, addr);
    assert(coyote_frame(&c, 0, b0) == B0_SIZE);
    assert(!coyote_notify(&c, id, sizeof(id)) && c.pending == 1 && !c.ready);
    assert(coyote_frame(&c, ACK_MS, b0) == -ETIMEDOUT);
    coyote_init(&c, addr);
    single(&c, 0, 0, 0, false);
    assert(coyote_notify(&c, id, sizeof(id)) == -EPROTO);
}

static void extended_run(void)
{
    coyote_t c = startup();
    coyote_toggle(&c, 0, 10);
    single(&c, 0, 10, 1, false);
    /* Simulated clock only. Cross the previous ten-minute boundary and
     * an hour while keeping the normal 100 ms schedule. */
    for(int ms = FRAME_MS; ms <= 3601000; ms += FRAME_MS) {
        single(&c, 0, 10 + ms, 1, true);
        assert(!seq && b0[8] == (ms / FRAME_MS % 2 ? 0 : 100));
    }
    coyote_toggle(&c, 0, 3601011);
    single(&c, 0, 3601011, 0, false);
    assert(c.ready && !c.ch[0].target && !c.ch[0].actual);
}

static void strength_range(int index)
{
    coyote_t c = startup();
    coyote_toggle(&c, index, 3000);
    single(&c, index, 3000, 1, false);
    assert(!coyote_frame(&c, 3099, b0));
    single(&c, index, 3100, 1, true);
    assert(!seq && c.ch[index].squeeze);
    int t = 3200;
    for(int i = 2; i <= LEVEL_LIMIT; i++, t += FRAME_MS) {
        coyote_step(&c, index, 1);
        single(&c, index, t, i, true);
    }
    coyote_step(&c, index, 1);
    assert(c.ch[index].target == LEVEL_LIMIT && limits[1 + index] == 0xc8);
    single(&c, index, t, LEVEL_LIMIT, true);
    assert(!seq);
    for(int i = LEVEL_LIMIT - 1; i >= 0; --i) {
        coyote_step(&c, index, -1);
        single(&c, index, t += FRAME_MS, i, i != 0);
        assert(seq > 0 && seq <= 15);
    }
    assert(c.ready && !c.ch[index].target && !c.ch[index].actual);

    /* A pending increase never delays a stop. Ignore its late reply. */
    coyote_toggle(&c, index, ++t);
    assert(coyote_frame(&c, t, b0) == B0_SIZE);
    uint8_t late[] = {0xb1, c.pending, !index, index};
    coyote_toggle(&c, index, ++t);
    assert(coyote_frame(&c, t, b0) == B0_SIZE && !b0[2] && !b0[3]);
    assert(coyote_notify(&c, late, sizeof(late)) == 0 && !c.ready);
    assert(coyote_frame(&c, t + ACK_MS, b0) == -ETIMEDOUT);
}

int main(void)
{
    subscription();
    presets();
    independent_channels();
    external_change_during_stop(false);
    external_change_during_stop(true);
    for(int b = 0; b < 2; ++b) {
        squeeze_and_swipe(b);
        stop_during_ramp(b);
        delayed_strength(b, true, false);
        delayed_strength(b, false, true);
        strength_range(b);
    }
    extended_run();
    coyote_t c = startup();
    coyote_toggle(&c, 0, 3000);
    assert(coyote_frame(&c, 3000, b0) == B0_SIZE);
    coyote_step(&c, 0, 1);
    assert(coyote_frame(&c, 3100, b0) == B0_SIZE && !b0[1] && b0[11] == 101);
    assert(coyote_notify(&c, (uint8_t[]){0xb1, c.pending, 1, 1}, 4) == -ERANGE);
    assert(coyote_notify(&c, (uint8_t[]){0xb1, 0, 201, 0}, 4) == -ERANGE);
    assert(coyote_notify(&c, (uint8_t[]){0xb1, 0, 0, 201}, 4) == -ERANGE);
    assert(coyote_notify(&c, (uint8_t[]){0xb1, 3, 1, 0}, 4) == -EPROTO);
    assert(coyote_notify(&c, (uint8_t[]){0xb1}, 1) == -EPROTO);
    assert(coyote_notify(&c, (uint8_t[]){0xb1, 0, 0, 0}, 4) == 0);
    assert(!c.ready && !c.ch[0].target);
    single(&c, 0, 3101, 0, false);
    coyote_toggle(&c, 0, 3200);
    single(&c, 0, 3200, 1, false);
    single(&c, 0, 3400, 1, true);
    assert(!coyote_frame(&c, 3401, b0));
    assert(coyote_frame(&c, 3700, b0) == -ETIME);
    coyote_stop(&c);
    single(&c, 0, 3700, 0, false);
    assert(c.ready && !c.ch[0].target);
    puts("V3 control and S3 loopback OK");
}
