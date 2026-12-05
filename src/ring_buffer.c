#include "ring_buffer.h"

#include <string.h>

#include "stm32f411xe.h"

#define RING_BUFFER_MASK (RING_BUFFER_SIZE - 1U)

_Static_assert((RING_BUFFER_SIZE & RING_BUFFER_MASK) == 0U,
               "The ring capacity must be a power of two");

static uint32_t minimum(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}

void rb_init(ring_buffer_t *ring) {
    ring->head = 0U;
    ring->tail = 0U;
    ring->high_watermark = 0U;
    ring->dropped_bytes = 0U;
}

uint32_t rb_push_span(ring_buffer_t *ring, const uint8_t *source, uint32_t count) {
    const uint32_t head = ring->head;
    const uint32_t used = head - ring->tail;
    const uint32_t accepted = minimum(count, RING_BUFFER_SIZE - used);
    const uint32_t offset = head & RING_BUFFER_MASK;
    const uint32_t first = minimum(accepted, RING_BUFFER_SIZE - offset);

    __DMB();  // Acquire slots released by the consumer.
    memcpy(&ring->bytes[offset], source, first);
    memcpy(ring->bytes, source + first, accepted - first);
    __DMB();  // Publish data before its write index.
    ring->head = head + accepted;

    if (used + accepted > ring->high_watermark) {
        ring->high_watermark = used + accepted;
    }
    ring->dropped_bytes += count - accepted;
    return accepted;
}

uint32_t rb_peek_span(const ring_buffer_t *ring, const uint8_t **bytes) {
    const uint32_t tail = ring->tail;
    const uint32_t available = ring->head - tail;
    const uint32_t offset = tail & RING_BUFFER_MASK;
    __DMB();  // Acquire bytes published by the producer.
    *bytes = &ring->bytes[offset];
    return minimum(available, RING_BUFFER_SIZE - offset);
}

void rb_consume(ring_buffer_t *ring, uint32_t count) {
    __DMB();  // Finish reading before the producer can reuse the slots.
    ring->tail += count;
}
