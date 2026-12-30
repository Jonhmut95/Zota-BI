/* Driver for the HTM12864K-11Y-N5P module (HOTDISPLAY), KS0108 compatible.
 * The board wiring is fixed to the module datasheet pinout:
 * DB0..DB7 = PB0..PB7, E = PB8, /RST = PB9, RS = PB10,
 * CS1 = PB11, CS2 = PB12, R/W = PB13 (write-only, held low).
 */

#include "lcd_ks0108.h"

#include "stm32f1_regs.h"

#define LCD_BACKLIGHT_PIN (1U << 0)
#define LCD_DATA_MASK 0x00FFU
#define LCD_CONTROL_MASK 0x3F00U
#define LCD_RS_PIN (1U << 10)
#define LCD_RW_PIN (1U << 13)
#define LCD_ENABLE_PIN (1U << 8)
#define LCD_CS1_PIN (1U << 11)
#define LCD_CS2_PIN (1U << 12)
#define LCD_RESET_PIN (1U << 9)
#define KS0108_PAGE_COUNT 8U
#define KS0108_CHIP_WIDTH 64U
#define KS0108_VISIBLE_PAGE_OFFSET 2U
#define LCD_CONTRAST_PWM_HZ 4000U

static uint8_t bar_initialized;
static uint8_t previous_bar_percent;
static char previous_lines[LCD_TEXT_ROWS][LCD_COLUMNS];
static uint8_t initialized_lines[LCD_TEXT_ROWS];
#define GFX_PAGES (LCD_GFX_HEIGHT / 8U)
static uint8_t gfx_frame[GFX_PAGES][LCD_GFX_WIDTH];
static uint8_t gfx_previous[GFX_PAGES][LCD_GFX_WIDTH];
static uint8_t gfx_active;

static void delay_cycles(volatile uint32_t count)
{
    while (count != 0U) {
        --count;
    }
}

/* main.c выбирает источник тактовой частоты (кварц 12 МГц на OSC_IN/OSC_OUT,
 * при его отказе — внутренний RC 8 МГц) и сообщает её сюда, поэтому все
 * задержки ниже задаются в реальном времени и не зависят от частоты.
 * Значения по умолчанию соответствуют HSI 8 МГц. */
static uint32_t cpu_clock_hz = 8000000UL;
static uint32_t tim2_clock_hz = 8000000UL;   /* TIM2 сидит на APB1, не на HCLK */
static uint32_t cycles_per_microsecond = 8UL;
static uint32_t cycles_per_millisecond = 8000UL;

void lcd_ks0108_set_clock(uint32_t clock_hz)
{
    if (clock_hz == 0U) {
        return;
    }
    cpu_clock_hz = clock_hz;
    tim2_clock_hz = clock_hz;
    cycles_per_microsecond = clock_hz / 1000000UL;
    cycles_per_millisecond = clock_hz / 1000UL;
}

/* Частота, которую реально видит TIM2 (PWM контраста). Она отличается от
 * HCLK: TIM2 сидит на APB1, а таймеры APB1 на STM32F103 тактируются вдвое
 * быстрее APB1, когда PPRE1 делит. При 72 МГц и PPRE1 = /4 TIM2 работает
 * на 36 МГц, а не на 72. */
void lcd_ks0108_set_timer_clock(uint32_t clock_hz)
{
    if (clock_hz != 0U) {
        tim2_clock_hz = clock_hz;
    }
}

static void delay_ns(uint32_t nanoseconds)
{
    delay_cycles((cycles_per_microsecond * nanoseconds) / 1000UL);
}

static void delay_ms(uint32_t milliseconds)
{
    while (milliseconds-- != 0U) {
        delay_cycles(cycles_per_millisecond);
    }
}

static void control_set(uint32_t pin, uint8_t high)
{
    if (high != 0U) {
        GPIOB->BSRR = pin;
    } else {
        GPIOB->BRR = pin;
    }
}

static void cs_deassert(void)
{
    GPIOB->BSRR = LCD_CS1_PIN | LCD_CS2_PIN;
}

static void select_chip(uint8_t chip)
{
    cs_deassert();
    GPIOB->BRR = (chip == 0U) ? LCD_CS1_PIN : LCD_CS2_PIN;
}

static void pulse_enable(void)
{
    delay_ns(2500U);
    control_set(LCD_ENABLE_PIN, 1U);
    delay_ns(2500U);
    control_set(LCD_ENABLE_PIN, 0U);
    delay_ns(2500U);
}

static void write_command(uint8_t command)
{
    control_set(LCD_RS_PIN, 0U);
    control_set(LCD_RW_PIN, 0U);
    GPIOB->BSRR = ((uint32_t)(~command) & LCD_DATA_MASK) << 16;
    GPIOB->BSRR = command;
    pulse_enable();
    delay_ns(2000U);
}

static void write_data(uint8_t data)
{
    control_set(LCD_RS_PIN, 1U);
    control_set(LCD_RW_PIN, 0U);
    GPIOB->BSRR = ((uint32_t)(~data) & LCD_DATA_MASK) << 16;
    GPIOB->BSRR = data;
    pulse_enable();
}

static void set_page_and_column(uint8_t page, uint8_t column)
{
    write_command((uint8_t)(0xB8U | page));
    write_command((uint8_t)(0x40U | column));
}

static void configure_pin_mode(uint32_t *configuration, uint8_t pin,
                               uint32_t nibble)
{
    uint8_t shift = (uint8_t)((pin & 7U) * 4U);
    *configuration = (*configuration & ~((uint32_t)0xFU << shift)) |
                     (nibble << shift);
}

static void configure_output_pin(uint32_t *configuration, uint8_t pin)
{
    configure_pin_mode(configuration, pin, 0x2U);
}

static void configure_port_pin(GpioRegisters *port, uint8_t pin,
                               uint32_t nibble)
{
    if (pin < 8U) {
        uint32_t crl = port->CRL;
        configure_pin_mode(&crl, pin, nibble);
        port->CRL = crl;
    } else {
        uint32_t crh = port->CRH;
        configure_pin_mode(&crh, pin, nibble);
        port->CRH = crh;
    }
}

static void configure_gpio(void)
{
    uint32_t gpio_b_crl = GPIOB->CRL;
    uint32_t gpio_b_crh = GPIOB->CRH;

    GPIOB->BRR = LCD_DATA_MASK | LCD_CONTROL_MASK;
    GPIOB->BSRR = LCD_RESET_PIN | LCD_CS1_PIN | LCD_CS2_PIN;
    GPIOA->BSRR = LCD_BACKLIGHT_PIN;
    GPIOA->CRL = (GPIOA->CRL & ~0xFU) | 0x2U;

    for (uint8_t pin = 0U; pin < 8U; ++pin) {
        configure_output_pin(&gpio_b_crl, pin);
    }
    for (uint8_t pin = 8U; pin < 14U; ++pin) {
        configure_output_pin(&gpio_b_crh, pin);
    }
    GPIOB->CRL = gpio_b_crl;
    GPIOB->CRH = gpio_b_crh;
    cs_deassert();
}

static const char font_characters[] =
    " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:-.,/%<+";

static const uint8_t font_columns[][5] = {
    {0x00U,0x00U,0x00U,0x00U,0x00U},
    {0x7EU,0x11U,0x11U,0x11U,0x7EU},
    {0x7FU,0x49U,0x49U,0x49U,0x36U},
    {0x3EU,0x41U,0x41U,0x41U,0x22U},
    {0x7FU,0x41U,0x41U,0x22U,0x1CU},
    {0x7FU,0x49U,0x49U,0x49U,0x41U},
    {0x7FU,0x09U,0x09U,0x09U,0x01U},
    {0x3EU,0x41U,0x49U,0x49U,0x7AU},
    {0x7FU,0x08U,0x08U,0x08U,0x7FU},
    {0x00U,0x41U,0x7FU,0x41U,0x00U},
    {0x20U,0x40U,0x41U,0x3FU,0x01U},
    {0x7FU,0x08U,0x14U,0x22U,0x41U},
    {0x7FU,0x40U,0x40U,0x40U,0x40U},
    {0x7FU,0x02U,0x04U,0x02U,0x7FU},
    {0x7FU,0x04U,0x08U,0x10U,0x7FU},
    {0x3EU,0x41U,0x41U,0x41U,0x3EU},
    {0x7FU,0x09U,0x09U,0x09U,0x06U},
    {0x3EU,0x41U,0x51U,0x21U,0x5EU},
    {0x7FU,0x09U,0x19U,0x29U,0x46U},
    {0x46U,0x49U,0x49U,0x49U,0x31U},
    {0x01U,0x01U,0x7FU,0x01U,0x01U},
    {0x3FU,0x40U,0x40U,0x40U,0x3FU},
    {0x1FU,0x20U,0x40U,0x20U,0x1FU},
    {0x3FU,0x40U,0x38U,0x40U,0x3FU},
    {0x63U,0x14U,0x08U,0x14U,0x63U},
    {0x07U,0x08U,0x70U,0x08U,0x07U},
    {0x61U,0x51U,0x49U,0x45U,0x43U},
    {0x3EU,0x51U,0x49U,0x45U,0x3EU},
    {0x00U,0x42U,0x7FU,0x40U,0x00U},
    {0x42U,0x61U,0x51U,0x49U,0x46U},
    {0x21U,0x41U,0x45U,0x4BU,0x31U},
    {0x18U,0x14U,0x12U,0x7FU,0x10U},
    {0x27U,0x45U,0x45U,0x45U,0x39U},
    {0x3CU,0x4AU,0x49U,0x49U,0x30U},
    {0x01U,0x71U,0x09U,0x05U,0x03U},
    {0x36U,0x49U,0x49U,0x49U,0x36U},
    {0x06U,0x49U,0x49U,0x29U,0x1EU},
    {0x00U,0x36U,0x36U,0x00U,0x00U},
    {0x08U,0x08U,0x08U,0x08U,0x08U},
    {0x00U,0x60U,0x60U,0x00U,0x00U},
    {0x00U,0x20U,0x60U,0x40U,0x00U},
    {0x20U,0x10U,0x08U,0x04U,0x02U},
    {0x63U,0x13U,0x08U,0x64U,0x63U},
    {0x10U,0x28U,0x44U,0x02U,0x01U},
    {0x08U,0x08U,0x3EU,0x08U,0x08U}
};

/* Кириллица 5x7 пикселя в том же столбцовом формате (бит 0 = верхняя строка).
 * Индекс 0..31 = буквы А..Я в алфавитном порядке (Ё отсутствует). */
static const uint8_t cyrillic_glyphs[][5] = {
    {0x7EU,0x09U,0x09U,0x09U,0x7EU},  /* А */
    {0x7FU,0x09U,0x09U,0x09U,0x7EU},  /* Б */
    {0x7FU,0x49U,0x49U,0x49U,0x36U},  /* В */
    {0x7FU,0x41U,0x41U,0x41U,0x41U},  /* Г */
    {0x7EU,0x41U,0x01U,0x41U,0x7EU},  /* Д */
    {0x7FU,0x49U,0x49U,0x49U,0x41U},  /* Е */
    {0x7FU,0x08U,0x7FU,0x08U,0x7FU},  /* Ж */
    {0x36U,0x49U,0x49U,0x49U,0x36U},  /* З */
    {0x7FU,0x00U,0x00U,0x00U,0x7FU},  /* И */
    {0x7EU,0x01U,0x01U,0x01U,0x7EU},  /* Й */
    {0x7FU,0x08U,0x14U,0x22U,0x41U},  /* К */
    {0x7CU,0x02U,0x01U,0x01U,0x7EU},  /* Л */
    {0x7FU,0x02U,0x0CU,0x02U,0x7FU},  /* М */
    {0x7FU,0x08U,0x08U,0x08U,0x7FU},  /* Н */
    {0x3EU,0x41U,0x41U,0x41U,0x3EU},  /* О */
    {0x7FU,0x01U,0x01U,0x01U,0x7FU},  /* П */
    {0x7FU,0x09U,0x09U,0x09U,0x06U},  /* Р */
    {0x3EU,0x41U,0x41U,0x41U,0x41U},  /* С */
    {0x01U,0x01U,0x7FU,0x01U,0x01U},  /* Т */
    {0x07U,0x08U,0x78U,0x08U,0x07U},  /* У */
    {0x1CU,0x22U,0x63U,0x22U,0x1CU},  /* Ф */
    {0x77U,0x08U,0x08U,0x08U,0x77U},  /* Х */
    {0x3EU,0x41U,0x41U,0x41U,0x61U},  /* Ц */
    {0x0FU,0x08U,0x78U,0x08U,0x0FU},  /* Ч */
    {0x7FU,0x40U,0x40U,0x40U,0x7FU},  /* Ш */
    {0x3FU,0x20U,0x60U,0x20U,0x3FU},  /* Щ */
    {0x3EU,0x41U,0x49U,0x49U,0x79U},  /* Ъ */
    {0x7FU,0x00U,0x18U,0x00U,0x7FU},  /* Ы */
    {0x3FU,0x41U,0x49U,0x49U,0x78U},  /* Ь */
    {0x3EU,0x41U,0x49U,0x49U,0x49U},  /* Э */
    {0x3EU,0x49U,0x49U,0x49U,0x3EU},  /* Ю */
    {0x76U,0x09U,0x09U,0x09U,0x7EU}   /* Я */
};

/* Крупные цифры 8x12 пикселя со штрихом в 2 пикселя.
 * Столбцовый битмап: 2 байта на столбец, бит 0 = верхний пиксель. */
static const uint8_t large_glyphs[][16] = {
    {0x00U,0x00U, 0xFEU,0x07U, 0xFFU,0x0FU, 0x01U,0x08U, 0x01U,0x08U, 0xFFU,0x0FU, 0xFEU,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0x06U,0x00U, 0xFFU,0x0FU, 0xFFU,0x0FU, 0x04U,0x00U, 0x00U,0x00U, 0x00U,0x00U, 0x00U,0x00U},
    {0x00U,0x00U, 0x86U,0x0FU, 0xC7U,0x0FU, 0x61U,0x08U, 0x39U,0x08U, 0x1FU,0x08U, 0x0EU,0x08U, 0x00U,0x00U},
    {0x00U,0x00U, 0x07U,0x07U, 0x27U,0x0FU, 0x21U,0x08U, 0xF9U,0x08U, 0xFFU,0x0FU, 0x8FU,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0x3FU,0x00U, 0x3FU,0x00U, 0x20U,0x00U, 0x20U,0x00U, 0xFFU,0x0FU, 0xFFU,0x0FU, 0x00U,0x00U},
    {0x00U,0x00U, 0x3FU,0x04U, 0x3FU,0x0CU, 0x21U,0x08U, 0x21U,0x08U, 0xE1U,0x0FU, 0xE1U,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0xFEU,0x07U, 0xFFU,0x0FU, 0x21U,0x08U, 0x21U,0x08U, 0xE3U,0x0FU, 0xE2U,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0x01U,0x0EU, 0x81U,0x0FU, 0xE1U,0x01U, 0x79U,0x00U, 0x1FU,0x00U, 0x07U,0x00U, 0x00U,0x00U},
    {0x00U,0x00U, 0xDEU,0x07U, 0xFFU,0x0FU, 0x21U,0x08U, 0x21U,0x08U, 0xFFU,0x0FU, 0xDEU,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0x1EU,0x04U, 0x3FU,0x0CU, 0x21U,0x08U, 0x21U,0x08U, 0xFFU,0x0FU, 0xDEU,0x07U, 0x00U,0x00U},
    {0x00U,0x00U, 0x00U,0x00U, 0x60U,0x00U, 0x60U,0x00U, 0x60U,0x00U, 0x60U,0x00U, 0x00U,0x00U, 0x00U,0x00U}
};

static const uint8_t *font_for_character(char character)
{
    if (character >= 'a' && character <= 'z') {
        character = (char)(character - 'a' + 'A');
    }

    for (uint8_t i = 0U;
         i < (uint8_t)(sizeof(font_characters) - 1U);
         ++i) {
        if (font_characters[i] == character) {
            return font_columns[i];
        }
    }
    return font_columns[0];
}

/* Возвращает глиф для одного символа UTF-8. Для двухбайтовых последовательностей
 * (кириллица) *index сдвигается на второй байт. */
static const uint8_t *glyph_for_utf8(const char *text, int16_t *index)
{
    uint8_t first = (uint8_t)text[*index];
    uint8_t offset;

    if (first < 0x80U) {
        return font_for_character((char)first);
    }

    if (first != 0xD0U && first != 0xD1U) {
        return font_columns[0];
    }

    uint16_t codepoint = (uint16_t)(((uint16_t)(first & 0x1FU) << 6) |
                                    (uint16_t)((uint8_t)text[*index + 1] & 0x3FU));

    if (codepoint >= 0x410U && codepoint <= 0x42FU) {
        offset = (uint8_t)(codepoint - 0x410U);      /* А..Я */
    } else if (codepoint >= 0x430U && codepoint <= 0x44FU) {
        offset = (uint8_t)(codepoint - 0x430U);      /* а..я */
    } else if (codepoint == 0x401U || codepoint == 0x451U) {
        offset = 5U;                                 /* Ё рисуется как Е */
    } else {
        return font_columns[0];
    }

    *index += 1;
    return cyrillic_glyphs[offset];
}

static void hardware_reset(void)
{
    control_set(LCD_RESET_PIN, 1U);
    delay_ms(10U);
    control_set(LCD_RESET_PIN, 0U);
    delay_ms(10U);
    control_set(LCD_RESET_PIN, 1U);
    delay_ms(10U);
}

static void init_controllers(void)
{
    for (uint8_t chip = 0U; chip < 2U; ++chip) {
        select_chip(chip);
        write_command(0x3FU);
        write_command(0xC0U);
    }
    cs_deassert();
}

static void fill_all_pages(uint8_t value)
{
    for (uint8_t chip = 0U; chip < 2U; ++chip) {
        select_chip(chip);
        for (uint8_t page = 0U; page < KS0108_PAGE_COUNT; ++page) {
            set_page_and_column(page, 0U);
            for (uint8_t column = 0U; column < KS0108_CHIP_WIDTH; ++column) {
                write_data(value);
            }
        }
    }
    cs_deassert();
}

void lcd_ks0108_init(void)
{
    bar_initialized = 0U;
    for (uint8_t row = 0U; row < LCD_TEXT_ROWS; ++row) {
        initialized_lines[row] = 0U;
    }
    for (uint8_t page = 0U; page < GFX_PAGES; ++page) {
        for (uint8_t column = 0U; column < LCD_GFX_WIDTH; ++column) {
            gfx_frame[page][column] = 0U;
            gfx_previous[page][column] = 0U;
        }
    }
    configure_gpio();
    delay_ms(10U);
    hardware_reset();
    init_controllers();
    fill_all_pages(0U);
}

void lcd_ks0108_contrast_clock_start(void)
{
    const uint32_t period = tim2_clock_hz / LCD_CONTRAST_PWM_HZ;

    RCC->APB1ENR |= 1U;
    TIM2->CR1 = 0U;
    TIM2->PSC = 0U;
    TIM2->ARR = period - 1U;
    TIM2->CCMR1 = (6U << 12) | (1U << 11);
    TIM2->CCER = 1U << 4;
    TIM2->EGR = 1U;
    configure_port_pin(GPIOA, 1U, 0xAU);
    lcd_ks0108_set_contrast(50U);
    TIM2->CR1 = (1U << 7) | 1U;
}

void lcd_ks0108_set_contrast(uint8_t percent)
{
    const uint32_t period = tim2_clock_hz / LCD_CONTRAST_PWM_HZ;

    if (percent > 100U) {
        percent = 100U;
    }
    /* ARR (период PWM) зависит от частоты TIM2 и должен быть перезаписан при
     * её смене. Иначе после переключения 24 -> 12 МГц остаётся старый ARR,
     * период PWM неверен, и контраст «уезжает». */
    TIM2->ARR = period - 1U;
    TIM2->CCR2 = (period * percent) / 100U;
}

/* Графический слой занимает весь экран (все 8 страниц контроллера), текстовые
 * строки — только страницы 2..5, поэтому при смене режима экран очищается. */
static void gfx_leave(void)
{
    if (gfx_active == 0U) {
        return;
    }
    for (uint8_t page = 0U; page < GFX_PAGES; ++page) {
        uint8_t screen_page = page;
        for (uint8_t x = 0U; x < LCD_GFX_WIDTH; ++x) {
            select_chip((uint8_t)(x / KS0108_CHIP_WIDTH));
            set_page_and_column(screen_page,
                                (uint8_t)(x % KS0108_CHIP_WIDTH));
            write_data(0U);
            gfx_previous[page][x] = 0U;
            gfx_frame[page][x] = 0U;
        }
    }
    cs_deassert();
    gfx_active = 0U;
    bar_initialized = 0U;
    for (uint8_t row = 0U; row < LCD_TEXT_ROWS; ++row) {
        initialized_lines[row] = 0U;
    }
}

void lcd_ks0108_write_bar(uint8_t row, uint8_t percent)
{
    const uint8_t inner_width = 124U;

    if (row >= LCD_TEXT_ROWS || percent > 100U) {
        cs_deassert();
        return;
    }

    gfx_leave();

    if (bar_initialized != 0U && previous_bar_percent == percent) {
        return;
    }

    initialized_lines[row] = 0U;
    uint8_t page = (uint8_t)(KS0108_VISIBLE_PAGE_OFFSET + row);
    uint8_t filled = (uint8_t)(((uint16_t)inner_width * percent + 50U) /
                               100U);
    for (uint8_t x = 0U; x < 126U; ++x) {
        uint8_t value;
        if (x == 0U || x == 125U) {
            value = 0xFFU;
        } else {
            value = (uint8_t)((x - 1U) < filled ? 0x7EU : 0x81U);
        }

        select_chip((uint8_t)(x / KS0108_CHIP_WIDTH));
        set_page_and_column(page, (uint8_t)(x % KS0108_CHIP_WIDTH));
        write_data(value);
    }
    cs_deassert();
    bar_initialized = 1U;
    previous_bar_percent = percent;
}

void lcd_ks0108_write_line(uint8_t row, const char *text)
{
    uint8_t page;
    uint8_t text_ended = 0U;

    if (row >= LCD_TEXT_ROWS || text == 0) {
        cs_deassert();
        return;
    }
    gfx_leave();
    if (row == 1U) {
        bar_initialized = 0U;
    }
    page = (uint8_t)(KS0108_VISIBLE_PAGE_OFFSET + row);

    for (uint8_t cell = 0U; cell < LCD_COLUMNS; ++cell) {
        char character = ' ';
        if (text_ended == 0U) {
            character = text[cell];
            if (character == '\0') {
                text_ended = 1U;
                character = ' ';
            }
        }
        if (initialized_lines[row] != 0U &&
            previous_lines[row][cell] == character) {
            continue;
        }

        const uint8_t *glyph = font_for_character(character);
        for (uint8_t glyph_column = 0U; glyph_column < 6U; ++glyph_column) {
            uint8_t x = (uint8_t)(cell * 6U + glyph_column);
            uint8_t chip = (uint8_t)(x / KS0108_CHIP_WIDTH);
            uint8_t column = (uint8_t)(x % KS0108_CHIP_WIDTH);
            select_chip(chip);
            set_page_and_column(page, column);
            write_data(glyph_column < 5U ? glyph[glyph_column] : 0U);
        }
        previous_lines[row][cell] = character;
    }
    initialized_lines[row] = 1U;
    cs_deassert();
}

static void gfx_set_pixel(int16_t x, int16_t y)
{
    if (x < 0 || x >= (int16_t)LCD_GFX_WIDTH ||
        y < 0 || y >= (int16_t)LCD_GFX_HEIGHT) {
        return;
    }
    gfx_frame[y >> 3][x] |= (uint8_t)(1U << (y & 7));
}

void lcd_ks0108_gfx_clear(void)
{
    for (uint8_t page = 0U; page < GFX_PAGES; ++page) {
        for (uint8_t x = 0U; x < LCD_GFX_WIDTH; ++x) {
            gfx_frame[page][x] = 0U;
        }
    }
}

void lcd_ks0108_gfx_pixel(int16_t x, int16_t y)
{
    gfx_set_pixel(x, y);
}

void lcd_ks0108_gfx_hline(int16_t x0, int16_t x1, int16_t y)
{
    if (x0 > x1) {
        int16_t swap = x0;
        x0 = x1;
        x1 = swap;
    }
    for (int16_t x = x0; x <= x1; ++x) {
        gfx_set_pixel(x, y);
    }
}

static void lcd_ks0108_gfx_vline(int16_t x, int16_t y0, int16_t y1)
{
    if (y0 > y1) {
        int16_t swap = y0;
        y0 = y1;
        y1 = swap;
    }
    for (int16_t y = y0; y <= y1; ++y) {
        gfx_set_pixel(x, y);
    }
}

void lcd_ks0108_gfx_rect(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    lcd_ks0108_gfx_hline(x0, x1, y0);
    lcd_ks0108_gfx_hline(x0, x1, y1);
    lcd_ks0108_gfx_vline(x0, y0, y1);
    lcd_ks0108_gfx_vline(x1, y0, y1);
}

void lcd_ks0108_gfx_fill(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    if (x0 > x1) {
        int16_t swap = x0;
        x0 = x1;
        x1 = swap;
    }
    if (y0 > y1) {
        int16_t swap = y0;
        y0 = y1;
        y1 = swap;
    }
    for (int16_t y = y0; y <= y1; ++y) {
        lcd_ks0108_gfx_hline(x0, x1, y);
    }
}

void lcd_ks0108_gfx_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    int16_t dx = x1 - x0;
    int16_t dy = y1 - y0;
    int16_t step_x = dx >= 0 ? 1 : -1;
    int16_t step_y = dy >= 0 ? 1 : -1;

    if (dx < 0) {
        dx = -dx;
    }
    if (dy < 0) {
        dy = -dy;
    }

    int16_t error = dx - dy;
    while (1) {
        gfx_set_pixel(x0, y0);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int16_t doubled = error * 2;
        if (doubled > -dy) {
            error -= dy;
            x0 += step_x;
        }
        if (doubled < dx) {
            error += dx;
            y0 += step_y;
        }
    }
}

/* Кольцо без разрывов: проверяем каждый пиксель ограничивающего квадрата. */
void lcd_ks0108_gfx_circle(int16_t cx, int16_t cy, int16_t radius)
{
    if (radius <= 0) {
        gfx_set_pixel(cx, cy);
        return;
    }

    int16_t outer = radius * radius;
    int16_t inner = (radius > 1) ? (radius - 1) * (radius - 1) : 0;

    for (int16_t dy = -radius; dy <= radius; ++dy) {
        for (int16_t dx = -radius; dx <= radius; ++dx) {
            int16_t squared = dx * dx + dy * dy;
            if (squared > inner && squared <= outer) {
                gfx_set_pixel(cx + dx, cy + dy);
            }
        }
    }
}

static void lcd_ks0108_gfx_bitmap(int16_t x, int16_t y, uint8_t width,
                                  uint8_t height, const uint8_t *columns)
{
    uint8_t bytes_per_column = (uint8_t)((height + 7U) / 8U);

    for (uint8_t column = 0U; column < width; ++column) {
        for (uint8_t byte = 0U; byte < bytes_per_column; ++byte) {
            uint8_t bits = columns[column * bytes_per_column + byte];
            for (uint8_t bit = 0U; bit < 8U; ++bit) {
                if ((bits & (1U << bit)) != 0U) {
                    gfx_set_pixel(x + (int16_t)column,
                                  y + (int16_t)(byte * 8U + bit));
                }
            }
        }
    }
}

uint8_t lcd_ks0108_gfx_text(int16_t x, int16_t y, const char *text)
{
    int16_t column = 0;

    for (int16_t index = 0; text[index] != '\0'; ++index) {
        const uint8_t *glyph = glyph_for_utf8(text, &index);

        for (uint8_t glyph_column = 0U; glyph_column < 5U; ++glyph_column) {
            for (uint8_t bit = 0U; bit < 7U; ++bit) {
                if ((glyph[glyph_column] & (1U << bit)) != 0U) {
                    gfx_set_pixel(x + column + (int16_t)glyph_column,
                                  y + (int16_t)bit);
                }
            }
        }
        column += 6;
    }

    return (uint8_t)(column > 0 ? column - 1 : 0);
}

uint8_t lcd_ks0108_gfx_large(int16_t x, int16_t y, const char *text)
{
    uint8_t width = 0U;

    for (int16_t index = 0; text[index] != '\0'; ++index) {
        const uint8_t *glyph = 0;
        if (text[index] >= '0' && text[index] <= '9') {
            glyph = large_glyphs[text[index] - '0'];
        } else if (text[index] == '-') {
            glyph = large_glyphs[10];
        }
        if (glyph != 0) {
            lcd_ks0108_gfx_bitmap(x + index * 8, y, 8U, 12U, glyph);
        }
        width = (uint8_t)(index * 8 + 8);
    }
    return width;
}

/* Шаг строки для крупного 2x-шрифта: цифры 16 пикселей, минус 12 —
 * его чертилка вдвое короче цифры, так "-22" уже Worst-Case по ширине. */
#define LARGE2X_DIGIT_STEP 16U
#define LARGE2X_MINUS_STEP 12U

uint8_t lcd_ks0108_gfx_large2x_width(const char *text)
{
    uint8_t width = 0U;

    for (int16_t index = 0; text[index] != '\0'; ++index) {
        width = (uint8_t)(width + (text[index] == '-'
                                       ? LARGE2X_MINUS_STEP
                                       : LARGE2X_DIGIT_STEP));
    }
    return width;
}

uint8_t lcd_ks0108_gfx_large2x(int16_t x, int16_t y, const char *text)
{
    int16_t cursor = x;

    for (int16_t index = 0; text[index] != '\0'; ++index) {
        const uint8_t *glyph = 0;
        uint8_t step = LARGE2X_DIGIT_STEP;
        if (text[index] >= '0' && text[index] <= '9') {
            glyph = large_glyphs[text[index] - '0'];
        } else if (text[index] == '-') {
            glyph = large_glyphs[10];
            step = LARGE2X_MINUS_STEP;
        }
        if (glyph != 0) {
            /* Каждый пиксель 8x12-битмапа — квадрат 2x2. */
            for (uint8_t column = 0U; column < 8U; ++column) {
                for (uint8_t byte = 0U; byte < 2U; ++byte) {
                    uint8_t bits = glyph[column * 2U + byte];
                    for (uint8_t bit = 0; bit < 8U; ++bit) {
                        if ((bits & (1U << bit)) != 0U) {
                            int16_t px = (int16_t)(cursor +
                                         (int16_t)(column * 2U));
                            int16_t py = (int16_t)(y +
                                         (int16_t)(byte * 8U + bit) * 2);
                            gfx_set_pixel(px, py);
                            gfx_set_pixel(px + 1, py);
                            gfx_set_pixel(px, py + 1);
                            gfx_set_pixel(px + 1, py + 1);
                        }
                    }
                }
            }
        }
        cursor = (int16_t)(cursor + step);
    }

    return (uint8_t)(cursor - x);
}

void lcd_ks0108_gfx_flush(void)
{
    for (uint8_t chip = 0U; chip < 2U; ++chip) {
        select_chip(chip);
        for (uint8_t page = 0U; page < GFX_PAGES; ++page) {
            uint8_t run_open = 0U;

            for (uint8_t column = 0U; column < KS0108_CHIP_WIDTH; ++column) {
                uint8_t index =
                    (uint8_t)(chip * KS0108_CHIP_WIDTH + column);
                uint8_t current = gfx_frame[page][index];

                if (current == gfx_previous[page][index] &&
                    gfx_active != 0U) {
                    run_open = 0U;
                    continue;
                }

                if (run_open == 0U) {
                    set_page_and_column(page, column);
                    run_open = 1U;
                }
                write_data(current);
                gfx_previous[page][index] = current;
            }
        }
    }
    cs_deassert();
    gfx_active = 1U;
}
