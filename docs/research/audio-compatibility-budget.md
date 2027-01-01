# 网络音频库兼容性与资源预算核对

核对日期：2026-12-29。范围：当前项目本地构建与 ESP32-audioI2S **3.4.0**，不是整体 yoRadio 移植评估。硬件可播放性已由用户确认，见[前期可行性记录](network-radio-feasibility.md)。

## 结论

当前框架具备接入该音频后端的条件：修正库内一处未初始化变量后，9 个音频源文件均通过当前工具链编译，并与现有固件完整链接成功。尚需适配组件 CMake，不能直接把上游目录放入 components 就视为集成完成。

测试镜像为 **2,746,992 字节（2.620 MiB）**，现有单个 3 MiB OTA 槽剩余 **398,736 字节（389.39 KiB，12.68%）**。当前无需扩大应用分区，但这些余量还要容纳播放控制、界面、台单及后续功能。

内部内存是更需要实测的约束：静态 D/IRAM 用量增加约 10.25 KiB，运行时 I2S DMA 数据缓冲另需 32 KiB，另有驱动、网络与解码开销。音频主要固定 PSRAM 缓冲约 808 KiB。**编译和链接通过不等于已验证运行时内存充足或播放稳定。**

## 当前版本与配置

| 项目 | 本地核对结果 | 依据 |
|---|---|---|
| ESP-IDF | 5.3.6 | `firmware/build/project_description.json`、实际编译参数 `IDF_VER` |
| Arduino ESP32 | 3.3.13 | `firmware/managed_components/espressif__arduino-esp32/cores/esp32/esp_arduino_version.h` |
| 主组件声明 | IDF `>=5.3,<5.6`；Arduino `^3.3.5` | `firmware/main/idf_component.yml` |
| 目标 | ESP32-S3，双核，CPU 默认 80 MHz | `firmware/sdkconfig` |
| PSRAM | 已启用，Octal、80 MHz，纳入 malloc | `firmware/sdkconfig`；实际容量与启动结果仍需实机日志确认 |
| 分配策略 | 小于 16 KiB 的 malloc 优先内部内存；内部保留池 32 KiB；允许 Wi-Fi/LwIP 使用 PSRAM | `CONFIG_SPIRAM_MALLOC_*` 等配置 |
| LVGL | 内置分配池 64 KiB；显示双缓冲放入 PSRAM | `CONFIG_LV_MEM_SIZE`、`firmware/main/Ui.cpp` |

这里的 32 KiB 内部保留池不是为音频独占，也不代表运行时一定还能分配 32 KiB DMA 内存。

## 音频库兼容性

采用与用户参考 BIN 中路径一致的官方 **3.4.0 标签源码**，不是追随最新版。源码来源：`https://github.com/schreibfaul1/ESP32-audioI2S/tree/3.4.0`。

该版本使用标准 I2S 驱动 `driver/i2s_std.h`；当前 IDF 5.3.6 已提供所用接口。本次编译、链接未发现这些 I2S API 与 Arduino 3.3.13 的符号冲突。库要求的 Arduino 3.x、PSRAM、多核目标条件与本地配置相符。

发现两项适配要求：

1. 上游 `CMakeLists.txt` 使用 `Arduino` 组件名，并包含 `REQUIRES "ESP32-audioI2S"` 自引用式声明。当前项目应编写自己的组件包装，显式声明 Arduino、`esp_driver_i2s`、`wear_levelling` 等实际依赖；Arduino 名称参照本项目组件使用的 `arduino-esp32` / 管理组件名称解析。该 CMake 包装尚未实施或验证。
2. `src/Audio.cpp` 的 `Audio::computeAudioTime()` 中，局部变量可能在未赋值时进入歌词时间判断，触发当前编译参数下的 `-Werror=maybe-uninitialized`。本次仅在临时源码副本应用以下修正，再编译通过：

```diff
-    float audioCurrentTime;
+    float audioCurrentTime = static_cast<float>(m_audioCurrentTime);
```

这项修正给尚未重新计算的时间值提供当前播放时间作为初值；没有通过新增关闭警告的参数绕过错误。上游其余非致命警告仍存在，不能称为零警告构建。

现阶段没有为了音频而升级 IDF 的必要。当前 Arduino 在 IDF < 5.4 时仍使用旧 I2C 驱动分支（`esp32-hal-i2c.c`），保留现有版本也可减少 SI4732 通路随框架升级发生变化的范围。

## 编译和链接验证方法

- 复用 `firmware/build/compile_commands.json` 中主程序的真实目标、头文件、sdkconfig、C++23、优化及警告参数；移除与音频文件无关的 TFT 强制包含，补上音频、I2S 和 wear_levelling 头文件路径。
- 使用现有 Xtensa GCC 13.2.0 工具链编译 Audio、MP3、AAC、FAAD、FLAC、Opus/CELT/SILK、Vorbis，共 9 个 `.cpp`；修正后返回码全部为 0。
- 复用 `firmware/build/build.ninja` 中当前固件 ELF 的完整链接参数和现有组件产物，加入上述对象及下面的测试入口。以 `-Wl,--undefined=audio_compat_probe` 强制保留入口，避免被链接器当作未引用代码清除。
- 完整链接返回码为 0；esptool 4.14.0 成功转换为 ESP32-S3、8 MB Flash 镜像，`image_info` 校验和与校验哈希均有效。

```cpp
#include "Audio.h"
extern "C" __attribute__((used)) void audio_compat_probe(const char* url) {
    static Audio audio;
    audio.setPinout(12, 13, 11, -1);
    audio.setVolume(10);
    audio.setTone(0, 0, 0);
    audio.connecttohost(url);
    audio.loop();
    audio.stopSong();
}
```

该入口仅用于让链接器保留播放路径，没有接入应用调用、没有上机运行，也没有请求音频流。测量包含其可达的解码与网络播放代码，但不包含将来新增的模式管理、UI 和台单代码。这是基于已有完整固件产物的增量编译/链接审计，不是经过 CMake 集成后的全量干净构建。

## Flash 预算

当前 `firmware/partitions.csv` 的布局如下。末尾到达 `0x800000`，总计 8 MiB。

| 分区 | 起点 | 大小 |
|---|---:|---:|
| nvs | `0x9000` | `0x5000` |
| otadata | `0xe000` | `0x2000` |
| app0 | `0x10000` | `0x300000`（3 MiB） |
| app1 | `0x310000` | `0x300000`（3 MiB） |
| littlefs | `0x610000` | `0x1d0000`（1,856 KiB） |
| settings | `0x7e0000` | `0x10000` |
| coredump | `0x7f0000` | `0x10000` |

| 项目 | 字节 | KiB |
|---|---:|---:|
| 当前本地 `ats-mini-pro.bin` | 2,294,016 | 2,240.25 |
| 加入音频路径的 `probe.bin` | 2,746,992 | 2,682.61 |
| 增量 | 452,976 | 442.36 |
| 当前固件单槽剩余 | 851,712 | 831.75 |
| 测试镜像单槽剩余 | 398,736 | 389.39 |

使用 BIN 实际长度判断 OTA 槽容量，不使用带调试信息的 ELF 文件长度。两个 OTA 槽不能合并算成单个应用的容量。LittleFS 上表仅为分区容量，未测实机已用空间；不能将其当作应用镜像余量。

参考固件自身约 3.07 MB、附带 16 MiB 分区表，不能据此推算本项目的新增成本或更换本项目分区表。本次实际增量链接提供了更直接的预算依据。

## 内存预算

`esp_idf_size --target esp32s3 --diff firmware/build/ats-mini-pro.map <临时目录>/probe.map` 的静态结果：

| 项目 | 当前固件（字节） | 测试链接（字节） | 增量 |
|---|---:|---:|---:|
| `.dram0.data` | 26,256 | 27,600 | 1,344 |
| `.dram0.bss` | 98,704 | 106,400 | 7,696 |
| IRAM 代码（不含向量及尾部填充） | 140,787 | 142,243 | 1,456 |
| 工具统计的共享 D/IRAM 静态占用 | 250,391 | 260,887 | 10,496 |
| 共享 D/IRAM 区域未占用 | 91,369 | 80,873 | -10,496 |

工具另外列出专用 IRAM 区域已用 16,383 字节、剩余 1 字节，两次相同；共享 D/IRAM 也承载 IRAM 代码，不能由这一行断言全部内部内存只剩 1 字节。上述 80,873 字节是链接区域统计，**不是开机后 free heap**；还会发生任务栈、驱动等动态分配，也有其他堆区域参与。链接器对齐会影响地址差值，因此不要混用区域统计和 `_heap_low_start` 差值。

`.dram0.dummy`、`.ext_ram.dummy` 是链接布局占位，不按实际分配的 RAM/PSRAM 缓冲累加。

音频的主要动态需求按 3.4.0 默认值计算：

| 用途 | 请求大小 | 存放位置/说明 |
|---|---:|---|
| 网络输入环形缓冲及预留 | `655350 + 24576 = 679926` 字节 | `ps_malloc`，约 664 KiB |
| 解码输出缓冲 | `8192 × sizeof(int16_t) = 16384` 字节 | PSRAM |
| 重采样缓冲 | `65536 × sizeof(int16_t) = 131072` 字节 | PSRAM |
| 上述 PSRAM 合计 | **827,382 字节，约 808 KiB** | 不含分配器开销、解码器、台单、元数据与网络对象 |
| I2S DMA 数据 | `16 × 512 × 2声道 × 2字节 = 32768` 字节 | 内部 DMA 内存，另加描述符、队列及驱动开销 |
| 音频任务栈 | 3,300 字节 | 静态数组，已计入 BSS，不能再次作为动态开销相加 |

依据为 `Audio.h` 中缓冲常量及 `Audio.cpp` 中 `AudioBuffer::init()`、构造函数、`setPinout()` 等分配处。当前 FreeRTOS Xtensa `StackType_t` 为字节类型；不能按上游注释把 3,300 误乘为 13,200 字节。MP3/AAC 等还会按解码器及流参数动态申请内存，尤其不能把上述 808 KiB 当作播放器全部内存。

现有 UI 可直接核算的 PSRAM 缓冲约 **358,400 字节（350 KiB）**：双帧缓冲 217,600、仪表 32,000、频谱 93,440、瀑布 15,360 字节。截图路径另有约 217,666 字节临时需求。这些也是部分用量，不能从标称 PSRAM 容量减去几项缓冲就宣称得到了实际剩余容量。

当前 CPU 默认仅 80 MHz。编译通过无法证明此频率能同时满足解码、重采样、Wi-Fi 与 LVGL 刷新。建议初次播放验证在网络模式使用 240 MHz，再按流格式、码率与界面负载评估降频；本次没有修改时钟配置。

## 后续实机验收

在初始化前、联网后、创建播放器后、开始解码后以及重复切换/停止后，记录：

- `heap_caps_get_free_size`、`heap_caps_get_minimum_free_size`、`heap_caps_get_largest_free_block`，分别使用 `MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`、`MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA`、`MALLOC_CAP_SPIRAM`；这些分类有交集，不能相加。
- 实际 PSRAM 容量、音频任务栈高水位、缓冲欠载、I2S/解码分配错误。
- 使用用户提供的测试音频，覆盖 HTTP/HTTPS、MP3/AAC，保持 LVGL/Web/MCP 与预期 BLE 状态，测试截图、重连、模式切换、休眠唤醒后的最低余量与回收情况。

只有这些结果才能确定运行时安全余量以及是否需要缩小缓冲、调整任务或裁剪解码器。正式集成后还需重新执行完整构建和 OTA 镜像容量检查。

## 审计产物与可追溯性

本次临时目录：`C:\Users\pp\AppData\Local\Temp\ats-audio-compat-3.4.0`。包含源代码包、原始 `Audio.cpp.original`、修正后的源码、`audit-config.json`、`compile-all.cjs`、9 个编译日志、`compile-results.json`、`probe-link.rsp`、`probe.elf/map/bin`。临时目录可能被系统清理，关键数值及修正已保存在本文。

SHA-256：

```text
官方 3.4.0 ZIP:
E4C1FC758A05A5F71B6DDE3ABE9884FBD0CCCC81C2E771D4FB4692D8FEFD1F06
当前本地 ats-mini-pro.bin:
DE25686C6BFE876FC89E79408FC784F258AE26CA350DC49F5BBC9E6FBA40A176
测试 probe.bin:
AA7C33625BA1B9AA83762426A983C598A1126515D5A32B267BCD738B2C94C1E5
```

没有修改生产代码、依赖清单或分区表，没有刷写设备。测试镜像只作离线链接和尺寸审计产物。
