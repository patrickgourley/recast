#include <stdint.h>

/* Storage for the guest memory base declared const in cpu.h. This file must not
   include cpu.h: it is the one place the base is written. */
uint8_t *aoe_guest_mem;

void guest_mem_set(void *base) { aoe_guest_mem = base; }
