/* Exercise real UI snapshots and input handling without starting the radio. */
#include "../src/controller.c"
#include <assert.h>

static void confirm(int a, int b)
{
    uint8_t frame[B0_SIZE];
    int64_t at = channel.stopping ? now_ms() : channel.next_frame;
    assert(coyote_frame(&channel, at, frame) == B0_SIZE);
    assert((frame[1] & 15) == 15 && frame[2] == a && frame[3] == b);
    if(!a) assert(frame[11] == 101);
    if(!b) assert(frame[19] == 101);
    uint8_t ack[] = {0xb1, frame[1] >> 4, a, b};
    assert(!coyote_notify(&channel, ack, sizeof(ack)));
}

static view_t input(int step)
{
    view_t v = controller_view();
    controller_input(&v, step);
    return controller_view();
}

static view_t side(void)
{
    view_t v = controller_view();
    controller_menu(&v);
    return controller_view();
}

static uint8_t zero_seq;

int gatt_write(gatt_t *g, const uint8_t *frame, size_t len)
{
    (void)g;
    assert(len == B0_SIZE && frame[0] == 0xb0 && (frame[1] & 15) == 15);
    assert(!frame[2] && !frame[3] && frame[11] == 101 && frame[19] == 101);
    zero_seq = frame[1] >> 4;
    return 0;
}

int gatt_recv(gatt_t *g, uint8_t *msg, int timeout_ms)
{
    (void)g;
    (void)timeout_ms;
    assert(zero_seq);
    msg[0] = 0xb1;
    msg[1] = zero_seq;
    msg[2] = msg[3] = 0;
    return 4;
}

static void offline_menus(void)
{
    const phase_t phases[] = {SCANNING, CHOOSE, CONNECTING, DISCOVERING, SYNCING, FAILED};
    for(size_t i = 0; i < sizeof(phases) / sizeof(phases[0]); ++i) {
        view = (view_t){ .phase = phases[i] };
        view_t back = side();
        assert(back.menu && back.cursor == MENU_RETURN);
        assert(input(-1).cursor == MENU_EXIT);
        assert(!controller_input(&back, 0) && !cancelled());
        assert(input(-1).cursor == MENU_RETURN);
        assert(!input(0).menu && !cancelled());
        assert(side().menu);
        view_t leave = input(1);
        assert(leave.cursor == MENU_EXIT && controller_input(&leave, 0));
        assert(cancelled());
        quit = false;
    }
    view = (view_t){0};
}

int main(void)
{
    offline_menus();
    coyote_init(&channel, (uint8_t[6]){0});
    confirm(0, 0);
    view.phase = CONTROL;
    view_t off = input(-1);
    assert(off.ready && !off.channel_b && off.squeeze && !off.target && !off.menu);
    assert(input(0).target == 1);
    controller_input(&off, 1);
    confirm(1, 0);
    assert(input(1).target == 2);
    confirm(2, 0);

    view_t front = controller_view();
    view_t menu = side();
    assert(menu.menu && menu.cursor == MENU_CHANNEL && menu.actual == 2);
    controller_input(&front, 0);
    assert(controller_view().target == 2);
    view_t b = input(0);
    assert(b.channel_b && !b.target && b.other_actual == 2);
    controller_input(&menu, 0);
    assert(controller_view().channel_b);
    assert(input(-1).cursor == MENU_WAVE);
    controller_input(&b, 0);
    assert(controller_view().squeeze);
    view_t preset = input(0);
    assert(!preset.squeeze && preset.other_squeeze && preset.other_target == 2);
    b = side();
    assert(!b.menu && b.channel_b && !b.squeeze && !b.target);
    controller_input(&preset, 0);
    controller_input(&front, 0);
    assert(!controller_view().target && controller_view().other_target == 2);

    assert(input(0).target == 1);
    confirm(2, 1);
    assert(input(1).target == 2);
    confirm(2, 2);
    assert(side().menu);
    assert(input(-1).cursor == MENU_WAVE);
    assert(!input(0).squeeze);
    assert(input(1).cursor == MENU_CHANNEL);
    view_t a = input(0);
    assert(!a.channel_b && a.squeeze && a.other_actual == 2);
    assert(input(1).cursor == MENU_EXIT);
    assert(input(1).cursor == MENU_RETURN);
    assert(!input(0).menu);
    view_t active = controller_view();
    assert(!input(0).ready);
    confirm(0, 2);
    controller_input(&active, 0);
    assert(!controller_view().target && controller_view().other_target == 2);
    assert(input(0).target == 1);
    confirm(1, 2);

    assert(side().menu);
    assert(input(-1).cursor == MENU_WAVE);
    assert(input(-1).cursor == MENU_STOP);
    view_t waiting = input(0);
    assert(!waiting.menu && !waiting.ready && !waiting.target && !waiting.other_target);
    confirm(0, 0);
    controller_input(&waiting, 0);
    assert(!coyote_active(&channel));
    assert(input(0).target == 1);
    confirm(1, 0);
    assert(side().menu && input(0).channel_b && !side().menu);
    assert(input(0).target == 1);
    confirm(1, 1);
    assert(side().menu);
    view_t leave = input(1);
    assert(leave.cursor == MENU_EXIT && controller_input(&leave, 0));
    assert(cancelled());
    gatt_t g = {0};
    assert(!shutdown_output(&g) && zero_seq);
    puts("Menus, stale gestures, dual controls, stop-all and exit zero OK");
}
