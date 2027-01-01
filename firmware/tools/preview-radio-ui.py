#!/usr/bin/env python3
"""Render the production radio home with the project's LVGL and fonts on a host.

No device or audio/network input is used. Requires CMake and a C/C++ compiler.
Run: python3 firmware/tools/preview-radio-ui.py
"""
from pathlib import Path
import os
import struct
import subprocess
import zlib

FIRMWARE = Path(__file__).resolve().parents[1]
OUT = FIRMWARE / "build/radio-ui-preview"


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


def png(path, rgb, width=320, height=170):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    rows = b"".join(b"\0" + rgb[y * width * 3:(y + 1) * width * 3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


PREAMBLE = r'''
#include "lvgl.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#define PANEL_W 320
#define PANEL_H 170
#define TOP_H 24
#define UI_MENU_ROWS 5
extern "C" const lv_font_t lv_font_cn_14, lv_font_cn_16, lv_font_cn_20, lv_font_radio_28;
extern "C" const lv_font_t lv_font_radio_14, lv_font_radio_16;
static lv_color_t g_bg, g_text, g_accent, g_muted;
static unsigned volume = 10;
static bool muted = false, favorite = false;
static bool categoryMode = true, active = true;
static int category = -1, cursor = 0;
bool netRadioCategoryMode() { return categoryMode; }
int netRadioSelectedCategory() { return category; }
int netRadioCategoryCursor() { return cursor; }
int netRadioCategorySelection() { return cursor < 0 ? -1 : 0; }
int radioCategoryCount() { return 3; }
int radioStationCount() { return 1; }
// Device rows pass -1, 0, 1 -> all, favourites, recent.
int radioCategoryStationCount(int c) {
  if(c == 0) return favorite ? 1 : 0;
  return 1;
}
int radioCategoryStationAt(int, int) { return 0; }
const char *radioCategoryName(int c) {
  return c == 0 ? "收藏" : c == 1 ? "最近" : "全部";
}
const char *radioStationName(int) { return "中国之声"; }
bool radioActive() { return active; }
enum RadioPlayState { RADIO_STOPPED, RADIO_CONNECTING, RADIO_PLAYING, RADIO_ERROR };
bool radioMuted() { return muted; }
bool radioStationFavorite(int) { return favorite; }
const char *radioStreamTitle() { return ""; }
static unsigned char pixels[320 * 170 * 3], draw[320 * 170 * 3];
static void flush(lv_display_t *d, const lv_area_t *area, uint8_t *data) {
  for(int y = area->y1; y <= area->y2; ++y)
    for(int x = area->x1; x <= area->x2; ++x) {
      auto *dst = pixels + (y * 320 + x) * 3;
      dst[0] = data[2]; dst[1] = data[1]; dst[2] = data[0]; data += 3;
    }
  lv_display_flush_ready(d);
}
'''

MAIN = r'''
static void checkLabel(lv_obj_t *obj, bool scrolls = false) {
  lv_area_t bounds;
  lv_obj_get_coords(obj, &bounds);
  assert(bounds.x1 >= 0 && bounds.y1 >= 0 && bounds.x2 < PANEL_W && bounds.y2 < PANEL_H);
  const auto *font = lv_obj_get_style_text_font(obj, LV_PART_MAIN);
  lv_point_t text;
  lv_text_get_size(&text, lv_label_get_text(obj), font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  // Verify every codepoint resolves to an actual glyph (including fallbacks).
  const unsigned char *ptr = (const unsigned char *)lv_label_get_text(obj);
  while(*ptr) {
    uint32_t cp = *ptr++;
    int continuation = cp < 0x80 ? 0 : (cp < 0xe0 ? 1 : (cp < 0xf0 ? 2 : 3));
    if(continuation) cp &= (1u << (6 - continuation)) - 1;
    while(continuation--) cp = (cp << 6) | (*ptr++ & 0x3f);
    lv_font_glyph_dsc_t glyph = {};
    if(!lv_font_get_glyph_dsc(font, &glyph, cp, 0) || glyph.is_placeholder) {
      fprintf(stderr, "Missing glyph U+%04X in %s\n", cp, lv_label_get_text(obj));
      assert(false);
    }
  }
  assert(text.y <= lv_obj_get_height(obj));
  if(!scrolls) assert(text.x <= lv_obj_get_width(obj));
}
static void saveFrame(lv_display_t *display, const char *name) {
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(display);
  auto filename = std::string(name) + ".rgb";
  FILE *f = fopen(filename.c_str(), "wb"); assert(f);
  assert(fwrite(pixels, 1, sizeof(pixels), f) == sizeof(pixels)); fclose(f);
}
int main() {
  lv_init();
  auto *display = lv_display_create(PANEL_W, PANEL_H);
  lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB888);
  lv_display_set_buffers(display, draw, nullptr, sizeof(draw), LV_DISPLAY_RENDER_MODE_FULL);
  lv_display_set_flush_cb(display, flush);
  g_bg = lv_color_hex(0x080d10); g_text = lv_color_hex(0xf4f7f6);
  g_accent = lv_color_hex(0xb9dcec); g_muted = lv_color_hex(0xa6b8bf);
  auto *screen = lv_screen_active();
  lv_obj_remove_style_all(screen);
  lv_obj_set_style_bg_color(screen, g_bg, 0);
  lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
  auto *heading = mkLabel(screen, &lv_font_cn_14, g_accent);
  lv_label_set_text(heading, "网络电台");
  lv_obj_set_pos(heading, 6, 5);
  auto *icons = mkLabel(screen, &lv_font_cn_16, g_muted);
  lv_label_set_text(icons, LV_SYMBOL_WIFI "  " LV_SYMBOL_BATTERY_FULL);
  lv_obj_align(icons, LV_ALIGN_TOP_RIGHT, -6, 4);
  s_radioPage = lv_obj_create(screen);
  lv_obj_remove_style_all(s_radioPage);
  lv_obj_set_size(s_radioPage, PANEL_W, PANEL_H - TOP_H);
  lv_obj_set_pos(s_radioPage, 0, TOP_H);
  lv_obj_clear_flag(s_radioPage, LV_OBJ_FLAG_SCROLLABLE);
  uiRadioHomeBuild();
  uiRadioListBuild();
  uiRadioListVisible(false);
  uiRadioHoldBuild();
  struct Scenario { const char *file; RadioPlayState state; unsigned vol; bool mute; const char *name; };
  Scenario cases[] = {
    {"playing", RADIO_PLAYING, 10, false, "中国之声"},
    {"stopped", RADIO_STOPPED, 0, false, "中国之声"},
    {"connecting", RADIO_CONNECTING, 63, false, "中国之声"},
    {"error", RADIO_ERROR, 10, false, "中国之声"},
    {"muted", RADIO_PLAYING, 10, true, "中国之声"},
    {"long-name", RADIO_PLAYING, 63, false, "中国香港/台湾 国际电台 音乐之声"},
  };
  for(auto &test : cases) {
    volume = test.vol; muted = test.mute;
    uiRadioHomeUpdate(0, test.state, test.name);
    const char *expected = test.state == RADIO_ERROR ? "短按 重试" :
      test.state == RADIO_CONNECTING ? "短按 取消" :
      test.state == RADIO_PLAYING ? "短按 停止" : "短按 播放";
    assert(strcmp(lv_label_get_text(s_radioHint[1]), expected) == 0);
    lv_obj_update_layout(screen);
    checkLabel(s_radioStation, true);
    checkLabel(s_radioTitle); checkLabel(s_radioStatus);
    checkLabel(s_radioVol); checkLabel(s_radioVolValue); checkLabel(s_radioVolMax);
    for(auto *hint : s_radioHint) checkLabel(hint);
    assert(lv_obj_get_width(s_radioBarFill) == int((volume * 92 + 31) / 63));
    saveFrame(display, test.file);
  }
  uiRadioHomeUpdate(0, RADIO_STOPPED, "中国之声");
  uiRadioHoldUpdate(50);
  lv_obj_update_layout(screen);
  assert(lv_obj_get_width(s_radioHold) == 152 && !lv_obj_has_flag(s_radioHold, LV_OBJ_FLAG_HIDDEN));
  saveFrame(display, "hold-half");
  uiRadioHoldUpdate(0);
  assert(lv_obj_has_flag(s_radioHold, LV_OBJ_FLAG_HIDDEN));
  uiRadioHomeVisible(false);
  struct ListCase { const char *file; bool categories; int category, cursor; bool fav, playing; const char *hint; };
  ListCase lists[] = {
    {"categories", true, -1, 0, false, false, "旋转 选择  短按 打开  长按 退出"},
    {"category-back", true, -2, 0, false, false, "短按 返回播放页  长按 退出"},
    {"category-exit", true, 2, 0, false, false, "短按 退出网络电台"},
    {"station-back", false, -1, -1, false, false, "旋转 选择  短按 返回筛选"},
    {"empty-favorites", false, 0, -1, false, false, "旋转 选择  短按 返回筛选"},
    {"station", false, -1, 0, false, false, "旋转 选择  短按 播放  长按 收藏"},
    {"station-playing", false, -1, 0, false, true, "短按 返回播放页  长按 收藏"},
    {"favorite-playing", false, 0, 0, true, true, "短按 返回播放页  长按 取消收藏"},
    {"favorite-stopped", false, 0, 0, true, false, "短按 播放  长按 取消收藏"},
  };
  for(auto &test : lists) {
    categoryMode = test.categories; category = test.category; cursor = test.cursor;
    favorite = test.fav; active = test.playing;
    uiRadioListVisible(true);
    uiRadioListUpdate(active ? 0 : -1);
    lv_obj_update_layout(screen);
    checkLabel(s_radioListTitle); checkLabel(s_radioListHint);
    assert(strcmp(lv_label_get_text(s_radioListHint), test.hint) == 0);
    for(auto *row : s_radioRow)
      if(!lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN)) checkLabel(row);
    saveFrame(display, test.file);
  }
  puts("16 LVGL states rendered; glyphs, text bounds, dynamic hints and hold/volume endpoints passed");
}
'''


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    ui = (FIRMWARE / "main/Ui.cpp").read_text()
    widgets = ui[ui.index("static lv_obj_t *s_radioPage"):ui.index("// Instruments:")]
    code = PREAMBLE + widgets + "\n" + "\n".join(block(ui, marker) for marker in (
        "static lv_obj_t *mkLabel(", "static void uiRadioHomeBuild()", "static void uiRadioHomeUpdate(", "static void uiRadioListBuild()",
        "static void uiRadioListUpdate(", "static void uiRadioHoldBuild()", "static void uiRadioHoldUpdate(",
        "static void uiRadioHomeVisible(", "static void uiRadioListVisible(")) + MAIN
    (OUT / "preview.cpp").write_text(code)
    (OUT / "lv_conf.h").write_text('''#pragma once
#define LV_CONF_H
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888
#define LV_USE_OS LV_OS_NONE
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_USE_FONT_COMPRESSED 1
#define LV_USE_LOG 0
''')
    (OUT / "CMakeLists.txt").write_text(f'''cmake_minimum_required(VERSION 3.16)
project(radio_preview LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(LV_BUILD_CONF_PATH "{OUT / 'lv_conf.h'}" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
set(LV_FETCH_DEPENDENCIES OFF CACHE BOOL "" FORCE)
add_subdirectory("{FIRMWARE / 'managed_components/lvgl__lvgl'}" lvgl)
add_executable(preview preview.cpp
  "{FIRMWARE / 'main/lv_font_cn_14.c'}" "{FIRMWARE / 'main/lv_font_cn_16.c'}"
  "{FIRMWARE / 'main/lv_font_cn_20.c'}" "{FIRMWARE / 'main/lv_font_radio_28.c'}"
  "{FIRMWARE / 'main/lv_font_radio_14.c'}" "{FIRMWARE / 'main/lv_font_radio_16.c'}")
target_link_libraries(preview PRIVATE lvgl::lvgl)
target_compile_options(preview PRIVATE -UNDEBUG)
''')
    cmake = os.environ.get("CMAKE", "cmake")
    subprocess.run([cmake, "-S", str(OUT), "-B", str(OUT / "host-build")], check=True)
    subprocess.run([cmake, "--build", str(OUT / "host-build"), "-j", "4"], check=True)
    subprocess.run([str(OUT / "host-build/preview")], cwd=OUT, check=True)
    for path in OUT.glob("*.rgb"):
        png(path.with_suffix(".png"), path.read_bytes())
    print("Previews:", OUT)


if __name__ == "__main__":
    main()
