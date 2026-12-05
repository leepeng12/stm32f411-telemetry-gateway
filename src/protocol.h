#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>

#define FRAME_SOF_1         0xAAU
#define FRAME_SOF_2         0x55U
#define FRAME_MAX_PAYLOAD   64U
#define FRAME_PAYLOAD_OFFSET 4U
#define FRAME_OVERHEAD      6U
#define FRAME_MAX_SIZE      (FRAME_MAX_PAYLOAD + FRAME_OVERHEAD)

#define FRAME_RESPONSE_BIT  0x80U
#define FRAME_TELEMETRY     0x40U

typedef enum {
    CMD_PING = 0x01U,
    CMD_LED_CTRL = 0x02U,
    CMD_GET_STATS = 0x03U,
    CMD_SET_RATE = 0x04U
} gateway_cmd_t;

typedef enum {
    ACK_OK = 0U,
    ACK_INVALID_PAYLOAD = 1U,
    ACK_UNKNOWN_CMD = 2U
} gateway_ack_t;

typedef struct {
    uint8_t cmd;
    uint8_t len;
    uint8_t payload[FRAME_MAX_PAYLOAD];
} telemetry_frame_t;

typedef struct {
    uint32_t valid_frames;
    uint32_t crc_errors;
    uint32_t length_errors;
} protocol_stats_t;

void protocol_init(void);
// Keep the same caller-owned frame until this function returns true.
bool protocol_feed_byte(uint8_t byte, telemetry_frame_t *frame);
const protocol_stats_t *protocol_get_stats(void);
// Write the payload at FRAME_PAYLOAD_OFFSET before finalizing the DMA buffer.
uint16_t protocol_finish_frame(uint8_t *wire, uint8_t cmd, uint8_t len);

#endif
