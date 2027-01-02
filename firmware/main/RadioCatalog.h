#ifndef RADIO_CATALOG_H
#define RADIO_CATALOG_H

// User-selected catalogue: 41 verified popular stations (CNR / satellite pull /
// Qingting FM / Beijing Radio / CRI). Revision 4 resets the previous radio-only
// preferences once on first boot so the expanded catalogue is picked up.
#define RADIO_CATALOG_VERSION 4

enum RadioGroup { RADIO_GROUP_CNR = 0, RADIO_GROUP_COUNT };

struct RadioCatalogEntry {
  const char *name;
  const char *url;
  uint8_t group;
};

static const RadioCatalogEntry radioCatalog[] = {
  // ---- CNR CDN (15) ----
  {"中国之声", "https://ngcdn002.cnr.cn/live/zgzs/index.m3u8", RADIO_GROUP_CNR},
  {"经济之声", "https://ngcdn002.cnr.cn/live/jjzs/index.m3u8", RADIO_GROUP_CNR},
  {"音乐之声", "https://ngcdn002.cnr.cn/live/yyzs/index.m3u8", RADIO_GROUP_CNR},
  {"文艺之声", "https://ngcdn002.cnr.cn/live/wyzs/index.m3u8", RADIO_GROUP_CNR},
  {"经典音乐广播", "https://ngcdn002.cnr.cn/live/dszs/index.m3u8", RADIO_GROUP_CNR},
  {"中华之声", "https://ngcdn002.cnr.cn/live/zhzs/index.m3u8", RADIO_GROUP_CNR},
  {"神州之声", "https://ngcdn002.cnr.cn/live/szzs/index.m3u8", RADIO_GROUP_CNR},
  {"香港之声", "https://ngcdn002.cnr.cn/live/xgzs/index.m3u8", RADIO_GROUP_CNR},
  {"老年之声", "https://ngcdn002.cnr.cn/live/lnzs/index.m3u8", RADIO_GROUP_CNR},
  {"民族之声", "https://ngcdn002.cnr.cn/live/mzzs/index.m3u8", RADIO_GROUP_CNR},
  {"中国交通广播", "https://ngcdn002.cnr.cn/live/gsgljtgb/index.m3u8", RADIO_GROUP_CNR},
  {"中国乡村之声", "https://ngcdn002.cnr.cn/live/xczs/index.m3u8", RADIO_GROUP_CNR},
  {"藏语广播", "https://ngcdn002.cnr.cn/live/zygb/index.m3u8", RADIO_GROUP_CNR},
  {"维吾尔语广播", "https://ngcdn002.cnr.cn/live/wygb/index.m3u8", RADIO_GROUP_CNR},
  {"哈萨克语广播", "https://ngcdn002.cnr.cn/live/hygb/index.m3u8", RADIO_GROUP_CNR},

  // ---- Satellite pull (11) ----
  {"北京城市广播", "https://satellitepull.cnr.cn/live/wxbjcsfwgl/playlist.m3u8", RADIO_GROUP_CNR},
  {"河北文艺广播", "https://satellitepull.cnr.cn/live/wxhebwygb/playlist.m3u8", RADIO_GROUP_CNR},
  {"河北交通广播", "https://satellitepull.cnr.cn/live/wxhebjtgb/playlist.m3u8", RADIO_GROUP_CNR},
  {"河北音乐广播", "https://satellitepull.cnr.cn/live/wxhebyygb/playlist.m3u8", RADIO_GROUP_CNR},
  {"广东新闻广播", "https://satellitepull.cnr.cn/live/wxgdxwgb/playlist.m3u8", RADIO_GROUP_CNR},
  {"广东音乐之声", "https://satellitepull.cnr.cn/live/wxgdyyzs/playlist.m3u8", RADIO_GROUP_CNR},
  {"上海新闻广播", "https://satellitepull.cnr.cn/live/wx32shrmgb/playlist.m3u8", RADIO_GROUP_CNR},
  {"上海东方广播", "https://satellitepull.cnr.cn/live/wx32dfgbdt/playlist.m3u8", RADIO_GROUP_CNR},
  {"广西交通广播", "https://satellitepull.cnr.cn/live/wx32gxjtgb/playlist.m3u8", RADIO_GROUP_CNR},
  {"浙江交通之声", "https://satellitepull.cnr.cn/live/wxzjjtgb/playlist.m3u8", RADIO_GROUP_CNR},
  {"四川交通广播", "https://satellitepull.cnr.cn/live/wxscjtgb/playlist.m3u8", RADIO_GROUP_CNR},

  // ---- Qingting FM (5) ----
  {"北京新闻广播", "https://ls.qingting.fm/live/339.m3u8", RADIO_GROUP_CNR},
  {"北京交通广播", "https://ls.qingting.fm/live/336.m3u8", RADIO_GROUP_CNR},
  {"北京音乐广播", "https://ls.qingting.fm/live/332.m3u8", RADIO_GROUP_CNR},
  {"北京文艺广播", "https://ls.qingting.fm/live/333.m3u8", RADIO_GROUP_CNR},
  {"黑龙江高校广播", "https://ls.qingting.fm/live/345.m3u8", RADIO_GROUP_CNR},

  // ---- Beijing Radio (5) ----
  {"北京新闻广播", "https://brtv-radiolive.rbc.cn/alive/fm945.m3u8", RADIO_GROUP_CNR},
  {"北京城市广播", "https://brtv-radiolive.rbc.cn/alive/fm1073.m3u8", RADIO_GROUP_CNR},
  {"北京音乐广播", "https://brtv-radiolive.rbc.cn/alive/fm974.m3u8", RADIO_GROUP_CNR},
  {"北京交通广播", "https://brtv-radiolive.rbc.cn/alive/fm1006.m3u8", RADIO_GROUP_CNR},
  {"北京文艺广播", "https://brtv-radiolive.rbc.cn/alive/fm1039.m3u8", RADIO_GROUP_CNR},

  // ---- CRI (5) ----
  {"环球资讯", "https://sk.cri.cn/905.m3u8", RADIO_GROUP_CNR},
  {"华语环球", "https://sk.cri.cn/hyhq.m3u8", RADIO_GROUP_CNR},
  {"南海之声", "https://sk.cri.cn/nhzs.m3u8", RADIO_GROUP_CNR},
  {"英语资讯", "https://sk.cri.cn/am846.m3u8", RADIO_GROUP_CNR},
  {"世界华声", "https://sk.cri.cn/hxfh.m3u8", RADIO_GROUP_CNR},
};

#define RADIO_CATALOG_COUNT (sizeof(radioCatalog) / sizeof(radioCatalog[0]))

#endif
