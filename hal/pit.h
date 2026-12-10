#ifndef HAL_PIT_H
#define HAL_PIT_H

/* Reprogram/remap the legacy PIC and start PIT channel 0 at 100 Hz.
 * IRQ0 is the only unmasked hardware interrupt. */
/* Returns nonzero when a PIT counter read confirms that the timer responds. */
int pit_start_100hz(void);

#endif
