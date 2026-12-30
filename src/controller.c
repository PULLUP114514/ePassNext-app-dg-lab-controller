#define _POSIX_C_SOURCE 200809L
#include "controller.h"
#include "gatt.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/resource.h>
#include <time.h>

enum { MAX_PEERS = 8, UI_TIMEOUT_MS = 750 };

/* Only the worker touches the radio. Never hold the UI mutex across I/O. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t worker;
static bool running, quit;
static int64_t last_tick;
static view_t view;
static peer_t peers[MAX_PEERS];
static coyote_t channel;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static void sleep_ms(int ms)
{
    nanosleep(&(struct timespec){ .tv_nsec = ms * 1000000L }, NULL);
}

static bool cancelled(void)
{
    pthread_mutex_lock(&lock);
    bool done = quit;
    pthread_mutex_unlock(&lock);
    return done;
}

static void phase(phase_t value)
{
    pthread_mutex_lock(&lock);
    if(view.phase == CONTROL && value != CONTROL) view.menu = false;
    view.phase = value;
    pthread_mutex_unlock(&lock);
}

void controller_menu(const view_t *visible)
{
    pthread_mutex_lock(&lock);
    if(!quit && visible->phase == view.phase && visible->menu == view.menu) {
        view.menu = !view.menu;
        view.cursor = view.phase == CONTROL ? MENU_CHANNEL : MENU_RETURN;
    }
    pthread_mutex_unlock(&lock);
}

static void menu_input(const view_t *visible, int step)
{
    if(step) {
        int first = view.phase == CONTROL ? MENU_CHANNEL : MENU_RETURN;
        int count = MENU_COUNT - first;
        view.cursor = first + (view.cursor - first + count - step) % count;
        return;
    }
    if(visible->cursor != view.cursor) return;
    if(view.cursor == MENU_EXIT) {
        quit = true;
        return;
    }
    if(view.cursor == MENU_RETURN) {
        view.menu = false;
        return;
    }
    if(view.phase != CONTROL) return;
    if(view.cursor == MENU_STOP) {
        coyote_stop(&channel);
        view.menu = false;
        return;
    }
    if(visible->channel_b != view.channel_b) return;
    if(view.cursor == MENU_CHANNEL) {
        view.channel_b = !view.channel_b;
    } else if(view.cursor == MENU_WAVE && visible->ready && !visible->target &&
              visible->squeeze == channel.ch[view.channel_b].squeeze) {
        coyote_wave(&channel, view.channel_b, !visible->squeeze);
    }
}

bool controller_input(const view_t *visible, int step)
{
    pthread_mutex_lock(&lock);
    if(!quit && visible->phase == view.phase && visible->menu == view.menu) {
        if(view.menu) menu_input(visible, step);
        else switch(visible->phase) {
        case FAILED:
            if(!step && running) view = (view_t){ .phase = SCANNING };
            break;
        case CHOOSE:
            if(step) {
                view.index = (view.index + step + view.count) % view.count;
                view.peer = peers[view.index];
            } else view.phase = CONNECTING;
            break;
        case CONTROL: {
            if(visible->channel_b != view.channel_b) break;
            coyote_channel_t *ch = &channel.ch[view.channel_b];
            if(!ch->target && (!visible->ready || visible->target ||
                               visible->squeeze != ch->squeeze)) break;
            if(step && !visible->target) break;
            if(step) coyote_step(&channel, view.channel_b, step);
            else coyote_toggle(&channel, view.channel_b, now_ms());
            break;
        }
        default: break;
        }
    }
    bool exiting = quit;
    pthread_mutex_unlock(&lock);
    return exiting;
}

view_t controller_view(void)
{
    pthread_mutex_lock(&lock);
    last_tick = now_ms();
    view_t result = view;
    if(view.phase == CONTROL) {
        const coyote_channel_t *ch = &channel.ch[view.channel_b];
        const coyote_channel_t *other = &channel.ch[!view.channel_b];
        result.actual = ch->actual;
        result.target = ch->target;
        result.ready = channel.ready;
        result.squeeze = ch->squeeze;
        result.other_actual = other->actual;
        result.other_target = other->target;
        result.other_squeeze = other->squeeze;
        if(ch->target) result.elapsed = (last_tick - ch->started) / 1000;
    }
    pthread_mutex_unlock(&lock);
    return result;
}

static int select_peer(ble_t *b, peer_t *selected)
{
    int n = ble_scan(b, "47L121000", peers, MAX_PEERS, 3000);
    if(n <= 0) return n < 0 ? n : -ENODEV;
    pthread_mutex_lock(&lock);
    view = (view_t){ .phase = CHOOSE, .count = n, .peer = peers[0],
                     .menu = view.menu, .cursor = view.cursor };
    pthread_mutex_unlock(&lock);
    int64_t poll = 0;
    while(!cancelled()) {
        pthread_mutex_lock(&lock);
        bool chosen = view.phase == CONNECTING;
        if(chosen) *selected = view.peer;
        pthread_mutex_unlock(&lock);
        if(chosen) return 0;
        if(now_ms() >= poll) {
            int rc = ble_idle(b);
            if(rc) return rc;
            poll = now_ms() + 500;
        }
        sleep_ms(20);
    }
    return -ECANCELED;
}

/* Even after a missing/malformed B1, try a fresh absolute zero and wait for
 * its own acknowledgement. A write completion is not a strength report. */
static int shutdown_output(gatt_t *g)
{
    uint8_t frame[B0_SIZE], msg[GATT_VALUE_MAX];
    pthread_mutex_lock(&lock);
    coyote_t stop = channel;
    pthread_mutex_unlock(&lock);
    coyote_stop(&stop);
    coyote_frame(&stop, now_ms(), frame);
    int rc = gatt_write(g, frame, sizeof(frame));
    if(rc) return rc;
    while(now_ms() < stop.deadline) {
        int n = gatt_recv(g, msg, 20);
        if(n < 0) return n;
        if(n == 4 && msg[0] == 0xb1 && msg[1] == stop.pending && !msg[2] && !msg[3])
            return 0;
    }
    return -ETIMEDOUT;
}

static int control(gatt_t *g, const peer_t *peer)
{
    uint8_t frame[B0_SIZE], msg[GATT_VALUE_MAX];
    pthread_mutex_lock(&lock);
    coyote_init(&channel, peer->addr);
    view.phase = SYNCING;
    pthread_mutex_unlock(&lock);
    int rc = gatt_write(g, limits, sizeof(limits));
    if(rc) return rc;

    while(!cancelled()) {
        int n = gatt_recv(g, msg, 0);
        if(n < 0) return n;
        pthread_mutex_lock(&lock);
        int64_t now = now_ms();
        if(coyote_active(&channel) && now - last_tick >= UI_TIMEOUT_MS) rc = -ETIME;
        else if(channel.pending && now >= channel.deadline) rc = -ETIMEDOUT;
        else if(n) rc = coyote_notify(&channel, msg, (size_t)n);
        if(!rc && channel.ready) view.phase = CONTROL;
        int len = rc || quit ? 0 : coyote_frame(&channel, now, frame);
        bool active = coyote_active(&channel) || channel.pending;
        pthread_mutex_unlock(&lock);
        if(rc || len < 0) return rc ? rc : len;
        if(len) {
            rc = gatt_write(g, frame, (size_t)len);
            if(rc) return rc;
        }
        if(!n) sleep_ms(active ? 4 : 12);
    }
    return 0;
}

static int session(ble_t *b, const char **message)
{
    peer_t selected;
    gatt_t g;
    int rc = ble_open(b, cancelled);
    if(rc) {
        *message = rc == -ENOENT ? "系统缺少蓝牙接口" : "蓝牙忙或未启用";
        return rc;
    }
    rc = select_peer(b, &selected);
    if(rc) {
        *message = rc == -ENODEV ? "未找到郊狼 V3" : "蓝牙扫描失败";
        return rc;
    }
    *message = "无法连接设备";
    rc = ble_connect(b, &selected);
    if(rc) return rc;
    phase(DISCOVERING);
    *message = "无法订阅设备通知";
    rc = gatt_open(&g, b, cancelled);
    if(rc || cancelled()) return rc;
    rc = control(&g, &selected);
    phase(SYNCING);
    int stop = b->connected ? shutdown_output(&g) : -ENOTCONN;
    fprintf(stderr, "dglab: control=%d final_zero=%d\n", rc, stop);
    *message = stop ? "未确认归零，请关闭主机" :
               rc == -ETIMEDOUT ? "强度回执超时，已归零" :
               rc == -ETIME ? "控制周期超时，已归零" : "控制中断，已归零";
    return rc ? rc : stop;
}

static void *run(void *unused)
{
    (void)unused;
    /* Linux nice values are thread-local. Prefer radio deadlines over
     * rendering, without requiring real-time scheduling privileges. */
    (void)setpriority(PRIO_PROCESS, 0, -5);
    while(!cancelled()) {
        ble_t b = {0};
        const char *message = NULL;
        int rc = session(&b, &message);
        ble_close(&b);
        if(cancelled()) break;
        fprintf(stderr, "dglab: %s (%d)\n", message, rc);
        pthread_mutex_lock(&lock);
        view = (view_t){ .phase = FAILED, .error = rc, .message = message,
                         .menu = view.menu, .cursor = view.cursor };
        pthread_mutex_unlock(&lock);
        for(;;) {
            pthread_mutex_lock(&lock);
            bool wait = !quit && view.phase == FAILED;
            pthread_mutex_unlock(&lock);
            if(!wait) break;
            sleep_ms(30);
        }
    }
    return NULL;
}

void controller_start(void)
{
    last_tick = now_ms();
    int rc = pthread_create(&worker, NULL, run, NULL);
    running = !rc;
    if(rc) view = (view_t){ .phase = FAILED, .error = -rc, .message = "无法启动蓝牙线程" };
}

void controller_exit(void)
{
    pthread_mutex_lock(&lock);
    quit = true;
    pthread_mutex_unlock(&lock);
    if(running) pthread_join(worker, NULL);
}
