/* 主机单测用最小 FreeRTOS 类型/临界区桩，不参与固件构建。 */
#ifndef AXK_HOST_TEST_FREERTOS_H
#define AXK_HOST_TEST_FREERTOS_H

#include <stddef.h>
#include <stdint.h>

typedef int32_t BaseType_t;
typedef uint32_t UBaseType_t;
typedef uint32_t TickType_t;
typedef void *TaskHandle_t;
typedef void *SemaphoreHandle_t;
typedef void *StackType_t;

#define portMAX_DELAY 0xFFFFFFFFUL
#define tskIDLE_PRIORITY 0
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define pdMS_TO_TICKS(x) (x)
#define taskENTER_CRITICAL() ((void)0)
#define taskEXIT_CRITICAL() ((void)0)

#endif
