/* Exercise the production H4 code with a packet-based, deterministic fake
 * controller. This test never opens a device or uses the system clock. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int mock_open(const char *path, int flags);
static int mock_close(int fd);
static ssize_t mock_read(int fd, void *buf, size_t len);
static ssize_t mock_write(int fd, const void *buf, size_t len);
static int mock_time(clockid_t id, struct timespec *ts);
static int mock_sleep(const struct timespec *ts, struct timespec *rem);

#define open mock_open
#define close mock_close
#define read mock_read
#define write mock_write
#define clock_gettime mock_time
#define nanosleep mock_sleep
#include "../src/hci.c"

static struct {
    int ms, cancel_at, first, last, closes, stops, disconnects, cancels;
    int read_error, write_error, open_error, failed_command;
    bool no_connection, wrong_peer;
    uint8_t packets[32][H4_MAX], sent[H4_MAX];
    size_t sizes[32], sent_len;
} mock;

static const peer_t target = { 1, { 6, 5, 4, 3, 2, 1 } };
static const uint8_t done[] = { 4, 0x13, 5, 1, 0x23, 1, 1, 0 };
static const uint8_t lost[] = { 4, 0x05, 4, 0, 0x23, 1, 0x13 };

static void enqueue(const uint8_t *p, size_t len)
{
    assert(mock.last - mock.first < 32 && len <= H4_MAX);
    int index = mock.last++ % 32;
    memcpy(mock.packets[index], p, len);
    mock.sizes[index] = len;
}

static int mock_open(const char *path, int flags)
{
    assert(!strcmp(path, "/dev/epass-bmc-hci") && flags == (O_RDWR | O_CLOEXEC));
    if(mock.open_error) { errno = mock.open_error; return -1; }
    return 17;
}

static int mock_close(int fd)
{
    assert(fd == 17);
    ++mock.closes;
    return 0;
}

static int mock_time(clockid_t id, struct timespec *ts)
{
    assert(id == CLOCK_MONOTONIC);
    ts->tv_sec = mock.ms / 1000;
    ts->tv_nsec = mock.ms % 1000 * 1000000;
    return 0;
}

static int mock_sleep(const struct timespec *ts, struct timespec *rem)
{
    assert(!rem && ts->tv_nsec == 1000000);
    ++mock.ms;
    return 0;
}

static bool cancel(void)
{
    return mock.cancel_at && mock.ms >= mock.cancel_at;
}

static ssize_t mock_read(int fd, void *buf, size_t len)
{
    assert(fd == 17);
    if(mock.read_error || mock.first == mock.last) {
        errno = mock.read_error ? mock.read_error : EAGAIN;
        return -1;
    }
    int index = mock.first++ % 32;
    assert(len >= mock.sizes[index]);
    memcpy(buf, mock.packets[index], mock.sizes[index]);
    return (ssize_t)mock.sizes[index];
}

static void scan_reports(void)
{
    /* Duplicate across packets, same address bytes but different type,
     * an unrelated name and a truncated field inside an advertising PDU. */
    uint8_t reports[] = {
        4, 0x3e, 44, 2, 2,
        4, 1, 6,5,4,3,2,1, 11, 10,9,'4','7','L','1','2','1','0','0','0', 0xc0,
        0, 0, 6,5,4,3,2,1, 11, 10,9,'4','7','L','1','2','1','0','0','0', 0xc1
    };
    enqueue(reports, sizeof(reports));
    enqueue(reports, sizeof(reports));
    reports[7] = 9;
    reports[24] = '1';
    reports[28] = 9;
    reports[35] = 18;
    enqueue(reports, sizeof(reports));
}

static ssize_t mock_write(int fd, const void *buf, size_t len)
{
    assert(fd == 17);
    if(mock.write_error) { errno = mock.write_error; return -1; }
    const uint8_t *p = buf;
    if(p[0] == H4_ACL) {
        assert(len >= 9 && len <= sizeof(mock.sent) && get16(p + 1) == 0x123);
        assert(get16(p + 3) == len - 5 && get16(p + 5) == len - 9);
        memcpy(mock.sent, buf, len);
        mock.sent_len = len;
        return (ssize_t)len;
    }
    assert(p[0] == H4_CMD && len == 4u + p[3]);
    int op = get16(p + 1);
    if(op == LE_CREATE || op == DISCONNECT) {
        uint8_t status[] = { 4, 0x0f, 4, 0, 1, p[1], p[2] };
        enqueue(status, sizeof(status));
        if(op == LE_CREATE) {
            assert(len == 29 && p[9] == target.type && !memcmp(p + 10, target.addr, 6));
            uint8_t up[22] = { 4, 0x3e, 19, 1, 0, 0x23, 1, 0, 1, 6,5,4,3,2,1 };
            if(mock.wrong_peer) ++up[9];
            if(!mock.no_connection) enqueue(up, sizeof(up));
        } else {
            assert(len == 7 && get16(p + 4) == 0x123 && p[6] == 0x13);
            assert(mock.first + 1 == mock.last); /* Only Command Status remains. */
            ++mock.disconnects;
            enqueue(lost, sizeof(lost));
        }
    } else {
        uint8_t complete[] = { 4, 0x0e, 4, 1, p[1], p[2], 0, 27, 0, 1 };
        if(mock.failed_command == op) complete[6] = 0x0c;
        if(op == LE_READ_BUFFER) complete[2] = 7;
        enqueue(complete, 3u + complete[2]);
        if(op == LE_SCAN_PARAMS) assert(p[4] == 1);
        if(op == LE_SCAN_ENABLE) {
            if(p[4]) scan_reports();
            else ++mock.stops;
        }
        if(op == LE_CANCEL) ++mock.cancels;
    }
    return (ssize_t)len;
}

static void test_scan(void)
{
    memset(&mock, 0, sizeof(mock));
    ble_t b = {0};
    peer_t peers[2];
    assert(ble_open(&b, cancel) == 0 && b.credits == 1);
    assert(ble_open(&b, cancel) == -EBUSY);
    assert(ble_scan(&b, "47L121000", peers, 2, 40) == 2 && mock.ms == 40);
    assert(peers[0].type == 1 && !memcmp(peers[0].addr, target.addr, 6));
    assert(peers[1].type == 0 && !memcmp(peers[1].addr, target.addr, 6));
    assert(ble_scan(&b, "47L121000", peers, 1, 40) == -ENOSPC && mock.ms == 80);
    assert(ble_scan(&b, "47L12100", peers, 2, 40) == 0 && mock.ms == 120);
    assert(ble_idle(&b) == 0 && mock.ms == 120);
    mock.cancel_at = 126;
    assert(ble_scan(&b, "47L121000", peers, 2, 40) == -ECANCELED);
    assert(mock.stops == 4 && mock.ms == 126);
    mock.cancel_at = 0;
    mock.read_error = ESTALE;
    assert(ble_idle(&b) == -ESTALE);
    ble_close(&b);
    ble_close(&b);
    assert(mock.closes == 1);
}

static void test_failure(void)
{
    memset(&mock, 0, sizeof(mock));
    ble_t b = {0};
    mock.open_error = EACCES;
    assert(ble_open(&b, cancel) == -EACCES && !b.opened);
    mock.open_error = 0;
    mock.failed_command = LE_READ_BUFFER;
    assert(ble_open(&b, cancel) == -EIO && !b.opened && mock.closes == 1);
    mock.failed_command = 0;
    assert(!ble_open(&b, cancel));
    mock.no_connection = true;
    mock.cancel_at = 3;
    assert(ble_connect(&b, &target) == -ECANCELED && mock.cancels == 1);
    mock.cancel_at = 0;
    assert(ble_connect(&b, &target) == -ETIMEDOUT && mock.cancels == 2);
    mock.no_connection = false;
    mock.wrong_peer = true;
    assert(ble_connect(&b, &target) == -EPROTO && !b.connected);
    ble_close(&b);
    assert(mock.closes == 2);
}

static void test_link(void)
{
    memset(&mock, 0, sizeof(mock));
    ble_t b = {0};
    uint8_t att[BLE_ATT_MTU] = { 0x52, 1, 0 };
    assert(!ble_open(&b, cancel) && !ble_connect(&b, &target));
    assert(ble_idle(&b) == -EISCONN);
    assert(!ble_send(&b, att, sizeof(att)) && !b.credits);
    assert(mock.sent_len == 32 && get16(mock.sent + 7) == 4);
    assert(!memcmp(mock.sent + 9, att, sizeof(att)));
    const uint8_t a[] = { 2, 0x23,0x21, 6,0, 4,0,4,0, 0x1b,7 };
    const uint8_t c[] = { 2, 0x23,0x11, 2,0, 0,0x44 };
    enqueue(a, sizeof(a));
    enqueue(c, sizeof(c));
    enqueue(done, sizeof(done));
    assert(!ble_send(&b, att, 3));
    assert(ble_recv(&b, att, 0) == 4 && !memcmp(att, "\x1b\x07\x00\x44", 4));
    assert(!ble_recv(&b, att, 0) && mock.ms == 0);
    assert(!ble_recv(&b, att, 12) && mock.ms == 12);
    assert(ble_send(&b, att, 3) == -ETIMEDOUT && mock.ms == 12 + SEND_MS);
    mock.cancel_at = 1; /* Pending shutdown must not prevent a final write. */
    const uint8_t mtu[] = { 2, 0x23,0x21, 7,0, 3,0,4,0, 0x02,0xf7,0 };
    enqueue(mtu, sizeof(mtu));
    enqueue(done, sizeof(done));
    assert(!ble_recv(&b, att, 0) && !memcmp(mock.sent + 9, "\x03\x17\x00", 3));
    enqueue(done, sizeof(done));
    assert(!ble_send(&b, att, 3));
    enqueue(done, sizeof(done));
    ble_close(&b);
    assert(mock.disconnects == 1 && mock.closes == 1);
    mock.cancel_at = 0;
    assert(!ble_open(&b, NULL) && !ble_connect(&b, &target));
    enqueue(c, sizeof(c)); /* Orphan continuation. */
    assert(ble_recv(&b, att, 0) == -EPROTO);
    enqueue(lost, sizeof(lost));
    assert(ble_recv(&b, att, 0) == -ENOTCONN);
    assert(ble_send(&b, att, 3) == -ENOTCONN);
    ble_close(&b);
    assert(mock.disconnects == 1 && mock.closes == 2);
}

static void test_control(void)
{
    memset(&mock, 0, sizeof(mock));
    ble_t b = {0};
    uint8_t att[BLE_ATT_MTU] = {0};
    assert(!ble_open(&b, NULL) && !ble_connect(&b, &target));
    const uint8_t update[] = {
        2, 0x23,0x21, 16,0, 12,0,5,0, 0x12,0x42,8,0, 12,0,24,0,0,0,200,0
    };
    enqueue(update, sizeof(update));
    assert(!ble_recv(&b, att, 0));
    assert(get16(mock.sent + 7) == 5 && mock.sent_len == 15);
    assert(!memcmp(mock.sent + 9, "\x13\x42\x02\x00\x01\x00", 6));
    enqueue(done, sizeof(done));
    assert(!ble_recv(&b, att, 0));
    mock.write_error = EAGAIN;
    assert(ble_send(&b, att, 1) == -ETIMEDOUT && b.credits == 1);
    mock.write_error = 0;
    assert(!ble_send(&b, att, 1) && !b.credits);
    int before = mock.ms;
    ble_close(&b);
    assert(mock.ms - before == SEND_MS && mock.disconnects == 1);

    assert(!ble_open(&b, NULL) && !ble_connect(&b, &target));
    const uint8_t malformed[] = { 2, 0x23,0x21, 4,0, 24,0,4,0 };
    enqueue(malformed, sizeof(malformed));
    assert(ble_recv(&b, att, 0) == -EMSGSIZE);
    ble_close(&b);
    assert(mock.closes == 2);
}

int main(void)
{
    for(int i = 0; i < 3; ++i) {
        test_scan();
        test_failure();
        test_link();
        test_control();
    }
    puts("HCI scan, cancellation, connection, flow control and recovery passed");
    return 0;
}
