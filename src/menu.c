#include "menu.h"

#include <epass/app.h>
#include <media_ui.h>
#include <stdio.h>
#include <string.h>

enum { LIST_X = 304, LIST_Y = 224, ROW_W = 392, ROW_H = 96, STEP = 100 };

static media_ui_t theme;
static lv_obj_t *page, *focus, *brief, *heading, *hint, *counter, *levels, *state;
static lv_obj_t *channel, *wave;
static struct {
    lv_obj_t *box, *number;
} rows[MENU_COUNT];

static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h, lv_color_t color)
{
    lv_obj_t *box = media_panel(parent, color);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_size(box, w, h);
    return box;
}

static lv_obj_t *text(lv_obj_t *parent, int x, int cy, int w, int px,
                      lv_color_t color, const char *caption)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, w);
    const lv_font_t *font = epass_font(px);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, caption);
    lv_obj_set_pos(label, x, cy - font->line_height / 2 - px / 16);
    return label;
}

static void update(lv_obj_t *label, const char *caption)
{
    if(strcmp(lv_label_get_text(label), caption)) lv_label_set_text(label, caption);
}

void menu_create(lv_obj_t *screen)
{
    media_ui_palette(&theme, 720);
    bool light = lv_color_eq(theme.text, theme.on_accent);
    lv_color_t base = light ? theme.bg : lv_color_hex(0x0e151c);
    lv_color_t surface = light ? theme.surface : lv_color_hex(0x19242c);
    page = panel(screen, 0, 0, 720, 1280, base);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    text(page, 36, 52, 264, 42, theme.text, "控制菜单");
    levels = text(page, 36, 110, 278, 30, theme.accent, "");
    state = text(page, 450, 80, 222, 32, theme.text, "");
    lv_obj_set_style_text_align(state, LV_TEXT_ALIGN_RIGHT, 0);
    panel(page, 36, 164, 648, 2, theme.neutral);

    const char *names[MENU_COUNT] = {"通道", "波形", "全部关闭", "返回", "退出"};
    for(int i = 0; i < MENU_COUNT; ++i) {
        lv_obj_t *box = panel(page, LIST_X, LIST_Y + i * STEP, ROW_W, ROW_H, surface);
        rows[i].box = box;
        lv_obj_set_style_bg_color(box, light ? theme.accent : theme.surface, LV_STATE_CHECKED);
        rows[i].number = text(box, 24, 48, 54, 26, theme.muted, "");
        text(box, 84, 48, 244, 40, theme.text, names[i]);
    }
    channel = text(rows[MENU_CHANNEL].box, 240, 48, 120, 32, theme.text, "");
    wave = text(rows[MENU_WAVE].box, 240, 48, 120, 32, theme.text, "");
    lv_obj_set_style_text_align(channel, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_align(wave, LV_TEXT_ALIGN_RIGHT, 0);

    focus = panel(page, LIST_X, LIST_Y, ROW_W, ROW_H, theme.accent);
    lv_obj_set_style_bg_opa(focus, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(focus, 4, 0);
    lv_obj_set_style_border_color(focus, light ? theme.text : theme.accent, 0);

    brief = panel(page, LIST_X, 784, ROW_W, 244, theme.surface);
    lv_obj_set_style_border_width(brief, 2, 0);
    lv_obj_set_style_border_color(brief, theme.neutral, 0);
    heading = text(brief, 30, 38, 324, 40, theme.text, "");
    hint = text(brief, 30, 100, 324, 32, theme.text, "");
    counter = text(brief, 30, 200, 324, 26, theme.text, "");
    lv_obj_set_style_text_align(counter, LV_TEXT_ALIGN_RIGHT, 0);
    media_touch_init(&theme, page, 720, theme.touch);
}

static void move_focus(void *obj, int32_t y)
{
    lv_obj_set_y(obj, y);
}

void menu_visible(bool visible)
{
    if(!visible) lv_anim_delete(focus, move_focus);
    media_visible(page, visible);
}

void menu_touch(const hal_input_t *input)
{
    media_touch_update(&theme, input);
}

static void select_row(int cursor, int first, bool animate)
{
    int y = LIST_Y + (cursor - first) * STEP;
    lv_anim_delete(focus, move_focus);
    if(animate) {
        lv_anim_t anim;
        lv_anim_init(&anim);
        lv_anim_set_var(&anim, focus);
        lv_anim_set_exec_cb(&anim, move_focus);
        lv_anim_set_values(&anim, lv_obj_get_y(focus), y);
        lv_anim_set_duration(&anim, 120);
        lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
        lv_anim_start(&anim);
    } else lv_obj_set_y(focus, y);

    for(int i = first; i < MENU_COUNT; ++i)
        lv_obj_set_state(rows[i].box, LV_STATE_CHECKED, i == cursor);
    lv_label_set_text_fmt(counter, "%02d / %02d", cursor - first + 1, MENU_COUNT - first);
}

void menu_draw(const view_t *v, const view_t *previous)
{
    bool connected = v->phase == CONTROL;
    int first = connected ? MENU_CHANNEL : MENU_RETURN;
    bool layout = !previous->menu || connected != (previous->phase == CONTROL);
    if(layout) {
        for(int i = 0; i < MENU_COUNT; ++i) {
            media_visible(rows[i].box, i >= first);
            if(i < first) continue;
            lv_obj_set_y(rows[i].box, LIST_Y + (i - first) * STEP);
            lv_label_set_text_fmt(rows[i].number, "%02d", i - first + 1);
        }
        lv_obj_set_y(brief, 784 - STEP * first);
    }
    if(layout || previous->cursor != v->cursor) select_row(v->cursor, first, !layout);

    char values[48] = "";
    if(connected) {
        snprintf(values, sizeof(values), "A  %d     B  %d",
                 v->channel_b ? v->other_actual : v->actual,
                 v->channel_b ? v->actual : v->other_actual);
        update(channel, v->channel_b ? "B" : "A");
        update(wave, v->squeeze ? "挤压" : "原档");
    }
    update(levels, values);
    static const char *const phases[] = {
        [SCANNING] = "搜索中", [CHOOSE] = "待确认", [CONNECTING] = "连接中",
        [DISCOVERING] = "连接中", [SYNCING] = "归零中", [CONTROL] = "已连接", [FAILED] = "未连接"
    };
    update(state, connected && !v->ready ? "归零中" : phases[v->phase]);
    static const char *const titles[] = {"切换通道", "切换波形", "全部关闭", "返回", "退出应用"};
    const char *notes[] = {
        v->channel_b ? "轻触切换到 A 通道" : "轻触切换到 B 通道",
        v->target ? (v->channel_b ? "请先关闭 B 通道" : "请先关闭 A 通道") :
                    (v->squeeze ? "轻触切换到原档" : "轻触切换到挤压"),
        "双路归零", "关闭控制菜单", connected ? "双路归零并断开" : "轻触确认退出"
    };
    update(heading, titles[v->cursor]);
    update(hint, connected && !v->ready && v->cursor == MENU_WAVE ? "正在归零" : notes[v->cursor]);
}
