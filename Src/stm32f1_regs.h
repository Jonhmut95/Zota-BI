#ifndef STM32F1_REGS_H
#define STM32F1_REGS_H

#include <stdint.h>

typedef struct {
    volatile uint32_t CR;
    volatile uint32_t CFGR;
    volatile uint32_t CIR;
    volatile uint32_t APB2RSTR;
    volatile uint32_t APB1RSTR;
    volatile uint32_t AHBENR;
    volatile uint32_t APB2ENR;
    volatile uint32_t APB1ENR;
    volatile uint32_t BDCR;
    volatile uint32_t CSR;
} RccRegisters;

typedef struct {
    volatile uint32_t CRL;
    volatile uint32_t CRH;
    volatile uint32_t IDR;
    volatile uint32_t ODR;
    volatile uint32_t BSRR;
    volatile uint32_t BRR;
    volatile uint32_t LCKR;
} GpioRegisters;

typedef struct {
    volatile uint32_t CR1;
    volatile uint32_t CR2;
    volatile uint32_t SMCR;
    volatile uint32_t DIER;
    volatile uint32_t SR;
    volatile uint32_t EGR;
    volatile uint32_t CCMR1;
    volatile uint32_t CCMR2;
    volatile uint32_t CCER;
    volatile uint32_t CNT;
    volatile uint32_t PSC;
    volatile uint32_t ARR;
    volatile uint32_t RESERVED;
    volatile uint32_t CCR1;
    volatile uint32_t CCR2;
} TimerRegisters;

typedef struct {
    volatile uint32_t SR;
    volatile uint32_t DR;
    volatile uint32_t BRR;
    volatile uint32_t CR1;
    volatile uint32_t CR2;
    volatile uint32_t CR3;
    volatile uint32_t GTPR;
} UsartRegisters;

typedef struct {
    volatile uint32_t CTRL;
    volatile uint32_t LOAD;
    volatile uint32_t VAL;
    volatile uint32_t CALIB;
} SysTickRegisters;

typedef struct {
    volatile uint32_t KR;    /* 0x40003000: регистр ключей */
    volatile uint32_t PR;    /* 0x40003004: предделитель */
    volatile uint32_t RLR;   /* 0x40003008: регистр перезагрузки */
    volatile uint32_t SR;    /* 0x4000300C: статус */
} IwdgRegisters;

#define RCC ((RccRegisters *)0x40021000UL)
/* FLASH_ACR: LATENCY = биты 0..2 (0 = до 24 МГц, 1 = до 48, 2 = до 72),
 * PRFTEN = бит 4 (предвыборка, включена после сброса). */
#define FLASH_ACR (*(volatile uint32_t *)0x40022000UL)
#define AFIO_MAPR (*(volatile uint32_t *)0x40010004UL)
#define DAC_CR (*(volatile uint32_t *)0x40007400UL)
#define TIM2 ((TimerRegisters *)0x40000000UL)
#define GPIOA ((GpioRegisters *)0x40010800UL)
#define GPIOB ((GpioRegisters *)0x40010C00UL)
#define GPIOC ((GpioRegisters *)0x40011000UL)
#define ADC1_SR (*(volatile uint32_t *)0x40012400UL)
#define ADC1_CR2 (*(volatile uint32_t *)0x40012408UL)
#define ADC1_SMPR1 (*(volatile uint32_t *)0x4001240CUL)
#define ADC1_SQR1 (*(volatile uint32_t *)0x4001242CUL)
#define ADC1_SQR3 (*(volatile uint32_t *)0x40012434UL)
#define ADC1_DR (*(volatile uint32_t *)0x4001244CUL)
#define USART1 ((UsartRegisters *)0x40013800UL)
#define SYSTICK ((SysTickRegisters *)0xE000E010UL)
#define NVIC_ISER1 (*(volatile uint32_t *)0xE000E104UL)
#define IWDG ((IwdgRegisters *)0x40003000UL)

#endif
