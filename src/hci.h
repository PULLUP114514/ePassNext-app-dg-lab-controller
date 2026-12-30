#ifndef DG_LAB_HCI_H
#define DG_LAB_HCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { BLE_ATT_MTU = 23 };

typedef struct {
    uint8_t type, addr[6];  /* Public or random, in HCI wire order. */
} peer_t;

/* Zero-initialize and use from a single worker. The queue preserves ATT
 * notifications while waiting for the controller to return ACL credits. */
typedef struct {
    int fd;
    bool opened, connected;
    bool (*cancel)(void);
    uint16_t handle;
    unsigned credits, max_credits;
    uint8_t frag[4 + BLE_ATT_MTU];
    size_t used;
    uint8_t pending[8][BLE_ATT_MTU], lengths[8];
    unsigned head, count;
    uint8_t reply[6], reply_len;
    uint16_t reply_cid;
} ble_t;

/* Errors are negative errno values. Cancellation applies through connection
 * setup only, so shutdown writes remain possible after a user requests exit. */
int ble_open(ble_t *b, bool (*cancel)(void));
int ble_scan(ble_t *b, const char *name, peer_t *peers, int capacity, int timeout_ms);
/* Renew the idle lease while waiting for device selection after a scan. */
int ble_idle(ble_t *b);
int ble_connect(ble_t *b, const peer_t *peer);
int ble_send(ble_t *b, const uint8_t *att, size_t len);
/* att must hold BLE_ATT_MTU bytes. A zero timeout polls without sleeping. */
int ble_recv(ble_t *b, uint8_t *att, int timeout_ms);
void ble_close(ble_t *b);

#endif
