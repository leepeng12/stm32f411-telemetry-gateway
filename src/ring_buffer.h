#ifndef RING_BUFFER_H
#define RING_BUFFER_H

#include <stdint.h>

#define RING_BUFFER_SIZE 1024U

typedef struct {
    uint8_t bytes[RING_BUFFER_SIZE];
    volatile uint32_t head;  // Written by the IRQ producer.
    volatile uint32_t tail;  // Written by the parser task.
    volatile uint32_t high_watermark;
    volatile uint32_t dropped_bytes;
} ring_buffer_t;

void rb_init(ring_buffer_t *ring);
uint32_t rb_push_span(ring_buffer_t *ring, const uint8_t *source, uint32_t count);
uint32_t rb_peek_span(const ring_buffer_t *ring, const uint8_t **bytes);
void rb_consume(ring_buffer_t *ring, uint32_t count);

#endif
