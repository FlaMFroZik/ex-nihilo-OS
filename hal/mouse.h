#ifndef HAL_MOUSE_H
#define HAL_MOUSE_H

#include <stdint.h>

typedef struct {
    int32_t dx;
    int32_t dy;
    uint32_t buttons; /* bit 0 left, bit 1 right, bit 2 middle */
} mouse_event_t;

/* Enable the PS/2 auxiliary port and mouse reporting. */
int mouse_init(void);
/* Nonblocking; returns 1 with one accumulated event, 0 if none available. */
int mouse_poll_event(mouse_event_t *event);
/* Shared with the keyboard poller when it encounters AUX bytes. */
void mouse_feed_byte(uint8_t byte);

#endif
