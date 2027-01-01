#pragma once
constexpr int WL_CONNECTED=3;
struct FakeWiFi { int state=WL_CONNECTED; int status() { return state; } void setSleep(bool) {} };
inline FakeWiFi WiFi;
