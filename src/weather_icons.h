#pragma once

#include "lvgl.h"

/**
 * Draw a weather icon on a 48x48 canvas based on WMO weather code.
 * Canvas must already have a buffer set (48x48 LV_IMG_CF_TRUE_COLOR).
 */
// bg_opa below LV_OPA_COVER needs an ARGB8888 canvas (transparent icon).
void weather_icon_draw(lv_obj_t *canvas, int weather_code, lv_color_t background = lv_color_hex(0x16213E), lv_opa_t bg_opa = LV_OPA_COVER);
