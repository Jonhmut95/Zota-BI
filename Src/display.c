#include "display.h"

#include "lcd_ks0108.h"

#define TELEMETRY_STALE_MS 3000U

/* Фактическая тактовая частота, сообщается main.c: её видно на экране
 * ожидания телеметрии, чтобы можно было проверить, запустился ли кварц. */
static uint32_t clock_hz = 8000000U;

void display_set_clock(uint32_t frequency_hz)
{
    if (frequency_hz != 0U) {
        clock_hz = frequency_hz;
    }
}

static void clear_rows(char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U])
{
    for (uint8_t row = 0U; row < LCD_TEXT_ROWS; ++row) {
        for (uint8_t column = 0U; column < LCD_COLUMNS; ++column) {
            rows[row][column] = ' ';
        }
        rows[row][LCD_COLUMNS] = '\0';
    }
}

static void put_text(char *row, uint8_t column, const char *text)
{
    while (*text != '\0' && column < LCD_COLUMNS) {
        row[column++] = *text++;
    }
}

/* "8M" для HSI, "12M" для HSE, "72M" для PLL ×6: две цифры, если >= 10 МГц. */
static void put_clock_mhz_at(char *row, uint8_t column, uint32_t frequency_hz)
{
    uint32_t megahertz = frequency_hz / 1000000U;

    if (megahertz >= 10U) {
        row[column++] = (char)('0' + (megahertz / 10U) % 10U);
    }
    row[column] = (char)('0' + megahertz % 10U);
    row[column + 1U] = 'M';
}

static void put_clock_mhz(char *row, uint8_t column)
{
    put_clock_mhz_at(row, column, clock_hz);
}

static void format_temperature(char output[9], int16_t temperature_deci_c,
                               uint8_t is_valid, uint8_t with_unit)
{
    if (is_valid == 0U) {
        output[0] = '-';
        output[1] = '-';
        output[2] = '.';
        output[3] = '-';
        output[4] = '\0';
        return;
    }

    int32_t value = temperature_deci_c;
    uint8_t position = 0U;
    if (value < 0) {
        output[position++] = '-';
        value = -value;
    }

    uint32_t whole = (uint32_t)value / 10U;
    uint8_t digits[5];
    uint8_t digit_count = 0U;
    do {
        digits[digit_count++] = (uint8_t)(whole % 10U);
        whole /= 10U;
    } while (whole != 0U && digit_count < 5U);
    while (digit_count != 0U) {
        output[position++] = (char)('0' + digits[--digit_count]);
    }
    output[position++] = '.';
    output[position++] = (char)('0' + ((uint32_t)value % 10U));
    if (with_unit != 0U) {
        output[position++] = 'C';
    }
    output[position] = '\0';
}

/* Главный экран рисуется графическим слоем на всю панель 128x64: дом с
 * комнатной температурой, уличная температура с подчёркиванием, круг с
 * температурой теплоносителя, два «пропеллера» насосов и прямоугольник с
 * текущей мощностью между ними. */

static uint8_t glyph_count(const char *text)
{
    uint8_t length = 0U;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

static void format_rounded(char output[6], int16_t temperature_deci_c,
                           uint8_t is_valid)
{
    if (is_valid == 0U) {
        output[0] = '-';
        output[1] = '-';
        output[2] = '\0';
        return;
    }

    int32_t value = temperature_deci_c;
    uint8_t position = 0U;
    if (value < 0) {
        output[position++] = '-';
        value = -value;
    }

    uint32_t whole = (uint32_t)(value + 5) / 10U;
    uint8_t digits[4];
    uint8_t digit_count = 0U;
    do {
        digits[digit_count++] = (uint8_t)(whole % 10U);
        whole /= 10U;
    } while (whole != 0U && digit_count < 4U);
    while (digit_count != 0U) {
        output[position++] = (char)('0' + digits[--digit_count]);
    }
    output[position] = '\0';
}

/* Мощность: в протоколе нет поля мощности, активный ТЭН даёт 3 кВт. */
static void format_power(char output[4], uint8_t heater_mask)
{
    uint8_t heaters = 0U;
    for (uint8_t bit = 0U; bit < 3U; ++bit) {
        if ((heater_mask & (1U << bit)) != 0U) {
            ++heaters;
        }
    }

    uint32_t kilowatts = (uint32_t)heaters * 3U;
    uint8_t position = 0U;
    if (kilowatts >= 10U) {
        output[position++] = (char)('0' + kilowatts / 10U);
    }
    output[position++] = (char)('0' + kilowatts % 10U);
    output[position] = '\0';
}

/* Левый край значения, выровненного по центру вместе со знаком градуса. */
static int16_t value_left(int16_t center_x, const char *value)
{
    int16_t total = (int16_t)(glyph_count(value) * 8U) + 4;
    int16_t left = center_x - total / 2;

    if (left < 0) {
        left = 0;
    }
    return left;
}

static void draw_value(int16_t center_x, int16_t text_y, const char *value)
{
    int16_t left = value_left(center_x, value);
    int16_t width = (int16_t)lcd_ks0108_gfx_large(left, text_y, value);

    lcd_ks0108_gfx_rect(left + width + 1, text_y,
                        left + width + 3, text_y + 2);
}

static void draw_underlined_value(int16_t center_x, int16_t text_y,
                                  int16_t underline_y, const char *value)
{
    int16_t left = value_left(center_x, value);
    int16_t width = (int16_t)lcd_ks0108_gfx_large(left, text_y, value);

    lcd_ks0108_gfx_rect(left + width + 1, text_y,
                        left + width + 3, text_y + 2);
    lcd_ks0108_gfx_hline(left, left + width - 1, underline_y);
}

/* Значение вдвое крупнее (цифра 16x24) — для домика, где места больше,
 * чем под обычные крупные цифры. Знак градуса тот же, 3x3. */
static void draw_value_house(int16_t center_x, int16_t text_y,
                             const char *value)
{
    int16_t total = (int16_t)lcd_ks0108_gfx_large2x_width(value) + 4;
    int16_t left = center_x - total / 2;

    if (left < 0) {
        left = 0;
    }
    int16_t width = (int16_t)lcd_ks0108_gfx_large2x(left, text_y, value);

    lcd_ks0108_gfx_rect(left + width + 1, text_y,
                        left + width + 3, text_y + 2);
}

static void draw_propeller(int16_t center_x, int16_t center_y,
                           uint8_t running, uint8_t phase)
{
    /* Шесть положений с шагом 60 градусов: трёхлопастный пропеллер имеет
     * симметрию 120 градусов, поэтому двух фаз было недостаточно и
     * вращение выглядело как мигание. */
    static const int16_t blades[6][3][2] = {
        {{0, 7}, {-6, -4}, {6, -4}},
        {{-2, 7}, {-4, -5}, {7, -1}},
        {{-4, 5}, {-2, -7}, {7, 1}},
        {{-6, 3}, {0, -7}, {6, 4}},
        {{-7, 1}, {2, -7}, {4, 5}},
        {{-7, -1}, {4, -5}, {2, 7}}
    };

    lcd_ks0108_gfx_circle(center_x, center_y, 7);

    if (running == 0U) {
        lcd_ks0108_gfx_pixel(center_x, center_y);
        return;
    }

    /* Лопасти рисуются в 2 пикселя толщиной, иначе на 128x64 панели
     * они выглядят как тонкие нити и пропадают на реальном экране. */
    for (uint8_t index = 0U; index < 3U; ++index) {
        for (int16_t offset = 0; offset < 2; ++offset) {
            lcd_ks0108_gfx_line(center_x + offset, center_y,
                                center_x + blades[phase][index][0],
                                center_y + blades[phase][index][1]);
        }
    }

    for (int16_t dy = -1; dy <= 1; ++dy) {
        for (int16_t dx = -1; dx <= 1; ++dx) {
            lcd_ks0108_gfx_pixel(center_x + dx, center_y + dy);
        }
    }
}

/* Три ячейки ТЭН внутри коробки мощности: заполненная = включён. */
static void draw_heater_cells(int16_t first_x, int16_t y, uint8_t heater_mask)
{
    for (uint8_t index = 0U; index < 3U; ++index) {
        int16_t left = first_x + (int16_t)index * 6;

        lcd_ks0108_gfx_rect(left, y, left + 3, y + 3);
        if ((heater_mask & (1U << index)) != 0U) {
            lcd_ks0108_gfx_fill(left + 1, y + 1, left + 2, y + 2);
        }
    }
}

static void display_main(const BiTelemetry *telemetry, uint32_t now_ms)
{
    char value[6];
    char power[4];

    lcd_ks0108_gfx_clear();

    /* Дом: комнатная температура, датчик 1 — крупным 2x-шрифтом.
     * Домик расширен (крыша до x=1..51), чтобы "-22" вдвое крупнее
     * помещалось с знаком градуса. Крыша рисуется штрихом в 2 пикселя,
     * чтобы не выглядеть тонкой линией на низком разрешении. */
    for (int16_t y = 0; y <= 18; ++y) {
        int16_t slope = (int16_t)((y * 25) / 18);
        lcd_ks0108_gfx_pixel(26 - slope, y);
        lcd_ks0108_gfx_pixel(26 - slope + 1, y);
        lcd_ks0108_gfx_pixel(26 + slope, y);
        lcd_ks0108_gfx_pixel(26 + slope - 1, y);
    }
    lcd_ks0108_gfx_rect(1, 18, 51, 46);
    format_rounded(value, telemetry->temperatures[0],
                   (uint8_t)(telemetry->sensor_valid_mask & 0x01U));
    draw_value_house(26, 20, value);

    /* Улица: датчик 3, значение подчёркнуто. Сдвинуто вправо на 2 пикселя
     * из-за расширенного домика. */
    format_rounded(value, telemetry->temperatures[2],
                   (uint8_t)(telemetry->sensor_valid_mask & 0x04U));
    draw_underlined_value(67, 24, 38, value);

    /* Теплоноситель: датчик 2 в круге. */
    lcd_ks0108_gfx_circle(104, 26, 17);
    format_rounded(value, telemetry->temperatures[1],
                   (uint8_t)(telemetry->sensor_valid_mask & 0x02U));
    draw_value(104, 20, value);

    /* Насосы: левый — насос 3 электрокотла, правый — насос 2
     * твердотопливного котла. Рабочий насос показан «вращающимся»
     * пропеллером: один шаг (60 градусов) на каждые 250 мс. */
    uint8_t phase = (uint8_t)((now_ms / 250U) % 6U);
    draw_propeller(14, 55, (uint8_t)((telemetry->pump_mask & 0x04U) != 0U),
                   phase);
    draw_propeller(114, 55,
                   (uint8_t)((telemetry->pump_mask & 0x02U) != 0U), phase);

    /* Текущая мощность электрокотла и состояние трёх ТЭН. */
    lcd_ks0108_gfx_rect(30, 48, 98, 62);
    format_power(power, telemetry->heater_mask);
    int16_t number_width = (int16_t)(glyph_count(power) * 8U);
    int16_t total_width = number_width + 18;  /* цифра + пробел + "кВт" */
    int16_t text_left = 31 + (int16_t)((67 - total_width) / 2);
    lcd_ks0108_gfx_large(text_left, 49, power);
    lcd_ks0108_gfx_text(text_left + number_width + 1, 52, "кВт");
    draw_heater_cells(80, 52, telemetry->heater_mask);

    lcd_ks0108_gfx_flush();
}

static void display_temperatures(char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U],
                                 const BiTelemetry *telemetry)
{
    char temperature[9];
    uint8_t valid_sensors = 0U;

    for (uint8_t sensor = 0U; sensor < BI_SENSOR_COUNT; ++sensor) {
        uint8_t row = (uint8_t)(sensor / 2U);
        uint8_t column = (uint8_t)((sensor % 2U) * 8U);
        uint8_t is_valid = (uint8_t)(telemetry->sensor_valid_mask &
                                     (1U << sensor));
        format_temperature(temperature, telemetry->temperatures[sensor],
                           is_valid, 0U);
        if (is_valid != 0U) {
            ++valid_sensors;
        }
        rows[row][column] = (char)('1' + sensor);
        rows[row][column + 1U] = ':';
        put_text(rows[row], (uint8_t)(column + 2U), temperature);
    }

    put_text(rows[3], 9U, "S:");
    rows[3][11] = (char)('0' + valid_sensors);
    rows[3][12] = '/';
    rows[3][13] = '7';
    put_text(rows[3], 14U, "CLK ");
    put_clock_mhz(rows[3], 18U);
}

/* Экран ожидания: телеметрии ещё нет или она устарела. Показываем только
 * факт ожидания и частоту ядра — этого достаточно, чтобы понять, что
 * прошивка жива и ждёт данные по UART. */
static void display_no_link(char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U])
{
    put_text(rows[0], 0U, "ZOTA");
    put_text(rows[0], 12U, "CLK ");
    put_clock_mhz(rows[0], 16U);

    put_text(rows[1], 0U, "WAITING FOR UART");

    put_text(rows[3], 0U, "NO TELEMETRY");
}

static void display_rows(char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U])
{
    for (uint8_t row = 0U; row < LCD_TEXT_ROWS; ++row) {
        lcd_ks0108_write_line(row, rows[row]);
    }
}

void display_update(const BiTelemetry *telemetry, uint32_t now_ms,
                    uint8_t page)
{
    char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U];

    if (telemetry->valid == 0U ||
        (uint32_t)(now_ms - telemetry->received_at_ms) > TELEMETRY_STALE_MS) {
        clear_rows(rows);
        display_no_link(rows);
        display_rows(rows);
        return;
    }

    clear_rows(rows);
    if ((page % 2U) == 0U) {
        display_main(telemetry, now_ms);
        return;
    }

    display_temperatures(rows, telemetry);
    display_rows(rows);
}

void display_show_settings(uint8_t contrast_percent, uint32_t clock_hz)
{
    char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U];

    clear_rows(rows);
    put_text(rows[0], 0U, "SETTINGS");
    put_text(rows[1], 0U, "CONTRAST");
    rows[1][9] = (char)('0' + (contrast_percent / 10U) % 10U);
    rows[1][10] = (char)('0' + contrast_percent % 10U);
    rows[1][11] = '%';
    put_text(rows[2], 0U, "CLOCK");
    put_clock_mhz_at(rows[2], 6U, clock_hz);
    put_text(rows[3], 0U, "2 CONTRAST 4 EXIT");
    display_rows(rows);
}

void display_show_contrast(uint8_t contrast_percent)
{
    char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U];

    clear_rows(rows);
    put_text(rows[0], 0U, "CONTRAST");
    rows[0][9] = (char)('0' + (contrast_percent / 10U) % 10U);
    rows[0][10] = (char)('0' + contrast_percent % 10U);
    rows[0][11] = '%';
    put_text(rows[2], 0U, "1 LEFT 3 RIGHT");
    put_text(rows[3], 0U, "4 BACK");

    lcd_ks0108_write_line(0U, rows[0]);
    lcd_ks0108_write_bar(1U, contrast_percent);
    lcd_ks0108_write_line(2U, rows[2]);
    lcd_ks0108_write_line(3U, rows[3]);
}

void display_show_button_error(void)
{
    char rows[LCD_TEXT_ROWS][LCD_COLUMNS + 1U];

    clear_rows(rows);
    put_text(rows[0], 0U, "BUTTON INPUT");
    put_text(rows[1], 0U, "ADC INIT ERROR");
    put_text(rows[2], 0U, "CHECK PC0");
    display_rows(rows);
}
