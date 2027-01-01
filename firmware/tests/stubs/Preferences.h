#pragma once
#include <map>
#include <string>
#include <vector>
#include <cstdint>
#include <cstring>
struct Preferences {
  inline static std::map<std::string,std::vector<uint8_t>> values;
  inline static bool failWrite = false;
  bool begin(const char *,bool,const char *) { return true; }
  void end() {}
  bool isKey(const char *k) { return values.count(k); }
  bool remove(const char *k) { return values.erase(k); }
  size_t getBytesLength(const char *k) { return isKey(k)?values[k].size():0; }
  size_t getBytes(const char *k,void *dst,size_t n) { if(getBytesLength(k)<n) return 0; std::memcpy(dst,values[k].data(),n); return n; }
  size_t putBytes(const char *k,const void *src,size_t n) { if(!n || failWrite) return 0; auto p=static_cast<const uint8_t *>(src); values[k]={p,p+n}; return n; }
  template<class T> T get(const char *k,T fallback) { T v; return getBytes(k,&v,sizeof(v))?v:fallback; }
  uint8_t getUChar(const char *k,uint8_t v=0) { return get(k,v); }
  uint16_t getUShort(const char *k,uint16_t v=0) { return get(k,v); }
  uint32_t getUInt(const char *k,uint32_t v=0) { return get(k,v); }
  size_t putUInt(const char *k,uint32_t v) { return putBytes(k,&v,sizeof(v)); }
  size_t putUChar(const char *k,uint8_t v) { return putBytes(k,&v,sizeof(v)); }
};
