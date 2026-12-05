#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#include <stdint.h>

#define configCPU_CLOCK_HZ                      100000000UL
#define configTICK_RATE_HZ                      1000U
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_IDLE_HOOK                     0
#define configUSE_TICK_HOOK                     0
#define configMAX_PRIORITIES                    5U
#define configMINIMAL_STACK_SIZE                128U
#define configMAX_TASK_NAME_LEN                 20U
#define configTICK_TYPE_WIDTH_IN_BITS           TICK_TYPE_WIDTH_32_BITS
#define configUSE_TASK_NOTIFICATIONS            1
#define configSUPPORT_STATIC_ALLOCATION         1
#define configSUPPORT_DYNAMIC_ALLOCATION        0
#define configUSE_MUTEXES                       0
#define configUSE_TIMERS                        0
#define configCHECK_FOR_STACK_OVERFLOW          2
#define configPRIO_BITS                         4U
#define configKERNEL_INTERRUPT_PRIORITY         (15U << 4)
#define configMAX_SYSCALL_INTERRUPT_PRIORITY    (5U << 4)

#define INCLUDE_xTaskDelayUntil                 1
#define INCLUDE_vTaskSuspend                    1
#define INCLUDE_uxTaskGetStackHighWaterMark     1

#define vPortSVCHandler                         SVC_Handler
#define xPortPendSVHandler                      PendSV_Handler
#define xPortSysTickHandler                     SysTick_Handler

void gateway_rtos_assert(const char *file, uint32_t line);
#define configASSERT(condition) \
    do { if (!(condition)) { gateway_rtos_assert(__FILE__, __LINE__); } } while (0)

#endif
