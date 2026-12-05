#include <string.h>

#include "FreeRTOS.h"
#include "queue.h"
#include "task.h"
#include "stm32f411xe.h"
#include "board.h"
#include "protocol.h"
#include "uart_dma.h"

#define COMMAND_QUEUE_LENGTH 64U
#define FRAME_POOL_LENGTH (COMMAND_QUEUE_LENGTH + 2U)
#define DEFAULT_REPORT_MS 100U
#define MIN_REPORT_MS 10U
#define MAX_REPORT_MS 5000U
#define MAX_BLINK_HZ 50U
#define MONITOR_INTERVAL_MS 250U

enum { PARSER_TASK, COMMAND_TASK, TELEMETRY_TASK, MONITOR_TASK, TASK_COUNT };

static TaskHandle_t tasks[TASK_COUNT];
static StaticTask_t task_control[TASK_COUNT];
static StackType_t parser_stack[256], command_stack[320], telemetry_stack[320], monitor_stack[192];
static StaticTask_t idle_control;
static StackType_t idle_stack[configMINIMAL_STACK_SIZE];

static telemetry_frame_t frame_pool[FRAME_POOL_LENGTH];
static telemetry_frame_t *free_storage[FRAME_POOL_LENGTH];
static telemetry_frame_t *command_storage[COMMAND_QUEUE_LENGTH];
static StaticQueue_t free_control, command_control;
static QueueHandle_t free_frames, commands;
static uint32_t command_high_watermark;

static TickType_t report_period = pdMS_TO_TICKS(DEFAULT_REPORT_MS);
static TickType_t rate_changed_at;
static uint32_t rate_generation;
static volatile uint32_t telemetry_activity;
static volatile uint32_t telemetry_dropped;
static volatile uint32_t monitor_heartbeat;

static const char *volatile assert_file;
static volatile uint32_t assert_line;

typedef struct {
    TickType_t half_period;
    TickType_t next_toggle;
} led_blink_t;

static bool deadline_reached(TickType_t now, TickType_t deadline) {
    return (int32_t)(now - deadline) >= 0;
}

static uint16_t get_u16(const uint8_t *in) {
    return (uint16_t)(in[0] | ((uint16_t)in[1] << 8U));
}

static void put_u16(uint8_t *out, uint16_t value) {
    out[0] = (uint8_t)value;
    out[1] = (uint8_t)(value >> 8U);
}

static void put_u32(uint8_t *out, uint32_t value) {
    for (uint32_t i = 0U; i < 4U; ++i) {
        out[i] = (uint8_t)(value >> (8U * i));
    }
}

static void Task_ProtocolParser(void *argument) {
    (void)argument;
    board_init();
    protocol_init();
    uart2_dma_init(tasks[PARSER_TASK]);

    telemetry_frame_t *frame;
    configASSERT(xQueueReceive(free_frames, &frame, portMAX_DELAY) == pdTRUE);
    for (;;) {
        const uint8_t *bytes;
        const uint32_t length = uart2_rx_peek(&bytes);
        if (length == 0U) {
            (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        uint32_t consumed = 0U;
        bool complete = false;
        while (consumed < length && !complete) {
            complete = protocol_feed_byte(bytes[consumed++], frame);
        }
        uart2_rx_consume(consumed);

        if (complete) {
            configASSERT(xQueueSend(commands, &frame, portMAX_DELAY) == pdTRUE);
            const uint32_t level = uxQueueMessagesWaiting(commands);
            if (level > command_high_watermark) {
                command_high_watermark = level;
            }
            configASSERT(xQueueReceive(free_frames, &frame, portMAX_DELAY) == pdTRUE);
        }
    }
}

static uint8_t encode_stats(uint8_t *payload) {
    taskENTER_CRITICAL();
    const protocol_stats_t protocol = *protocol_get_stats();
    const uint32_t cmd_peak = command_high_watermark;
    taskEXIT_CRITICAL();
    const uart_dma_stats_t uart = uart2_dma_get_stats();

    const uint32_t fields[] = {
        protocol.valid_frames, protocol.crc_errors, protocol.length_errors,
        uart.rx_high_watermark, cmd_peak,
        uxTaskGetStackHighWaterMark(tasks[PARSER_TASK]),
        uxTaskGetStackHighWaterMark(tasks[COMMAND_TASK]),
        uxTaskGetStackHighWaterMark(tasks[TELEMETRY_TASK]),
        uxTaskGetStackHighWaterMark(tasks[MONITOR_TASK]),
        uart.rx_dropped_bytes, uart.rx_errors, uart.tx_errors,
        telemetry_dropped, monitor_heartbeat, board_reset_flags()
    };
    _Static_assert(1U + sizeof(fields) <= FRAME_MAX_PAYLOAD, "Stats exceed the frame payload");
    payload[0] = ACK_OK;
    for (uint32_t i = 0U; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        put_u32(payload + 1U + 4U * i, fields[i]);
    }
    return 1U + sizeof(fields);
}

static gateway_ack_t apply_led_command(const telemetry_frame_t *frame, led_blink_t *blink) {
    if (frame->len == 1U && frame->payload[0] <= 2U) {
        blink->half_period = 0U;
        if (frame->payload[0] == 2U) {
            board_led_toggle();
        } else {
            board_led_set(frame->payload[0] == 1U);
        }
        return ACK_OK;
    }
    if (frame->len == 3U && frame->payload[0] == 3U) {
        const uint16_t hz = get_u16(frame->payload + 1);
        if (hz >= 1U && hz <= MAX_BLINK_HZ) {
            blink->half_period = pdMS_TO_TICKS((500U + hz / 2U) / hz);
            blink->next_toggle = xTaskGetTickCount() + blink->half_period;
            board_led_set(true);
            return ACK_OK;
        }
    }
    return ACK_INVALID_PAYLOAD;
}

static uint8_t handle_command(const telemetry_frame_t *frame, uint8_t *payload, led_blink_t *blink) {
    switch (frame->cmd) {
        case CMD_PING: {
            const uint8_t tag_length = frame->len < 4U ? frame->len : 4U;
            memcpy(payload, "PONG", 4U);
            memcpy(payload + 4U, frame->payload, tag_length);
            return 4U + tag_length;
        }
        case CMD_LED_CTRL:
            payload[0] = apply_led_command(frame, blink);
            return 1U;
        case CMD_GET_STATS:
            if (frame->len == 0U) {
                return encode_stats(payload);
            }
            payload[0] = ACK_INVALID_PAYLOAD;
            return 1U;
        case CMD_SET_RATE:
            if (frame->len == 2U) {
                const uint16_t ms = get_u16(frame->payload);
                if (ms >= MIN_REPORT_MS && ms <= MAX_REPORT_MS) {
                    taskENTER_CRITICAL();
                    report_period = pdMS_TO_TICKS(ms);
                    rate_changed_at = xTaskGetTickCount();
                    ++rate_generation;
                    taskEXIT_CRITICAL();
                    payload[0] = ACK_OK;
                    put_u16(payload + 1U, ms);
                    return 3U;
                }
            }
            payload[0] = ACK_INVALID_PAYLOAD;
            return 1U;
        default:
            payload[0] = ACK_UNKNOWN_CMD;
            return 1U;
    }
}

static TickType_t led_wait(led_blink_t *blink) {
    if (blink->half_period == 0U) {
        return portMAX_DELAY;
    }
    const TickType_t now = xTaskGetTickCount();
    if (deadline_reached(now, blink->next_toggle)) {
        const TickType_t elapsed = (now - blink->next_toggle) / blink->half_period + 1U;
        if ((elapsed & 1U) != 0U) {
            board_led_toggle();
        }
        blink->next_toggle += elapsed * blink->half_period;
    }
    return blink->next_toggle - now;
}

static void Task_CommandExec(void *argument) {
    (void)argument;
    led_blink_t blink = {0};
    for (;;) {
        telemetry_frame_t *frame;
        if (xQueueReceive(commands, &frame, led_wait(&blink)) == pdTRUE) {
            uart_tx_buffer_t *buffer = uart2_tx_acquire(portMAX_DELAY);
            configASSERT(buffer != NULL);
            const uint8_t length = handle_command(frame, buffer->bytes + FRAME_PAYLOAD_OFFSET,
                                                  &blink);
            const uint16_t wire_size = protocol_finish_frame(buffer->bytes,
                                                  frame->cmd | FRAME_RESPONSE_BIT, length);
            uart2_tx_submit(buffer, wire_size);
            configASSERT(xQueueSend(free_frames, &frame, 0U) == pdTRUE);
        }
    }
}

static void send_telemetry(TickType_t sample_tick, TickType_t period, uint32_t sequence) {
    uart_tx_buffer_t *buffer = uart2_tx_acquire(0U);
    if (buffer == NULL) {
        ++telemetry_dropped;
        return;
    }

    uint8_t *payload = buffer->bytes + FRAME_PAYLOAD_OFFSET;
    const float temperature = board_temperature_c();
    uint32_t temperature_bits;
    _Static_assert(sizeof(temperature_bits) == sizeof(temperature), "Float must be 32 bits");
    memcpy(&temperature_bits, &temperature, sizeof(temperature_bits));
    put_u32(payload, sample_tick);
    put_u32(payload + 4U, temperature_bits);
    put_u32(payload + 8U, board_button_count());
    put_u16(payload + 12U, (uint16_t)period);
    put_u32(payload + 14U, sequence);
    uart2_tx_submit(buffer, protocol_finish_frame(buffer->bytes, FRAME_TELEMETRY, 18U));
}

static void Task_Telemetry(void *argument) {
    (void)argument;
    TickType_t wake = xTaskGetTickCount();
    TickType_t next_report = wake + pdMS_TO_TICKS(DEFAULT_REPORT_MS);
    uint32_t generation = 0U;
    uint32_t sequence = 0U;

    for (;;) {
        taskENTER_CRITICAL();
        const TickType_t period = report_period;
        if (generation != rate_generation) {
            generation = rate_generation;
            next_report = rate_changed_at + period;
        }
        taskEXIT_CRITICAL();

        const TickType_t now = xTaskGetTickCount();
        ++telemetry_activity;
        if (deadline_reached(now, next_report)) {
            const TickType_t elapsed = (now - next_report) / period + 1U;
            sequence += elapsed;
            telemetry_dropped += elapsed - 1U;
            next_report += elapsed * period;
            send_telemetry(now, period, sequence);
        }

        // Recheck rate changes within 10 ms, including when a 5 s report is pending.
        const TickType_t remaining = next_report - now;
        const TickType_t interval = remaining < pdMS_TO_TICKS(MIN_REPORT_MS) ?
                                    remaining : pdMS_TO_TICKS(MIN_REPORT_MS);
        if (deadline_reached(now, wake + interval)) {
            wake = now;
        }
        vTaskDelayUntil(&wake, interval);
    }
}

static void Task_Monitor(void *argument) {
    (void)argument;
    board_watchdog_start();
    TickType_t wake = xTaskGetTickCount();
    uint32_t last_activity = telemetry_activity;
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(MONITOR_INTERVAL_MS));
        const uint32_t activity = telemetry_activity;
        if (activity != last_activity) {
            ++monitor_heartbeat;
            board_watchdog_feed();
        }
        last_activity = activity;
    }
}

void vApplicationGetIdleTaskMemory(StaticTask_t **control, StackType_t **stack,
                                   configSTACK_DEPTH_TYPE *depth) {
    *control = &idle_control;
    *stack = idle_stack;
    *depth = configMINIMAL_STACK_SIZE;
}

void gateway_rtos_assert(const char *file, uint32_t line) {
    __disable_irq();
    assert_file = file;
    assert_line = line;
    for (;;) {
        __NOP();
    }
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task;
    gateway_rtos_assert(name, 0U);
}

int main(void) {
    free_frames = xQueueCreateStatic(FRAME_POOL_LENGTH, sizeof(telemetry_frame_t *),
                                     (uint8_t *)free_storage, &free_control);
    commands = xQueueCreateStatic(COMMAND_QUEUE_LENGTH, sizeof(telemetry_frame_t *),
                                   (uint8_t *)command_storage, &command_control);
    configASSERT(free_frames != NULL && commands != NULL);
    for (uint32_t i = 0U; i < FRAME_POOL_LENGTH; ++i) {
        telemetry_frame_t *frame = &frame_pool[i];
        configASSERT(xQueueSend(free_frames, &frame, 0U) == pdTRUE);
    }

    tasks[PARSER_TASK] = xTaskCreateStatic(Task_ProtocolParser, "Task_ProtocolParser",
                          sizeof(parser_stack) / sizeof(parser_stack[0]), NULL, 4U,
                          parser_stack, &task_control[PARSER_TASK]);
    tasks[COMMAND_TASK] = xTaskCreateStatic(Task_CommandExec, "Task_CommandExec",
                          sizeof(command_stack) / sizeof(command_stack[0]), NULL, 3U,
                          command_stack, &task_control[COMMAND_TASK]);
    tasks[TELEMETRY_TASK] = xTaskCreateStatic(Task_Telemetry, "Task_Telemetry",
                          sizeof(telemetry_stack) / sizeof(telemetry_stack[0]), NULL, 2U,
                          telemetry_stack, &task_control[TELEMETRY_TASK]);
    tasks[MONITOR_TASK] = xTaskCreateStatic(Task_Monitor, "Task_Monitor",
                          sizeof(monitor_stack) / sizeof(monitor_stack[0]), NULL, 1U,
                          monitor_stack, &task_control[MONITOR_TASK]);
    for (uint32_t i = 0U; i < TASK_COUNT; ++i) {
        configASSERT(tasks[i] != NULL);
    }
    vTaskStartScheduler();
    gateway_rtos_assert(__FILE__, __LINE__);
    return 1;
}
