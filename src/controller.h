#pragma once

#include "coyote.h"
#include "hci.h"

typedef enum {
    SCANNING, CHOOSE, CONNECTING, DISCOVERING, SYNCING, CONTROL, FAILED
} phase_t;

enum { MENU_CHANNEL, MENU_WAVE, MENU_STOP, MENU_RETURN, MENU_EXIT, MENU_COUNT };

typedef struct {
    phase_t phase;
    peer_t peer;
    int index, count, error;
    const char *message;
    int actual, target, elapsed;
    int other_actual, other_target;
    bool ready, squeeze, other_squeeze, channel_b, menu;
    int cursor;
} view_t;

void controller_start(void);
void controller_exit(void);
void controller_menu(const view_t *visible);
/* Zero is a tap. Return true when the user confirms Exit. */
bool controller_input(const view_t *visible, int step);
view_t controller_view(void);
