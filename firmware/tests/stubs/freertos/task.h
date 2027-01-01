#pragma once
using TaskHandle_t=void *;
inline int xTaskCreatePinnedToCore(void(*)(void *),const char *,int,void *,int,TaskHandle_t *task,int) { *task=reinterpret_cast<void *>(1); return 1; }
