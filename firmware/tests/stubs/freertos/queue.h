#pragma once
#include <vector>
#include <cstring>
struct FakeQueue { std::vector<unsigned char> data; bool pending=false; };
using QueueHandle_t=FakeQueue *;
inline QueueHandle_t xQueueCreate(int,size_t n) { return new FakeQueue{std::vector<unsigned char>(n),false}; }
inline int xQueueOverwrite(QueueHandle_t q,const void *data) { std::memcpy(q->data.data(),data,q->data.size()); q->pending=true; return 1; }
inline int xQueueReceive(QueueHandle_t q,void *data,int) { if(!q->pending) return 0; std::memcpy(data,q->data.data(),q->data.size()); q->pending=false; return 1; }
