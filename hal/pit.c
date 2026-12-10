#include <stdint.h>
#include "hal/pit.h"

#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1
#define PIT_CMD   0x43
#define PIT_CH0   0x40

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" :: "a"(value), "Nd"(port));
}

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void io_wait(void)
{
    outb(0x80, 0);
}

int pit_start_100hz(void)
{
    /* Remap IRQ0..15 to vectors 0x20..0x2F. */
    outb(PIC1_CMD, 0x11); io_wait();
    outb(PIC2_CMD, 0x11); io_wait();
    outb(PIC1_DATA, 0x20); io_wait();
    outb(PIC2_DATA, 0x28); io_wait();
    outb(PIC1_DATA, 0x04); io_wait();
    outb(PIC2_DATA, 0x02); io_wait();
    outb(PIC1_DATA, 0x01); io_wait();
    outb(PIC2_DATA, 0x01); io_wait();

    /* Keep all IRQs masked except the PIT timer on IRQ0. */
    outb(PIC2_DATA, 0xFF);
    outb(PIC1_DATA, 0xFE);

    /* PIT input clock 1,193,182 Hz / 11,932 ~= 100 Hz. */
    uint16_t divisor = 11932;
    outb(PIT_CMD, 0x36);                 /* ch0, lobyte/hibyte, mode 3 */
    outb(PIT_CH0, (uint8_t)divisor);
    outb(PIT_CH0, (uint8_t)(divisor >> 8));

    /* Latch/read back the counter. Allow the first PIT clock edge to load
     * the divisor; hardware-free emulators return zero and decline preemption. */
    for (volatile uint32_t retry = 0; retry < 8; retry++) {
        outb(PIT_CMD, 0x00);
        uint16_t count = inb(PIT_CH0);
        count |= (uint16_t)inb(PIT_CH0) << 8;
        if (count != 0)
            return 1;
        for (volatile uint32_t spin = 0; spin < 1000; spin++)
            __asm__ volatile ("nop");
    }
    return 0;
}
