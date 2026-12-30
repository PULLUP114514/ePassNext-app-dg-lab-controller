#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "gatt.h"

#include <errno.h>
#include <string.h>
#include <time.h>

enum {
    ATT_ERROR = 0x01, ATT_FIND_INFO = 0x04, ATT_READ_TYPE = 0x08,
    ATT_READ_GROUP = 0x10, ATT_WRITE = 0x12, ATT_NOTIFY = 0x1b,
    ATT_INDICATE = 0x1d, ATT_CONFIRM = 0x1e, ATT_WRITE_CMD = 0x52,
    PROP_WRITE_CMD = 0x04, PROP_WRITE = 0x08, PROP_NOTIFY = 0x10,
    UUID_SERVICE = 0x180c, UUID_WRITE = 0x150a, UUID_NOTIFY = 0x150b,
    UUID_CCCD = 0x2902
};

typedef struct {
    gatt_t *g;
    int64_t deadline;
    bool (*cancel)(void);
} operation_t;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static uint16_t get16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

/* ATT transmits the Bluetooth Base UUID least significant byte first. */
static uint16_t uuid16(const uint8_t *p, int size)
{
    static const uint8_t base[] = {
        0xfb, 0x34, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80, 0x00, 0x10, 0x00, 0x00
    };
    if(size == 2) return get16(p);
    if(size == 16 && !memcmp(p, base, sizeof(base)) && !get16(p + 14))
        return get16(p + 12);
    return 0;
}

static int notify(gatt_t *g, const uint8_t *p, int n)
{
    if(n < 3 || !get16(p + 1)) return -EPROTO;
    if(get16(p + 1) != g->notify_handle) return 0;
    if(g->count == GATT_QUEUE_SIZE) return -ENOBUFS;
    unsigned slot = (g->head + g->count) % GATT_QUEUE_SIZE;
    memcpy(g->pending[slot], p + 3, n - 3);
    g->lengths[slot] = n - 3;
    g->count++;
    return 1;
}

/* There is at most one outstanding ATT request. Its response can arrive
 * after one or more notifications, including during the CCCD write. */
static int receive(const operation_t *op, uint8_t request, uint8_t *p)
{
    gatt_t *g = op->g;
    for(unsigned i = 0; ; i++) {
        if(op->cancel && op->cancel()) return -ECANCELED;
        int64_t left = op->deadline ? op->deadline - now_ms() : 0;
        if(op->deadline && left <= 0) return 0;
        if(!op->deadline && i == 32) return 0;  /* Bound a busy zero-time poll. */
        int wait = op->cancel && left > 40 ? 40 : (int)left;
        int n = ble_recv(g->ble, p, wait);
        if(!n && wait < left) continue;
        if(n <= 0) return n;
        if(n > BLE_ATT_MTU) return -EPROTO;
        if(p[0] == ATT_NOTIFY) {
            int r = notify(g, p, n);
            if(r < 0 || (!request && r)) return r;
            continue;
        }
        if(p[0] == ATT_INDICATE) {
            if(n < 3 || !get16(p + 1)) return -EPROTO;
            uint8_t confirm = ATT_CONFIRM;
            int r = ble_send(g->ble, &confirm, 1);
            if(r < 0) return r;
            continue;
        }
        if(request && (p[0] == request + 1 || p[0] == ATT_ERROR)) return n;
        return -EPROTO;
    }
}

static int request(const operation_t *op, const uint8_t *p, size_t len, uint8_t *reply)
{
    if(op->cancel && op->cancel()) return -ECANCELED;
    if(now_ms() >= op->deadline) return -ETIMEDOUT;
    int r = ble_send(op->g->ble, p, len);
    if(r < 0) return r;
    r = receive(op, p[0], reply);
    if(r <= 0) return r ? r : -ETIMEDOUT;
    if(reply[0] != ATT_ERROR) return r;
    if(r != 5 || reply[1] != p[0]) return -EPROTO;
    switch(reply[4]) {
    case 0x0a:
        /* Only a matching Attribute Not Found ends discovery. A transport
         * error such as -ENOENT must never silently truncate the scan. */
        if(p[0] == ATT_WRITE || get16(reply + 2) != get16(p + 1)) return -EPROTO;
        return 0;
    case 0x02: case 0x03: case 0x05: case 0x08: case 0x0c: case 0x0f:
        return -EACCES;
    default: return -EREMOTEIO;
    }
}

/* Each discovery response has a two-byte header and complete, fixed-size
 * records. Find Information uses a format code instead of a byte count. */
static int page(const operation_t *op, uint8_t method, uint16_t start, uint16_t end,
                uint8_t *reply, int *stride)
{
    uint8_t p[7] = { method };
    put16(p + 1, start);
    put16(p + 3, end);
    put16(p + 5, method == ATT_READ_GROUP ? 0x2800 : 0x2803);
    int n = request(op, p, method == ATT_FIND_INFO ? 5 : 7, reply);
    if(n <= 0) return n;
    if(n <= 2) return -EPROTO;
    int size = reply[1];
    if(method == ATT_FIND_INFO) {
        if(size != 1 && size != 2) return -EPROTO;
        size = size == 1 ? 4 : 18;
    } else {
        int min = method == ATT_READ_GROUP ? 6 : 7;
        if(size != min && size != min + 14) return -EPROTO;
    }
    if((n - 2) % size) return -EPROTO;
    *stride = size;
    return n;
}

static int service(const operation_t *op, uint16_t *first, uint16_t *last)
{
    uint16_t previous = 0;
    while(previous < UINT16_MAX) {
        uint8_t p[BLE_ATT_MTU];
        int stride;
        int n = page(op, ATT_READ_GROUP, previous + 1, UINT16_MAX, p, &stride);
        if(!n) break;
        if(n < 0) return n;
        for(int i = 2; i < n; i += stride) {
            uint16_t start = get16(p + i), end = get16(p + i + 2);
            if(start <= previous || end < start) return -EPROTO;
            if(uuid16(p + i + 4, stride - 4) == UUID_SERVICE) {
                if(*first) return -EPROTO;
                *first = start;
                *last = end;
            }
            previous = end;
        }
        if(*first) return 0;
    }
    return -ENOENT;
}

static int characteristics(const operation_t *op, uint16_t first, uint16_t last,
                           uint16_t *notify_end)
{
    gatt_t *g = op->g;
    uint16_t start = first, previous_value = first;
    *notify_end = last;
    while(previous_value < last) {
        uint8_t p[BLE_ATT_MTU];
        int stride;
        int n = page(op, ATT_READ_TYPE, start, last, p, &stride);
        if(!n) break;
        if(n < 0) return n;
        for(int i = 2; i < n; i += stride) {
            uint16_t decl = get16(p + i), value = get16(p + i + 3);
            uint8_t props = p[i + 2];
            if(decl <= previous_value || value <= decl || value > last) return -EPROTO;
            /* A CCCD on the next characteristic must never be selected. */
            if(g->notify_handle && *notify_end == last) *notify_end = decl - 1;
            switch(uuid16(p + i + 5, stride - 5)) {
            case UUID_WRITE:
                if(g->write_handle) return -EPROTO;
                if(!(props & (PROP_WRITE_CMD | PROP_WRITE))) return -EOPNOTSUPP;
                g->write_handle = value;
                g->write_command = (props & PROP_WRITE_CMD) != 0;
                break;
            case UUID_NOTIFY:
                if(g->notify_handle) return -EPROTO;
                if(!(props & PROP_NOTIFY)) return -EOPNOTSUPP;
                g->notify_handle = value;
                break;
            }
            start = decl + 1;
            previous_value = value;
        }
    }
    return g->write_handle && g->notify_handle ? 0 : -ENOENT;
}

static int subscribe(const operation_t *op, uint16_t end)
{
    uint16_t previous = op->g->notify_handle;
    while(previous < end) {
        uint8_t p[BLE_ATT_MTU];
        int stride;
        int n = page(op, ATT_FIND_INFO, previous + 1, end, p, &stride);
        if(!n) break;
        if(n < 0) return n;
        uint16_t cccd = 0;
        for(int i = 2; i < n; i += stride) {
            uint16_t handle = get16(p + i);
            if(handle <= previous || handle > end) return -EPROTO;
            uint16_t uuid = uuid16(p + i + 2, stride - 2);
            if(uuid >= 0x2800 && uuid <= 0x2803) return -EPROTO;
            if(uuid == UUID_CCCD) {
                if(cccd) return -EPROTO;
                cccd = handle;
            }
            previous = handle;
        }
        if(cccd) {
            uint8_t enable[] = { ATT_WRITE, 0, 0, 1, 0 };
            put16(enable + 1, cccd);
            n = request(op, enable, sizeof(enable), p);
            if(n < 0) return n;
            return n == 1 ? 0 : -EPROTO;
        }
    }
    return -ENOENT;
}

int gatt_open(gatt_t *g, ble_t *b, bool (*cancel)(void))
{
    if(!g || !b) return -EINVAL;
    *g = (gatt_t){ .ble = b };
    operation_t op = { g, now_ms() + 5000, cancel };
    uint16_t first = 0, last = 0, end;
    int r = service(&op, &first, &last);
    if(!r) r = characteristics(&op, first, last, &end);
    if(!r) r = subscribe(&op, end);
    if(r < 0) *g = (gatt_t){0};
    return r;
}

int gatt_write(gatt_t *g, const uint8_t *data, size_t len)
{
    if(!g || !data || !len) return -EINVAL;
    if(!g->ble) return -ENOTCONN;
    if(len > GATT_VALUE_MAX) return -EMSGSIZE;
    uint8_t p[BLE_ATT_MTU] = { g->write_command ? ATT_WRITE_CMD : ATT_WRITE };
    put16(p + 1, g->write_handle);
    memcpy(p + 3, data, len);
    if(g->write_command) {
        int r = ble_send(g->ble, p, len + 3);
        return r < 0 ? r : 0;
    }
    operation_t op = { g, now_ms() + 300, NULL };
    uint8_t reply[BLE_ATT_MTU];
    int n = request(&op, p, len + 3, reply);
    if(n < 0) return n;
    return n == 1 ? 0 : -EPROTO;
}

int gatt_recv(gatt_t *g, uint8_t *data, int timeout_ms)
{
    if(!g || !data || timeout_ms < 0) return -EINVAL;
    if(!g->ble) return -ENOTCONN;
    if(!g->count) {
        operation_t op = { g, timeout_ms ? now_ms() + timeout_ms : 0, NULL };
        uint8_t p[BLE_ATT_MTU];
        int r = receive(&op, 0, p);
        if(r <= 0) return r;
    }
    int n = g->lengths[g->head];
    memcpy(data, g->pending[g->head], n);
    g->head = (g->head + 1) % GATT_QUEUE_SIZE;
    g->count--;
    return n;
}
