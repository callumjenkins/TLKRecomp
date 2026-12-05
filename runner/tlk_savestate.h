#pragma once
#include <stddef.h>
#include <stdint.h>
/* Savestates between frames (task S). Return 1 on success. */
int tlk_state_save(const char *path, uint32_t host_frame);
int tlk_state_load(const char *path, uint32_t *host_frame);
/* The same state in memory, byte for byte what the file holds. tlk_state_save_mem returns the bytes written, or 0
 * when the state doesn't fit in cap; tlk_state_bound() bytes always fit. */
size_t tlk_state_bound(void);
size_t tlk_state_save_mem(uint8_t *out, size_t cap, uint32_t host_frame);
int tlk_state_load_mem(const uint8_t *in, size_t len, uint32_t *host_frame);
