/* 主机单测用最小互斥锁接口桩。 */
#ifndef AXK_HOST_TEST_SEMPHR_H
#define AXK_HOST_TEST_SEMPHR_H

#include "FreeRTOS.h"

SemaphoreHandle_t xSemaphoreCreateMutex(void);
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, TickType_t ticks);
BaseType_t xSemaphoreGive(SemaphoreHandle_t sem);

#endif
