/* The D1s driver leases the C3 controller and transfers one complete H4
 * packet per syscall. There is no poll method. Even an empty RX renews the
 * five-second lease, so the worker must continue reading while idle. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "hci.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    H4_CMD = 1, H4_ACL = 2, H4_EVT = 4, H4_MAX = 259,
    DISCONNECT = 0x0406, SET_EVENT_MASK = 0x0c01, RESET = 0x0c03,
    LE_SET_MASK = 0x2001, LE_READ_BUFFER = 0x2002, LE_SCAN_PARAMS = 0x200b,
    LE_SCAN_ENABLE = 0x200c, LE_CREATE = 0x200d, LE_CANCEL = 0x200e,
    CID_ATT = 4, CID_SIGNAL = 5, CID_SMP = 6,
    CMD_MS = 1000, CONNECT_MS = 5000, SEND_MS = 60, CLOSE_MS = 250
};

static uint16_t get16(const uint8_t *p)
{
    return p[0] | (uint16_t)p[1] << 8;
}

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = value;
    p[1] = value >> 8;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static bool cancelled(const ble_t *b)
{
    return !b->connected && b->cancel && b->cancel();
}

static int h4_transfer(ble_t *b, uint8_t *packet, size_t tx_len, int64_t until)
{
    for(;;) {
        if(cancelled(b)) return -ECANCELED;
        ssize_t n = tx_len ? write(b->fd, packet, tx_len) : read(b->fd, packet, H4_MAX);
        if(n >= 0) {
            if(tx_len) return n == (ssize_t)tx_len ? 0 : -EIO;
            if(n >= 3 && packet[0] == H4_EVT && n == 3 + packet[2]) {
                if(packet[1] == 0x10 || packet[1] == 0x1a) return -EIO;
                if(packet[1] == 0x05 && n == 7 && !packet[3] &&
                   b->connected && get16(packet + 4) == b->handle) {
                    b->connected = false;
                    return -ENOTCONN;
                }
                return (int)n;
            }
            if(n >= 5 && packet[0] == H4_ACL && n == 5 + get16(packet + 3))
                return (int)n;
            return n ? -EPROTO : -EPIPE;
        }
        if(errno != EAGAIN && errno != EINTR) return -errno;
        if(now_ms() >= until) return tx_len ? -ETIMEDOUT : 0;
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
    }
}

/* Command Complete and Command Status have different opcode/status offsets.
 * Only one command is outstanding. Scanning reports can precede Scan Disable. */
static int command(ble_t *b, uint16_t opcode, const uint8_t *params, size_t len,
                   int64_t until)
{
    uint8_t p[H4_MAX] = { H4_CMD };
    put16(p + 1, opcode);
    p[3] = len;
    if(len) memcpy(p + 4, params, len);
    int rc = h4_transfer(b, p, len + 4, until);
    if(rc < 0) return rc;
    do {
        int n = h4_transfer(b, p, 0, until);
        if(n <= 0) return n ? n : -ETIMEDOUT;
        if(p[0] != H4_EVT) continue;
        if(p[1] == 0x0f && n == 7 && get16(p + 5) == opcode) {
            if(p[3]) return -EIO;
            if(opcode == LE_CREATE || opcode == DISCONNECT) return 0;
        }
        if(p[1] != 0x0e || n < 7 || get16(p + 4) != opcode) continue;
        if(p[6]) return -EIO;
        if(opcode == LE_READ_BUFFER) {
            if(n != 10 || get16(p + 7) < 4 + BLE_ATT_MTU || !p[9]) return -EPROTO;
            b->max_credits = b->credits = p[9];
        }
        return 0;
    } while(now_ms() < until);
    return -ETIMEDOUT;
}

int ble_open(ble_t *b, bool (*cancel)(void))
{
    if(b->opened) return -EBUSY;
    if(cancel && cancel()) return -ECANCELED;
    int fd = open("/dev/epass-bmc-hci", O_RDWR | O_CLOEXEC);
    if(fd < 0) return -errno;
    *b = (ble_t){ .fd = fd, .opened = true, .cancel = cancel };

    /* Disconnection, hardware error, overflow, LE Meta. Use legacy active
     * scanning and the corresponding LE connection and report subevents. */
    const uint8_t events[8] = { 0x10, 0x80, 0, 2, 0, 0, 0, 0x20 };
    const uint8_t le_events[8] = { 0x07 };
    int rc = command(b, RESET, NULL, 0, now_ms() + CMD_MS);
    if(!rc) rc = command(b, SET_EVENT_MASK, events, 8, now_ms() + CMD_MS);
    if(!rc) rc = command(b, LE_SET_MASK, le_events, 8, now_ms() + CMD_MS);
    if(!rc) rc = command(b, LE_READ_BUFFER, NULL, 0, now_ms() + CMD_MS);
    if(rc) ble_close(b);
    return rc;
}

static bool matches_name(const uint8_t *data, size_t len, const char *name)
{
    size_t wanted = strlen(name);
    while(len) {
        size_t size = *data++;
        --len;
        if(!size || size > len) break;
        if(data[0] == 0x09 && size == wanted + 1 && !memcmp(data + 1, name, wanted))
            return true;
        data += size;
        len -= size;
    }
    return false;
}

/* Each report includes its own address, data length and trailing RSSI.
 * Scan responses carry the complete local name on many peripherals. */
static int collect_reports(const uint8_t *p, size_t len, const char *name,
                           peer_t *peers, int count, int capacity)
{
    if(len < 5 || p[0] != H4_EVT || p[1] != 0x3e || p[3] != 2) return count;
    unsigned reports = p[4];
    p += 5;
    len -= 5;
    for(unsigned i = 0; i < reports; ++i) {
        if(len < 10 || len < 10u + p[8]) return -EPROTO;
        size_t report_size = 10u + p[8];
        if((p[0] == 0 || p[0] == 1 || p[0] == 4) && p[1] <= 1 &&
           matches_name(p + 9, p[8], name)) {
            int j = 0;
            while(j < count && (peers[j].type != p[1] ||
                                memcmp(peers[j].addr, p + 2, 6))) ++j;
            if(j == count) {
                if(count == capacity) return -ENOSPC;
                peers[j].type = p[1];
                memcpy(peers[j].addr, p + 2, 6);
                ++count;
            }
        }
        len -= report_size;
        p += report_size;
    }
    return count;
}

int ble_scan(ble_t *b, const char *name, peer_t *peers, int capacity, int timeout_ms)
{
    if(!b->opened) return -EBADF;
    if(b->connected) return -EISCONN;
    if(!name || !*name || !peers || capacity <= 0 || timeout_ms <= 0) return -EINVAL;
    const uint8_t params[] = { 1, 0x30, 0, 0x30, 0, 0, 0 };
    const uint8_t enable[] = { 1, 0 }, disable[] = { 0, 0 };
    int rc = command(b, LE_SCAN_PARAMS, params, sizeof(params), now_ms() + CMD_MS);
    if(rc) return rc;
    rc = command(b, LE_SCAN_ENABLE, enable, sizeof(enable), now_ms() + CMD_MS);
    if(rc) return rc;

    int64_t until = now_ms() + timeout_ms;
    int count = 0;
    while(now_ms() < until) {
        uint8_t p[H4_MAX];
        int n = h4_transfer(b, p, 0, until);
        if(n < 0) { count = n; break; }
        if(!n) break;
        if(count >= 0) count = collect_reports(p, n, name, peers, count, capacity);
    }
    /* Stop even on cancellation. If the controller is gone close() also
     * releases the lease and the BMC performs its own controller reset. */
    bool (*cancel)(void) = b->cancel;
    b->cancel = NULL;
    rc = command(b, LE_SCAN_ENABLE, disable, sizeof(disable), now_ms() + CLOSE_MS);
    b->cancel = cancel;
    return count < 0 || !rc ? count : rc;
}

int ble_idle(ble_t *b)
{
    if(!b->opened) return -EBADF;
    if(b->connected) return -EISCONN;
    uint8_t p[H4_MAX];
    int n = h4_transfer(b, p, 0, now_ms());
    return n < 0 ? n : 0;
}

int ble_connect(ble_t *b, const peer_t *peer)
{
    if(!b->opened) return -EBADF;
    if(b->connected) return -EISCONN;
    if(!peer || peer->type > 1) return -EINVAL;
    /* Scan continuously, use the controller public address, request
     * 15-30 ms connection intervals, no latency and 2 s supervision. */
    uint8_t params[25] = {
        0x60, 0, 0x60, 0, 0, peer->type, 0, 0, 0, 0, 0, 0, 0,
        12, 0, 24, 0, 0, 0, 200, 0, 0, 0, 0, 0
    };
    memcpy(params + 6, peer->addr, 6);
    int rc = command(b, LE_CREATE, params, sizeof(params), now_ms() + CMD_MS);
    if(rc) return rc;

    int64_t until = now_ms() + CONNECT_MS;
    rc = -ETIMEDOUT;
    while(now_ms() < until) {
        uint8_t p[H4_MAX];
        int n = h4_transfer(b, p, 0, until);
        if(n <= 0) { if(n) rc = n; break; }
        if(n < 5 || p[0] != H4_EVT || p[1] != 0x3e || (p[3] != 1 && p[3] != 10))
            continue;
        if(p[4]) return -ECONNREFUSED;
        if(n != (p[3] == 1 ? 22 : 34) || p[7] != 0 || p[8] != peer->type ||
           memcmp(p + 9, peer->addr, 6)) return -EPROTO;
        b->handle = get16(p + 5);
        b->connected = true;
        b->used = b->count = b->head = b->reply_len = 0;
        b->credits = b->max_credits;
        return 0;
    }
    bool (*cancel)(void) = b->cancel;
    b->cancel = NULL;
    (void)command(b, LE_CANCEL, NULL, 0, now_ms() + CLOSE_MS);
    b->cancel = cancel;
    return rc;
}

static int send_acl(ble_t *b, uint16_t cid, const uint8_t *data, size_t len,
                    int64_t until)
{
    uint8_t p[9 + BLE_ATT_MTU] = { H4_ACL };
    /* PB=0 for the first non-flushable host-to-controller LE fragment.
     * The minimum controller payload of 27 fits the entire ATT MTU. */
    put16(p + 1, b->handle);
    put16(p + 3, 4 + len);
    put16(p + 5, len);
    put16(p + 7, cid);
    memcpy(p + 9, data, len);
    int rc = h4_transfer(b, p, 9 + len, until);
    if(!rc) --b->credits;
    return rc;
}

static int flush_reply(ble_t *b, int64_t until)
{
    if(!b->reply_len || !b->credits) return 0;
    int rc = send_acl(b, b->reply_cid, b->reply, b->reply_len, until);
    if(!rc) b->reply_len = 0;
    return rc;
}

static int queue_pdu(ble_t *b, uint16_t cid, const uint8_t *data, size_t len)
{
    if(!len) return -EPROTO;
    if(cid == CID_ATT && data[0] != 0x02) {
        unsigned slots = sizeof(b->lengths);
        if(b->count == slots) return -ENOBUFS;
        unsigned index = (b->head + b->count++) % slots;
        b->lengths[index] = len;
        memcpy(b->pending[index], data, len);
        return 0;
    }

    /* Do not recurse into the receive loop if all ACL credits are in use.
     * A pending control reply gets the next available credit. */
    if(b->reply_len) return -ENOBUFS;
    b->reply_cid = cid;
    if(cid == CID_ATT) {
        if(len != 3) return -EPROTO;
        b->reply[0] = 0x03;
        put16(b->reply + 1, BLE_ATT_MTU);
        b->reply_len = 3;
    } else if(cid == CID_SIGNAL) {
        if(len < 4 || len != 4u + get16(data + 2) || !data[1]) return -EPROTO;
        if(data[0] == 0x01 || data[0] == 0x13) return 0;
        /* Retain our selected interval; reject other unsupported commands. */
        bool update = data[0] == 0x12 && len == 12;
        b->reply[0] = update ? 0x13 : 0x01;
        b->reply[1] = data[1];
        put16(b->reply + 2, 2);
        put16(b->reply + 4, update ? 1 : 0);
        b->reply_len = 6;
    } else if(cid == CID_SMP && (data[0] == 0x01 || data[0] == 0x0b)) {
        /* This client only supports unpaired peripherals. */
        b->reply[0] = 0x05;
        b->reply[1] = 0x05;
        b->reply_len = 2;
    }
    return 0;
}

static int receive_acl(ble_t *b, const uint8_t *p, size_t n)
{
    uint16_t header = get16(p + 1);
    if((header & 0x0fff) != b->handle) return 0;
    unsigned pb = (header >> 12) & 3;
    if(pb == 3 || (pb == 1) != (b->used != 0)) return -EPROTO;
    if(n == 5 || n - 5 > sizeof(b->frag) - b->used) return -EMSGSIZE;
    memcpy(b->frag + b->used, p + 5, n - 5);
    b->used += n - 5;
    if(b->used < 4) return 0;
    size_t len = get16(b->frag);
    if(len > BLE_ATT_MTU || b->used > 4 + len) return -EMSGSIZE;
    if(b->used < 4 + len) return 0;
    b->used = 0;
    return queue_pdu(b, get16(b->frag + 2), b->frag + 4, len);
}

/* Process one packet, including events that arrive while waiting to send. */
static int pump(ble_t *b, int64_t until)
{
    uint8_t p[H4_MAX];
    int n = h4_transfer(b, p, 0, until);
    if(n <= 0) return n;
    if(p[0] == H4_ACL) {
        int rc = receive_acl(b, p, n);
        if(rc) return rc;
    } else if(p[1] == 0x13) {
        /* HCI Number Of Completed Packets contains (handle, count) pairs. */
        if(n < 4 || n != 4 + 4 * p[3]) return -EPROTO;
        for(int i = 4; i < n; i += 4) {
            if(get16(p + i) != b->handle) continue;
            unsigned done = get16(p + i + 2);
            if(done > b->max_credits - b->credits) return -EPROTO;
            b->credits += done;
        }
    }
    return 1;
}

int ble_send(ble_t *b, const uint8_t *att, size_t len)
{
    if(!b->connected) return -ENOTCONN;
    if(!att || !len || len > BLE_ATT_MTU) return -EINVAL;
    int64_t until = now_ms() + SEND_MS;
    do {
        int rc = flush_reply(b, until);
        if(rc) return rc;
        if(b->credits) return send_acl(b, CID_ATT, att, len, until);
        rc = pump(b, until);
        if(rc <= 0) return rc ? rc : -ETIMEDOUT;
    } while(now_ms() < until);
    return -ETIMEDOUT;
}

int ble_recv(ble_t *b, uint8_t *att, int timeout_ms)
{
    if(!b->connected) return -ENOTCONN;
    if(!att || timeout_ms < 0) return -EINVAL;
    int64_t until = now_ms() + timeout_ms;
    /* A zero-timeout call still drains a bounded batch of queued events so
     * a completion event does not hide a notification immediately behind it. */
    for(unsigned i = 0;; ++i) {
        int rc = flush_reply(b, until);
        if(rc && rc != -ETIMEDOUT) return rc;
        if(b->count) {
            int length = b->lengths[b->head];
            memcpy(att, b->pending[b->head], length);
            b->head = (b->head + 1) % sizeof(b->lengths);
            --b->count;
            return length;
        }
        if(timeout_ms ? i && now_ms() >= until : i >= 20) return 0;
        rc = pump(b, until);
        if(rc <= 0) return rc;
    }
}

void ble_close(ble_t *b)
{
    if(!b->opened) return;
    int64_t until = now_ms() + CLOSE_MS;
    /* A successful Write Command only means the C3 accepted the packet.
     * Give the last ACL packet time to leave before Disconnect flushes the
     * controller queue. Completed packets are not an application-level ACK. */
    int64_t drain = now_ms() + SEND_MS;
    while(b->connected && b->credits < b->max_credits && now_ms() < drain) {
        if(pump(b, drain) <= 0) break;
    }
    if(b->connected) {
        uint8_t params[3] = { 0, 0, 0x13 };
        put16(params, b->handle);
        int rc = command(b, DISCONNECT, params, sizeof(params), until);
        while(!rc && b->connected && now_ms() < until) {
            uint8_t p[H4_MAX];
            if(h4_transfer(b, p, 0, until) <= 0) break;
        }
    }
    close(b->fd);
    *b = (ble_t){0};
}
