#!/usr/bin/env python3
"""Exercise the real catalogue and its one-time Preferences reset, without audio."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

MAIN = Path(__file__).resolve().parents[1] / "main"


def block(source, marker):
    start = source.index(marker)
    end = source.index("{", start) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


STUBS = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "Radio.h"
#include "RadioCatalog.h"
#define STORAGE_PARTITION "settings"
using Bytes = std::vector<uint8_t>;
std::map<std::string, std::map<std::string, Bytes>> storage;
bool failOpen = false, failClear = false, failWrite = false;
int clearCount = 0, playbackCalls = 0;
class Preferences {
  std::string space;
 public:
  bool begin(const char *name, bool readOnly, const char *partition) {
    if(failOpen) return false;
    space = std::string(partition) + "/" + name;
    (void)readOnly;
    return true;
  }
  void end() {}
  bool clear() { if(failClear) return false; ++clearCount; storage[space].clear(); return true; }
  bool remove(const char *key) { return storage[space].erase(key); }
  bool isKey(const char *key) { return storage[space].count(key); }
  size_t getBytesLength(const char *key) { return storage[space][key].size(); }
  size_t getBytes(const char *key, void *out, size_t size) {
    auto &data = storage[space][key]; size = std::min(size, data.size());
    if(size) std::memcpy(out, data.data(), size);
    return size;
  }
  size_t putBytes(const char *key, const void *value, size_t size) {
    if(failWrite) return 0;
    auto data = static_cast<const uint8_t *>(value);
    storage[space][key] = Bytes(data, data + size); return size;
  }
  uint8_t getUChar(const char *key, uint8_t def = 0) {
    uint8_t value; return getBytes(key, &value, sizeof(value)) == sizeof(value) ? value : def;
  }
  uint32_t getUInt(const char *key, uint32_t def = 0) {
    uint32_t value; return getBytes(key, &value, sizeof(value)) == sizeof(value) ? value : def;
  }
  size_t putUChar(const char *key, uint8_t value) { return putBytes(key, &value, sizeof(value)); }
  size_t putUInt(const char *key, uint32_t value) { return putBytes(key, &value, sizeof(value)); }
};
void esp_rom_printf(const char *, ...) {}
bool radioPlay(const char *) { ++playbackCalls; return true; }
'''

TESTS = r'''
int checks = 0, failures = 0;
void check(bool value, const char *name) {
  ++checks; if(!value) { ++failures; std::printf("FAIL: %s\n", name); }
}
void reboot() { catalogLoaded = false; favoriteIds.clear(); selectedStation = 0; radioLoadCatalog(); }
int main() {
  storage["settings/preferences"]["volume"] = {10};
  storage["nvs/wifi"]["configured"] = {1};
  const auto savedSettings = storage["settings/preferences"], savedWiFi = storage["nvs/wifi"];
  radioPrefs.begin("radio", false, STORAGE_PARTITION);
  radioPrefs.putUChar("CatalogV", 2);
  radioPrefs.putUInt("SelectedV2", 99);
  radioPrefs.putUInt("FavIDsV2", 123);
  storage["settings/radio"]["old-custom-stations"] = {1,2,3};
  storage["settings/radio"]["old-custom-categories"] = {4,5,6};
  radioPrefs.end();
  radioLoadCatalog();
  check(catalogLoaded && clearCount == 1, "old radio preferences reset once");
  check(storage["settings/preferences"] == savedSettings && storage["nvs/wifi"] == savedWiFi,
        "reset preserves other settings and Wi-Fi");
  check(!storage["settings/radio"].count("old-custom-stations") &&
        !storage["settings/radio"].count("old-custom-categories"), "old custom entries are cleared");
  check(radioStationCount() == 1 && radioSelectedStation() == 0, "only one valid selected station");
  check(std::string(radioStationName(0)) == "中国之声", "remaining station is Voice of China");
  check(std::string(radioStationUrl(0)) == "https://ngcdn002.cnr.cn/live/zgzs/index.m3u8",
        "one existing HTTPS source is retained");
  check(!radioStationFavorite(0) && favoriteIds.empty(), "old favorites are cleared");
  check(radioCategoryCount() == 2, "categories contain only favorites and CNR");
  check(std::string(radioCategoryName(0)) == "央广" && radioCategoryStationCount(0) == 1,
        "CNR category contains the one station");
  check(radioCategoryStationCount(-1) == 0, "favorites starts empty");
  check(radioCategoryStationAt(0, 0) == 0 && radioCategoryStationAt(0, 1) == -1,
        "no second station can be selected");
  check(std::string(radioStationName(1)).empty() && std::string(radioStationUrl(1)).empty(),
        "out of range station lookup is empty");
  check(std::string(radioCategoryName(1)).empty() && std::string(radioCategoryName(-2)).empty(),
        "out of range category lookup is empty");
  check(std::string(radioStationCategoryName(0)) == "央广", "playback page shows actual station group");
  check(playbackCalls == 0, "catalogue reset never starts playback");
  reboot();
  check(clearCount == 1 && radioSelectedStation() == 0, "reboot does not reset radio again");
  radioToggleFavorite(0);
  check(radioStationFavorite(0) && radioCategoryStationCount(-1) == 1, "new favorite can be added");
  reboot();
  check(clearCount == 1 && radioStationFavorite(0), "new favorite survives reboot");
  radioToggleFavorite(0);
  reboot();
  check(clearCount == 1 && !radioStationFavorite(0) && !storage["settings/radio"].count("FavIDsV2"),
        "removing last favorite remains empty after reboot");
  radioSelectStation(-1); check(radioSelectedStation() == 0, "negative selection clamps to only station");
  radioSelectStation(999); check(radioSelectedStation() == 0, "large selection clamps to only station");
  radioPrefs.begin("radio", false, STORAGE_PARTITION);
  radioPrefs.putUChar("CatalogV", 2); radioPrefs.end();
  failClear = true; reboot(); check(!catalogLoaded, "failed clear remains retryable");
  failClear = false; failWrite = true; reboot(); check(!catalogLoaded, "failed version write remains retryable");
  failWrite = false; reboot(); check(catalogLoaded && radioSelectedStation() == 0, "reset recovers after storage retry");
  failOpen = true; reboot(); check(!catalogLoaded, "failed open remains retryable");
  failOpen = false; reboot(); check(catalogLoaded, "open retry succeeds");
  check(playbackCalls == 0, "all catalogue and favorite operations remain silent");
  std::printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
'''


def main():
    radio = (MAIN / "Radio.cpp").read_text()
    state = radio[radio.index("static const RadioCatalogEntry *stations"):radio.index("void copyText(")]
    functions = ["static void radioLoadCatalog()", "int radioStationCount()",
                 "const char *radioStationName(int index)", "const char *radioStationCategoryName(int index)",
                 "const char *radioStationUrl(int index)", "bool radioStationFavorite(int index)",
                 "int radioSelectedStation()", "void radioSelectStation(int index)",
                 "void radioToggleFavorite(int index)", "int radioCategoryCount()",
                 "const char *radioCategoryName(int category)", "int radioCategoryStationCount(int category)",
                 "int radioCategoryStationAt(int category, int position)"]
    code = STUBS + state + "\n".join(block(radio, f) for f in functions) + TESTS
    compiler = os.environ.get("CXX") or shutil.which("c++") or shutil.which("clang++")
    if not compiler:
        raise SystemExit("C++ compiler required")
    with tempfile.TemporaryDirectory(prefix="ats-catalog-test-") as temp:
        cpp, exe = Path(temp) / "catalog.cpp", Path(temp) / "catalog-test"
        cpp.write_text(code)
        subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-I", str(MAIN), str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
