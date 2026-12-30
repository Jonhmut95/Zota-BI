#include "uart_protocol.h"

#define UART_FRAME_TIMEOUT_MS 100U
#define UART_PROTOCOL_VERSION 1U

static uint16_t crc16_ccitt_false(const uint8_t *data, uint8_t length)
{
    uint16_t crc = 0xFFFFU;

    for (uint8_t i = 0U; i < length; ++i) {
        crc ^= (uint16_t)data[i] << 8;
        for (uint8_t bit = 0U; bit < 8U; ++bit) {
            crc = (crc & 0x8000U) != 0U
                ? (uint16_t)((crc << 1) ^ 0x1021U)
                : (uint16_t)(crc << 1);
        }
    }

    return crc;
}

static void parser_reset(BiUartParser *parser)
{
    parser->length = 0U;
    parser->expected_length = 0U;
}

static int16_t read_i16_le(const uint8_t *data)
{
    uint16_t raw = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    int32_t value = raw < 0x8000U ? (int32_t)raw : (int32_t)raw - 0x10000L;
    return (int16_t)value;
}

static uint8_t apply_telemetry(const uint8_t *frame,
                               uint32_t now_ms,
                               BiTelemetry *telemetry)
{
    const uint8_t *payload = &frame[5];
    uint8_t payload_length = frame[4];

    if (frame[2] != UART_PROTOCOL_VERSION ||
        frame[3] != BI_TELEMETRY_COMMAND ||
        payload_length != BI_TELEMETRY_LENGTH ||
        payload[0] > 3U || payload[1] > 4U ||
        (payload[6] & 0x80U) != 0U ||
        (payload[21] & 0xF8U) != 0U ||
        (payload[22] & 0xF8U) != 0U ||
        (payload[23] & 0xF0U) != 0U) {
        return 0U;
    }

    telemetry->mode = payload[0];
    telemetry->state = payload[1];
    telemetry->setpoint_deci_c = read_i16_le(&payload[2]);
    telemetry->sensor2_deci_c = read_i16_le(&payload[4]);
    telemetry->sensor_valid_mask = payload[6];
    for (uint8_t i = 0U; i < BI_SENSOR_COUNT; ++i) {
        telemetry->temperatures[i] = read_i16_le(&payload[7U + i * 2U]);
    }
    telemetry->heater_mask = payload[21];
    telemetry->pump_mask = payload[22];
    telemetry->input_mask = payload[23];
    telemetry->rx_bytes = (uint16_t)payload[24] |
                          ((uint16_t)payload[25] << 8);
    telemetry->valid_frames = (uint16_t)payload[26] |
                              ((uint16_t)payload[27] << 8);
    telemetry->crc_errors = (uint16_t)payload[28] |
                            ((uint16_t)payload[29] << 8);
    telemetry->received_at_ms = now_ms;
    telemetry->valid = 1U;
    return 1U;
}

void bi_uart_parser_init(BiUartParser *parser)
{
    parser_reset(parser);
    parser->last_byte_ms = 0U;
    parser->command = 0U;
    parser->command_status = BI_UART_STATUS_OK;
    parser->rx_bytes = 0U;
    parser->frames = 0U;
    parser->crc_errors = 0U;
    parser->last_byte = 0U;
    parser->head_len = 0U;
    parser->a5_hits = 0U;
    for (uint8_t i = 0U; i < BI_UART_HEAD_SIZE; ++i) {
        parser->head[i] = 0U;
    }
}

uint8_t bi_uart_parser_process_byte(BiUartParser *parser,
                                    uint8_t byte,
                                    uint32_t now_ms,
                                    BiTelemetry *telemetry)
{
    ++parser->rx_bytes;
    parser->last_byte = byte;

    if (byte == 0xA5U) {
        ++parser->a5_hits;
    }

    if (parser->length != 0U &&
        (uint32_t)(now_ms - parser->last_byte_ms) > UART_FRAME_TIMEOUT_MS) {
        parser_reset(parser);
    }
    parser->last_byte_ms = now_ms;

    if (parser->length == 0U) {
        if (byte == 0xA5U) {
            parser->frame[0] = byte;
            parser->head[0] = byte;
            parser->head_len = 1U;
            parser->length = 1U;
        }
        return 0U;
    }

    if (parser->length == 1U) {
        if (byte == 0x5AU) {
            parser->frame[parser->length++] = byte;
            parser->head[1] = byte;
            parser->head_len = 2U;
        } else if (byte == 0xA5U) {
            parser->frame[0] = byte;
            parser->head[0] = byte;
            parser->head_len = 1U;
        } else {
            parser_reset(parser);
        }
        return 0U;
    }

    parser->frame[parser->length++] = byte;
    if (parser->length <= BI_UART_HEAD_SIZE) {
        parser->head[parser->length - 1U] = byte;
        parser->head_len = parser->length;
    }
    if (parser->length == 5U) {
        if (parser->frame[2] != UART_PROTOCOL_VERSION ||
            parser->frame[4] > BI_UART_MAX_PAYLOAD) {
            parser_reset(parser);
            return 0U;
        }
        parser->expected_length = (uint8_t)(7U + parser->frame[4]);
    }

    if (parser->expected_length == 0U ||
        parser->length < parser->expected_length) {
        return 0U;
    }

    uint8_t payload_length = parser->frame[4];
    uint16_t expected_crc = (uint16_t)parser->frame[5U + payload_length] |
                            ((uint16_t)parser->frame[6U + payload_length]
                             << 8);
    uint16_t actual_crc = crc16_ccitt_false(&parser->frame[2],
                                            (uint8_t)(3U + payload_length));
    uint8_t event = BI_UART_EVENT_NONE;

    ++parser->frames;
    if (actual_crc != expected_crc) {
        ++parser->crc_errors;
    }

    if (actual_crc == expected_crc) {
        if (parser->frame[3] == BI_UART_COMMAND_ENTER_BOOTLOADER) {
            parser->command = parser->frame[3];
            parser->command_status = BI_UART_STATUS_OK;
            if (payload_length != 4U) {
                parser->command_status = BI_UART_STATUS_BAD_LENGTH;
            } else if (parser->frame[5] != 'B' ||
                       parser->frame[6] != 'O' ||
                       parser->frame[7] != 'O' ||
                       parser->frame[8] != 'T') {
                parser->command_status = BI_UART_STATUS_BAD_VALUE;
            }
            event = BI_UART_EVENT_COMMAND;
        } else if (apply_telemetry(parser->frame, now_ms, telemetry) != 0U) {
            event = BI_UART_EVENT_TELEMETRY;
        }
    }
    parser_reset(parser);
    return event;
}

uint8_t bi_uart_encode_frame(uint8_t command,
                             const uint8_t *payload,
                             uint8_t payload_length,
                             uint8_t *frame,
                             uint8_t frame_capacity)
{
    uint8_t frame_length;
    uint16_t crc;

    if (frame == 0 || payload_length > BI_UART_MAX_PAYLOAD ||
        (payload_length != 0U && payload == 0) ||
        frame_capacity < (uint8_t)(BI_UART_FRAME_OVERHEAD + payload_length)) {
        return 0U;
    }

    frame_length = (uint8_t)(5U + payload_length);
    frame[0] = 0xA5U;
    frame[1] = 0x5AU;
    frame[2] = 1U;
    frame[3] = command;
    frame[4] = payload_length;
    for (uint8_t i = 0U; i < payload_length; ++i) {
        frame[5U + i] = payload[i];
    }

    crc = crc16_ccitt_false(&frame[2], (uint8_t)(3U + payload_length));
    frame[frame_length++] = (uint8_t)(crc & 0xFFU);
    frame[frame_length++] = (uint8_t)(crc >> 8);
    return frame_length;
}
