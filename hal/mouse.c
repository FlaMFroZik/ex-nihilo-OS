#include "hal/mouse.h"

#define PS2_DATA   0x60
#define PS2_STATUS 0x64
#define PS2_CMD    0x64
#define MOUSE_QUEUE_SIZE 16u

static uint8_t packet[3];
static unsigned int packet_pos;
static mouse_event_t queue[MOUSE_QUEUE_SIZE];
static unsigned int queue_read, queue_write;
static int initialized;

static inline uint8_t inb(uint16_t port)
{
    uint8_t value;
    __asm__ volatile ("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void outb(uint16_t port, uint8_t value)
{
    __asm__ volatile ("outb %0, %1" :: "a"(value), "Nd"(port));
}

static int wait_input_empty(void)
{
    for (uint32_t i = 0; i < 100000u; i++)
        if ((inb(PS2_STATUS) & 0x02u) == 0) return 1;
    return 0;
}

static int wait_output_full(void)
{
    for (uint32_t i = 0; i < 100000u; i++)
        if (inb(PS2_STATUS) & 0x01u) return 1;
    return 0;
}

static int write_mouse(uint8_t value)
{
    if (!wait_input_empty()) return 0;
    outb(PS2_CMD, 0xD4);
    if (!wait_input_empty()) return 0;
    outb(PS2_DATA, value);
    if (!wait_output_full()) return 0;
    return inb(PS2_DATA) == 0xFA;
}

int mouse_init(void)
{
    if (!wait_input_empty()) return 0;
    outb(PS2_CMD, 0xA8);                 /* enable auxiliary port */
    if (!wait_input_empty()) return 0;
    outb(PS2_CMD, 0x20);                 /* read controller command byte */
    if (!wait_output_full()) return 0;
    uint8_t command_byte = inb(PS2_DATA);
    command_byte &= (uint8_t)~0x20u;     /* auxiliary clock enabled */
    command_byte &= (uint8_t)~0x02u;     /* polling, not IRQ12 */
    if (!wait_input_empty()) return 0;
    outb(PS2_CMD, 0x60);
    if (!wait_input_empty()) return 0;
    outb(PS2_DATA, command_byte);

    if (!write_mouse(0xF6) || !write_mouse(0xF4))
        return 0;
    packet_pos = 0;
    queue_read = queue_write = 0;
    initialized = 1;
    return 1;
}

void mouse_feed_byte(uint8_t byte)
{
    if (!initialized) return;
    if (packet_pos == 0 && (byte & 0x08u) == 0)
        return;                           /* resynchronize at packet header */
    packet[packet_pos++] = byte;
    if (packet_pos < 3) return;
    packet_pos = 0;

    mouse_event_t event;
    if (packet[0] & 0xC0u) {
        event.dx = 0;
        event.dy = 0;
    } else {
        event.dx = (int8_t)packet[1];
        event.dy = -(int32_t)(int8_t)packet[2];
    }
    event.buttons = packet[0] & 0x07u;

    unsigned int next = (queue_write + 1u) % MOUSE_QUEUE_SIZE;
    if (next == queue_read)
        queue_read = (queue_read + 1u) % MOUSE_QUEUE_SIZE; /* drop oldest */
    queue[queue_write] = event;
    queue_write = next;
}

int mouse_poll_event(mouse_event_t *event)
{
    if (!event || !initialized) return 0;

    /* Poll AUX bytes only. Leave pending keyboard data for kbd_poll(). */
    for (unsigned int i = 0; i < 32u; i++) {
        uint8_t status = inb(PS2_STATUS);
        if ((status & 0x01u) == 0 || (status & 0x20u) == 0)
            break;
        mouse_feed_byte(inb(PS2_DATA));
    }
    if (queue_read == queue_write) return 0;
    *event = queue[queue_read];
    queue_read = (queue_read + 1u) % MOUSE_QUEUE_SIZE;
    return 1;
}
