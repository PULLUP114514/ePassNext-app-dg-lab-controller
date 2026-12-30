#include "controller.h"
#include "menu.h"

#include <epass/app.h>
#include <errno.h>
#include <lvgl.h>
#include <media_platform.h>
#include <stdio.h>
#include <string.h>

enum {
    BG = 0x0e151c, PANEL = 0x19242c, LINE = 0x29363f, INK = 0xf1f6f5,
    DIM = 0xa1b2bd, MINT = 0x63edc2, WARM = 0xffba71, ALERT = 0xff876e,
    SEGMENTS = 20, SIDE_HOLD_MS = 600
};

static lv_obj_t *layer, *status, *title, *value, *detail, *notice, *tap, *swipe;
static lv_obj_t *bars[SEGMENTS], *indicator, *other_panel;
static view_t shown = { .phase = FAILED, .index = -1 };

static lv_obj_t *block(int x, int y, int w, int h, int radius, int color)
{
    lv_obj_t *obj = lv_obj_create(layer);
    lv_obj_remove_style_all(obj);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *label(int x, int y, int w, int px, int color, const char *text)
{
    lv_obj_t *obj = lv_label_create(layer);
    lv_obj_set_width(obj, w);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(obj, epass_font(px), 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(obj, text);
    lv_obj_align(obj, LV_ALIGN_LEFT_MID, x, y - 640);
    return obj;
}

static void update_label(lv_obj_t *obj, const char *text)
{
    if(strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static void poll_keys(hal_input_t *input)
{
    static uint32_t pressed_at;
    static bool side_down, ignore_touch;
    hal_input_event_t ev;
    for(int i = 0; i < 32 && hal_input_next_event(input, &ev); ++i) {
        if(ev.repeat) continue;
        if(!ev.from_slider) {
            if(ev.key != HAL_KEY_CANCEL) continue;
            if(ev.pressed) {
                side_down = true;
                pressed_at = lv_tick_get();
            } else if(side_down) {
                side_down = false;
                if(lv_tick_get() - pressed_at < SIDE_HOLD_MS) {
                    controller_menu(&shown);
                    ignore_touch = true;
                }
            }
            continue;
        }
        if(!ev.pressed || ignore_touch || side_down) continue;
        if(ev.key == HAL_KEY_CONFIRM && controller_input(&shown, 0)) {
            epass_exit();
            return;
        }
        if(ev.key == HAL_KEY_UP) controller_input(&shown, 1);
        if(ev.key == HAL_KEY_DOWN) controller_input(&shown, -1);
    }
    if(ignore_touch) {
        int position;
        unsigned progress;
        ignore_touch = hal_input_slider_feedback(input, &position, &progress);
    }
}

static int segment_color(view_t v, int index)
{
    int base = index * LEVEL_LIMIT / SEGMENTS;
    return base < v.actual ? MINT : base < v.target ? WARM : LINE;
}

static void tick(void)
{
    hal_input_t *input = &epass_platform()->input;
    poll_keys(input);
    if(!epass_running()) return;
    view_t v = controller_view();
    if(v.menu) menu_touch(input);
    if(!hal_input_has_slider(input) && (v.target || v.other_target)) {
        epass_fail();
        return;
    }
    if(v.phase == shown.phase && v.index == shown.index && v.ready == shown.ready &&
       v.actual == shown.actual && v.target == shown.target && v.squeeze == shown.squeeze &&
       v.other_actual == shown.other_actual && v.other_target == shown.other_target &&
       v.other_squeeze == shown.other_squeeze && v.channel_b == shown.channel_b &&
       v.cursor == shown.cursor && v.menu == shown.menu &&
       v.elapsed == shown.elapsed && v.error == shown.error) return;
    input->slider_step = v.phase == CONTROL && !v.menu && v.target ? 80 : 0;
    if(v.menu != shown.menu) menu_visible(v.menu);
    if(v.menu) {
        if(!shown.menu || v.phase != shown.phase || v.cursor != shown.cursor || v.channel_b != shown.channel_b ||
           v.squeeze != shown.squeeze || v.ready != shown.ready || v.target != shown.target ||
           v.actual != shown.actual || v.other_actual != shown.other_actual) menu_draw(&v, &shown);
        shown = v;
        return;
    }
    const char *state = "搜索中", *headline = "郊狼 V3", *number = "···";
    const char *info = "47L121000", *note = "", *action = "", *move = "机身键菜单";
    char addr[32], heading[96], level[16], feedback[96], other[96], settings[128];
    int color = WARM, size = 80;
    switch(v.phase) {
    case SCANNING: break;
    case CHOOSE: {
        const uint8_t *a = v.peer.addr;
        snprintf(addr, sizeof(addr), "%02X:%02X:%02X:%02X:%02X:%02X",
                 a[5], a[4], a[3], a[2], a[1], a[0]);
        snprintf(heading, sizeof(heading), "选择设备    %d / %d", v.index + 1, v.count);
        state = "待确认";
        headline = heading;
        number = "47L121000";
        info = addr;
        snprintf(settings, sizeof(settings), "连接将保存 A / B 上限 %d，平衡参数 0", LEVEL_LIMIT);
        note = settings;
        action = "轻触连接";
        if(v.count > 1) move = "上下选择    ·    机身键菜单";
        break;
    }
    case CONNECTING: case DISCOVERING: case SYNCING:
        state = "连接中";
        info = v.phase == CONNECTING ? "正在连接" :
               v.phase == DISCOVERING ? "正在订阅" : "正在归零";
        break;
    case CONTROL: {
        bool active = v.target != 0;
        color = v.ready ? MINT : WARM;
        state = v.ready ? "已连接" : "归零中";
        snprintf(heading, sizeof(heading), "%c 通道    ·    %s",
                 v.channel_b ? 'B' : 'A', v.squeeze ? "挤压" : "原档");
        headline = heading;
        size = 196;
        snprintf(level, sizeof(level), "%d", v.actual);
        number = level;
        if(active && v.target != v.actual)
            snprintf(feedback, sizeof(feedback), "目标  %d", v.target);
        else if(active)
            snprintf(feedback, sizeof(feedback), "已开启    ·    %02d:%02d:%02d",
                     v.elapsed / 3600, v.elapsed / 60 % 60, v.elapsed % 60);
        info = active ? feedback : v.actual ? "正在归零" : "已关闭";
        char other_state[32];
        if(v.other_target) snprintf(other_state, sizeof(other_state), "已开启  %d", v.other_actual);
        else snprintf(other_state, sizeof(other_state), "%s", v.other_actual ? "归零中" : "已关闭");
        snprintf(other, sizeof(other), "%c 通道     ·     %s     ·     %s",
                 v.channel_b ? 'A' : 'B', v.other_squeeze ? "挤压" : "原档", other_state);
        note = other;
        action = active ? "轻触关闭" : v.ready ? "轻触开启" : "等待确认";
        if(active) move = "滑动调节    ·    机身键菜单";
        break;
    }
    case FAILED:
        state = "未连接";
        color = ALERT;
        number = "—";
        info = v.message;
        if(v.error == -EBUSY || v.error == -EACCES) note = "请断开手机连接并关闭飞行模式";
        action = "轻触重新搜索";
        break;
    }
    if(shown.menu || v.phase != shown.phase || v.ready != shown.ready || shown.index < 0) {
        lv_obj_set_style_bg_color(indicator, lv_color_hex(color), 0);
        lv_obj_set_style_text_color(status, lv_color_hex(color), 0);
        lv_obj_set_style_text_font(value, epass_font(size), 0);
        lv_obj_set_flag(other_panel, LV_OBJ_FLAG_HIDDEN, v.phase != CONTROL);
        for(int i = 0; i < SEGMENTS; ++i)
            lv_obj_set_flag(bars[i], LV_OBJ_FLAG_HIDDEN, v.phase != CONTROL);
    }
    if(shown.menu || !!v.target != !!shown.target)
        lv_obj_set_style_text_color(value, lv_color_hex(v.target ? MINT : INK), 0);
    if(shown.menu || !!v.other_target != !!shown.other_target)
        lv_obj_set_style_text_color(notice, lv_color_hex(v.other_target ? MINT : DIM), 0);
    update_label(status, state);
    update_label(title, headline);
    update_label(value, number);
    update_label(detail, info);
    update_label(notice, note);
    update_label(tap, action);
    update_label(swipe, move);
    for(int i = 0; i < SEGMENTS; ++i) {
        int fill = segment_color(v, i);
        if(shown.menu || fill != segment_color(shown, i))
            lv_obj_set_style_bg_color(bars[i], lv_color_hex(fill), 0);
    }
    shown = v;
}

static void create(void)
{
    hal_input_t *input = &epass_platform()->input;
    hal_input_destroy(input);
    hal_input_init_with_side_button(input);
    input->suppress_scroll_after_hold = true;
    if(!hal_input_has_slider(input)) {
        epass_fail();
        return;
    }
    layer = lv_screen_active();
    lv_obj_set_style_bg_color(layer, lv_color_hex(BG), 0);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_SCROLLABLE);
    const int pulse[] = { 14, 34, 58, 24, 42, 14 };
    for(int i = 0; i < 6; ++i) block(48 + i * 11, 88 - pulse[i]/2, 6, pulse[i], 3, MINT);
    label(128, 86, 220, 38, INK, "郊狼控制器");
    indicator = block(519, 80, 16, 16, 8, WARM);
    status = label(540, 86, 140, 32, WARM, "");
    block(48, 164, 624, 2, 0, LINE);
    title = label(24, 270, 672, 46, INK, "");
    value = label(20, 448, 680, 80, INK, "");
    detail = label(20, 616, 680, 36, DIM, "");
    for(int i = 0; i < SEGMENTS; ++i)
        bars[i] = block(53 + i * 31, 696, 25, 18, 4, LINE);
    other_panel = block(48, 770, 624, 116, 18, PANEL);
    notice = label(24, 828, 672, 32, DIM, "");
    block(48, 953, 624, 2, 0, LINE);
    tap = label(20, 1040, 680, 44, INK, "");
    swipe = label(20, 1142, 680, 32, DIM, "");
    menu_create(layer);
    controller_start();
    tick();
}

int main(int argc, char **argv)
{
    return epass_run(argc, argv, &(epass_app_t){
        .on_create = create, .on_tick = tick,
        .on_destroy = controller_exit, .manual_input = true, .slider_only = true
    });
}
