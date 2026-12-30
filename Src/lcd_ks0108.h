#ifndef LCD_KS0108_H
#define LCD_KS0108_H

#include <stdint.h>

#define LCD_COLUMNS 21U
#define LCD_TEXT_ROWS 4U
#define LCD_GFX_WIDTH 128U
#define LCD_GFX_HEIGHT 64U

void lcd_ks0108_init(void);
void lcd_ks0108_set_clock(uint32_t clock_hz);
void lcd_ks0108_set_timer_clock(uint32_t clock_hz);
void lcd_ks0108_contrast_clock_start(void);
void lcd_ks0108_set_contrast(uint8_t percent);
void lcd_ks0108_write_line(uint8_t row, const char *text);
void lcd_ks0108_write_bar(uint8_t row, uint8_t percent);

/* Графический слой: покадровый буфер на весь экран 128x64 пикселя.
 * gfx_* меняют только буфер, на дисплей попадает lcd_ks0108_gfx_flush().
 * Координаты знаковые: вывод за пределы экрана просто отбрасывается.
 * gfx_text и gfx_large возвращают ширину нарисованной строки в пикселях
 * (0 для пустой строки), чтобы вызывающий мог выровнять текст по центру. */
void lcd_ks0108_gfx_clear(void);
void lcd_ks0108_gfx_pixel(int16_t x, int16_t y);
void lcd_ks0108_gfx_hline(int16_t x0, int16_t x1, int16_t y);
void lcd_ks0108_gfx_rect(int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void lcd_ks0108_gfx_fill(int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void lcd_ks0108_gfx_line(int16_t x0, int16_t y0, int16_t x1, int16_t y1);
void lcd_ks0108_gfx_circle(int16_t cx, int16_t cy, int16_t radius);
uint8_t lcd_ks0108_gfx_text(int16_t x, int16_t y, const char *text);
uint8_t lcd_ks0108_gfx_large(int16_t x, int16_t y, const char *text);
/* Те же крупные цифры, но каждый пиксель — квадрат 2x2 (цифра 16x24).
 * Минус нарисован уже цифры и занимает 12 пикселей вместо 16.
 * _width возвращает длину строки без рисования — для центровки. */
uint8_t lcd_ks0108_gfx_large2x_width(const char *text);
uint8_t lcd_ks0108_gfx_large2x(int16_t x, int16_t y, const char *text);
void lcd_ks0108_gfx_flush(void);

#endif
