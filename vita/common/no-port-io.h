#ifndef VITA_X86_NO_PORT_IO_H
#define VITA_X86_NO_PORT_IO_H

#include <stdlib.h>

// libx86emu compiles its hardware-port helpers even when guest I/O is disabled.
// The Vita tests give the guest no I/O permissions or host-port access.
static inline unsigned deny_port_read(unsigned port)
{
    (void)port;
    abort();
}

static inline void deny_port_write(unsigned value, unsigned port)
{
    (void)value;
    (void)port;
    abort();
}

#define inb deny_port_read
#define inw deny_port_read
#define inl deny_port_read
#define outb deny_port_write
#define outw deny_port_write
#define outl deny_port_write

#endif
