/* The rewind ring: every entry restores the state pushed for it, through drops, commits, and size changes. */
#include "tlk_rewind.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_failed;
#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            s_failed++;                                                       \
            fprintf(stderr, "%s:%d: %s: ", __FILE__, __LINE__, #cond);        \
            fprintf(stderr, __VA_ARGS__);                                     \
            fputc('\n', stderr);                                              \
        }                                                                     \
    } while (0)

enum { kPicture = 256 * 224 * 4 };

static uint32_t s_seed = 12345;
static uint32_t Rand(void) {
    s_seed = s_seed * 1103515245u + 12345u;
    return s_seed >> 8;
}

/* A state of len bytes that differs from base in about one byte in `every`. */
static uint8_t *Mutate(const uint8_t *base, size_t base_len, size_t len, int every) {
    uint8_t *s = (uint8_t *)malloc(len);
    for (size_t i = 0; i < len; i++) s[i] = i < base_len ? base[i] : (uint8_t)Rand();
    for (size_t i = 0; i < len; i++)
        if (Rand() % (uint32_t)every == 0) s[i] ^= (uint8_t)(1 + Rand() % 255);
    return s;
}

/* A picture filled with one colour, so the thumbnail says which push it came from. */
static uint8_t *Picture(uint8_t shade) {
    uint8_t *p = (uint8_t *)malloc(kPicture);
    for (int i = 0; i < kPicture; i += 4) p[i] = p[i + 1] = p[i + 2] = shade, p[i + 3] = 0;
    return p;
}

static uint16_t Rgb565(uint8_t shade) { return (uint16_t)((shade >> 3) << 11 | (shade >> 2) << 5 | shade >> 3); }

static int Restores(const TlkRewind *r, int back, const uint8_t *want, size_t want_len) {
    uint8_t *out = (uint8_t *)malloc(tlk_rewind_max_len(r) + 1);
    size_t n = tlk_rewind_state(r, back, out, tlk_rewind_max_len(r));
    int ok = n == want_len && !memcmp(out, want, want_len);
    free(out);
    return ok;
}

typedef struct {
    uint8_t *state[16];
    size_t len[16];
    int count;
} Pushed;

/* Pushes count states of the given lengths, each a small change from the last, and keeps them for comparison. */
static void PushAll(TlkRewind *r, Pushed *p, const size_t *lens, int count, int every) {
    uint8_t *pic;
    for (int i = 0; i < count; i++) {
        int k = p->count++;
        p->len[k] = lens[i];
        p->state[k] = k ? Mutate(p->state[k - 1], p->len[k - 1], lens[i], every) : Mutate(NULL, 0, lens[i], every);
        pic = Picture((uint8_t)(k * 16));
        CHECK(tlk_rewind_push(r, p->state[k], p->len[k], 100 + k * 6, pic), "push %d", k);
        free(pic);
    }
}

static void FreeAll(Pushed *p) {
    for (int i = 0; i < p->count; i++) free(p->state[i]);
}

static void codec_roundtrip_unchanged(void) {
    TlkRewind *r = tlk_rewind_new(4);
    uint8_t *s = Mutate(NULL, 0, 5000, 1), *pic = Picture(0);
    tlk_rewind_push(r, s, 5000, 0, pic);
    tlk_rewind_push(r, s, 5000, 6, pic);
    CHECK(Restores(r, 1, s, 5000), "equal states");
    CHECK(tlk_rewind_bytes(r) == 5000, "an unchanged state costs no difference bytes: %zu", tlk_rewind_bytes(r));
    free(s), free(pic);
    tlk_rewind_free(r);
}

static void codec_roundtrip_scattered_changes(void) {
    TlkRewind *r = tlk_rewind_new(16);
    Pushed p = { 0 };
    const size_t lens[10] = { 300000, 300000, 300000, 300000, 300000, 300000, 300000, 300000, 300000, 300000 };
    PushAll(r, &p, lens, 10, 100);
    for (int k = 0; k < 10; k++) CHECK(Restores(r, 9 - k, p.state[k], p.len[k]), "entry %d", 9 - k);
    CHECK(tlk_rewind_bytes(r) < 300000 + 9 * 30000, "differences stay small: %zu", tlk_rewind_bytes(r));
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void codec_zero_run_needing_a_multibyte_count(void) {
    TlkRewind *r = tlk_rewind_new(4);
    uint8_t *a = Mutate(NULL, 0, 200001, 1), *b = (uint8_t *)malloc(200001), *pic = Picture(0);
    memcpy(b, a, 200001);
    b[200000] ^= 0x5a;
    tlk_rewind_push(r, a, 200001, 0, pic);
    tlk_rewind_push(r, b, 200001, 6, pic);
    CHECK(Restores(r, 1, a, 200001), "200,000 equal bytes then one change");
    CHECK(Restores(r, 0, b, 200001), "head");
    free(a), free(b), free(pic);
    tlk_rewind_free(r);
}

static void codec_lengths_differ_both_ways(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[3] = { 1000, 1200, 1000 };
    PushAll(r, &p, lens, 3, 50);
    for (int k = 0; k < 3; k++) CHECK(Restores(r, 2 - k, p.state[k], p.len[k]), "entry %d of %zu bytes", 2 - k, p.len[k]);
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_each_entry_restores_its_snapshot(void) {
    TlkRewind *r = tlk_rewind_new(16);
    Pushed p = { 0 };
    const size_t lens[10] = { 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096, 4096 };
    PushAll(r, &p, lens, 10, 20);
    CHECK(tlk_rewind_count(r) == 10, "count %d", tlk_rewind_count(r));
    for (int back = 0; back < 10; back++) {
        CHECK(Restores(r, back, p.state[9 - back], 4096), "entry %d", back);
        CHECK(tlk_rewind_frame(r, back) == 100 + (9 - back) * 6, "entry %d frame %ld", back, tlk_rewind_frame(r, back));
    }
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_full_drops_the_oldest(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[6] = { 4096, 4096, 4096, 4096, 4096, 4096 };
    PushAll(r, &p, lens, 6, 20);
    CHECK(tlk_rewind_count(r) == 4, "count %d", tlk_rewind_count(r));
    CHECK(Restores(r, 3, p.state[2], 4096), "the oldest left is push 2");
    CHECK(tlk_rewind_frame(r, 3) == 112, "its frame %ld", tlk_rewind_frame(r, 3));
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_commit_drops_newer_entries(void) {
    TlkRewind *r = tlk_rewind_new(8);
    Pushed p = { 0 };
    const size_t lens[6] = { 4096, 4096, 4096, 4096, 4096, 4096 };
    PushAll(r, &p, lens, 6, 20);
    tlk_rewind_drop_newer(r, 2);
    CHECK(tlk_rewind_count(r) == 4, "count %d", tlk_rewind_count(r));
    CHECK(Restores(r, 0, p.state[3], 4096), "push 3 is the head");
    CHECK(Restores(r, 3, p.state[0], 4096), "push 0 still restores");
    const size_t more[1] = { 4096 };
    PushAll(r, &p, more, 1, 20);   /* push 6, made from push 5, which the ring no longer holds */
    CHECK(tlk_rewind_count(r) == 5, "count %d", tlk_rewind_count(r));
    CHECK(Restores(r, 0, p.state[6], 4096), "the new push is the head");
    CHECK(Restores(r, 1, p.state[3], 4096), "and push 3 follows it");
    CHECK(Restores(r, 4, p.state[0], 4096), "push 0 still restores");
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_entry_past_the_end_fails(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[2] = { 64, 64 };
    PushAll(r, &p, lens, 2, 4);
    uint8_t out[64];
    memset(out, 0xee, sizeof out);
    CHECK(tlk_rewind_state(r, 2, out, sizeof out) == 0, "entry 2 of 2");
    CHECK(tlk_rewind_state(r, -1, out, sizeof out) == 0, "entry -1");
    CHECK(tlk_rewind_state(r, 0, out, 63) == 0, "room short of the largest state");
    CHECK(out[0] == 0xee && out[63] == 0xee, "buffer untouched");
    CHECK(tlk_rewind_thumb(r, 2) == NULL && tlk_rewind_frame(r, 2) == -1, "no thumbnail or frame past the end");
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_thumbnail_follows_its_entry(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[6] = { 64, 64, 64, 64, 64, 64 };
    PushAll(r, &p, lens, 6, 4);
    for (int back = 0; back < 4; back++) {
        const uint16_t *t = tlk_rewind_thumb(r, back);
        uint16_t want = Rgb565((uint8_t)((5 - back) * 16));
        CHECK(t && t[0] == want && t[TLK_REWIND_THUMB_W * TLK_REWIND_THUMB_H - 1] == want, "entry %d", back);
    }
    tlk_rewind_drop_newer(r, 1);
    CHECK(tlk_rewind_thumb(r, 0)[0] == Rgb565(4 * 16), "after a commit, the head shows push 4");
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_off_holds_nothing(void) {
    TlkRewind *r = tlk_rewind_new(0);
    uint8_t s[16] = { 1 }, *pic = Picture(0);
    CHECK(tlk_rewind_push(r, s, sizeof s, 0, pic), "push is accepted");
    CHECK(tlk_rewind_count(r) == 0 && tlk_rewind_bytes(r) == 0, "and kept nowhere");
    free(pic);
    tlk_rewind_free(r);
}

static void ring_clear_empties(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[3] = { 64, 64, 64 };
    PushAll(r, &p, lens, 3, 4);
    tlk_rewind_clear(r);
    CHECK(tlk_rewind_count(r) == 0 && tlk_rewind_bytes(r) == 0, "empty");
    const size_t more[1] = { 64 };
    PushAll(r, &p, more, 1, 4);
    CHECK(tlk_rewind_count(r) == 1 && Restores(r, 0, p.state[3], 64), "a push after clearing");
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_of_one_keeps_the_newest(void) {
    TlkRewind *r = tlk_rewind_new(1);
    Pushed p = { 0 };
    const size_t lens[3] = { 64, 80, 64 };
    PushAll(r, &p, lens, 3, 4);
    CHECK(tlk_rewind_count(r) == 1 && Restores(r, 0, p.state[2], 64), "the last push");
    CHECK(tlk_rewind_bytes(r) == 64, "bytes %zu", tlk_rewind_bytes(r));
    FreeAll(&p);
    tlk_rewind_free(r);
}

static void ring_thumbnail_keeps_colour_and_place(void) {
    uint8_t *pic = Picture(0);
    for (int y = 0; y < 224; y++)
        for (int x = 0; x < 256; x++) {   /* red on the left half, blue on the right; XRGB8888 is B, G, R, X */
            uint8_t *p = pic + ((size_t)y * 256 + (size_t)x) * 4;
            p[0] = x < 128 ? 0 : 248, p[1] = 0, p[2] = x < 128 ? 248 : 0;
        }
    /* The bottom right thumbnail pixel averages greens 0, 0, 252, 252 from its 2x2 block. */
    pic[((size_t)222 * 256 + 255) * 4 + 1] = 252;
    pic[((size_t)223 * 256 + 255) * 4 + 1] = 252;
    TlkRewind *r = tlk_rewind_new(2);
    uint8_t s[8] = { 0 };
    tlk_rewind_push(r, s, sizeof s, 0, pic);
    const uint16_t *t = tlk_rewind_thumb(r, 0);
    CHECK(t[0] == 31 << 11, "top left is red: %04x", t[0]);
    CHECK(t[TLK_REWIND_THUMB_W - 1] == 31, "top right is blue: %04x", t[TLK_REWIND_THUMB_W - 1]);
    const uint16_t corner = t[TLK_REWIND_THUMB_W * TLK_REWIND_THUMB_H - 1];
    CHECK(corner == (uint16_t)(31 | (126 >> 2) << 5), "bottom right averages its block: %04x", corner);
    free(pic);
    tlk_rewind_free(r);
}

static void ring_bytes_match_a_ring_that_never_held_more(void) {
    Pushed p = { 0 };
    const size_t lens[6] = { 4096, 4096, 4096, 4096, 4096, 4096 };
    TlkRewind *full = tlk_rewind_new(4);
    PushAll(full, &p, lens, 6, 20);
    TlkRewind *last4 = tlk_rewind_new(4), *first4 = tlk_rewind_new(8), *committed = tlk_rewind_new(8);
    uint8_t *pic = Picture(0);
    for (int i = 2; i < 6; i++) tlk_rewind_push(last4, p.state[i], p.len[i], i, pic);
    CHECK(tlk_rewind_bytes(full) == tlk_rewind_bytes(last4), "after dropping the oldest: %zu, want %zu",
          tlk_rewind_bytes(full), tlk_rewind_bytes(last4));
    for (int i = 0; i < 6; i++) tlk_rewind_push(committed, p.state[i], p.len[i], i, pic);
    tlk_rewind_drop_newer(committed, 2);
    for (int i = 0; i < 4; i++) tlk_rewind_push(first4, p.state[i], p.len[i], i, pic);
    CHECK(tlk_rewind_bytes(committed) == tlk_rewind_bytes(first4), "after a commit: %zu, want %zu",
          tlk_rewind_bytes(committed), tlk_rewind_bytes(first4));
    free(pic);
    FreeAll(&p);
    tlk_rewind_free(full), tlk_rewind_free(last4), tlk_rewind_free(first4);
    tlk_rewind_free(committed);
}

static void ring_commit_after_wrapping(void) {
    TlkRewind *r = tlk_rewind_new(4);
    Pushed p = { 0 };
    const size_t lens[6] = { 4096, 4096, 4096, 4096, 4096, 4096 };
    PushAll(r, &p, lens, 6, 20);   /* six into four: the ring has wrapped */
    tlk_rewind_drop_newer(r, 2);
    const size_t more[2] = { 4096, 4096 };
    PushAll(r, &p, more, 2, 20);
    const int want[4] = { 7, 6, 3, 2 };
    for (int back = 0; back < 4; back++)
        CHECK(Restores(r, back, p.state[want[back]], 4096) && tlk_rewind_frame(r, back) == 100 + want[back] * 6,
              "entry %d is push %d", back, want[back]);
    tlk_rewind_drop_newer(r, tlk_rewind_count(r));
    tlk_rewind_drop_newer(r, 0);
    CHECK(tlk_rewind_count(r) == 4 && Restores(r, 0, p.state[7], 4096), "dropping none, or past the end, changes nothing");
    FreeAll(&p);
    tlk_rewind_free(r);
}

int main(void) {
    codec_roundtrip_unchanged();
    codec_roundtrip_scattered_changes();
    codec_zero_run_needing_a_multibyte_count();
    codec_lengths_differ_both_ways();
    ring_each_entry_restores_its_snapshot();
    ring_full_drops_the_oldest();
    ring_commit_drops_newer_entries();
    ring_entry_past_the_end_fails();
    ring_thumbnail_follows_its_entry();
    ring_off_holds_nothing();
    ring_clear_empties();
    ring_of_one_keeps_the_newest();
    ring_thumbnail_keeps_colour_and_place();
    ring_bytes_match_a_ring_that_never_held_more();
    ring_commit_after_wrapping();
    if (s_failed) fprintf(stderr, "%d failed\n", s_failed);
    else printf("tlk_rewind: ok\n");
    return s_failed != 0;
}
