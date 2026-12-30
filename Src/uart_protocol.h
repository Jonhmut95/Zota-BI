#ifndef UART_PROTOCOL_H
#define UART_PROTOCOL_H

#include <stdint.h>

#define BI_UART_MAX_PAYLOAD 32U
#define BI_UART_FRAME_OVERHEAD 7U
#define BI_UART_MAX_FRAME \
    (BI_UART_MAX_PAYLOAD + BI_UART_FRAME_OVERHEAD)
#define BI_TELEMETRY_COMMAND 0x10U
#define BI_TELEMETRY_LENGTH 30U
#define BI_SENSOR_COUNT 7U
#define BI_UART_COMMAND_ENTER_BOOTLOADER 0x07U
#define BI_UART_COMMAND_SELF_TEST 0x00U
#define BI_UART_EVENT_NONE 0U
#define BI_UART_EVENT_TELEMETRY 1U
#define BI_UART_EVENT_COMMAND 2U
#define BI_UART_STATUS_OK 0x00U
#define BI_UART_STATUS_BAD_LENGTH 0x01U
#define BI_UART_STATUS_BAD_VALUE 0x02U
#define BI_UART_STATUS_BOOTLOADER_ERROR 0x05U
/* Размер окна для диагностики: первые 8 байтов последней попытки собрать
 * кадр (начиная с A5). Кадр всегда начинается с A5 5A, поэтому именно
 * начало, а не хвост, показывает, что реально передаёт передатчик. */
#define BI_UART_HEAD_SIZE 8U

typedef struct {
    uint8_t mode;
    uint8_t state;
    int16_t setpoint_deci_c;
    int16_t sensor2_deci_c;
    uint8_t sensor_valid_mask;
    int16_t temperatures[BI_SENSOR_COUNT];
    uint8_t heater_mask;
    uint8_t pump_mask;
    uint8_t input_mask;
    uint16_t rx_bytes;
    uint16_t valid_frames;
    uint16_t crc_errors;
    uint32_t received_at_ms;
    uint8_t valid;
} BiTelemetry;

typedef struct {
    uint8_t frame[BI_UART_MAX_FRAME];
    uint8_t length;
    uint8_t expected_length;
    uint32_t last_byte_ms;
    uint8_t command;
    uint8_t command_status;
    /* Счётчики самого экрана: они полезны именно тогда, когда телеметрии
     * нет, и показывают, живёт ли вообще линия UART. */
    uint16_t rx_bytes;
    uint16_t frames;
    uint16_t crc_errors;
    uint8_t last_byte;
    /* Первые BI_UART_HEAD_SIZE байтов последней попытки собрать кадр:
     * заполняется, только если в потоке встретился 0xA5. */
    uint8_t head[BI_UART_HEAD_SIZE];
    uint8_t head_len;
    /* Сколько раз в потоке встречался 0xA5. Если ноль — передатчик не
     * отправляет протокол (или USART его не распознаёт). */
    uint16_t a5_hits;
} BiUartParser;

void bi_uart_parser_init(BiUartParser *parser);
uint8_t bi_uart_parser_process_byte(BiUartParser *parser,
                                    uint8_t byte,
                                    uint32_t now_ms,
                                    BiTelemetry *telemetry);
uint8_t bi_uart_encode_frame(uint8_t command,
                             const uint8_t *payload,
                             uint8_t payload_length,
                             uint8_t *frame,
                             uint8_t frame_capacity);

#endif
