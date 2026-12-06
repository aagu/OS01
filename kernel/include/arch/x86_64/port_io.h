#ifndef _ARCH_X86_64_PORT_IO_H
#define _ARCH_X86_64_PORT_IO_H

/* x86_64-only I/O port accessors (inb/outb/inw/outw/ind/outd). */

#include <arch/io.h>
#include <arch/x86_64/hw.h>

#define arch_inb   inb
#define arch_outb  outb
#define arch_inw   inw
#define arch_outw  outw
#define arch_ind   ind
#define arch_outd  outd

#endif /* _ARCH_X86_64_PORT_IO_H */
