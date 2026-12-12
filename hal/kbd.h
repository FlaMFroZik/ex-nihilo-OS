#ifndef KBD_H
#define KBD_H

/* Неблокирующее чтение одного ASCII-символа с PS/2 или COM1; -1 если пусто. */
int kbd_poll(void);
/* Блокирующее чтение одного ASCII-символа с клавиатуры PS/2 или COM1. */
int kbd_getc(void);

#endif
