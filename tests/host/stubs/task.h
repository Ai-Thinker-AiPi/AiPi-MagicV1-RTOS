/* 主机单测用最小任务接口桩。 */
#ifndef AXK_HOST_TEST_TASK_H
#define AXK_HOST_TEST_TASK_H

#include "FreeRTOS.h"

BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg,
                       UBaseType_t prio, TaskHandle_t *out);
void vTaskDelay(TickType_t ticks);
void vTaskDelete(TaskHandle_t task);
TickType_t xTaskGetTickCount(void);

#endif
