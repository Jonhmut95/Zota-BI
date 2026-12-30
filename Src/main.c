#include "display.h"
#include "lcd_ks0108.h"
#include "stm32f1_regs.h"
#include "uart_protocol.h"

#include <stdint.h>

#define HSI_CLOCK_HZ 8000000UL
#define HSE_CLOCK_HZ 12000000UL
#define PLL72_CLOCK_HZ 72000000UL /* HSE 12 МГц × 6 через PLL */
#define UART_BAUD_RATE 9600U
#define UART_RX_BUFFER_SIZE 128U
#define UART_RX_BUFFER_MASK (UART_RX_BUFFER_SIZE - 1U)
#define DISPLAY_REFRESH_MS 250U
#define BUTTON_SAMPLE_MS 5U
#define BUTTON_CONTRAST_MIN 10U
#define BUTTON_CONTRAST_MAX 50U
#define BUTTON_CONTRAST_STEP 5U
#define BUTTON_ADC_ERROR 0xFFU
#define SYSTEM_MEMORY_BASE 0x1FFFF000U
#define BOOTLOADER_REQUEST_MAGIC 0xB00710ADU
#define STM32F103_SRAM_BASE 0x20000000U
#define STM32F103_SRAM_END 0x20010000U
#define SCB_ICSR (*(volatile uint32_t *)0xE000ED04UL)
#define SCB_VTOR (*(volatile uint32_t *)0xE000ED08UL)
#define SCB_AIRCR (*(volatile uint32_t *)0xE000ED0CUL)
#define NVIC_ICER0 (*(volatile uint32_t *)0xE000E180UL)
#define NVIC_ICER1 (*(volatile uint32_t *)0xE000E184UL)
#define NVIC_ICPR0 (*(volatile uint32_t *)0xE000E280UL)
#define NVIC_ICPR1 (*(volatile uint32_t *)0xE000E284UL)

static volatile uint32_t bootloader_request_magic
    __attribute__((section(".noinit")));
static volatile uint32_t bootloader_request_inverse
    __attribute__((section(".noinit")));
static volatile uint32_t system_tick_ms;
static uint32_t cpu_clock_hz = HSI_CLOCK_HZ;
static uint32_t tim2_clock_hz = HSI_CLOCK_HZ;  /* clock actually seen by TIM2 */
static volatile uint8_t uart_rx_buffer[UART_RX_BUFFER_SIZE];
static volatile uint8_t uart_rx_head;
static volatile uint8_t uart_rx_tail;
static BiUartParser uart_parser;
static BiTelemetry telemetry;

typedef enum {
    UI_TELEMETRY,
    UI_SETTINGS,
    UI_CONTRAST,
    UI_BUTTON_ERROR
} UiScreen;

enum {
    BUTTON_NONE = 0U,
    BUTTON_LEFT = 1U,
    BUTTON_SELECT = 2U,
    BUTTON_RIGHT = 3U,
    BUTTON_BACK = 4U
};

void SysTick_Handler(void)
{
    ++system_tick_ms;
}

void USART1_IRQHandler(void)
{
    uint32_t status = USART1->SR;

    if ((status & (1U << 5)) != 0U) {   /* RXNE */
        uint8_t byte = (uint8_t)USART1->DR;
        uint8_t next = (uint8_t)((uart_rx_head + 1U) & UART_RX_BUFFER_MASK);
        if (next != uart_rx_tail) {
            uart_rx_buffer[uart_rx_head] = byte;
            uart_rx_head = next;
        }
    } else if ((status & (1U << 3)) != 0U) {
        /* Overrun: на F1 флаг снимается чтением DR. */
        (void)USART1->DR;
    }
}

/* Ожидание флага с ограничением по времени. Вечное ожидание на старте хуже
 * самого отказа: оно навсегда запирает загрузку, и разглядеть какие-либо
 * признаки жизни уже невозможно. */
static uint8_t wait_flag(volatile uint32_t *reg, uint32_t mask,
                         uint32_t iterations)
{
    for (uint32_t i = 0U; i < iterations; ++i) {
        if ((*reg & mask) != 0U) {
            return 1U;
        }
    }
    return 0U;
}

/* Кварц 12 МГц подключён к OSC_IN/OSC_OUT (PD0/PD1). В корпусе LQFP64 это
 * физически ноги 5 и 6, а OSC32_IN/OSC32_OUT (PC14/PC15) — ноги 3 и 4
 * (DS5792, таблица pinout). Он точнее
 * внутреннего RC-осциллятора (HSI: ±1.1..2%), поэтому используем его, но
 * только если он действительно запустился: без кварца иначе остались бы
 * вообще без экрана. */
/* RCC_CR: HSEON = bit 16, HSERDY = bit 17, HSEBYP = bit 18.
 * Раньше здесь были биты 7 и 8 — это поля HSITRIM/HSICAL, поэтому кварц
 * никогда не запускался и SYSCLK оставался на HSI 8 МГц. */
static uint8_t hse_try_start(void)
{
    RCC->CR &= ~(1U << 18);                   /* HSEBYP off: используем кварц */
    RCC->CR |= 1U << 16;                      /* HSEON */
    /* ~0.25 с на 8 МГц: типичный запуск кварца — 2 мс, запас большой. */
    if (wait_flag(&RCC->CR, 1U << 17, 500000U) != 0U) {   /* HSERDY */
        return 1U;
    }
    RCC->CR &= ~(1U << 16);                   /* HSEON off */
    return 0U;
}

/* SYSCLK = HSE ×6 через PLL = 72 МГц. Латентность flash — 2 WS
 * (FLASH_ACR: 2 = до 72 МГц). APB1 — /2 (36 МГц, максимум для APB1),
 * APB2 — /4 (18 МГц): ADC подключён к нему (максимум 14 МГц), а USART1
 * получает 18 МГц, из которых 9600 бод делятся без ошибки (BRR = 1875).
 * Если PLL или переключение не подтвердились, остаёмся на HSE 12 МГц;
 * если кварц не запустился — откат на HSI 8 МГц. */
static void clock_init(void)
{
    RCC->CR |= 1U;                            /* HSION */
    (void)wait_flag(&RCC->CR, 1U << 1, 200000U);   /* HSIRDY */

    /* До трёх попыток: кристаллу иногда нужно "разойтись" сразу после
     * подачи питания. Всего не больше секунды, экран не зависает. */
    uint8_t hse_ready = 0U;
    for (uint8_t attempt = 0U; attempt < 3U; ++attempt) {
        if (hse_try_start() != 0U) {
            hse_ready = 1U;
            break;
        }
    }

    if (hse_ready != 0U) {
        RCC->CFGR = (RCC->CFGR & ~3U) | 1U;   /* SW = HSE */
        /* RCC_CFGR: SW = биты 0..1, SWS (фактический источник) = биты 2..3.
         * Значение 01 означает "SYSCLK = HSE". Раньше проверялся бит 4,
         * который относится к HPRE (предделитель AHB) и всегда равен 0 при
         * HCLK/1, поэтому переключение никогда не подтверждалось и SYSCLK
         * оставался на HSI 8 МГц, хотя кварц 12 МГц запускался (HSE1). */
        if (wait_flag(&RCC->CFGR, 1U << 2, 200000U) != 0U) {  /* SWS = 01 */
            cpu_clock_hz = HSE_CLOCK_HZ;

            /* Разгон до 72 МГц: PLL ×6 от HSE. Предделители выставляем
             * ДО перехода: на 72 МГц APB1 допустим только /2 (36 МГц —
             * максимум), APB2 — /4 (18 МГц), чтобы ADC (≤14 МГц) и USART1
             * (точный BRR для 9600 бод) остались в норме. */
            RCC->CFGR = (RCC->CFGR & ~(7U << 8)) | (4U << 8);    /* PPRE1 = /2 */
            RCC->CFGR = (RCC->CFGR & ~(7U << 11)) | (5U << 11);  /* PPRE2 = /4 */
            /* 2 WS ставим ДО перехода на 72 МГц: при 72 МГц нулевая и
             * единичная латентность недопустимы. */
            FLASH_ACR = (FLASH_ACR & ~7U) | 2U;

            /* PLL ×6: PLLSRC = бит 16 (1 = HSE), PLLMUL = биты 21..18
             * (0100 = ×6). PLLON = RCC_CR бит 24, PLLRDY = бит 25. */
            RCC->CFGR = (RCC->CFGR & ~(0xFU << 18)) | (1U << 16) | (4U << 18);
            RCC->CR |= 1U << 24;                      /* PLLON */
            if (wait_flag(&RCC->CR, 1U << 25, 200000U) != 0U) {  /* PLLRDY */
                RCC->CFGR = (RCC->CFGR & ~3U) | 2U;   /* SW = PLL */
                if (wait_flag(&RCC->CFGR, 2U << 2, 200000U) != 0U) {  /* SWS = 10 */
                    cpu_clock_hz = PLL72_CLOCK_HZ;
                } else {
                    /* PLL готов, но переключение не подтвердилось: 12 МГц. */
                    FLASH_ACR = (FLASH_ACR & ~7U);    /* LATENCY = 0 */
                    RCC->CR &= ~(1U << 24);
                    RCC->CFGR &= ~((7U << 8) | (7U << 11));  /* PPRE1=/1, PPRE2=/1 */
                }
            } else {
                /* PLL не захватился: остаёмся на 12 МГц. */
                RCC->CR &= ~(1U << 24);
                FLASH_ACR = (FLASH_ACR & ~7U);        /* LATENCY = 0 */
                RCC->CFGR &= ~((7U << 8) | (7U << 11));  /* PPRE1=/1, PPRE2=/1 */
            }
        } else {
            /* Кварц готов, но переключение не подтвердилось: остаёмся на HSI. */
            RCC->CFGR &= ~3U;
            RCC->CR &= ~(1U << 16);
            cpu_clock_hz = HSI_CLOCK_HZ;
        }
    } else {
        RCC->CFGR &= ~3U;                     /* SW = HSI */
        cpu_clock_hz = HSI_CLOCK_HZ;
    }

    /* Частота, которую реально видит TIM2 (PWM контраста). На STM32F103
     * таймеры APB1 (TIM2..TIM7) тактируются вдвое быстрее самой APB1, когда
     * PPRE1 делит: при 72 МГц и PPRE1 = /4 APB1 = 18 МГц, а TIM2 = 36 МГц.
     * Значение берётся из CFGR, а не из константы, чтобы не расходиться с
     * тем, что действительно установлено. */
    {
        const uint32_t ppre1 = (RCC->CFGR >> 8) & 7U;
        const uint32_t divisor = (ppre1 < 4U) ? 1U : (1U << (ppre1 - 3U));
        const uint32_t apb1 = cpu_clock_hz / divisor;
        tim2_clock_hz = (divisor == 1U) ? apb1 : apb1 * 2U;
    }

}

/* Независимый watchdog (IWDG): сбрасывает микроконтроллер, если главный
 * цикл зависает. LSI ≈ 40 кГц, предделитель 128 -> 312.5 Гц,
 * перезагрузка 1250 -> около 4 секунд. */
static void watchdog_init(void)
{
    IWDG->KR = 0x5555U;   /* запуск IWDG */
    IWDG->KR = 0x8000U;   /* разблокировать PR и RLR */
    IWDG->PR = 0x05U;     /* предделитель /128 */
    IWDG->RLR = 1250U;    /* перезагрузка: ~4 с при LSI 40 кГц */
    IWDG->KR = 0xAAAAU;   /* перезагрузить счётчик */
}

static void watchdog_refresh(void)
{
    IWDG->KR = 0xAAAAU;   /* перезагрузка счётчика */
}

static void gpio_init(void)
{
    const uint32_t status_led_pin = 1U << 13;

    RCC->APB2ENR |= (1U << 0) | (1U << 2) | (1U << 3) | (1U << 4) |
                    (1U << 9) | (1U << 14);

    /* PB3/PB4 нужны шине LCD. PA13 освобождаем под LED, поэтому отключаем
     * JTAG и SWD; для отладки SWD понадобится подключение под сбросом.
     *
     * Запись в регистр периферии в такт сразу после включения её тактирования
     * может быть потеряна, поэтому сначала выполняется чтение AFIO_MAPR, и
     * запись повторяется, пока прочитанное значение не совпадёт. */
    for (uint8_t attempt = 0U; attempt < 8U; ++attempt) {
        uint32_t mapr = AFIO_MAPR;
        AFIO_MAPR = (mapr & ~(7U << 24)) | (4U << 24);
        if (((AFIO_MAPR >> 24) & 7U) == 4U) {
            break;
        }
    }

    GPIOA->CRH &= ~((0xFU << 4) | (0xFU << 8));
    GPIOA->CRH |= (0xBU << 4) | (0x4U << 8);
    GPIOA->BRR = status_led_pin;
    GPIOA->CRH = (GPIOA->CRH & ~(0xFU << 20)) | (0x2U << 20);
    GPIOA->BSRR = status_led_pin;
}

static uint8_t adc1_wait_clear(uint32_t mask)
{
    for (uint32_t i = 0U; i < 100000U; ++i) {
        if ((ADC1_CR2 & mask) == 0U) {
            return 1U;
        }
    }
    return 0U;
}

static uint8_t adc1_init(void)
{
    GPIOC->CRL &= ~0xFU;
    ADC1_SMPR1 = (ADC1_SMPR1 & ~7U) | 7U;
    ADC1_SQR1 = 0U;
    ADC1_SQR3 = 10U;
    ADC1_CR2 = 1U;
    for (volatile uint32_t delay = 0U; delay < 16U; ++delay) {
    }
    ADC1_CR2 |= 1U << 3;
    if (adc1_wait_clear(1U << 3) == 0U) {
        return 0U;
    }
    ADC1_CR2 |= 1U << 2;
    if (adc1_wait_clear(1U << 2) == 0U) {
        return 0U;
    }
    ADC1_CR2 = 1U | (7U << 17) | (1U << 20);
    return 1U;
}

static uint8_t adc1_read(uint16_t *value)
{
    ADC1_CR2 |= 1U << 22;
    for (uint32_t i = 0U; i < 100000U; ++i) {
        if ((ADC1_SR & (1U << 1)) != 0U) {
            *value = (uint16_t)(ADC1_DR & 0x0FFFU);
            return 1U;
        }
    }
    return 0U;
}

static uint8_t button_from_adc(uint16_t value)
{
    if (value >= 950U && value < 1490U) {
        return BUTTON_LEFT;
    }
    if (value >= 1490U && value < 1840U) {
        return BUTTON_SELECT;
    }
    if (value >= 1840U && value < 2030U) {
        return BUTTON_RIGHT;
    }
    if (value >= 2420U && value <= 3100U) {
        return BUTTON_BACK;
    }
    return BUTTON_NONE;
}

static uint8_t buttons_poll(void)
{
    static uint16_t samples[4];
    static uint16_t sample_sum;
    static uint8_t sample_index;
    static uint8_t sample_count;
    static uint8_t candidate;
    static uint8_t candidate_count;
    static uint8_t stable_button;
    uint16_t sample;

    if (adc1_read(&sample) == 0U) {
        return BUTTON_ADC_ERROR;
    }
    if (sample_count < 4U) {
        samples[sample_index] = sample;
        sample_sum += sample;
        ++sample_count;
    } else {
        sample_sum = (uint16_t)(sample_sum - samples[sample_index] + sample);
        samples[sample_index] = sample;
    }
    sample_index = (uint8_t)((sample_index + 1U) & 3U);
    if (sample_count < 4U) {
        return BUTTON_NONE;
    }

    uint8_t button = button_from_adc((uint16_t)(sample_sum / 4U));
    if (button != candidate) {
        candidate = button;
        candidate_count = 1U;
    } else if (candidate_count < 3U) {
        ++candidate_count;
    }
    if (candidate_count < 3U || stable_button == candidate) {
        return BUTTON_NONE;
    }

    stable_button = candidate;
    return stable_button;
}

static uint8_t usart1_send_frame(uint8_t command,
                                 const uint8_t *payload,
                                 uint8_t payload_length);

static void handle_button(uint8_t button, UiScreen *screen,
                          uint8_t *contrast_percent,
                          uint8_t *telemetry_page)
{
    if (*screen == UI_TELEMETRY) {
        if (button == BUTTON_SELECT) {
            /* Настройки доступны всегда, даже без телеметрии. */
            *screen = UI_SETTINGS;
        } else if (button == BUTTON_LEFT) {
            *telemetry_page = (uint8_t)((*telemetry_page + 1U) % 2U);
        } else if (button == BUTTON_RIGHT) {
            *telemetry_page = (uint8_t)((*telemetry_page + 1U) % 2U);
        }
        return;
    }
    if (*screen == UI_SETTINGS) {
        if (button == BUTTON_SELECT) {
            *screen = UI_CONTRAST;
        } else if (button == BUTTON_BACK) {
            *screen = UI_TELEMETRY;
        }
        return;
    }
    if (*screen == UI_CONTRAST) {
        if (button == BUTTON_LEFT &&
            *contrast_percent > BUTTON_CONTRAST_MIN) {
            *contrast_percent -= BUTTON_CONTRAST_STEP;
            lcd_ks0108_set_contrast(*contrast_percent);
        } else if (button == BUTTON_RIGHT &&
                   *contrast_percent < BUTTON_CONTRAST_MAX) {
            *contrast_percent += BUTTON_CONTRAST_STEP;
            lcd_ks0108_set_contrast(*contrast_percent);
        } else if (button == BUTTON_BACK) {
            *screen = UI_SETTINGS;
        }
    }
}

static void lcd_contrast_release(void)
{
    RCC->APB1ENR |= 1U << 29;
    DAC_CR = 0U;
    GPIOA->CRL &= ~(0xFU << 16);
}

static void systick_init(void)
{
    SYSTICK->LOAD = cpu_clock_hz / 1000U - 1U;
    SYSTICK->VAL = 0U;
    SYSTICK->CTRL = 7U;
}

/* Частота, на которой реально сидит USART1. USART1 подключён к APB2, а не
 * к SYSCLK напрямую, поэтому BRR считается от APB2, прочитанной из CFGR. */
static uint32_t apb2_clock_hz(void)
{
    const uint32_t ppre2 = (RCC->CFGR >> 11) & 7U;
    const uint32_t divisor = (ppre2 < 4U) ? 1U : (1U << (ppre2 - 3U));
    return cpu_clock_hz / divisor;
}

/* BRR = APB2 / baud. Формат: DIV_Mantissa = USARTDIV / 16 в битах 4..15,
 * DIV_Fraction = USARTDIV % 16 в битах 0..3, то есть BRR = USARTDIV.
 * APB2 всегда 12 МГц (PPRE2 = /2 при SYSCLK 24 МГц и /1 при 12 МГц),
 * поэтому BRR = 1250 и 9600 бод получаются ровно при любой из частот.
 * DIV_Mantissa занимает 12 бит, поэтому BRR не может превышать 65535. */
static void usart1_set_baud(uint32_t baud)
{
    uint32_t brr;

    if (baud < 300U) {
        baud = 300U;
    }
    brr = apb2_clock_hz() / baud;
    if (brr > 65535U) {
        brr = 65535U;
    }
    /* На лету (смена частоты) BRR пишется при выключенном USART:
     * делитель перезагрузится чисто, без обрезанного последнего бита. */
    const uint32_t cr1 = USART1->CR1;
    USART1->CR1 = cr1 & ~(1U << 13);   /* UE = 0 */
    USART1->BRR = brr;
    USART1->CR1 = cr1;
}

static void usart1_init(void)
{
    USART1->CR1 = 0U;
    USART1->CR2 = 0U;
    USART1->CR3 = 0U;
    usart1_set_baud(UART_BAUD_RATE);
    USART1->CR1 = (1U << 13) | (1U << 5) | (1U << 3) | (1U << 2);
    /* STM32F103 USART1 = IRQ37, то есть ISER1 bit 5. */
    NVIC_ISER1 = 1U << 5;
}

static uint8_t usart1_send_frame(uint8_t command,
                                 const uint8_t *payload,
                                 uint8_t payload_length)
{
    uint8_t frame[BI_UART_MAX_FRAME];
    uint8_t frame_length = bi_uart_encode_frame(
        command, payload, payload_length, frame, (uint8_t)sizeof(frame));

    if (frame_length == 0U) {
        return 0U;
    }
    for (uint8_t i = 0U; i < frame_length; ++i) {
        if (wait_flag(&USART1->SR, 1U << 7, 200000U) == 0U) {
            return 0U;
        }
        USART1->DR = frame[i];
    }
    return wait_flag(&USART1->SR, 1U << 6, 200000U);
}

static void uart_write_u32(uint8_t *buffer, uint8_t *offset, uint32_t value)
{
    buffer[(*offset)++] = (uint8_t)value;
    buffer[(*offset)++] = (uint8_t)(value >> 8);
    buffer[(*offset)++] = (uint8_t)(value >> 16);
    buffer[(*offset)++] = (uint8_t)(value >> 24);
}

static uint8_t system_bootloader_get_vectors(uint32_t *stack_pointer,
                                             uint32_t *entry_point,
                                             uint8_t *validation_errors)
{
    uint32_t stack = *(volatile const uint32_t *)SYSTEM_MEMORY_BASE;
    uint32_t entry = *(volatile const uint32_t *)(SYSTEM_MEMORY_BASE + 4U);
    uint8_t errors = 0U;

    if (stack < STM32F103_SRAM_BASE || stack > STM32F103_SRAM_END) {
        errors |= 0x01U;
    }
    if ((stack & 0x03U) != 0U) {
        errors |= 0x02U;
    }
    if ((entry & 0x01U) == 0U) {
        errors |= 0x04U;
    }
    if ((entry & ~0x01U) < SYSTEM_MEMORY_BASE) {
        errors |= 0x08U;
    }
    if ((entry & ~0x01U) >= 0x20000000U) {
        errors |= 0x10U;
    }

    *stack_pointer = stack;
    *entry_point = entry;
    *validation_errors = errors;
    return (uint8_t)(errors == 0U);
}

static void system_bootloader_jump(uint32_t stack_pointer,
                                   uint32_t entry_point)
    __attribute__((noreturn));

static void system_bootloader_jump(uint32_t stack_pointer,
                                   uint32_t entry_point)
{
    const uint32_t apb2_reset_mask =
        (1U << 0) | (1U << 2) | (1U << 3) | (1U << 4) |
        (1U << 9) | (1U << 14);
    const uint32_t apb1_reset_mask = (1U << 0) | (1U << 29);

    __asm volatile ("cpsid i" ::: "memory");
    SYSTICK->CTRL = 0U;
    SYSTICK->LOAD = 0U;
    SYSTICK->VAL = 0U;
    SCB_ICSR = (1U << 25) | (1U << 27);
    NVIC_ICER0 = 0xFFFFFFFFU;
    NVIC_ICER1 = 0xFFFFFFFFU;
    NVIC_ICPR0 = 0xFFFFFFFFU;
    NVIC_ICPR1 = 0xFFFFFFFFU;

    RCC->APB2RSTR |= apb2_reset_mask;
    RCC->APB2RSTR &= ~apb2_reset_mask;
    RCC->APB1RSTR |= apb1_reset_mask;
    RCC->APB1RSTR &= ~apb1_reset_mask;
    RCC->APB2ENR = 0U;
    RCC->APB1ENR = 0U;

    RCC->CR |= 1U;
    (void)wait_flag(&RCC->CR, 1U << 1, 200000U);
    RCC->CFGR = 0U;
    RCC->CR &= ~((1U << 16) | (1U << 24));   /* HSEON и PLLON: загрузчик работает на HSI */
    SCB_VTOR = SYSTEM_MEMORY_BASE;
    __asm volatile ("dsb\n\tisb" ::: "memory");
    __asm volatile (
        "movs r2, #0\n\t"
        "msr basepri, r2\n\t"
        "msr faultmask, r2\n\t"
        "msr control, r2\n\t"
        "msr msp, %0\n\t"
        "cpsie i\n\t"
        "bx %1\n\t"
        :
        : "r" (stack_pointer), "r" (entry_point)
        : "r2", "memory"
    );
    __builtin_unreachable();
}

static void system_software_reset(void)
    __attribute__((noreturn));

static void system_software_reset(void)
{
    __asm volatile ("dsb" ::: "memory");
    SCB_AIRCR = (0x5FAU << 16) | (1U << 2);
    __asm volatile ("dsb" ::: "memory");
    for (;;) {
    }
}

static void handle_bootloader_command(void)
{
    uint8_t status = uart_parser.command_status;
    uint8_t response_payload[10];
    uint8_t response_length = 1U;
    uint32_t stack_pointer = 0U;
    uint32_t entry_point = 0U;
    uint8_t validation_errors = 0U;

    response_payload[0] = status;
    if (status == BI_UART_STATUS_OK &&
        system_bootloader_get_vectors(&stack_pointer, &entry_point,
                                      &validation_errors) == 0U) {
        status = BI_UART_STATUS_BOOTLOADER_ERROR;
        response_payload[0] = status;
        uart_write_u32(response_payload, &response_length, stack_pointer);
        uart_write_u32(response_payload, &response_length, entry_point);
        response_payload[response_length++] = validation_errors;
    }

    if (usart1_send_frame(
            (uint8_t)(BI_UART_COMMAND_ENTER_BOOTLOADER | 0x80U),
            response_payload, response_length) == 0U) {
        return;
    }
    if (status == BI_UART_STATUS_OK) {
        bootloader_request_inverse = ~BOOTLOADER_REQUEST_MAGIC;
        bootloader_request_magic = BOOTLOADER_REQUEST_MAGIC;
        __asm volatile ("dsb" ::: "memory");
        uint32_t started_ms = system_tick_ms;
        while ((uint32_t)(system_tick_ms - started_ms) < 20U) {
        }
        system_software_reset();
    }
}

int main(void)
{
    if (bootloader_request_magic == BOOTLOADER_REQUEST_MAGIC &&
        bootloader_request_inverse == ~BOOTLOADER_REQUEST_MAGIC) {
        bootloader_request_magic = 0U;
        bootloader_request_inverse = 0U;
        __asm volatile ("dsb" ::: "memory");

        uint32_t stack_pointer = 0U;
        uint32_t entry_point = 0U;
        uint8_t validation_errors = 0U;
        if (system_bootloader_get_vectors(&stack_pointer, &entry_point,
                                          &validation_errors) != 0U) {
            system_bootloader_jump(stack_pointer, entry_point);
        }
    }

    clock_init();
    display_set_clock(cpu_clock_hz);
    gpio_init();
    lcd_contrast_release();
    systick_init();
    bi_uart_parser_init(&uart_parser);
    usart1_init();
    lcd_ks0108_set_clock(cpu_clock_hz);
    lcd_ks0108_set_timer_clock(tim2_clock_hz);
    lcd_ks0108_init();
    lcd_ks0108_contrast_clock_start();
    watchdog_init();
    uint8_t contrast_percent = 50U;
    uint8_t telemetry_page = 0U;
    UiScreen screen = adc1_init() != 0U
        ? UI_TELEMETRY : UI_BUTTON_ERROR;

    uint32_t last_display_ms = system_tick_ms - DISPLAY_REFRESH_MS;
    uint32_t last_button_sample_ms = system_tick_ms - BUTTON_SAMPLE_MS;
    while (1) {
        watchdog_refresh();

        while (uart_rx_tail != uart_rx_head) {
            uint8_t byte = uart_rx_buffer[uart_rx_tail];
            uart_rx_tail = (uint8_t)((uart_rx_tail + 1U) &
                                     UART_RX_BUFFER_MASK);
            uint8_t event = bi_uart_parser_process_byte(
                &uart_parser, byte, system_tick_ms, &telemetry);
            if (event == BI_UART_EVENT_COMMAND &&
                uart_parser.command == BI_UART_COMMAND_ENTER_BOOTLOADER) {
                handle_bootloader_command();
            }
        }

        uint32_t now_ms = system_tick_ms;
        if (screen != UI_BUTTON_ERROR &&
            (uint32_t)(now_ms - last_button_sample_ms) >= BUTTON_SAMPLE_MS) {
            last_button_sample_ms = now_ms;
            uint8_t button = buttons_poll();
            if (button == BUTTON_ADC_ERROR) {
                screen = UI_BUTTON_ERROR;
            } else if (button != BUTTON_NONE) {
                handle_button(button, &screen, &contrast_percent,
                              &telemetry_page);
            }
        }
        if ((uint32_t)(now_ms - last_display_ms) >= DISPLAY_REFRESH_MS) {
            last_display_ms = now_ms;
            if (screen == UI_SETTINGS) {
                display_show_settings(contrast_percent, cpu_clock_hz);
            } else if (screen == UI_CONTRAST) {
                display_show_contrast(contrast_percent);
            } else if (screen == UI_BUTTON_ERROR) {
                display_show_button_error();
            } else {
                display_update(&telemetry, now_ms, telemetry_page);
            }
        }
    }
}
