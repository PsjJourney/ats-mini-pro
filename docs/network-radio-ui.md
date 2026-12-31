# Network radio playback screen

The 320×170 screen follows the supplied device photo: a compact header, a large
station name, the station's catalogue category below it, playback status at the
lower left, and a numeric volume plus bar at the lower right. Three aligned hints
sit below a divider. Long station names scroll within the title area.

The hints describe the existing controls: rotate for volume, tap to play/stop,
and hold for categories. Category and station lists retain their Back rows.
The header shows Wi-Fi and battery icons on this page; the clock and numerical
battery voltage remain available on the other screens.

`Radio.cpp::radioStationCategoryName()` supplies the category of the displayed
station, independently of the currently selected browser category. The playback
page displays this category instead of stream-title metadata.

## Rendering a preview

Run `python3 firmware/tools/preview-radio-ui.py` from the repository root, with
CMake and a C/C++ compiler available. `CMAKE` can specify an alternate CMake binary.
The tool extracts the production widget creation and update functions and builds
them against the same local LVGL source and fonts as the firmware. It writes PNGs
for six playback states under `firmware/build/radio-ui-preview/`, and checks label
bounds and volume endpoints. It does not connect to a radio stream or device.

The preview uses fixed sample state and colours. Device colours still follow the
selected theme. It does not replace checking the physical screen and knob.

## Title font

`firmware/main/lv_font_radio_28.c` is a 28px, 4bpp subset of Noto Sans CJK SC Regular
2.004, generated using `lv_font_conv` 1.5.3. Copyright and the SIL Open Font License
are in `Noto-CJK-LICENSE.txt`. The generated file's header records the conversion
arguments and character set; supply a local `NotoSansCJKsc-Regular.otf` to regenerate
it. LVGL's Montserrat 28 supplies fallback symbols. Compressed-font support must
be enabled in LVGL, as it is in both the device configuration and preview tool.
