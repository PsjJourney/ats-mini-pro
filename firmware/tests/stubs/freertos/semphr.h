#pragma once
using SemaphoreHandle_t=bool *;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new bool(false); }
inline int xSemaphoreTake(SemaphoreHandle_t mutex,int) { if(*mutex) return 0; *mutex=true; return 1; }
inline void xSemaphoreGive(SemaphoreHandle_t mutex) { *mutex=false; }
