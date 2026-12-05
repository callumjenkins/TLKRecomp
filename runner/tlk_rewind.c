/* tlk_rewind.c -- the rewind ring.
 *
 * A difference is the XOR of an older state with the next newer one, padded with zeros to the older one's length,
 * written as pairs of (zeros to skip, literal bytes) with LEB128 counts. */
#include "tlk_rewind.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *diff;   /* turns entry i-1 into this one; NULL for entry 0 */
    size_t diff_len;
    size_t len;
    long frame;
    uint16_t thumb[TLK_REWIND_THUMB_W * TLK_REWIND_THUMB_H];
} Entry;

struct TlkRewind {
    Entry *entries;
    int capacity, count, first;   /* entry 0 is entries[first]; older ones follow, wrapping */
    uint8_t *head;                /* entry 0's state */
    size_t head_cap, max_len;
    uint8_t *scratch;
    size_t scratch_cap;
    size_t diff_bytes;
};

/* Zero runs shorter than this stay in the literal, where they cost at most a byte more than two counts would. */
enum { kMinZeroRun = 4 };

static Entry *At(const TlkRewind *r, int back) { return &r->entries[(r->first + back) % r->capacity]; }

static int Grow(uint8_t **buf, size_t *cap, size_t need) {
    if (*cap >= need) return 1;
    uint8_t *p = (uint8_t *)realloc(*buf, need);
    if (!p) return 0;
    *buf = p;
    *cap = need;
    return 1;
}

static size_t PutCount(uint8_t *out, size_t n) {
    size_t i = 0;
    do {
        out[i] = (uint8_t)(n & 0x7f) | (n > 0x7f ? 0x80 : 0);
        n >>= 7;
        i++;
    } while (n);
    return i;
}

static int GetCount(const uint8_t *in, size_t len, size_t *pos, size_t *n) {
    size_t v = 0;
    for (int shift = 0; *pos < len && shift < 64; shift += 7) {
        uint8_t b = in[(*pos)++];
        v |= (size_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) { *n = v; return 1; }
    }
    return 0;
}

static uint8_t XorAt(const uint8_t *older, const uint8_t *newer, size_t newer_len, size_t i) {
    return (uint8_t)(older[i] ^ (i < newer_len ? newer[i] : 0));
}

/* Writes the difference that turns `newer` into `older` to out, which has room for 3 * older_len + 32 bytes. */
static size_t Encode(const uint8_t *older, size_t older_len, const uint8_t *newer, size_t newer_len, uint8_t *out) {
    size_t o = 0, i = 0;
    while (i < older_len) {
        size_t zeros = 0;
        while (i + zeros < older_len && XorAt(older, newer, newer_len, i + zeros) == 0) zeros++;
        size_t lit = i + zeros, end = lit;
        while (end < older_len) {
            size_t run = 0;
            while (end + run < older_len && run < kMinZeroRun && XorAt(older, newer, newer_len, end + run) == 0) run++;
            if (run == kMinZeroRun || end + run == older_len) break;
            end += run + 1;
        }
        if (end == lit) break;   /* only zeros remain, which decoding takes as given */
        o += PutCount(out + o, zeros);
        o += PutCount(out + o, end - lit);
        for (size_t j = lit; j < end; j++) out[o++] = XorAt(older, newer, newer_len, j);
        i = end;
    }
    return o;
}

/* Turns the state in buf (len bytes) into the older one the difference was made from, of older_len bytes. */
static int Decode(const uint8_t *diff, size_t diff_len, uint8_t *buf, size_t len, size_t older_len) {
    if (older_len > len) memset(buf + len, 0, older_len - len);
    size_t pos = 0, at = 0;
    while (pos < diff_len) {
        size_t zeros, lit;
        if (!GetCount(diff, diff_len, &pos, &zeros) || !GetCount(diff, diff_len, &pos, &lit)) return 0;
        if (zeros > older_len - at || lit > older_len - at - zeros || lit > diff_len - pos) return 0;
        at += zeros;
        for (size_t j = 0; j < lit; j++) buf[at + j] ^= diff[pos + j];
        at += lit;
        pos += lit;
    }
    return 1;
}

/* 2x2 averages of the 256x224 frame. */
static void Thumb(const uint8_t *picture, uint16_t *out) {
    for (int y = 0; y < TLK_REWIND_THUMB_H; y++)
        for (int x = 0; x < TLK_REWIND_THUMB_W; x++) {
            unsigned r = 0, g = 0, b = 0;
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) {
                    const uint8_t *p = picture + ((size_t)(y * 2 + j) * 256 + (size_t)(x * 2 + i)) * 4;
                    b += p[0];
                    g += p[1];
                    r += p[2];
                }
            r /= 4, g /= 4, b /= 4;
            out[y * TLK_REWIND_THUMB_W + x] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
        }
}

TlkRewind *tlk_rewind_new(int capacity) {
    TlkRewind *r = (TlkRewind *)calloc(1, sizeof *r);
    if (!r) return NULL;
    if (capacity > 0) {
        r->entries = (Entry *)calloc((size_t)capacity, sizeof *r->entries);
        if (!r->entries) { free(r); return NULL; }
        r->capacity = capacity;
    }
    return r;
}

void tlk_rewind_clear(TlkRewind *r) {
    for (int i = 0; i < r->count; i++) {
        Entry *e = At(r, i);
        free(e->diff);
        e->diff = NULL;
    }
    r->count = 0;
    r->first = 0;
    r->diff_bytes = 0;
}

void tlk_rewind_free(TlkRewind *r) {
    if (!r) return;
    tlk_rewind_clear(r);
    free(r->entries);
    free(r->head);
    free(r->scratch);
    free(r);
}

int tlk_rewind_push(TlkRewind *r, const uint8_t *state, size_t len, long frame, const uint8_t *picture) {
    if (!r->capacity) return 1;
    int ok = 1;
    if (r->count == r->capacity) {   /* the oldest goes; its slot is the one the new entry takes */
        Entry *old = At(r, r->count - 1);
        r->diff_bytes -= old->diff_len;
        free(old->diff);
        old->diff = NULL;
        r->count--;
    }
    if (r->count > 0) {
        Entry *prev = At(r, 0);
        uint8_t *diff = NULL;
        size_t n = 0;
        if (Grow(&r->scratch, &r->scratch_cap, 3 * prev->len + 32)) {
            n = Encode(r->head, prev->len, state, len, r->scratch);
            diff = (uint8_t *)malloc(n ? n : 1);
        }
        if (diff) {
            memcpy(diff, r->scratch, n);
            prev->diff = diff;
            prev->diff_len = n;
            r->diff_bytes += n;
        } else {
            tlk_rewind_clear(r);
            ok = 0;
        }
    }
    if (!Grow(&r->head, &r->head_cap, len)) {
        tlk_rewind_clear(r);
        return 0;
    }
    r->first = (r->first + r->capacity - 1) % r->capacity;
    Entry *e = At(r, 0);
    memcpy(r->head, state, len);
    e->diff = NULL;
    e->diff_len = 0;
    e->len = len;
    e->frame = frame;
    Thumb(picture, e->thumb);
    r->count++;
    if (len > r->max_len) r->max_len = len;
    return ok;
}

int tlk_rewind_count(const TlkRewind *r) { return r->count; }
size_t tlk_rewind_max_len(const TlkRewind *r) { return r->max_len; }
long tlk_rewind_frame(const TlkRewind *r, int back) { return back >= 0 && back < r->count ? At(r, back)->frame : -1; }

const uint16_t *tlk_rewind_thumb(const TlkRewind *r, int back) {
    return back >= 0 && back < r->count ? At(r, back)->thumb : NULL;
}

size_t tlk_rewind_state(const TlkRewind *r, int back, uint8_t *out, size_t cap) {
    if (back < 0 || back >= r->count || cap < r->max_len) return 0;
    size_t len = At(r, 0)->len;
    if (out != r->head) memcpy(out, r->head, len);
    for (int i = 1; i <= back; i++) {
        const Entry *e = At(r, i);
        if (!Decode(e->diff, e->diff_len, out, len, e->len)) return 0;
        len = e->len;
    }
    return len;
}

void tlk_rewind_drop_newer(TlkRewind *r, int back) {
    if (back <= 0 || back >= r->count) return;
    if (!Grow(&r->head, &r->head_cap, r->max_len) || !tlk_rewind_state(r, back, r->head, r->head_cap)) {
        tlk_rewind_clear(r);
        return;
    }
    for (int i = 1; i <= back; i++) {
        Entry *e = At(r, i);
        r->diff_bytes -= e->diff_len;
        free(e->diff);
        e->diff = NULL;
        e->diff_len = 0;
    }
    r->first = (r->first + back) % r->capacity;
    r->count -= back;
}

size_t tlk_rewind_bytes(const TlkRewind *r) { return r->diff_bytes + (r->count ? At(r, 0)->len : 0); }
