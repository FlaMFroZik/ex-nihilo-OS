/* hal/video.c — вывод текста в графическом режиме VBE (1024x768x32).
 *
 * Режим и шрифт подготовлены загрузчиком (boot2.asm), потому что
 * INT 10h работает только в реальном режиме. Здесь — только рисование
 * в линейный буфер по адресу из VIDEO_INFO_ADDR.
 *
 * Почему не «залить фон и дорисовать символ» на каждый символ:
 * обновление одной ячейки 8x16 = 128 пикселей, это дёшево; полная
 * перерисовка экрана 1024x768 = 786432 пикселя, а выполняется она
 * только при очистке и прокрутке.
 */

#include "hal/video.h"

/* Общая область, заполненная boot2.asm. */
/* 0x0500 занят номером загрузочного диска (BOOT_DRIVE_ADDR), поэтому
 * параметры кадра лежат после карты E820, а шрифт — за ними.
 * Адреса обязаны совпадать с boot2.asm. */
#define VIDEO_INFO_ADDR  0x0900u
#define FONT_ADDR        0x1000u        /* копия ROM-шрифта, 4096 Б */

/* Поля читаем по отдельности, через volatile-указатель на dword.
 *
 * База хранится в переменной, а не в макросе с константой: на
 * константном адресе gcc доказывает «выход за границы массива» и
 * падает с -Werror=array-bounds, хотя это просто физический адрес
 * области, заполненной загрузчиком. */
static volatile uintptr_t info_base;

static uint32_t info_field(uint32_t off)
{
    return *(volatile uint32_t *)(info_base + off);
}

/* База шрифта — тоже переменная: на константном адресе gcc снова
 * доказывает выход за границы массива и падает с -Werror=array-bounds. */
static const uint8_t *font;

/* Текстовый режим 0xB8000 (запасной вариант). */
#define TEXT_MEM   ((volatile uint8_t *)0xB8000)
#define TEXT_COLS  80
#define TEXT_ROWS  25
#define TEXT_ATTR  0x07

static int     graphics;
static unsigned int cols, rows;
static unsigned int width, height, bpp;
static uint32_t pitch;
static volatile uint8_t *lfb;

int video_init(void)
{
    uint32_t info_w, info_h, info_pitch, info_lfb, info_bpp, info_active;

    info_base = VIDEO_INFO_ADDR;
    font = (const uint8_t *)FONT_ADDR;

    info_w      = info_field(0);
    info_h      = info_field(4);
    info_pitch  = info_field(8);
    info_lfb    = info_field(12);
    info_bpp    = info_field(16);
    info_active = info_field(20);

    graphics = (info_active == 1 && info_lfb != 0 &&
                info_w >= 320 && info_h >= 200);

    if (graphics) {
        width  = info_w;
        height = info_h;
        pitch  = info_pitch ? info_pitch : info_w * 4;
        bpp    = info_bpp;
        lfb    = (volatile uint8_t *)(uintptr_t)info_lfb;
        cols   = width / VIDEO_GLYPH_W;
        rows   = height / VIDEO_GLYPH_H;
    } else {
        cols = TEXT_COLS;
        rows = TEXT_ROWS;
        width = TEXT_COLS * VIDEO_GLYPH_W;
        height = TEXT_ROWS * VIDEO_GLYPH_H;
        bpp = 4;
    }
    return graphics;
}

uint32_t video_framebuffer(void)
{
    return graphics ? (uint32_t)(uintptr_t)lfb : 0;
}

uint32_t video_framebuffer_size(void)
{
    return graphics ? pitch * height : 0;
}

int video_is_graphics(void) { return graphics; }
unsigned int video_cols(void) { return cols; }
unsigned int video_rows(void) { return rows; }
unsigned int video_width(void) { return width; }
unsigned int video_height(void) { return height; }
unsigned int video_bpp(void) { return bpp; }
unsigned int video_pitch(void) { return pitch; }

/* ------------------------------------------------------------------
 * Пиксели
 * ------------------------------------------------------------------ */

/* Записать пиксель. VBE с 32 битами на пиксель почти всегда даёт
 * раскладку 0x00RRGGBB (байты B,G,R,0), но порядок каналов задаётся
 * полями ModeInfoBlock. Мы просим 32bpp и пишем BGRA — именно это
 * отдают QEMU/Bochs и подавляющее большинство BIOS.
 *
 * 16bpp (RGB565) поддержан на случай, если 32bpp-режима не нашлось:
 * иначе отчёт превратился бы в мусор. */
static void put_pixel(uint32_t x, uint32_t y, uint32_t rgb)
{
    volatile uint8_t *base = lfb + (uint32_t)y * pitch;

    if (bpp == 32) {
        volatile uint32_t *p = (volatile uint32_t *)(base + x * 4u);
        uint32_t value = rgb & 0x00FFFFFFu;

        if (*p != value) *p = value;
    } else if (bpp == 16) {
        /* 0x00RRGGBB -> 5-6-5 */
        uint32_t r = (rgb >> 16) & 0xFF;
        uint32_t g = (rgb >> 8) & 0xFF;
        uint32_t b = rgb & 0xFF;
        uint16_t value = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        volatile uint16_t *p = (volatile uint16_t *)(base + x * 2u);

        if (*p != value) *p = value;
    } else if (bpp == 24) {
        uint8_t b = (uint8_t)rgb;
        uint8_t g = (uint8_t)(rgb >> 8);
        uint8_t r = (uint8_t)(rgb >> 16);
        volatile uint8_t *p = base + x * 3u;

        if (p[0] != b || p[1] != g || p[2] != r) {
            p[0] = b;
            p[1] = g;
            p[2] = r;
        }
    }
}

/* Залить прямоугольник — используется для очистки и стирания символа. */
static void fill_rect(uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                      uint32_t rgb)
{
    for (uint32_t row = 0; row < h; row++)
        for (uint32_t col = 0; col < w; col++)
            put_pixel(x + col, y + row, rgb);
}

/* Прокрутка копирует пиксель только если значение на экране отличается. */
static void copy_pixel_if_changed(uint32_t x, uint32_t dst_y, uint32_t src_y)
{
    volatile uint8_t *dst = lfb + dst_y * pitch + x * (bpp / 8u);
    volatile const uint8_t *src = lfb + src_y * pitch + x * (bpp / 8u);

    if (bpp == 32) {
        volatile uint32_t *d = (volatile uint32_t *)dst;
        volatile const uint32_t *s = (volatile const uint32_t *)src;
        uint32_t value = *s;
        if (*d != value) *d = value;
    } else if (bpp == 16) {
        volatile uint16_t *d = (volatile uint16_t *)dst;
        volatile const uint16_t *s = (volatile const uint16_t *)src;
        uint16_t value = *s;
        if (*d != value) *d = value;
    } else if (bpp == 24) {
        uint8_t b = src[0], g = src[1], r = src[2];
        if (dst[0] != b || dst[1] != g || dst[2] != r) {
            dst[0] = b;
            dst[1] = g;
            dst[2] = r;
        }
    }
}

/* ------------------------------------------------------------------
 * Символы
 * ------------------------------------------------------------------ */

void video_putc_color(unsigned int row, unsigned int col, char c, uint32_t fg)
{
    if (row >= rows || col >= cols)
        return;

    if (!graphics) {
        volatile uint8_t *cell = TEXT_MEM + (row * TEXT_COLS + col) * 2;

        uint8_t ch = (uint8_t)c;
        uint8_t attr = (fg == VIDEO_FG_GREEN) ? 0x0A :
                       (fg == VIDEO_FG_RED)   ? 0x0C : TEXT_ATTR;

        if (cell[0] != ch) cell[0] = ch;
        if (cell[1] != attr) cell[1] = attr;
        return;
    }

    uint32_t x = col * VIDEO_GLYPH_W;
    uint32_t y = row * VIDEO_GLYPH_H;
    const uint8_t *glyph = font + ((uint8_t)c) * VIDEO_GLYPH_H;

    /* Шрифт 8x16: каждый байт — строка, старший бит — левый пиксель. */
    for (uint32_t gy = 0; gy < VIDEO_GLYPH_H; gy++) {
        uint8_t bits = glyph[gy];

        for (uint32_t gx = 0; gx < VIDEO_GLYPH_W; gx++) {
            uint32_t on = (bits >> (7 - gx)) & 1u;

            put_pixel(x + gx, y + gy, on ? fg : 0);
        }
    }
}

void video_putc(unsigned int row, unsigned int col, char c)
{
    video_putc_color(row, col, c, VIDEO_FG);
}

void video_clear(void)
{
    if (!graphics) {
        for (unsigned int row = 0; row < TEXT_ROWS; row++)
            for (unsigned int col = 0; col < TEXT_COLS; col++) {
                volatile uint8_t *cell = TEXT_MEM + (row * TEXT_COLS + col) * 2;

                if (cell[0] != ' ') cell[0] = ' ';
                if (cell[1] != TEXT_ATTR) cell[1] = TEXT_ATTR;
            }
        return;
    }

    /* put_pixel сравнивает цвет с текущим содержимым LFB, поэтому очистка
     * не отправляет повторные записи для уже чёрных пикселей. */
    fill_rect(0, 0, width, height, 0);
}

void video_scroll(void)
{
    if (!graphics) {
        for (unsigned int row = 1; row < TEXT_ROWS; row++)
            for (unsigned int col = 0; col < TEXT_COLS; col++) {
                volatile uint8_t *dst = TEXT_MEM + ((row - 1) * TEXT_COLS + col) * 2;
                volatile uint8_t *src = TEXT_MEM + (row * TEXT_COLS + col) * 2;

                if (dst[0] != src[0]) dst[0] = src[0];
                if (dst[1] != src[1]) dst[1] = src[1];
            }
        for (unsigned int col = 0; col < TEXT_COLS; col++) {
            volatile uint8_t *cell = TEXT_MEM + ((TEXT_ROWS - 1) * TEXT_COLS + col) * 2;

            if (cell[0] != ' ') cell[0] = ' ';
            if (cell[1] != TEXT_ATTR) cell[1] = TEXT_ATTR;
        }
        return;
    }

    /* Сдвиг на текстовую строку: источник расположен ниже назначения,
     * поэтому обход сверху вниз сохраняет ещё не скопированные строки.
     * Каждая запись сверяется и пропускается, если пиксель уже совпадает. */
    for (uint32_t y = 0; y < height - VIDEO_GLYPH_H; y++)
        for (uint32_t x = 0; x < width; x++)
            copy_pixel_if_changed(x, y, y + VIDEO_GLYPH_H);

    fill_rect(0, height - VIDEO_GLYPH_H, width, VIDEO_GLYPH_H, 0);
}
