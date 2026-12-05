#include "uart_dma.h"

#include "queue.h"
#include "semphr.h"
#include "stm32f411xe.h"
#include "ring_buffer.h"

#define DMA_RX_SIZE 512U
#define TX_BUFFER_COUNT 32U
#define USART2_BAUD 921600U
#define USART2_APB_CLOCK 50000000U
#define DMA_IRQ_PRIORITY (configMAX_SYSCALL_INTERRUPT_PRIORITY >> (8U - configPRIO_BITS))

#define RX_DMA_ERRORS (DMA_HISR_TEIF5 | DMA_HISR_DMEIF5 | DMA_HISR_FEIF5)
// In direct TX mode FEIF can latch while DMA waits for its first memory read.
#define TX_DMA_ERRORS (DMA_HISR_TEIF6 | DMA_HISR_DMEIF6)
#define RX_DMA_CLEAR (DMA_HIFCR_CTCIF5 | DMA_HIFCR_CHTIF5 | DMA_HIFCR_CTEIF5 | \
                      DMA_HIFCR_CDMEIF5 | DMA_HIFCR_CFEIF5)
#define TX_DMA_CLEAR (DMA_HIFCR_CTCIF6 | DMA_HIFCR_CHTIF6 | DMA_HIFCR_CTEIF6 | \
                      DMA_HIFCR_CDMEIF6 | DMA_HIFCR_CFEIF6)
#define USART_RX_ERRORS (USART_SR_ORE | USART_SR_NE | USART_SR_FE | USART_SR_PE)

static uint8_t dma_rx[DMA_RX_SIZE];
static uint32_t last_rx_position;
static ring_buffer_t rx_ring;
static TaskHandle_t parser;
static volatile uint32_t rx_errors;
static volatile uint32_t tx_errors;

static uart_tx_buffer_t tx_buffers[TX_BUFFER_COUNT];
static StaticQueue_t tx_free_control, tx_pending_control;
static uart_tx_buffer_t *tx_free_storage[TX_BUFFER_COUNT];
static uart_tx_buffer_t *tx_pending_storage[TX_BUFFER_COUNT];
static QueueHandle_t tx_free, tx_pending;
static StaticSemaphore_t tx_idle_control;
static SemaphoreHandle_t tx_idle;
static uart_tx_buffer_t *tx_active;

static void disable_stream(DMA_Stream_TypeDef *stream) {
    stream->CR &= ~DMA_SxCR_EN;
    while ((stream->CR & DMA_SxCR_EN) != 0U) {}
}

static void enable_irq(IRQn_Type irq) {
    NVIC_ClearPendingIRQ(irq);
    NVIC_SetPriority(irq, DMA_IRQ_PRIORITY);
    NVIC_EnableIRQ(irq);
}

static void tx_start(uart_tx_buffer_t *buffer) {
    tx_active = buffer;
    DMA1->HIFCR = TX_DMA_CLEAR;
    DMA1_Stream6->M0AR = (uintptr_t)buffer->bytes;
    DMA1_Stream6->NDTR = buffer->length;
    __DMB();
    // Arm the stream before USART2 can request the first byte (AN4031 4.3).
    DMA1_Stream6->CR |= DMA_SxCR_EN;
    (void)DMA1_Stream6->CR;
    USART2->CR3 |= USART_CR3_DMAT;
}

static void rx_sync(BaseType_t *woken) {
    const uint32_t position = (DMA_RX_SIZE - DMA1_Stream5->NDTR) & (DMA_RX_SIZE - 1U);
    const uint32_t previous = last_rx_position;
    if (position == previous) {
        return;
    }

    __DMB();
    if (position > previous) {
        (void)rb_push_span(&rx_ring, &dma_rx[previous], position - previous);
    } else {
        (void)rb_push_span(&rx_ring, &dma_rx[previous], DMA_RX_SIZE - previous);
        (void)rb_push_span(&rx_ring, dma_rx, position);
    }
    last_rx_position = position;
    vTaskNotifyGiveFromISR(parser, woken);
}

void uart2_dma_init(TaskHandle_t parser_task) {
    parser = parser_task;
    rb_init(&rx_ring);
    tx_free = xQueueCreateStatic(TX_BUFFER_COUNT, sizeof(uart_tx_buffer_t *),
                                 (uint8_t *)tx_free_storage, &tx_free_control);
    tx_pending = xQueueCreateStatic(TX_BUFFER_COUNT, sizeof(uart_tx_buffer_t *),
                                    (uint8_t *)tx_pending_storage, &tx_pending_control);
    tx_idle = xSemaphoreCreateBinaryStatic(&tx_idle_control);
    configASSERT(tx_free != NULL && tx_pending != NULL && tx_idle != NULL);
    configASSERT(xSemaphoreGive(tx_idle) == pdTRUE);
    for (uint32_t i = 0U; i < TX_BUFFER_COUNT; ++i) {
        uart_tx_buffer_t *buffer = &tx_buffers[i];
        configASSERT(xQueueSend(tx_free, &buffer, 0U) == pdTRUE);
    }

    RCC->AHB1ENR |= RCC_AHB1ENR_GPIOAEN | RCC_AHB1ENR_DMA1EN;
    RCC->APB1ENR |= RCC_APB1ENR_USART2EN;
    (void)RCC->AHB1ENR;
    (void)RCC->APB1ENR;

    GPIOA->AFR[0] = (GPIOA->AFR[0] & ~(GPIO_AFRL_AFSEL2_Msk | GPIO_AFRL_AFSEL3_Msk)) |
                    (7U << GPIO_AFRL_AFSEL2_Pos) | (7U << GPIO_AFRL_AFSEL3_Pos);
    GPIOA->PUPDR = (GPIOA->PUPDR & ~(GPIO_PUPDR_PUPD2_Msk | GPIO_PUPDR_PUPD3_Msk)) |
                   GPIO_PUPDR_PUPD3_0;
    GPIOA->OSPEEDR |= GPIO_OSPEEDR_OSPEED2_1 | GPIO_OSPEEDR_OSPEED3_1;
    GPIOA->MODER = (GPIOA->MODER & ~(GPIO_MODER_MODER2_Msk | GPIO_MODER_MODER3_Msk)) |
                   GPIO_MODER_MODER2_1 | GPIO_MODER_MODER3_1;

    USART2->CR1 = 0U;
    USART2->CR2 = 0U;
    USART2->CR3 = 0U;
    (void)USART2->SR;
    (void)USART2->DR;
    USART2->BRR = (USART2_APB_CLOCK + USART2_BAUD / 2U) / USART2_BAUD;

    disable_stream(DMA1_Stream5);
    disable_stream(DMA1_Stream6);
    DMA1->HIFCR = RX_DMA_CLEAR | TX_DMA_CLEAR;
    DMA1_Stream5->FCR = 0U;
    DMA1_Stream5->PAR = (uintptr_t)&USART2->DR;
    DMA1_Stream5->M0AR = (uintptr_t)dma_rx;
    DMA1_Stream5->NDTR = DMA_RX_SIZE;
    DMA1_Stream5->CR = (4U << DMA_SxCR_CHSEL_Pos) |
                      DMA_SxCR_MINC | DMA_SxCR_CIRC | DMA_SxCR_PL_1 |
                      DMA_SxCR_HTIE | DMA_SxCR_TCIE | DMA_SxCR_TEIE | DMA_SxCR_DMEIE;

    DMA1_Stream6->FCR = 0U;
    DMA1_Stream6->PAR = (uintptr_t)&USART2->DR;
    DMA1_Stream6->CR = (4U << DMA_SxCR_CHSEL_Pos) | DMA_SxCR_DIR_0 |
                      DMA_SxCR_MINC | DMA_SxCR_PL_0 |
                      DMA_SxCR_TCIE | DMA_SxCR_TEIE | DMA_SxCR_DMEIE;

    // Equal preemption priorities make IDLE and DMA HT/TC one serialized producer.
    enable_irq(USART2_IRQn);
    enable_irq(DMA1_Stream5_IRQn);
    enable_irq(DMA1_Stream6_IRQn);
    DMA1_Stream5->CR |= DMA_SxCR_EN;
    USART2->CR3 = USART_CR3_DMAR | USART_CR3_EIE;
    USART2->CR1 = USART_CR1_TE | USART_CR1_RE | USART_CR1_IDLEIE | USART_CR1_UE;
}

void USART2_IRQHandler(void) {
    const uint32_t status = USART2->SR;
    BaseType_t woken = pdFALSE;
    if ((status & (USART_SR_IDLE | USART_RX_ERRORS)) != 0U) {
        (void)USART2->DR;  // The preceding SR read arms the flag clear.
        if ((status & USART_RX_ERRORS) != 0U) {
            ++rx_errors;
        }
        rx_sync(&woken);
    }
    portYIELD_FROM_ISR(woken);
}

void DMA1_Stream5_IRQHandler(void) {
    const uint32_t status = DMA1->HISR;
    BaseType_t woken = pdFALSE;
    DMA1->HIFCR = RX_DMA_CLEAR;
    if ((status & RX_DMA_ERRORS) != 0U) {
        ++rx_errors;
        disable_stream(DMA1_Stream5);
        rx_sync(&woken);
        DMA1->HIFCR = RX_DMA_CLEAR;
        DMA1_Stream5->NDTR = DMA_RX_SIZE;
        last_rx_position = 0U;
        DMA1_Stream5->CR |= DMA_SxCR_EN;
    } else if ((status & (DMA_HISR_HTIF5 | DMA_HISR_TCIF5)) != 0U) {
        rx_sync(&woken);
    }
    portYIELD_FROM_ISR(woken);
}

void DMA1_Stream6_IRQHandler(void) {
    const uint32_t status = DMA1->HISR;
    BaseType_t woken = pdFALSE;
    DMA1->HIFCR = TX_DMA_CLEAR;
    if ((status & (DMA_HISR_TCIF6 | TX_DMA_ERRORS)) != 0U && tx_active != NULL) {
        if ((status & TX_DMA_ERRORS) != 0U) {
            ++tx_errors;
            disable_stream(DMA1_Stream6);
            DMA1->HIFCR = TX_DMA_CLEAR;
        }
        USART2->CR3 &= ~USART_CR3_DMAT;

        uart_tx_buffer_t *finished = tx_active;
        tx_active = NULL;
        configASSERT(xQueueSendFromISR(tx_free, &finished, &woken) == pdTRUE);
        configASSERT(xSemaphoreGiveFromISR(tx_idle, &woken) == pdTRUE);

        uart_tx_buffer_t *next;
        if (xQueueReceiveFromISR(tx_pending, &next, &woken) == pdTRUE) {
            configASSERT(xSemaphoreTakeFromISR(tx_idle, &woken) == pdTRUE);
            tx_start(next);
        }
    }
    portYIELD_FROM_ISR(woken);
}

uint32_t uart2_rx_peek(const uint8_t **bytes) {
    return rb_peek_span(&rx_ring, bytes);
}

void uart2_rx_consume(uint32_t count) {
    rb_consume(&rx_ring, count);
}

uart_dma_stats_t uart2_dma_get_stats(void) {
    taskENTER_CRITICAL();
    const uart_dma_stats_t result = {
        .rx_high_watermark = rx_ring.high_watermark,
        .rx_dropped_bytes = rx_ring.dropped_bytes,
        .rx_errors = rx_errors,
        .tx_errors = tx_errors
    };
    taskEXIT_CRITICAL();
    return result;
}

uart_tx_buffer_t *uart2_tx_acquire(TickType_t wait) {
    uart_tx_buffer_t *buffer;
    return xQueueReceive(tx_free, &buffer, wait) == pdTRUE ? buffer : NULL;
}

void uart2_tx_submit(uart_tx_buffer_t *buffer, uint16_t length) {
    configASSERT(length >= FRAME_OVERHEAD && length <= FRAME_MAX_SIZE);
    buffer->length = length;
    taskENTER_CRITICAL();
    configASSERT(xQueueSend(tx_pending, &buffer, 0U) == pdTRUE);
    if (xSemaphoreTake(tx_idle, 0U) == pdTRUE) {
        uart_tx_buffer_t *next;
        configASSERT(xQueueReceive(tx_pending, &next, 0U) == pdTRUE);
        tx_start(next);
    }
    taskEXIT_CRITICAL();
}
