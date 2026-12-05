/* tlk_savestate.c -- savestates for both hosts (task S, docs/devlog.md).
 *
 * File layout (little-endian, this build only: the blob is the runtime's
 * in-process rollback snapshot, which has no cross-build promise):
 *   "TLKSTAT1"  u32 version  u32 host_frame
 *   u32 resume_pc  u8 wai_halted  u8 short_field  u8 late_nmi  u8 pad
 *   u64 blob_len  blob (RtlRollbackSaveToMemory: guest snapshot + timing residue,
 *                       incl. g_cpu, interp bridge state, refresh carry, PPU/DMA residue)
 *
 * Taken between frames only. A fiber suspended mid-routine (task Q) cannot be
 * serialized; on load it is discarded and the driver resumes at the saved PC,
 * which exact pacing (task M) makes indistinguishable from the in-place resume. */
#include "tlk_savestate.h"

#include "common_rtl.h"
#include "cpu_state.h"
#include "snes/ppu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t tlk_bfd_resume_pc_get(void);
void tlk_bfd_resume_pc_set(uint32_t pc);
int tlk_bfd_wai_halted_get(void);
void tlk_bfd_wai_halted_set(int v);
int tlk_snes_short_field_get(void);
void tlk_snes_short_field_set(int v);
int tlk_snes_late_nmi_get(void);
void tlk_snes_late_nmi_set(int v);
void tlk_fiber_discard(void);
extern uint64_t g_aot_pace_next;

#define TLKS_MAGIC "TLKSTAT1"
#define TLKS_VERSION 1u

typedef struct {
    char magic[8];
    uint32_t version, host_frame;
    uint32_t resume_pc;
    uint8_t wai_halted, short_field, late_nmi, pad;
    uint64_t blob_len;
} TlkStateHeader;

size_t tlk_state_bound(void) { return sizeof(TlkStateHeader) + RtlRollbackSnapshotBound(); }

size_t tlk_state_save_mem(uint8_t *out, size_t cap, uint32_t host_frame) {
    if (cap < sizeof(TlkStateHeader)) return 0;
    size_t n = RtlRollbackSaveToMemory(out + sizeof(TlkStateHeader), cap - sizeof(TlkStateHeader));
    if (!n) return 0;
    TlkStateHeader h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, TLKS_MAGIC, 8);
    h.version = TLKS_VERSION;
    h.host_frame = host_frame;
    h.resume_pc = tlk_bfd_resume_pc_get();
    h.wai_halted = (uint8_t)tlk_bfd_wai_halted_get();
    h.short_field = (uint8_t)tlk_snes_short_field_get();
    h.late_nmi = (uint8_t)tlk_snes_late_nmi_get();
    h.blob_len = n;
    memcpy(out, &h, sizeof h);
    return sizeof h + n;
}

int tlk_state_load_mem(const uint8_t *in, size_t len, uint32_t *host_frame) {
    TlkStateHeader h;
    if (len < sizeof h) return 0;
    memcpy(&h, in, sizeof h);
    if (memcmp(h.magic, TLKS_MAGIC, 8) || h.version != TLKS_VERSION || h.blob_len == 0 ||
        h.blob_len > len - sizeof h)
        return 0;
    tlk_fiber_discard();
    if (!RtlRollbackLoadFromMemory(in + sizeof h, (size_t)h.blob_len)) return 0;
    /* Frames are drawn from the last two fields' register journals, which belong to the run being left. */
    ppu_rasterReset();
    tlk_bfd_resume_pc_set(h.resume_pc);
    tlk_bfd_wai_halted_set(h.wai_halted);
    tlk_snes_short_field_set(h.short_field);
    tlk_snes_late_nmi_set(h.late_nmi);
    g_aot_pace_next = 0;
    if (host_frame) *host_frame = h.host_frame;
    return 1;
}

int tlk_state_save(const char *path, uint32_t host_frame) {
    size_t cap = tlk_state_bound();
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) return 0;
    size_t n = tlk_state_save_mem(buf, cap, host_frame);
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = n ? fopen(tmp, "wb") : NULL;
    int ok = f && fwrite(buf, 1, n, f) == n;
    if (f && fclose(f) != 0) ok = 0;
    free(buf);
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok && f) remove(tmp);
    return ok;
}

int tlk_state_load(const char *path, uint32_t *host_frame) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    long len = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    int ok = len > 0 && len < (64l << 20) && fseek(f, 0, SEEK_SET) == 0;
    uint8_t *buf = ok ? (uint8_t *)malloc((size_t)len) : NULL;
    ok = ok && buf && fread(buf, 1, (size_t)len, f) == (size_t)len;
    fclose(f);
    ok = ok && tlk_state_load_mem(buf, (size_t)len, host_frame);
    free(buf);
    return ok;
}
