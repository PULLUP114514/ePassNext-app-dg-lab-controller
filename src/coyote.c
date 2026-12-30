#include "coyote.h"

#include <errno.h>
#include <string.h>

const uint8_t limits[7] = { 0xbf, LEVEL_LIMIT, LEVEL_LIMIT, 0, 0, 0, 0 };

void coyote_init(coyote_t *c, const uint8_t addr[6])
{
    *c = (coyote_t){
        .identity = {0x53, 0x00, addr[3], addr[2], addr[1], addr[0]},
        .identifying = true,
        .ch = {{.squeeze = true}, {.squeeze = true}}
    };
    coyote_stop(c);
}

bool coyote_active(const coyote_t *c)
{
    return c->ch[0].target || c->ch[1].target;
}

static void stop_channel(coyote_t *c, int index)
{
    coyote_channel_t *ch = &c->ch[index];
    ch->target = 0;
    ch->high_next = false;
    /* Supersede the old sequence without applying a queued increase to
     * the other output. Its last command may already have taken effect. */
    for(int i = 0; i < 2; ++i) {
        coyote_channel_t *out = &c->ch[i];
        if(!c->pending && !c->stopping) out->requested = out->actual;
        if(out->requested > out->target) out->requested = out->target;
    }
    c->ready = false;
    c->pending = 0;
    c->stopping = true;
}

void coyote_stop(coyote_t *c)
{
    stop_channel(c, 0);
    stop_channel(c, 1);
}

void coyote_toggle(coyote_t *c, int index, int64_t now)
{
    coyote_channel_t *ch = &c->ch[index];
    if(ch->target) {
        stop_channel(c, index);
    } else if(c->ready) {
        if(!coyote_active(c)) c->next_frame = now;
        ch->target = 1;
        ch->started = now;
    }
}

void coyote_wave(coyote_t *c, int index, bool squeeze)
{
    coyote_channel_t *ch = &c->ch[index];
    if(!c->ready || ch->actual || ch->target) return;
    ch->squeeze = squeeze;
    ch->high_next = false;
}

void coyote_step(coyote_t *c, int index, int step)
{
    coyote_channel_t *ch = &c->ch[index];
    if(!ch->target || !step) return;
    int base = c->pending && ch->requested < ch->actual ? ch->requested : ch->actual;
    if(step > 0 && c->ready && base && ch->target < LEVEL_LIMIT && ch->target < base + MAX_AHEAD)
        ++ch->target;
    if(step < 0) {
        if(ch->target > ch->actual) ch->target = ch->actual;
        else --ch->target;
        if(!ch->target) stop_channel(c, index);
    }
}

static void fill_wave(coyote_channel_t *ch, uint8_t *wave)
{
    if(!ch->actual || !ch->target) {
        wave[7] = 101;
        return;
    }
    memset(wave, ch->squeeze ? 10 : 100, 4);
    memset(wave + 4, ch->squeeze ? (ch->high_next ? 100 : 0) : 10, 4);
    ch->high_next = ch->squeeze && !ch->high_next;
}

int coyote_frame(coyote_t *c, int64_t now, uint8_t frame[B0_SIZE])
{
    if(c->pending && now >= c->deadline) return -ETIMEDOUT;
    if(!c->stopping) {
        if(!coyote_active(c) || now < c->next_frame) return 0;
        if(now - c->next_frame >= 2 * FRAME_MS) return -ETIME;
        c->next_frame += FRAME_MS;
        if(c->next_frame < now + FRAME_MS / 2) c->next_frame = now + FRAME_MS;
    } else {
        c->next_frame = now + FRAME_MS;
    }

    memset(frame, 0, B0_SIZE);
    frame[0] = 0xb0;
    bool change = c->stopping;
    for(int i = 0; i < 2; ++i) {
        coyote_channel_t *ch = &c->ch[i];
        fill_wave(ch, frame + 4 + i * 8);
        if(ch->target != ch->actual) change = true;
    }
    /* One B1 acknowledges both absolute levels. Until then keep sending
     * both waveforms with mode 00, unless a stop preempts the request. */
    if(change && !c->pending) {
        c->sequence = c->sequence % 15 + 1;
        c->pending = c->sequence;
        c->deadline = now + ACK_MS;
        frame[1] = (c->sequence << 4) | 0x0f;
        for(int i = 0; i < 2; ++i) {
            coyote_channel_t *ch = &c->ch[i];
            if(!c->stopping) {
                int ceiling = ch->actual ? ch->actual + MAX_RISE : 1;
                ch->requested = ch->target > ceiling ? ceiling : ch->target;
            }
            frame[2 + i] = ch->requested;
        }
        c->stopping = false;
    }
    return B0_SIZE;
}

int coyote_notify(coyote_t *c, const uint8_t *data, size_t len)
{
    if(c->identifying && len == sizeof(c->identity) && !memcmp(data, c->identity, len)) {
        c->identifying = false;
        return 0;
    }
    if(len && data[0] == 0xbe) return 0;
    if(len != 4 || data[0] != 0xb1 || data[1] > 15) return -EPROTO;
    if(data[2] > LEVEL_LIMIT || data[3] > LEVEL_LIMIT) return -ERANGE;
    if(c->stopping || (!c->ready && c->pending && data[1] != c->pending)) {
        if(!data[1] && coyote_active(c)) coyote_stop(c);
        return 0;
    }
    if(!data[1]) {
        if(data[2] != c->ch[0].actual || data[3] != c->ch[1].actual || c->pending)
            coyote_stop(c);
        return 0;
    }
    if(c->pending != data[1]) return -EPROTO;
    if(data[2] != c->ch[0].requested || data[3] != c->ch[1].requested) return -ERANGE;
    c->ch[0].actual = data[2];
    c->ch[1].actual = data[3];
    c->identifying = false;
    c->pending = 0;
    c->ready = true;
    return 0;
}
