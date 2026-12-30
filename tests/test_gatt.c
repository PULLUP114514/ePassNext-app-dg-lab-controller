#include "gatt.h"
#include "coyote.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* A single ordered trace catches unexpected writes as well as missing ones. */
typedef struct {
    bool tx;
    int len;
    uint8_t p[BLE_ATT_MTU];
} step_t;

static step_t steps[64];
static unsigned next, total;
static int last_wait;
static ble_t ble;
static gatt_t g;
static uint8_t data[GATT_VALUE_MAX];

static void add(step_t step)
{
    assert(total < sizeof(steps) / sizeof(*steps));
    steps[total++] = step;
}

#define TX(...) add((step_t){ true, sizeof((uint8_t[]){__VA_ARGS__}), {__VA_ARGS__} })
#define RX(...) add((step_t){ false, sizeof((uint8_t[]){__VA_ARGS__}), {__VA_ARGS__} })
#define BASE(lo, hi) 0xfb,0x34,0x9b,0x5f,0x80,0,0,0x80,0,0x10,0,0,lo,hi,0,0

int ble_send(ble_t *b, const uint8_t *att, size_t len)
{
    assert(b == &ble && next < total);
    const step_t *s = &steps[next++];
    assert(s->tx);
    if(s->len < 0) return s->len;
    assert(len == (size_t)s->len && !memcmp(s->p, att, len));
    return 0;
}

int ble_recv(ble_t *b, uint8_t *att, int timeout_ms)
{
    assert(b == &ble && next < total && timeout_ms >= 0);
    last_wait = timeout_ms;
    const step_t *s = &steps[next++];
    assert(!s->tx);
    if(s->len > 0) memcpy(att, s->p, s->len);
    return s->len;
}

static void done(void)
{
    assert(next == total);
    next = total = 0;
}

static void begin_service(void)
{
    TX(0x10,1,0,0xff,0xff,0,0x28);
    RX(0x11,6, 1,0,9,0,0,0x18, 10,0,20,0,0x0c,0x18);
    TX(0x08,10,0,20,0,3,0x28);
}

static void find_cccd(uint8_t props)
{
    begin_service();
    RX(0x09,7, 11,0,props,12,0,10,0x15, 13,0,0x10,14,0,11,0x15);
    TX(0x08,14,0,20,0,3,0x28);
    RX(0x09,7, 17,0,0x10,18,0,0,0x15);
    TX(0x08,18,0,20,0,3,0x28);
    RX(1,0x08,18,0,0x0a);
    TX(0x04,15,0,16,0);
}

static void enable(uint8_t props)
{
    find_cccd(props);
    RX(0x05,1,15,0,1,0x29);
    TX(0x04,16,0,16,0);
    RX(0x05,1,16,0,2,0x29);
    TX(0x12,16,0,1,0);
}

static void test_command(void)
{
    enable(0x0c);
    RX(0x1b,18,0,60);                /* unrelated battery notification */
    RX(0x1b,14,0,0xb1,0,0,0);
    RX(0x13);
    assert(gatt_open(&g, &ble, NULL) == 0);
    assert(gatt_recv(&g, data, 0) == 4);
    assert(!memcmp(data, (uint8_t[]){0xb1,0,0,0}, 4));
    done();

    const uint8_t value[] = { 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19 };
    assert(gatt_write(&g, value, 0) == -EINVAL);
    assert(gatt_write(&g, value, 21) == -EMSGSIZE);
    TX(0x52,12,0,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19);
    assert(gatt_write(&g, value, sizeof(value)) == 0);
    RX(0x1d,7,0,0,0);
    TX(0x1e);
    RX(0x1b,18,0,99);
    RX(0x1b,14,0,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19);
    assert(gatt_recv(&g, data, 0) == 20 && last_wait == 0);
    assert(!memcmp(data, value, sizeof(value)));
    add((step_t){0});
    assert(gatt_recv(&g, data, 0) == 0 && last_wait == 0);
    add((step_t){0});
    assert(gatt_recv(&g, data, 100) == 0 && last_wait > 0 && last_wait <= 100);
    RX(0x1b,14);
    assert(gatt_recv(&g, data, 0) == -EPROTO);
    add((step_t){ .len = -ENOTCONN });
    assert(gatt_recv(&g, data, 0) == -ENOTCONN);
    add((step_t){ .tx = true, .len = -EIO });
    assert(gatt_write(&g, value, sizeof(value)) == -EIO);
    done();
}

static void test_write_response(void)
{
    enable(0x08);
    RX(0x13);
    assert(gatt_open(&g, &ble, NULL) == 0);
    for(unsigned i = 0; i < 6; i++) {
        TX(0x12,12,0,42);
        RX(0x1b,14,0,0xb1,1,0,0);
        RX(0x1b,18,0,60);
        RX(0x1b,14,0,0xb1,2,0,0);
        RX(0x13);
        assert(gatt_write(&g, (uint8_t[]){42}, 1) == 0);
        assert(gatt_recv(&g, data, 0) == 4 && data[1] == 1);
        assert(gatt_recv(&g, data, 0) == 4 && data[1] == 2);
        done();
    }
    TX(0x12,12,0,42);
    add((step_t){0});
    assert(gatt_write(&g, (uint8_t[]){42}, 1) == -ETIMEDOUT);
    assert(last_wait > 0 && last_wait <= 300);
    done();

    enable(0x08);
    RX(0x13);
    assert(gatt_open(&g, &ble, NULL) == 0);
    TX(0x12,12,0,42);
    for(unsigned i = 0; i <= GATT_QUEUE_SIZE; i++) RX(0x1b,14,0,42);
    assert(gatt_write(&g, (uint8_t[]){42}, 1) == -ENOBUFS);
    done();
}

static void test_long_uuids(void)
{
    TX(0x10,1,0,0xff,0xff,0,0x28);
    RX(0x11,6, 1,0,0xef,0xff,0,0x18);
    TX(0x10,0xf0,0xff,0xff,0xff,0,0x28);
    RX(0x11,20, 0xf0,0xff,0xff,0xff,BASE(0x0c,0x18));
    TX(0x08,0xf0,0xff,0xff,0xff,3,0x28);
    RX(0x09,21, 0xf1,0xff,0x04,0xf2,0xff,BASE(10,0x15));
    TX(0x08,0xf2,0xff,0xff,0xff,3,0x28);
    RX(0x09,21, 0xf3,0xff,0x10,0xfe,0xff,BASE(11,0x15));
    TX(0x08,0xf4,0xff,0xff,0xff,3,0x28);
    RX(1,0x08,0xf4,0xff,0x0a);
    TX(0x04,0xff,0xff,0xff,0xff);
    RX(0x05,2,0xff,0xff,BASE(2,0x29));
    TX(0x12,0xff,0xff,1,0);
    RX(0x13);
    assert(gatt_open(&g, &ble, NULL) == 0);
    TX(0x52,0xf2,0xff,42);
    assert(gatt_write(&g, (uint8_t[]){42}, 1) == 0);
    done();
}

static void failed_open(int error)
{
    assert(gatt_open(&g, &ble, NULL) == error);
    assert(gatt_write(&g, (uint8_t[]){42}, 1) == -ENOTCONN);
    done();
}

static bool canceled(void)
{
    return next == 2;
}

static void test_discovery_errors(void)
{
    TX(0x10,1,0,0xff,0xff,0,0x28);
    add((step_t){0});
    assert(gatt_open(&g, &ble, canceled) == -ECANCELED);
    assert(last_wait > 0 && last_wait <= 40);
    done();
    TX(0x10,1,0,0xff,0xff,0,0x28);
    add((step_t){0});
    failed_open(-ETIMEDOUT);
    TX(0x10,1,0,0xff,0xff,0,0x28);
    RX(0x11,6,1,0,0xff,0xff,0,0x18);
    failed_open(-ENOENT);
    TX(0x10,1,0,0xff,0xff,0,0x28);
    RX(0x11,6,2,0,1,0,0x0c,0x18);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,0,1);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,7,11,0,4,12,0,10);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,7,11,0,4,21,0,10,0x15);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,7,11,0,4,12,0,10,0x15, 12,0,16,13,0,11,0x15);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,7,11,0,2,12,0,10,0x15);
    failed_open(-EOPNOTSUPP);
    begin_service();
    RX(0x09,7,11,0,0x20,12,0,11,0x15);
    failed_open(-EOPNOTSUPP);
    begin_service();
    RX(0x09,7,11,0,4,12,0,10,0x15, 13,0,16,14,0,11,0x15);
    TX(0x08,14,0,20,0,3,0x28);
    RX(1,0x08,13,0,0x0a);
    failed_open(-EPROTO);
    begin_service();
    RX(0x09,7,11,0,4,12,0,10,0x15, 13,0,16,14,0,11,0x15);
    TX(0x08,14,0,20,0,3,0x28);
    add((step_t){ .len = -ENOENT });
    failed_open(-ENOENT);
    find_cccd(4);
    RX(0x05,1,19,0,2,0x29);          /* another characteristic's CCCD */
    failed_open(-EPROTO);
    find_cccd(4);
    RX(1,0x04,15,0,0x0a);
    failed_open(-ENOENT);
    enable(4);
    RX(1,0x12,16,0,3);
    failed_open(-EACCES);
    enable(4);
    RX(1,0x08,16,0,0x0a);
    failed_open(-EPROTO);
    enable(4);
    RX(0x13,0);
    failed_open(-EPROTO);
}

/* V3 may place 150B before 150A and report its identity immediately after
 * CCCD enable. Keep the synthetic address independent of the test hardware. */
static void test_v3_subscription(void)
{
    TX(0x10,1,0,255,255,0,0x28);
    RX(0x11,6,1,0,9,0,0,0x18,10,0,13,0,1,0x18,14,0,19,0,12,0x18);
    TX(0x08,14,0,19,0,3,0x28);
    RX(0x09,7,15,0,16,16,0,11,0x15,18,0,4,19,0,10,0x15);
    TX(0x04,17,0,17,0);
    RX(0x05,1,17,0,2,0x29);
    TX(0x12,17,0,1,0);
    RX(0x13);
    assert(gatt_open(&g, &ble, NULL) == 0);
    coyote_t c;
    coyote_init(&c, (uint8_t[]){6,5,4,3,2,1});
    TX(0x52,19,0,0xbf,200,200,0,0,0,0);
    assert(!gatt_write(&g, limits, sizeof(limits)));
    RX(0x1b,16,0,0x53,0,3,4,5,6);
    assert(gatt_recv(&g, data, 0) == 6 && !coyote_notify(&c, data, 6));
    assert(!c.ready);
    assert(coyote_frame(&c, 0, data) == B0_SIZE);
    TX(0x52,19,0,0xb0,0x1f,0,0,0,0,0,0,0,0,0,101,0,0,0,0,0,0,0,101);
    assert(!gatt_write(&g, data, B0_SIZE));
    RX(0x1b,16,0,0xb1,1,0,0);
    assert(gatt_recv(&g, data, 0) == 4 && !coyote_notify(&c, data, 4));
    assert(c.ready && !c.ch[0].actual && !c.ch[1].actual);

    coyote_wave(&c, 0, false);
    coyote_toggle(&c, 1, 1);
    assert(coyote_frame(&c, 1, data) == B0_SIZE);
    TX(0x52,19,0,0xb0,0x2f,0,1, 0,0,0,0,0,0,0,101, 0,0,0,0,0,0,0,101);
    assert(!gatt_write(&g, data, B0_SIZE));
    RX(0x1b,16,0,0xb1,2,0,1);
    assert(gatt_recv(&g, data, 0) == 4 && !coyote_notify(&c, data, 4));
    assert(c.ready && !c.ch[0].target && c.ch[1].actual == 1);
    coyote_toggle(&c, 0, 101);
    coyote_step(&c, 1, 1);
    assert(coyote_frame(&c, 101, data) == B0_SIZE);
    TX(0x52,19,0,0xb0,0x3f,1,2, 0,0,0,0,0,0,0,101, 10,10,10,10,0,0,0,0);
    assert(!gatt_write(&g, data, B0_SIZE));
    RX(0x1b,16,0,0xb1,3,1,2);
    assert(gatt_recv(&g, data, 0) == 4 && !coyote_notify(&c, data, 4));
    assert(c.ch[0].actual == 1 && c.ch[1].actual == 2 && !c.pending);
    assert(coyote_frame(&c, 201, data) == B0_SIZE);
    TX(0x52,19,0,0xb0,0,0,0, 100,100,100,100,10,10,10,10, 10,10,10,10,100,100,100,100);
    assert(!gatt_write(&g, data, B0_SIZE));
    done();
}

int main(void)
{
    test_v3_subscription();
    test_command();
    test_write_response();
    test_long_uuids();
    test_discovery_errors();
    puts("gatt tests passed");
    return 0;
}
