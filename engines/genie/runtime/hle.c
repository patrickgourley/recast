#include <zlib.h>

#include "funcs.h"
#include "runtime.h"

/* Host replacements for guest functions that cannot be statically recompiled.
   Each one is listed in overrides.txt and is entered like any guest function:
   arguments on the guest stack above the return address. */

static void guest_ret(CPU *c, uint32_t eax) {
    c->eax = eax;
    c->esp += 4;
}

/* Streaming raw-deflate decoder (AoE2 0x5ef04b).
   int inflate_chunk(u8 *in, u32 in_off, u32 *in_len, u8 *out, u32 out_off,
                     u32 *out_len, void *state, int final)
   Decodes from in+in_off until the output is full or input runs out, then writes
   bytes consumed to *in_len and bytes produced to *out_len. The 0xAD90-byte state
   block persists between calls for one stream; the original suspends by copying
   its own stack into it, which is why it is replaced rather than recompiled. */
#define INFLATE_STATE_MARK 0xa958u
#define MAX_STREAMS 16

static struct {
    uint32_t state;
    uint32_t next_in;
    z_stream z;
    bool ended;
} streams[MAX_STREAMS];

static int stream_slot(uint32_t state, uint32_t next_in) {
    int free_slot = -1;
    for (int i = 0; i < MAX_STREAMS; i++) {
        if (streams[i].state == state) {
            if (MEM32(state + INFLATE_STATE_MARK) == 0x484C4531u && streams[i].next_in == next_in) return i;
            inflateEnd(&streams[i].z);
            streams[i].state = 0;
        }
        if (!streams[i].state && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        free_slot = 0;
        inflateEnd(&streams[0].z);
    }
    streams[free_slot].state = state;
    streams[free_slot].ended = false;
    memset(&streams[free_slot].z, 0, sizeof(z_stream));
    inflateInit2(&streams[free_slot].z, -15);
    MEM32(state + INFLATE_STATE_MARK) = 0x484C4531u;
    return free_slot;
}

#ifdef GENIE_HLE_inflate
void GENIE_HLE_inflate(CPU *c) {
    uint32_t in = ARG(0) + ARG(1), in_len_p = ARG(2);
    uint32_t out = ARG(3) + ARG(4), out_len_p = ARG(5);
    uint32_t state = ARG(6);
    int i = stream_slot(state, in);
    z_stream *z = &streams[i].z;
    z->next_in = M + in;
    z->avail_in = MEM32(in_len_p);
    z->next_out = M + out;
    z->avail_out = MEM32(out_len_p);
    int r = streams[i].ended ? Z_STREAM_END : inflate(z, Z_NO_FLUSH);
    uint32_t consumed = (uint32_t)(z->next_in - (M + in));
    uint32_t produced = (uint32_t)(z->next_out - (M + out));
    MEM32(in_len_p) = consumed;
    MEM32(out_len_p) = produced;
    streams[i].next_in = in + consumed;
    if (r == Z_STREAM_END) streams[i].ended = true;
    bool ok = r == Z_OK || r == Z_STREAM_END || r == Z_BUF_ERROR;
    if (!ok) LOG("inflate override: zlib error %d (%s)", r, z->msg ? z->msg : "");
    guest_ret(c, ok ? 0 : 0xFFFFFFFFu);
}
#endif

/* memcpy and memmove: MSVC's memcpy also has memmove semantics. */
static void crt_memmove(CPU *c) {
    uint32_t dst = ARG(0), src = ARG(1), n = ARG(2);
    memmove(M + dst, M + src, n);
    guest_ret(c, dst);
}
#ifdef GENIE_HLE_memcpy
void GENIE_HLE_memcpy(CPU *c) { crt_memmove(c); }
#endif
#ifdef GENIE_HLE_memmove
void GENIE_HLE_memmove(CPU *c) { crt_memmove(c); }
#endif
