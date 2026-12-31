#ifndef RADIO_CATALOG_H
#define RADIO_CATALOG_H

// User-selected catalogue: one China National Radio Voice of China entry.
// Revision 3 resets the previous radio-only preferences once on first boot.
#define RADIO_CATALOG_VERSION 3

enum RadioGroup { RADIO_GROUP_CNR = 0, RADIO_GROUP_COUNT };

struct RadioCatalogEntry {
  const char *name;
  const char *url;
  uint8_t group;
};

static const RadioCatalogEntry radioCatalog[] = {
  {"中国之声", "https://ngcdn002.cnr.cn/live/zgzs/index.m3u8", RADIO_GROUP_CNR},
};

#define RADIO_CATALOG_COUNT (sizeof(radioCatalog) / sizeof(radioCatalog[0]))

#endif
