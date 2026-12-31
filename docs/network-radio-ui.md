# Network radio playback screen

The 320×170 screen follows the supplied device photo: a compact header, a large
station name, the station's catalogue category below it, playback status at the
lower left, and a numeric volume plus bar at the lower right. Three aligned hints
sit below a divider. Long station names scroll within the title area.

The home footer follows playback state: tap to play, stop, cancel a connection,
or retry a failure. Rotate adjusts volume and hold opens categories. Muted text
separates category, volume units and hints from the station name and volume value.
A thin line above the footer follows the actual debounced 0.5-second hold timer;
it clears on release or after the one-shot action, and stays hidden on station Back.
Category and station lists label their Back rows with an arrow and destination.
The category list also has an explicit Exit row. Both this row and the category
hold enqueue a stop before leaving for the receiver screen. Back preserves playback.
List hints follow the selected action, including removing an existing favourite.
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
for 16 playback, hold-feedback and browser states under
`firmware/build/radio-ui-preview/`, and checks glyph coverage, label bounds,
context-sensitive hints and hold/volume endpoints. It does not connect to a radio
stream or device. Playback previews use the actual single-station name, 中国之声;
the long-name case deliberately uses a longer test label.

The preview uses fixed sample state and colours. Device colours still follow the
selected theme. It does not replace checking the physical screen and knob.

## Title font

`firmware/main/lv_font_radio_28.c` is a 28px, 4bpp subset of Noto Sans CJK SC Regular
2.004, generated using `lv_font_conv` 1.5.3. Copyright and the SIL Open Font License
are in `Noto-CJK-LICENSE.txt`. The generated file's header records the conversion
arguments and character set; supply a local `NotoSansCJKsc-Regular.otf` to regenerate
it. LVGL's Montserrat 28 supplies fallback symbols. Compressed-font support must
be enabled in LVGL, as it is in both the device configuration and preview tool.

`lv_font_radio_14.c` and `lv_font_radio_16.c` supplement the existing small fonts
with the missing characters in the new hints and Back labels, using the same
Noto source and licence. Their fallbacks are `lv_font_cn_14` and `lv_font_cn_16`;
line height and baseline match those existing fonts to keep mixed text aligned.
