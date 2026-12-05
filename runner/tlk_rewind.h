/* tlk_rewind.h -- a ring of recent states for rewind, each with a small picture of its frame.
 *
 * Entry 0 is the newest. The ring keeps entry 0 whole and every older one as its difference from the next newer
 * one, so restoring entry k costs k small decodes. Its states take about what the game changes per capture; the
 * pictures take more. */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { TLK_REWIND_THUMB_W = 128, TLK_REWIND_THUMB_H = 112 };

typedef struct TlkRewind TlkRewind;

/* A ring of `capacity` entries; 0 makes one that keeps nothing. NULL when out of memory. */
TlkRewind *tlk_rewind_new(int capacity);
void tlk_rewind_free(TlkRewind *r);

/* Adds a state as the newest entry, dropping the oldest when full. picture is the 256x224 XRGB8888 frame, little
 * endian. 0 when out of memory, and then the older entries are gone. */
int tlk_rewind_push(TlkRewind *r, const uint8_t *state, size_t len, long frame, const uint8_t *picture);

int tlk_rewind_count(const TlkRewind *r);
/* The largest state pushed since the ring was made: the room tlk_rewind_state needs. */
size_t tlk_rewind_max_len(const TlkRewind *r);
long tlk_rewind_frame(const TlkRewind *r, int back);
/* RGB565, TLK_REWIND_THUMB_W x TLK_REWIND_THUMB_H. */
const uint16_t *tlk_rewind_thumb(const TlkRewind *r, int back);

/* Writes entry `back` into out and returns its length; 0 when there is no such entry, cap is short, or a difference
 * doesn't decode. */
size_t tlk_rewind_state(const TlkRewind *r, int back, uint8_t *out, size_t cap);
/* Forgets the entries newer than `back`, so entry `back` becomes entry 0. */
void tlk_rewind_drop_newer(TlkRewind *r, int back);
void tlk_rewind_clear(TlkRewind *r);
/* Bytes held by the newest state and the differences, without the pictures. */
size_t tlk_rewind_bytes(const TlkRewind *r);
