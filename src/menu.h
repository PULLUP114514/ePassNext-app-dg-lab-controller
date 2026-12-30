#pragma once

#include "controller.h"
#include <hal_input.h>
#include <lvgl.h>

void menu_create(lv_obj_t *screen);
void menu_visible(bool visible);
void menu_touch(const hal_input_t *input);
void menu_draw(const view_t *v, const view_t *previous);
