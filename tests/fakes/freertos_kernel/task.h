// SPDX-License-Identifier: GPL-2.0-only
// Copyright (c) 2026 Xaloqi
/* Host fake of the FreeRTOS task API used by freertos_exec.c (EDS#890). */
#ifndef FAKE_FREERTOS_TASK_H
#define FAKE_FREERTOS_TASK_H

#include "FreeRTOS.h"

typedef struct fake_task *TaskHandle_t;
typedef void (*TaskFunction_t)(void *arg);
typedef enum { eNoAction = 0, eSetBits } eNotifyAction;

void         fake_critical_enter(void);
void         fake_critical_exit(void);
#define taskENTER_CRITICAL() fake_critical_enter()
#define taskEXIT_CRITICAL()  fake_critical_exit()

TaskHandle_t xTaskCreateStatic(TaskFunction_t fn, const char *name, uint32_t words,
                               void *arg, UBaseType_t prio, StackType_t *stack,
                               StaticTask_t *tcb);
void         vTaskDelete(TaskHandle_t task);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
TickType_t   xTaskGetTickCount(void);
BaseType_t   xTaskNotify(TaskHandle_t task, uint32_t value, eNotifyAction action);
BaseType_t   xTaskNotifyWait(uint32_t clear_on_entry, uint32_t clear_on_exit,
                             uint32_t *value, TickType_t timeout);

#endif /* FAKE_FREERTOS_TASK_H */
