#include "protocol.h"

typedef enum {
    WAIT_SOF1, WAIT_SOF2, WAIT_CMD, WAIT_LEN, WAIT_PAYLOAD, WAIT_CRC_L, WAIT_CRC_H
} parser_state_t;

static parser_state_t state;
static uint8_t payload_index;
static uint16_t crc;
static uint8_t received_crc_low;
static protocol_stats_t stats;

static uint16_t crc16_update(uint16_t value, uint8_t byte) {
    value ^= byte;
    for (uint32_t bit = 0U; bit < 8U; ++bit) {
        value = (value & 1U) != 0U ? (value >> 1U) ^ 0xA001U : value >> 1U;
    }
    return value;
}

void protocol_init(void) {
    state = WAIT_SOF1;
    stats = (protocol_stats_t){0};
}

bool protocol_feed_byte(uint8_t byte, telemetry_frame_t *frame) {
    switch (state) {
        case WAIT_SOF1:
            if (byte == FRAME_SOF_1) {
                state = WAIT_SOF2;
            }
            break;

        case WAIT_SOF2:
            if (byte == FRAME_SOF_2) {
                state = WAIT_CMD;
            } else if (byte != FRAME_SOF_1) {
                state = WAIT_SOF1;
            }
            break;

        case WAIT_CMD:
            frame->cmd = byte;
            crc = crc16_update(0xFFFFU, byte);
            state = WAIT_LEN;
            break;

        case WAIT_LEN:
            if (byte > FRAME_MAX_PAYLOAD) {
                ++stats.length_errors;
                state = byte == FRAME_SOF_1 ? WAIT_SOF2 : WAIT_SOF1;
                break;
            }
            frame->len = byte;
            crc = crc16_update(crc, byte);
            payload_index = 0U;
            state = byte == 0U ? WAIT_CRC_L : WAIT_PAYLOAD;
            break;

        case WAIT_PAYLOAD:
            frame->payload[payload_index++] = byte;
            crc = crc16_update(crc, byte);
            if (payload_index == frame->len) {
                state = WAIT_CRC_L;
            }
            break;

        case WAIT_CRC_L:
            received_crc_low = byte;
            state = WAIT_CRC_H;
            break;

        case WAIT_CRC_H:
            if (crc == (uint16_t)(received_crc_low | ((uint16_t)byte << 8U))) {
                ++stats.valid_frames;
                state = WAIT_SOF1;
                return true;
            }
            ++stats.crc_errors;
            state = byte == FRAME_SOF_1 ? WAIT_SOF2 : WAIT_SOF1;
            break;
    }
    return false;
}

const protocol_stats_t *protocol_get_stats(void) {
    return &stats;
}

uint16_t protocol_finish_frame(uint8_t *wire, uint8_t cmd, uint8_t len) {
    wire[0] = FRAME_SOF_1;
    wire[1] = FRAME_SOF_2;
    wire[2] = cmd;
    wire[3] = len;
    const uint16_t payload_end = (uint16_t)(FRAME_PAYLOAD_OFFSET + len);
    uint16_t value = 0xFFFFU;
    for (uint16_t i = 2U; i < payload_end; ++i) {
        value = crc16_update(value, wire[i]);
    }
    wire[payload_end] = (uint8_t)value;
    wire[payload_end + 1U] = (uint8_t)(value >> 8U);
    return (uint16_t)(payload_end + 2U);
}
