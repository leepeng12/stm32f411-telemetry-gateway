#ifndef UART_DMA_H
#define UART_DMA_H

#include "FreeRTOS.h"
#include "task.h"
#include "protocol.h"

typedef struct {
    uint8_t bytes[FRAME_MAX_SIZE];
    uint16_t length;
} uart_tx_buffer_t;

typedef struct {
    uint32_t rx_high_watermark;
    uint32_t rx_dropped_bytes;
    uint32_t rx_errors;
    uint32_t tx_errors;
} uart_dma_stats_t;

void uart2_dma_init(TaskHandle_t parser_task);
uint32_t uart2_rx_peek(const uint8_t **bytes);
void uart2_rx_consume(uint32_t count);
uart_dma_stats_t uart2_dma_get_stats(void);

// A task owns the buffer from acquire until submit. DMA owns it after submit.
uart_tx_buffer_t *uart2_tx_acquire(TickType_t wait);
void uart2_tx_submit(uart_tx_buffer_t *buffer, uint16_t length);

#endif
