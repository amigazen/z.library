/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 amigazen project
 *
 * ZTest.c - Standalone zlib smoke / regression harness, built twice:
 *
 *   ZTest        calls z.library
 *   ZTestStatic  (ZTEST_STATIC) is linked with zlib.lib, through zt_static.c.
 *                zlib.lib has no inflateBack(), so that is not tested; it
 *                needs a zalloc, so its callbacks are tested all through.
 *
 * Build after "smake headers" in Source/lib_source.  ZTest tests the
 * z.library in LIBS:, so copy the one to test there first.
 * Exercises every public z.library LVO from SDK/SFD/z_lib.sfd.
 * Callbacks take their parameters on the stack and need __saveds to use
 * small data: InflateBack() is tested that way.  ZTest leaves zalloc NULL.
 *
 *   ZTest -bench-only
 *       Time Compress2, Uncompress, Inflate and the checksums on 4K and 64K
 *       of text, code, repeated and random data (lowlevel.library V40).
 *       Every result is checked.  Times are microseconds a call; short calls
 *       are repeated until a sample lasts 0.2 seconds.  "build" tells builds
 *       of z.library apart (it is the CRC of the file in LIBS:).  "out" is
 *       the size and CRC of the compressed data: it must not.
 *
 *   ZTest -bench-only 10
 *       Up to ten samples of each (default 3), or 2 seconds of them.
 *       "3x16" is three samples of 16 calls.
 *
 *   ZTest -bench-only -file NAME
 *       The same on a file of your own.
 *
 *   ZTest -bench 5
 *       Run full API tests, then benchmarks with five samples each.
 *
 *   ZTest -stress-only
 *       Deterministic roundtrip matrix, chunked stream I/O, negative cases,
 *       and a soak loop with AvailMem leak check.
 *
 *   ZTest -stress-only 5
 *       Repeat the roundtrip matrix five times (different PRNG stream each pass).
 *
 *   ZTest -stress-only -seed 12345
 *       Reproducible pseudo-random payloads.
 *
 *   ZTest -stress
 *       Run full API tests, then stress suite.
 */

#include <exec/types.h>
#include <exec/libraries.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libraries/z.h>
#include <clib/compiler-specific.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/lowlevel.h>
#ifdef ZTEST_STATIC
#include <clib/z_protos.h>      /* plain functions, in zt_static.c */
#else
#include <proto/z.h>
#endif

#ifndef ZTEST_STATIC
extern struct Library *ZBase;
#endif
extern struct ExecBase *SysBase;

#ifndef ZTEST_STATIC
static BOOL zt_library_in_use;
#endif

#define ZT_GZIP_WINDOW  (15L + 16L)
#define ZT_RAW_WINDOW   (-15L)
#define ZT_IB_WINDOW    15L
#define ZT_IB_WINDOW_SZ (1UL << ZT_IB_WINDOW)

/* gzip(mtime=0) of "Hello, Amiga!" */
static const UBYTE zt_gzip_hello[] = {
    0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x02, 0xff, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0xd7,
    0x51, 0x70, 0xcc, 0xcd, 0x4c, 0x4f, 0x54, 0x04,
    0x00, 0x0c, 0xba, 0x3f, 0xb5, 0x0d, 0x00, 0x00,
    0x00
};

static const STRPTR zt_plain_hello = (STRPTR)"Hello, Amiga!";

/* zlib wrapper of "Hello, Amiga!" */
static const UBYTE zt_zlib_hello[] = {
    0x78, 0xda, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0xd7,
    0x51, 0x70, 0xcc, 0xcd, 0x4c, 0x4f, 0x54, 0x04,
    0x00, 0x1e, 0xd7, 0x04, 0x41
};

static const UBYTE zt_dict[] = "hello ";
static const UBYTE zt_dict_src[] =
    "hello there, hello there, hello there!";

static ULONG zt_pass;
static ULONG zt_fail;
static BOOL zt_bench_mode;
static BOOL zt_bench_only;
static ULONG zt_bench_iters;
static BOOL zt_stress_mode;
static BOOL zt_stress_only;
static ULONG zt_stress_mult;
static ULONG zt_stress_seed;
static ULONG zt_stress_pass;
static ULONG zt_stress_fail;
static ULONG zt_rng;
static char *zt_bench_file;

#define ZT_BENCH_4K   (4UL * 1024UL)
#define ZT_BENCH_64K  (64UL * 1024UL)
#define ZT_STRESS_SOAK_ITERS  1000UL
#define ZT_STRESS_SOAK_SIZE   1024UL
#define ZT_STRESS_IN_CHUNK    137UL
#define ZT_STRESS_OUT_CHUNK   211UL
#define ZT_SEED               20261226UL  /* the data zt_kinds[] describes */
#define ZT_STRESS_ZLIB_WINDOW 15L

/* lowlevel.library/ElapsedTime (V40) - see NDK Autodocs/lowlevel.doc */
static struct EClockVal zt_et_ctx;

static VOID zt_stream_clear(z_stream *strm);

static VOID
zt_stress_note(STRPTR name, BOOL ok, STRPTR detail)
{
    if (ok) {
        zt_stress_pass++;
    } else {
        zt_stress_fail++;
    }
    Printf("ZStress: %s %s", ok ? (STRPTR)"PASS" : (STRPTR)"FAIL", name);
    if (detail != NULL && detail[0] != '\0') {
        Printf(" (%s)", detail);
    }
    Printf("\n");
    Flush(Output());
}

static VOID
zt_rng_seed(ULONG seed)
{
    if (seed == 0UL) {
        seed = 0x5eed1234UL;
    }
    zt_rng = seed;
}

/*
 * Test data.  Every byte comes from zt_rng, so any compiler makes the same
 * data; zt_kinds[] holds checksums of the first 64K, worked out elsewhere.
 */
#define ZT_TEXT    0UL  /* English-like words: compresses about 3:1 */
#define ZT_CODE    1UL  /* 68k-like opcodes and operands: about 2:1 */
#define ZT_REPEAT  2UL  /* one sentence over and over: all long matches */
#define ZT_RANDOM  3UL  /* noise: does not compress */
#define ZT_KINDS   4UL

struct zt_kind {
    char *name;
    ULONG crc;
    ULONG adler;
};

static const struct zt_kind zt_kinds[ZT_KINDS] = {
    { "text",   0x7fc8fc61UL, 0xb8785703UL },
    { "code",   0xf315d47cUL, 0x26f2adf4UL },
    { "repeat", 0x7adb2e70UL, 0x067816c4UL },
    { "random", 0x652534ecUL, 0xfaf1897fUL }
};

static const char zt_words[] =
    "the of and to in a is that it was for on are as with his they at be this "
    "from have or by one had not but what all were when we there can an your "
    "which their said if do will each about how up out them then she many some "
    "so these would other into has more her two like him see time could no make "
    "than first been its who now people my made over did down only way find use "
    "may water long little very after words called just where most know get "
    "through back much before go good new write our used me man too any day "
    "same right look think also around another came come work three word must "
    "because does part even place well such here take why things help put years "
    "different away again off went old number great tell men say small every "
    "found still between name should home big give air line set own under read "
    "last never us left end along while might next sound below saw something "
    "thought both few those always looked show large often together asked house "
    "library memory screen window message signal device process allocate";

static UBYTE
zt_rng_next(VOID)
{
    zt_rng = (zt_rng * 1103515245UL) + 12345UL;
    return (UBYTE)((zt_rng >> 16) & 0xFFUL);
}

static VOID
zt_fill_text(UBYTE *p, ULONG len)
{
    static UWORD start[400];
    ULONG count;
    ULONG n;
    ULONG i;
    ULONG a;
    ULONG b;
    ULONG col;
    BOOL cap;
    const char *w;
    UBYTE c;

    count = 0UL;
    start[count++] = 0;
    for (i = 0; zt_words[i] != '\0'; i++) {
        if (zt_words[i] == ' ' && count < 400UL) {
            start[count++] = (UWORD)(i + 1UL);
        }
    }
    n = 0UL;
    col = 0UL;
    cap = TRUE;
    while (n < len) {
        /* the lower of two picks: common words come up more often */
        a = ((ULONG)zt_rng_next() * count) >> 8;
        b = ((ULONG)zt_rng_next() * count) >> 8;
        if (b < a) {
            a = b;
        }
        w = zt_words + start[a];
        while (*w != ' ' && *w != '\0' && n < len) {
            c = (UBYTE)*w++;
            if (cap) {
                c = (UBYTE)(c - 32);
                cap = FALSE;
            }
            p[n++] = c;
            col++;
        }
        a = (ULONG)zt_rng_next();
        if (a < 20UL && n < len) {
            p[n++] = (UBYTE)'.';
            cap = TRUE;
        } else if (a < 40UL && n < len) {
            p[n++] = (UBYTE)',';
        }
        if (n < len) {
            if (col > 65UL) {
                p[n++] = (UBYTE)'\n';
                col = 0UL;
            } else {
                p[n++] = (UBYTE)' ';
                col++;
            }
        }
    }
}

static VOID
zt_fill_code(UBYTE *p, ULONG len)
{
    static const UWORD ops[32] = {
        0x2000, 0x202F, 0x2F00, 0x4E75, 0x7000, 0x6700, 0x6600, 0x2228,
        0x2040, 0x4EAE, 0x2C6C, 0x5880, 0x4A80, 0x226F, 0x1010, 0x6000,
        0xD081, 0xB081, 0x48E7, 0x4CDF, 0x4FEF, 0xE588, 0x3028, 0x0C80,
        0x43E8, 0x2540, 0x4280, 0x5387, 0x1218, 0x8081, 0xC0BC, 0x6100
    };
    ULONG n;
    ULONG a;
    ULONG b;
    UBYTE w[4];
    ULONG k;

    n = 0UL;
    while (n < len) {
        a = (ULONG)zt_rng_next() >> 3;
        b = (ULONG)zt_rng_next() >> 3;
        if (b < a) {
            a = b;
        }
        w[0] = (UBYTE)(ops[a] >> 8);
        w[1] = (UBYTE)(ops[a] & 0xFF);
        b = (ULONG)zt_rng_next();
        if (b < 48UL) {
            w[0] = (UBYTE)(w[0] ^ ((b & 7UL) << 1));    /* another register */
        }
        k = 2UL;
        if (a & 1UL) {
            b = (ULONG)zt_rng_next();
            w[2] = (UBYTE)(b < 40UL ? 0xFF : 0x00);
            w[3] = (UBYTE)((b < 200UL ? (b & 0x3CUL) : b) & 0xFEUL);
            k = 4UL;
        }
        for (b = 0UL; b < k && n < len; b++) {
            p[n++] = w[b];
        }
    }
}

/* fill p with data of one kind, the same for the same seed */
static VOID
zt_fill(UBYTE *p, ULONG len, ULONG kind, ULONG seed)
{
    static const char pattern[] =
        "Hello, Amiga! The quick brown fox jumps over the lazy dog. ";
    ULONG i;

    zt_rng_seed(seed);
    switch (kind) {
    case ZT_TEXT:
        zt_fill_text(p, len);
        break;
    case ZT_CODE:
        zt_fill_code(p, len);
        break;
    case ZT_REPEAT:
        for (i = 0; i < len; i++) {
            p[i] = (UBYTE)pattern[i % (sizeof(pattern) - 1)];
        }
        break;
    default:
        for (i = 0; i < len; i++) {
            p[i] = zt_rng_next();
        }
        break;
    }
}

/*
 * Checksums made here, straight from their definitions, so the library's
 * are not checked against themselves.
 */
static ULONG zt_ref_table[256];

static ULONG
zt_ref_crc32(CONST_APTR buf, ULONG len)
{
    const UBYTE *p;
    ULONG c;
    ULONG i;
    ULONG k;

    if (zt_ref_table[1] == 0UL) {
        for (i = 0; i < 256UL; i++) {
            c = i;
            for (k = 0; k < 8UL; k++) {
                c = (c & 1UL) ? ((c >> 1) ^ 0xEDB88320UL) : (c >> 1);
            }
            zt_ref_table[i] = c;
        }
    }
    p = (const UBYTE *)buf;
    c = 0xFFFFFFFFUL;
    while (len-- > 0UL) {
        c = zt_ref_table[(c ^ (ULONG)*p++) & 0xFFUL] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFUL;
}

static ULONG
zt_ref_adler32(CONST_APTR buf, ULONG len)
{
    const UBYTE *p;
    ULONG a;
    ULONG b;

    p = (const UBYTE *)buf;
    a = 1UL;
    b = 0UL;
    while (len-- > 0UL) {
        a += (ULONG)*p++;
        if (a >= 65521UL) {
            a -= 65521UL;
        }
        b += a;
        if (b >= 65521UL) {
            b -= 65521UL;
        }
    }
    return (b << 16) | a;
}

static ULONG
zt_stress_out_cap(ULONG plain_len, LONG windowBits)
{
    ULONG cap;

    cap = plain_len + (plain_len >> 4) + 128UL;
    if (windowBits > ZT_STRESS_ZLIB_WINDOW) {
        cap += 32UL;
    }
    if (cap < 256UL) {
        cap = 256UL;
    }
    return cap;
}

static BOOL
zt_stress_deflate_all(CONST_APTR in, ULONG in_len, LONG level, LONG windowBits,
    UBYTE *out, ULONG out_cap, ULONG *out_len, BOOL chunked)
{
    z_stream strm;
    ULONG in_off;
    ULONG in_chunk;
    ULONG take;
    LONG rc;
    LONG flush;

    /* Chunked mode feeds input in small slices; output uses the full buffer
       (same pattern as zt_inflate_chunked in the smoke tests). */
    in_chunk = chunked ? ZT_STRESS_IN_CHUNK : in_len;
    in_off = 0;
    *out_len = 0;

    zt_stream_clear(&strm);
    rc = DeflateInit2(&strm, level, Z_DEFLATED, windowBits, 8,
        Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        return FALSE;
    }

    strm.next_out = out;
    strm.avail_out = out_cap;
    flush = Z_NO_FLUSH;

    for (;;) {
        if (strm.avail_in == 0 && in_off < in_len) {
            take = in_len - in_off;
            if (take > in_chunk) {
                take = in_chunk;
            }
            strm.next_in = ((UBYTE *)in) + in_off;
            strm.avail_in = take;
            in_off += take;
        }
        if (in_off >= in_len && strm.avail_in == 0) {
            flush = Z_FINISH;
        }

        rc = Deflate(&strm, flush);
        if (rc == Z_STREAM_END) {
            *out_len = out_cap - strm.avail_out;
            DeflateEnd(&strm);
            return TRUE;
        }
        if (rc != Z_OK) {
            DeflateEnd(&strm);
            return FALSE;
        }
        if (flush == Z_FINISH && strm.avail_out == 0) {
            DeflateEnd(&strm);
            return FALSE;
        }
    }
}

static BOOL
zt_stress_inflate_all(CONST_APTR comp, ULONG comp_len, LONG windowBits,
    UBYTE *out, ULONG out_cap, ULONG *out_len, BOOL chunked)
{
    z_stream strm;
    ULONG in_off;
    ULONG out_off;
    ULONG take;
    ULONG give;
    LONG rc;

    /* Chunked: input in small slices and output in others, so that the
       library has to keep its own window. */
    *out_len = 0;
    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, windowBits);
    if (rc != Z_OK) {
        return FALSE;
    }
    in_off = 0UL;
    out_off = 0UL;
    for (;;) {
        take = comp_len - in_off;
        if (chunked && take > ZT_STRESS_IN_CHUNK) {
            take = ZT_STRESS_IN_CHUNK;
        }
        give = out_cap - out_off;
        if (chunked && give > ZT_STRESS_OUT_CHUNK) {
            give = ZT_STRESS_OUT_CHUNK;
        }
        strm.next_in = ((UBYTE *)comp) + in_off;
        strm.avail_in = take;
        strm.next_out = out + out_off;
        strm.avail_out = give;
        rc = Inflate(&strm, Z_NO_FLUSH);
        take -= strm.avail_in;
        give -= strm.avail_out;
        in_off += take;
        out_off += give;
        if (rc == Z_STREAM_END) {
            *out_len = out_off;
            InflateEnd(&strm);
            return (BOOL)(in_off == comp_len);
        }
        if (rc != Z_OK || (take == 0UL && give == 0UL)) {
            InflateEnd(&strm);
            return FALSE;
        }
    }
}

static BOOL
zt_stress_roundtrip_one(CONST_APTR plain, ULONG plain_len, LONG level,
    LONG windowBits, BOOL chunked, BOOL shrinks, STRPTR label)
{
    UBYTE *comp;
    UBYTE *out;
    ULONG comp_cap;
    ULONG comp_len;
    ULONG out_len;
    ULONG adler_plain;
    ULONG adler_out;
    BOOL ok;

    comp_cap = zt_stress_out_cap(plain_len, windowBits);
    comp = (UBYTE *)AllocMem(comp_cap, MEMF_ANY);
    out = (UBYTE *)AllocMem(plain_len > 0UL ? plain_len : 1UL, MEMF_ANY);
    if (comp == NULL || out == NULL) {
        if (comp != NULL) {
            FreeMem(comp, comp_cap);
        }
        if (out != NULL) {
            FreeMem(out, plain_len > 0UL ? plain_len : 1UL);
        }
        zt_stress_note(label, FALSE, (STRPTR)"no mem");
        return FALSE;
    }

    adler_plain = zt_ref_adler32(plain, plain_len);
    ok = zt_stress_deflate_all(plain, plain_len, level, windowBits,
        comp, comp_cap, &comp_len, chunked);
    if (!ok) {
        FreeMem(comp, comp_cap);
        FreeMem(out, plain_len > 0UL ? plain_len : 1UL);
        zt_stress_note(label, FALSE, (STRPTR)"deflate");
        return FALSE;
    }
    if (shrinks && comp_len > (plain_len * 3UL) / 4UL) {
        FreeMem(comp, comp_cap);
        FreeMem(out, plain_len);
        zt_stress_note(label, FALSE, (STRPTR)"hardly compressed");
        return FALSE;
    }

    ok = zt_stress_inflate_all(comp, comp_len, windowBits,
        out, plain_len > 0UL ? plain_len : 1UL, &out_len, chunked);
    if (!ok || out_len != plain_len) {
        FreeMem(comp, comp_cap);
        FreeMem(out, plain_len > 0UL ? plain_len : 1UL);
        zt_stress_note(label, FALSE, (STRPTR)"inflate len");
        return FALSE;
    }

    if (plain_len > 0UL && memcmp(out, plain, plain_len) != 0) {
        FreeMem(comp, comp_cap);
        FreeMem(out, plain_len);
        zt_stress_note(label, FALSE, (STRPTR)"data mismatch");
        return FALSE;
    }

    adler_out = Adler32(Adler32(0, NULL, 0), out, out_len);
    if (adler_plain != adler_out) {
        FreeMem(comp, comp_cap);
        FreeMem(out, plain_len > 0UL ? plain_len : 1UL);
        zt_stress_note(label, FALSE, (STRPTR)"adler mismatch");
        return FALSE;
    }

    FreeMem(comp, comp_cap);
    FreeMem(out, plain_len > 0UL ? plain_len : 1UL);
    zt_stress_note(label, TRUE, NULL);
    return TRUE;
}

static VOID
zt_stress_roundtrip_matrix(VOID)
{
    static const ULONG sizes[] = {
        0UL, 1UL, 3UL, 127UL, 128UL, 255UL, 256UL,
        4095UL, 4096UL, 65535UL, 65536UL
    };
    static const LONG levels[] = { 0L, 1L, 3L, 6L, 9L };
    static const LONG windows[] = {
        ZT_RAW_WINDOW, ZT_STRESS_ZLIB_WINDOW, ZT_GZIP_WINDOW
    };
    static const STRPTR wrap_names[] = {
        (STRPTR)"raw", (STRPTR)"zlib", (STRPTR)"gzip"
    };
    UBYTE *plain;
    ULONG pass_idx;
    ULONG si;
    ULONG li;
    ULONG wi;
    ULONG ci;
    ULONG k;
    char label[96];

    for (pass_idx = 0; pass_idx < zt_stress_mult; pass_idx++) {
        for (si = 0; si < (ULONG)(sizeof(sizes) / sizeof(sizes[0])); si++) {
            plain = (UBYTE *)AllocMem(sizes[si] > 0UL ? sizes[si] : 1UL, MEMF_ANY);
            if (plain == NULL) {
                sprintf(label, "roundtrip pass=%lu size=%lu",
                    (unsigned long)pass_idx, (unsigned long)sizes[si]);
                zt_stress_note((STRPTR)label, FALSE, (STRPTR)"no plain mem");
                continue;
            }

            for (wi = 0; wi < (ULONG)(sizeof(windows) / sizeof(windows[0])); wi++) {
                for (li = 0; li < (ULONG)(sizeof(levels) / sizeof(levels[0])); li++) {
                    for (ci = 0; ci < 2UL; ci++) {
                        /* each level gets each kind of data in turn */
                        k = (si + wi + li + (ci * 2UL) + pass_idx) % ZT_KINDS;
                        zt_fill(plain, sizes[si], k,
                            zt_stress_seed + pass_idx);
                        sprintf(label,
                            "roundtrip pass=%lu size=%lu wrap=%s lvl=%ld %s %s",
                            (unsigned long)pass_idx, (unsigned long)sizes[si],
                            (char *)wrap_names[wi], (long)levels[li],
                            ci ? "chunked" : "whole", zt_kinds[k].name);
                        (void)zt_stress_roundtrip_one(plain, sizes[si], levels[li],
                            windows[wi], (BOOL)(ci != 0UL),
                            (BOOL)(k != ZT_RANDOM && levels[li] > 0L
                                && sizes[si] >= 4095UL), (STRPTR)label);
                    }
                }
            }

            FreeMem(plain, sizes[si] > 0UL ? sizes[si] : 1UL);
        }
    }
}

static BOOL
zt_stress_quick_ok(VOID)
{
    UBYTE comp[64];
    UBYTE out[32];
    ULONG comp_len;
    ULONG out_len;
    LONG rc;

    comp_len = (ULONG)sizeof(comp);
    rc = Compress2(comp, &comp_len, (CONST_APTR)zt_plain_hello,
        (ULONG)strlen((char *)zt_plain_hello), Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        return FALSE;
    }
    out_len = (ULONG)sizeof(out);
    rc = Uncompress(out, &out_len, comp, comp_len);
    if (rc != Z_OK) {
        return FALSE;
    }
    return TRUE;
}

static VOID
zt_stress_negative(VOID)
{
    z_stream strm;
    UBYTE out[64];
    UBYTE garbage[128];
    ULONG half;
    ULONG i;
    LONG rc;

    half = (ULONG)sizeof(zt_zlib_hello) / 2UL;
    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/truncated init", FALSE, (STRPTR)"init");
        return;
    }
    strm.next_in = (UBYTE *)zt_zlib_hello;
    strm.avail_in = half;
    strm.next_out = out;
    strm.avail_out = (ULONG)sizeof(out);
    rc = Inflate(&strm, Z_FINISH);
    InflateEnd(&strm);
    if (rc == Z_OK || rc == Z_STREAM_END) {
        zt_stress_note((STRPTR)"neg/truncated zlib", FALSE, (STRPTR)"accepted");
    } else {
        zt_stress_note((STRPTR)"neg/truncated zlib", TRUE, NULL);
    }

    for (i = 0; i < (ULONG)sizeof(garbage); i++) {
        garbage[i] = (UBYTE)(0xA5U ^ (UBYTE)i);
    }
    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/garbage init", FALSE, (STRPTR)"init");
        return;
    }
    strm.next_in = garbage;
    strm.avail_in = (ULONG)sizeof(garbage);
    strm.next_out = out;
    strm.avail_out = (ULONG)sizeof(out);
    rc = Inflate(&strm, Z_FINISH);
    InflateEnd(&strm);
    if (rc == Z_OK || rc == Z_STREAM_END) {
        zt_stress_note((STRPTR)"neg/garbage zlib", FALSE, (STRPTR)"accepted");
    } else {
        zt_stress_note((STRPTR)"neg/garbage zlib", TRUE, NULL);
    }

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/gzip-inflate init", FALSE, (STRPTR)"init");
        return;
    }
    strm.next_in = (UBYTE *)zt_zlib_hello;
    strm.avail_in = (ULONG)sizeof(zt_zlib_hello);
    strm.next_out = out;
    strm.avail_out = (ULONG)sizeof(out);
    rc = Inflate(&strm, Z_FINISH);
    InflateEnd(&strm);
    if (rc == Z_STREAM_END) {
        zt_stress_note((STRPTR)"neg/gzip-inflate zlib blob", FALSE, (STRPTR)"accepted");
    } else {
        zt_stress_note((STRPTR)"neg/gzip-inflate zlib blob", TRUE, NULL);
    }

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_RAW_WINDOW);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/raw-inflate init", FALSE, (STRPTR)"init");
        return;
    }
    strm.next_in = (UBYTE *)zt_zlib_hello;
    strm.avail_in = (ULONG)sizeof(zt_zlib_hello);
    strm.next_out = out;
    strm.avail_out = (ULONG)sizeof(out);
    rc = Inflate(&strm, Z_FINISH);
    InflateEnd(&strm);
    if (rc == Z_STREAM_END) {
        zt_stress_note((STRPTR)"neg/raw-inflate zlib blob", FALSE, (STRPTR)"accepted");
    } else {
        zt_stress_note((STRPTR)"neg/raw-inflate zlib blob", TRUE, NULL);
    }

    zt_stream_clear(&strm);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/double DeflateEnd init", FALSE, (STRPTR)"init");
        return;
    }
    rc = DeflateEnd(&strm);
    if (rc != Z_OK) {
        zt_stress_note((STRPTR)"neg/double DeflateEnd first", FALSE, (STRPTR)"end");
        return;
    }
    rc = DeflateEnd(&strm);
    if (rc == Z_STREAM_ERROR) {
        zt_stress_note((STRPTR)"neg/double DeflateEnd", TRUE, NULL);
    } else {
        zt_stress_note((STRPTR)"neg/double DeflateEnd", FALSE, (STRPTR)"no error");
    }

    if (zt_stress_quick_ok()) {
        zt_stress_note((STRPTR)"neg/recover after errors", TRUE, NULL);
    } else {
        zt_stress_note((STRPTR)"neg/recover after errors", FALSE, NULL);
    }
}

static VOID
zt_stress_soak(VOID)
{
    UBYTE *plain;
    UBYTE *comp;
    UBYTE *out;
    ULONG plain_len;
    ULONG comp_cap;
    ULONG comp_len;
    ULONG out_len;
    ULONG mem_before;
    ULONG mem_after;
    LONG mem_delta;
    ULONG i;
    LONG rc;
    char detail[64];

    plain_len = ZT_STRESS_SOAK_SIZE;
    comp_cap = CompressBound(plain_len);
    plain = (UBYTE *)AllocMem(plain_len, MEMF_ANY);
    comp = (UBYTE *)AllocMem(comp_cap, MEMF_ANY);
    out = (UBYTE *)AllocMem(plain_len, MEMF_ANY);
    if (plain == NULL || comp == NULL || out == NULL) {
        if (plain != NULL) {
            FreeMem(plain, plain_len);
        }
        if (comp != NULL) {
            FreeMem(comp, comp_cap);
        }
        if (out != NULL) {
            FreeMem(out, plain_len);
        }
        zt_stress_note((STRPTR)"soak/setup", FALSE, (STRPTR)"no mem");
        return;
    }

    zt_fill(plain, plain_len, ZT_TEXT, zt_stress_seed + 999UL);

    mem_before = AvailMem(MEMF_ANY);
    for (i = 0; i < ZT_STRESS_SOAK_ITERS; i++) {
        comp_len = comp_cap;
        rc = Compress2(comp, &comp_len, plain, plain_len, Z_DEFAULT_COMPRESSION);
        if (rc != Z_OK) {
            sprintf(detail, "compress iter=%lu rc=%ld",
                (unsigned long)i, (long)rc);
            zt_stress_note((STRPTR)"soak/Compress2", FALSE, (STRPTR)detail);
            break;
        }
        out_len = plain_len;
        rc = Uncompress(out, &out_len, comp, comp_len);
        if (rc != Z_OK || out_len != plain_len
            || memcmp(out, plain, plain_len) != 0) {
            sprintf(detail, "uncompress iter=%lu rc=%ld",
                (unsigned long)i, (long)rc);
            zt_stress_note((STRPTR)"soak/Uncompress", FALSE, (STRPTR)detail);
            break;
        }
    }
    mem_after = AvailMem(MEMF_ANY);

    FreeMem(plain, plain_len);
    FreeMem(comp, comp_cap);
    FreeMem(out, plain_len);

    if (i < ZT_STRESS_SOAK_ITERS) {
        return;
    }

    zt_stress_note((STRPTR)"soak/roundtrip", TRUE, NULL);

    if (mem_after >= mem_before) {
        mem_delta = (LONG)(mem_after - mem_before);
    } else {
        mem_delta = -(LONG)(mem_before - mem_after);
    }
    sprintf(detail, "iters=%lu mem_before=%lu mem_after=%lu delta=%ld",
        (unsigned long)ZT_STRESS_SOAK_ITERS,
        (unsigned long)mem_before, (unsigned long)mem_after, (long)mem_delta);
    if (mem_delta >= -4096L) {
        zt_stress_note((STRPTR)"soak/AvailMem", TRUE, (STRPTR)detail);
    } else {
        zt_stress_note((STRPTR)"soak/AvailMem", FALSE, (STRPTR)detail);
    }
}

static VOID
zt_run_stress(VOID)
{
    zt_stress_pass = 0;
    zt_stress_fail = 0;

    Printf("ZStress: stress harness\n");
#ifndef ZTEST_STATIC
    if (ZBase != NULL && ZBase->lib_IdString != NULL) {
        Printf("ZStress: library=%s\n", ZBase->lib_IdString);
    }
#endif
    Printf("ZStress: seed=%lu passes=%lu\n",
        (unsigned long)zt_stress_seed, (unsigned long)zt_stress_mult);
    Flush(Output());

    zt_stress_roundtrip_matrix();
    zt_stress_negative();
    zt_stress_soak();

    Printf("ZStress: %lu passed, %lu failed\n",
        zt_stress_pass, zt_stress_fail);
    Flush(Output());
}

static VOID
zt_note(STRPTR name, BOOL ok, STRPTR detail)
{
    if (ok) {
        zt_pass++;
        Printf("ZTest: PASS %s", name);
    } else {
        zt_fail++;
        Printf("ZTest: FAIL %s", name);
    }
    if (detail != NULL && detail[0] != '\0') {
        Printf(" (%s)", detail);
    }
    Printf("\n");
    Flush(Output());
}

static VOID
zt_note_zerr(STRPTR name, LONG rc)
{
    STRPTR msg;
    char buf[64];

    msg = (STRPTR)ZError(rc);
    if (msg == NULL) {
        msg = (STRPTR)"?";
    }
    sprintf(buf, "rc=%ld %s", (long)rc, (char *)msg);
    zt_note(name, FALSE, (STRPTR)buf);
}

#ifdef ZTEST_STATIC
/* what every stream is given as opaque, and must hand back */
static ULONG zt_opaque;

static APTR __SAVE_DS__ __STDARGS__
zt_zalloc(APTR opaque, ULONG items, ULONG size)
{
    if (opaque != (APTR)&zt_opaque || size == 0UL
        || items > 0x7FFFFFFFUL / size) {
        return NULL;
    }
    return (APTR)AllocVec(items * size, MEMF_ANY);
}

static VOID __SAVE_DS__ __STDARGS__
zt_zfree(APTR opaque, APTR address)
{
    if (opaque == (APTR)&zt_opaque) {
        FreeVec(address);       /* else it shows as a leak */
    }
}
#endif

static VOID
zt_stream_clear(z_stream *strm)
{
    memset(strm, 0, sizeof(*strm));
#ifdef ZTEST_STATIC
    strm->zalloc = zt_zalloc;
    strm->zfree = zt_zfree;
    strm->opaque = (APTR)&zt_opaque;
#endif
    /* else NULL: z.library's own pooled malloc (amihttp pattern) */
}

#ifdef ZTEST_STATIC
/* the same for zt_static.c */
VOID
zt_stream_setup(z_stream *strm)
{
    zt_stream_clear(strm);
}
#endif

static VOID
zt_flush(VOID)
{
    Flush(Output());
}

static VOID
zt_et_init(VOID)
{
    if (LowLevelBase != NULL) {
        return;
    }
    LowLevelBase = OpenLibrary((STRPTR)"lowlevel.library", 40);
    if (LowLevelBase == NULL) {
        return;
    }
    zt_et_ctx.ev_hi = 0UL;
    zt_et_ctx.ev_lo = 0UL;
    (void)ElapsedTime(&zt_et_ctx);
}

static VOID
zt_et_fini(VOID)
{
    if (LowLevelBase != NULL) {
        CloseLibrary(LowLevelBase);
        LowLevelBase = NULL;
    }
}

/* start timing */
static VOID
zt_et_reset(VOID)
{
    (void)ElapsedTime(&zt_et_ctx);
}

/* microseconds since zt_et_reset(), in steps of 1/65536 second */
static ULONG
zt_et_delta_us(VOID)
{
    ULONG et;

    et = ElapsedTime(&zt_et_ctx);
    return ((et >> 16) * 1000000UL) + (((et & 0xFFFFUL) * 15625UL) / 1024UL);
}

static VOID
zt_bench_printf(STRPTR fmt, ...)
{
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsprintf(buf, (const char *)fmt, ap);
    va_end(ap);
    PutStr((STRPTR)buf);
    zt_flush();
}

#define ZT_BENCH_COMPRESS2   1UL    /* Compress2(): whole call */
#define ZT_BENCH_UNCOMPRESS  2UL    /* Uncompress(): whole call */
#define ZT_BENCH_INFLATE     3UL    /* Inflate() of raw deflate, one call */
#define ZT_BENCH_INFLATE4K   4UL    /* Inflate(), output in 4K pieces */
#define ZT_BENCH_ADLER32     5UL
#define ZT_BENCH_CRC32       6UL

/* A timed sample repeats the call until it lasts at least this long. */
#define ZT_BENCH_SAMPLE_US   200000UL
#define ZT_BENCH_ENOUGH_US 2000000UL

struct zt_bench {
    ULONG kind;
    LONG level;
    UBYTE *plain;       /* the data */
    ULONG plain_len;
    UBYTE *comp;        /* zlib form, level 6 */
    ULONG comp_len;
    UBYTE *raw;         /* raw deflate form, level 6 */
    ULONG raw_len;
    UBYTE *out;         /* where the call being timed writes */
    ULONG out_cap;
    ULONG result;       /* its length, or the checksum */
    z_stream strm;      /* for the two Inflate() benchmarks */
};

static struct zt_bench zt_b;
static ULONG zt_bench_failed;

/* one call of what is being timed */
static BOOL
zt_bench_call(VOID)
{
    ULONG left;
    ULONG take;
    LONG rc;

    switch (zt_b.kind) {
    case ZT_BENCH_COMPRESS2:
        zt_b.result = zt_b.out_cap;
        return (BOOL)(Compress2(zt_b.out, &zt_b.result, zt_b.plain,
            zt_b.plain_len, zt_b.level) == Z_OK);
    case ZT_BENCH_UNCOMPRESS:
        zt_b.result = zt_b.plain_len;
        return (BOOL)(Uncompress(zt_b.out, &zt_b.result, zt_b.comp,
            zt_b.comp_len) == Z_OK);
    case ZT_BENCH_INFLATE:
        if (InflateReset(&zt_b.strm) != Z_OK) {
            return FALSE;
        }
        zt_b.strm.next_in = zt_b.raw;
        zt_b.strm.avail_in = zt_b.raw_len;
        zt_b.strm.next_out = zt_b.out;
        zt_b.strm.avail_out = zt_b.plain_len;
        rc = Inflate(&zt_b.strm, Z_FINISH);
        zt_b.result = zt_b.plain_len - zt_b.strm.avail_out;
        return (BOOL)(rc == Z_STREAM_END);
    case ZT_BENCH_INFLATE4K:
        if (InflateReset(&zt_b.strm) != Z_OK) {
            return FALSE;
        }
        zt_b.strm.next_in = zt_b.raw;
        zt_b.strm.avail_in = zt_b.raw_len;
        zt_b.strm.next_out = zt_b.out;
        left = zt_b.plain_len;
        rc = Z_OK;
        while (rc == Z_OK) {
            take = left < 4096UL ? left : 4096UL;
            zt_b.strm.avail_out = take;
            rc = Inflate(&zt_b.strm, Z_NO_FLUSH);
            left -= take - zt_b.strm.avail_out;
        }
        zt_b.result = zt_b.plain_len - left;
        return (BOOL)(rc == Z_STREAM_END);
    case ZT_BENCH_ADLER32:
        zt_b.result = Adler32(1UL, zt_b.plain, zt_b.plain_len);
        return TRUE;
    case ZT_BENCH_CRC32:
        zt_b.result = CRC32(0UL, zt_b.plain, zt_b.plain_len);
        return TRUE;
    }
    return FALSE;
}

/* Is what the call left right?  *check: a checksum of the output. */
static BOOL
zt_bench_verify(ULONG *check, UBYTE *tmp)
{
    ULONG len;

    *check = 0UL;
    switch (zt_b.kind) {
    case ZT_BENCH_COMPRESS2:
        *check = zt_ref_crc32(zt_b.out, zt_b.result);
        len = zt_b.plain_len;
        return (BOOL)(Uncompress(tmp, &len, zt_b.out, zt_b.result) == Z_OK
            && len == zt_b.plain_len
            && memcmp(tmp, zt_b.plain, len) == 0);
    case ZT_BENCH_ADLER32:
        return (BOOL)(zt_b.result
            == zt_ref_adler32(zt_b.plain, zt_b.plain_len));
    case ZT_BENCH_CRC32:
        return (BOOL)(zt_b.result
            == zt_ref_crc32(zt_b.plain, zt_b.plain_len));
    default:
        return (BOOL)(zt_b.result == zt_b.plain_len
            && memcmp(zt_b.out, zt_b.plain, zt_b.plain_len) == 0);
    }
}

/* passes calls in microseconds; 0 if one failed */
static ULONG
zt_bench_sample(ULONG passes)
{
    ULONG i;
    ULONG us;

    zt_et_reset();
    for (i = 0; i < passes; i++) {
        if (!zt_bench_call()) {
            return 0UL;
        }
    }
    us = zt_et_delta_us();
    return us > 0UL ? us : 1UL;
}

static VOID
zt_bench_run(char *data, char *op, ULONG kind, LONG level, UBYTE *tmp)
{
    ULONG passes;
    ULONG us;
    ULONG total;
    ULONG min_us;
    ULONG max_us;
    ULONG avg;
    ULONG bytes;
    ULONG spent;
    ULONG n;
    ULONG check;
    ULONG check2;
    ULONG result;
    BOOL ok;

    zt_b.kind = kind;
    zt_b.level = level;

    /* once untimed, to check it */
    memset(zt_b.out, 0xA5, zt_b.out_cap);
    ok = zt_bench_call();
    if (ok) {
        ok = zt_bench_verify(&check, tmp);
    }
    if (!ok) {
        zt_bench_failed++;
        zt_bench_printf((STRPTR)"ZBench: %s %s %lu FAIL (wrong result)\n",
            data, op, (unsigned long)zt_b.plain_len);
        return;
    }
    result = zt_b.result;

    passes = 1UL;
    for (;;) {
        us = zt_bench_sample(passes);
        if (us == 0UL || us >= ZT_BENCH_SAMPLE_US || passes >= 65536UL) {
            break;
        }
        passes = us < (ZT_BENCH_SAMPLE_US / 8UL) ? passes * 8UL : passes * 2UL;
    }

    total = 0UL;
    min_us = 0xFFFFFFFFUL;
    max_us = 0UL;
    /* the first sample is the one just taken; 2 seconds of them will do */
    spent = 0UL;
    n = 0UL;
    while (us > 0UL) {
        spent += us;
        n++;
        us = (us + (passes / 2UL)) / passes;
        total += us;
        if (us < min_us) {
            min_us = us;
        }
        if (us > max_us) {
            max_us = us;
        }
        us = 1UL;
        if (n >= zt_bench_iters || spent >= ZT_BENCH_ENOUGH_US) {
            break;
        }
        us = zt_bench_sample(passes);
    }

    /* and the last timed call must have done the same work */
    ok = (BOOL)(us > 0UL && zt_b.result == result);
    if (ok) {
        ok = (BOOL)(zt_bench_verify(&check2, tmp) && check2 == check);
    }
    if (!ok) {
        zt_bench_failed++;
        zt_bench_printf((STRPTR)"ZBench: %s %s %lu FAIL (timed result)\n",
            data, op, (unsigned long)zt_b.plain_len);
        return;
    }

    avg = (total + (n / 2UL)) / n;
    if (avg == 0UL) {
        avg = 1UL;
    }
    /* KB/s = bytes * 1000000 / 1024 / us, in 32 bits */
    bytes = zt_b.plain_len;
    us = avg;
    while (bytes > 0x3FFFFUL) {
        bytes >>= 1;
        us >>= 1;
    }
    if (us == 0UL) {
        us = 1UL;
    }
    zt_bench_printf((STRPTR)
        "ZBench: %-6s %-12s %7lu avg_us=%-8lu min=%-8lu max=%-8lu %6lu KB/s %lux%lu",
        data, op, (unsigned long)zt_b.plain_len, (unsigned long)avg,
        (unsigned long)min_us, (unsigned long)max_us,
        (unsigned long)((bytes * 15625UL) / 16UL / us),
        (unsigned long)n, (unsigned long)passes);
    if (kind == ZT_BENCH_COMPRESS2) {
        zt_bench_printf((STRPTR)" out=%lu/%08lx", (unsigned long)result,
            (unsigned long)check);
    }
    zt_bench_printf((STRPTR)"\n");
}

/* all benchmarks on one piece of data */
static VOID
zt_bench_data(char *name, UBYTE *plain, ULONG len, BOOL sums)
{
    UBYTE *tmp;
    ULONG cap;
    BOOL ok;

    memset(&zt_b, 0, sizeof(zt_b));
    zt_stream_clear(&zt_b.strm);
    cap = CompressBound(len) + 64UL;
    zt_b.plain = plain;
    zt_b.plain_len = len;
    zt_b.out_cap = cap;
    zt_b.comp = (UBYTE *)AllocMem(cap, MEMF_ANY);
    zt_b.raw = (UBYTE *)AllocMem(cap, MEMF_ANY);
    zt_b.out = (UBYTE *)AllocMem(cap, MEMF_ANY);
    tmp = (UBYTE *)AllocMem(cap, MEMF_ANY);

    ok = (BOOL)(zt_b.comp != NULL && zt_b.raw != NULL && zt_b.out != NULL
        && tmp != NULL);
    if (ok) {
        zt_b.comp_len = cap;
        ok = (BOOL)(Compress2(zt_b.comp, &zt_b.comp_len, plain, len, 6L)
                == Z_OK
            && zt_stress_deflate_all(plain, len, 6L, ZT_RAW_WINDOW,
                zt_b.raw, cap, &zt_b.raw_len, FALSE)
            && InflateInit2(&zt_b.strm, ZT_RAW_WINDOW) == Z_OK);
    }
    if (ok) {
        zt_bench_run(name, "compress_l1", ZT_BENCH_COMPRESS2, 1L, tmp);
        zt_bench_run(name, "compress_l6", ZT_BENCH_COMPRESS2, 6L, tmp);
        zt_bench_run(name, "compress_l9", ZT_BENCH_COMPRESS2, 9L, tmp);
        zt_bench_run(name, "uncompress", ZT_BENCH_UNCOMPRESS, 0L, tmp);
        zt_bench_run(name, "inflate_raw", ZT_BENCH_INFLATE, 0L, tmp);
        zt_bench_run(name, "inflate_4k", ZT_BENCH_INFLATE4K, 0L, tmp);
        if (sums) {
            zt_bench_run(name, "adler32", ZT_BENCH_ADLER32, 0L, tmp);
            zt_bench_run(name, "crc32", ZT_BENCH_CRC32, 0L, tmp);
        }
        InflateEnd(&zt_b.strm);
    } else {
        zt_bench_failed++;
        zt_bench_printf((STRPTR)"ZBench: %s FAIL (memory or set-up)\n", name);
    }
    if (tmp != NULL) {
        FreeMem(tmp, cap);
    }
    if (zt_b.out != NULL) {
        FreeMem(zt_b.out, cap);
    }
    if (zt_b.raw != NULL) {
        FreeMem(zt_b.raw, cap);
    }
    if (zt_b.comp != NULL) {
        FreeMem(zt_b.comp, cap);
    }
}

/* the whole of a file; *len 0 if it cannot be read */
static UBYTE *
zt_load_file(char *name, ULONG *len)
{
    BPTR fh;
    LONG size;
    UBYTE *buf;

    *len = 0UL;
    fh = Open((STRPTR)name, MODE_OLDFILE);
    if (fh == (BPTR)0) {
        return NULL;
    }
    buf = NULL;
    (void)Seek(fh, 0L, OFFSET_END);
    size = Seek(fh, 0L, OFFSET_BEGINNING);
    if (size > 0L) {
        buf = (UBYTE *)AllocMem((ULONG)size, MEMF_ANY);
        if (buf != NULL && Read(fh, buf, size) != size) {
            FreeMem(buf, (ULONG)size);
            buf = NULL;
        }
        if (buf != NULL) {
            *len = (ULONG)size;
        }
    }
    Close(fh);
    return buf;
}

#ifdef ZTEST_STATIC
static VOID
zt_print_build(char *who)
{
    zt_bench_printf((STRPTR)"%s: static zlib.lib %s\n", who,
        (char *)ZlibVersion());
}
#else
/*
 * An unused z.library stays in memory after its file is replaced, and the
 * next program would be given the old one.  Take it out, so that the library
 * tested is the one in LIBS:.
 */
static VOID
zt_drop_old_library(VOID)
{
    struct Library *lib;

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList,
        (STRPTR)"z.library");
    if (lib != NULL && lib->lib_OpenCnt == 0) {
        RemLibrary(lib);
    }
    zt_library_in_use = (BOOL)(FindName(&SysBase->LibList,
        (STRPTR)"z.library") != NULL);
    Permit();
}

static VOID
zt_print_build(char *who)
{
    UBYTE *file;
    ULONG len;

    zt_bench_printf((STRPTR)"%s: library=%s\n", who,
        ZBase->lib_IdString != NULL ? (char *)ZBase->lib_IdString : "?");
    if (zt_library_in_use) {
        zt_bench_printf((STRPTR)"%s: build=unknown (z.library was already "
            "in use, so it may not be the one in LIBS:)\n", who);
        return;
    }
    file = zt_load_file("LIBS:z.library", &len);
    if (file == NULL) {
        zt_bench_printf((STRPTR)"%s: build=unknown\n", who);
        return;
    }
    zt_bench_printf((STRPTR)"%s: build=%08lx size=%lu\n", who,
        (unsigned long)zt_ref_crc32(file, len), (unsigned long)len);
    FreeMem(file, len);
}
#endif

static VOID
zt_run_bench(VOID)
{
    UBYTE *plain;
    ULONG len;
    ULONG k;
    BYTE oldpri;

    zt_bench_failed = 0UL;
    zt_et_init();
    if (LowLevelBase == NULL) {
        zt_bench_failed++;
        zt_bench_printf((STRPTR)
            "ZBench: FAIL lowlevel.library not available (need V40+)\n");
        return;
    }

    zt_print_build("ZBench");
    oldpri = SetTaskPri(FindTask(NULL), 10L);

    if (zt_bench_file != NULL) {
        plain = zt_load_file(zt_bench_file, &len);
        if (plain == NULL) {
            zt_bench_failed++;
            zt_bench_printf((STRPTR)"ZBench: FAIL cannot read %s\n",
                zt_bench_file);
        } else {
            zt_bench_data("file", plain, len, TRUE);
            FreeMem(plain, len);
        }
    } else {
        plain = (UBYTE *)AllocMem(ZT_BENCH_64K, MEMF_ANY);
        if (plain == NULL) {
            zt_bench_failed++;
            zt_bench_printf((STRPTR)"ZBench: FAIL no memory\n");
        } else {
            zt_bench_printf((STRPTR)
                "ZBench: samples=%lu cpu=%04lx memory=%s\n",
                (unsigned long)zt_bench_iters,
                (unsigned long)SysBase->AttnFlags,
                (TypeOfMem(plain) & MEMF_CHIP) ? "chip" : "fast");
            for (k = 0; k < ZT_KINDS; k++) {
                zt_fill(plain, ZT_BENCH_64K, k, ZT_SEED);
                if (zt_ref_crc32(plain, ZT_BENCH_64K) != zt_kinds[k].crc) {
                    zt_bench_failed++;
                    zt_bench_printf((STRPTR)
                        "ZBench: %s FAIL (test data is wrong)\n",
                        zt_kinds[k].name);
                    continue;
                }
                if (k == ZT_TEXT) {
                    /* small jobs: mostly the cost of setting up */
                    zt_bench_data(zt_kinds[k].name, plain, ZT_BENCH_4K, TRUE);
                }
                zt_bench_data(zt_kinds[k].name, plain, ZT_BENCH_64K,
                    (BOOL)(k == ZT_TEXT));
            }
            FreeMem(plain, ZT_BENCH_64K);
        }
    }

    (void)SetTaskPri(FindTask(NULL), (LONG)oldpri);
    if (zt_bench_failed == 0UL) {
        zt_bench_printf((STRPTR)"ZBench: every result checked, all correct\n");
    } else {
        zt_bench_printf((STRPTR)"ZBench: %lu FAILED\n",
            (unsigned long)zt_bench_failed);
    }
    zt_et_fini();
}

#ifndef ZTEST_STATIC
static BOOL
zt_test_open(VOID)
{
    zt_drop_old_library();
    ZBase = OpenLibrary((STRPTR)"z.library", 2);
    if (ZBase == NULL) {
        zt_note("OpenLibrary(z.library,2)", FALSE, (STRPTR)"not found");
        return FALSE;
    }
    zt_note("OpenLibrary(z.library,2)", TRUE, NULL);
    return TRUE;
}
#endif

static VOID
zt_test_version(VOID)
{
    CONST_STRPTR ver;

    ver = ZlibVersion();
    if (ver == NULL || ver[0] == '\0') {
        zt_note("ZlibVersion", FALSE, (STRPTR)"NULL/empty");
        return;
    }
    zt_note("ZlibVersion", TRUE, (STRPTR)ver);
}

static VOID
zt_test_zerror(VOID)
{
    CONST_STRPTR msg;

    /* zlib maps Z_OK to an empty string, not an error description. */
    msg = ZError(Z_OK);
    if (msg == NULL) {
        zt_note("ZError", FALSE, (STRPTR)"Z_OK NULL");
        return;
    }
    msg = ZError(Z_DATA_ERROR);
    if (msg == NULL || msg[0] == '\0') {
        zt_note("ZError", FALSE, (STRPTR)"Z_DATA_ERROR");
        return;
    }
    zt_note("ZError", TRUE, NULL);
}

static VOID
zt_test_crc32(VOID)
{
    ULONG crc;
    ULONG init;

    init = CRC32(0, NULL, 0);
    crc = CRC32(init, (CONST_APTR)"123456789", 9);
    if (crc == 0xcbf43926UL) {
        zt_note("CRC32", TRUE, NULL);
    } else {
        zt_note("CRC32", FALSE, (STRPTR)"bad value");
    }
}

static VOID
zt_test_adler32(VOID)
{
    ULONG adler;
    ULONG init;

    init = Adler32(0, NULL, 0);
    adler = Adler32(init, (CONST_APTR)"Wikipedia", 9);
    if (adler == 0x11e60398UL) {
        zt_note("Adler32", TRUE, NULL);
    } else {
        zt_note("Adler32", FALSE, (STRPTR)"bad value");
    }
}

static VOID
zt_test_combine(VOID)
{
    ULONG base;
    ULONG a1;
    ULONG a2;
    ULONG ac;
    ULONG ad;
    ULONG c1;
    ULONG c2;
    ULONG cc;
    ULONG cd;
    ULONG op;

    base = Adler32(0, NULL, 0);
    a1 = Adler32(base, (CONST_APTR)"abc", 3);
    a2 = Adler32(base, (CONST_APTR)"def", 3);
    ac = Adler32Combine(a1, a2, 3);
    ad = Adler32(base, (CONST_APTR)"abcdef", 6);
    if (ac != ad) {
        zt_note("Adler32Combine", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("Adler32Combine", TRUE, NULL);

    c1 = CRC32(0, (CONST_APTR)"abc", 3);
    c2 = CRC32(0, (CONST_APTR)"def", 3);
    cc = CRC32Combine(c1, c2, 3);
    cd = CRC32(0, (CONST_APTR)"abcdef", 6);
    if (cc != cd) {
        zt_note("CRC32Combine", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("CRC32Combine", TRUE, NULL);

    op = CRC32CombineGen(3);
    if (op == 0) {
        zt_note("CRC32CombineGen", FALSE, (STRPTR)"zero op");
        return;
    }
    if (CRC32CombineOp(c1, c2, op) != cd) {
        zt_note("CRC32CombineOp", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("CRC32CombineGen/CRC32CombineOp", TRUE, NULL);
}

static VOID
zt_test_compress(VOID)
{
    UBYTE comp[256];
    UBYTE plain[256];
    ULONG comp_len;
    ULONG plain_len;
    LONG rc;

    comp_len = sizeof(comp);
    rc = Compress(comp, &comp_len, (CONST_APTR)zt_plain_hello,
        (ULONG)strlen((char *)zt_plain_hello));
    if (rc != Z_OK || comp_len == 0) {
        zt_note("Compress", FALSE, (STRPTR)"compress failed");
        return;
    }

    plain_len = sizeof(plain);
    rc = Uncompress(plain, &plain_len, comp, comp_len);
    if (rc != Z_OK) {
        zt_note("Uncompress", FALSE, (STRPTR)"uncompress failed");
        return;
    }
    plain[plain_len] = '\0';
    if (strcmp((char *)plain, (char *)zt_plain_hello) != 0) {
        zt_note("Compress/Uncompress", FALSE, (STRPTR)"roundtrip mismatch");
        return;
    }
    zt_note("Compress/Uncompress", TRUE, NULL);
}

static VOID
zt_test_compress_extras(VOID)
{
    UBYTE comp[256];
    UBYTE plain[256];
    ULONG src_len;
    ULONG comp_len;
    ULONG plain_len;
    ULONG src_used;
    ULONG bound;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);
    bound = CompressBound(src_len);
    if (bound < src_len) {
        zt_note("CompressBound", FALSE, (STRPTR)"too small");
        return;
    }
    zt_note("CompressBound", TRUE, NULL);

    comp_len = sizeof(comp);
    rc = Compress2(comp, &comp_len, (CONST_APTR)zt_plain_hello, src_len,
        Z_BEST_COMPRESSION);
    if (rc != Z_OK || comp_len == 0) {
        zt_note("Compress2", FALSE, (STRPTR)"failed");
        return;
    }
    zt_note("Compress2", TRUE, NULL);

    plain_len = sizeof(plain);
    src_used = comp_len;
    rc = Uncompress2(plain, &plain_len, comp, &src_used);
    if (rc != Z_OK || src_used != comp_len) {
        zt_note("Uncompress2", FALSE, (STRPTR)"failed");
        return;
    }
    plain[plain_len] = '\0';
    if (strcmp((char *)plain, (char *)zt_plain_hello) != 0) {
        zt_note("Uncompress2", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("Uncompress2", TRUE, NULL);
}

static BOOL
zt_inflate_buffer(z_stream *strm, CONST_APTR in, ULONG in_len,
    APTR out, ULONG out_cap, ULONG *out_len)
{
    LONG rc;

    *out_len = 0;
    strm->next_in = (UBYTE *)in;
    strm->avail_in = in_len;
    strm->next_out = (UBYTE *)out;
    strm->avail_out = out_cap;

    rc = Inflate(strm, Z_FINISH);
    *out_len = out_cap - strm->avail_out;

    if (rc != Z_STREAM_END) {
        return FALSE;
    }
    return TRUE;
}

static BOOL
zt_inflate_chunked(z_stream *strm, CONST_APTR in, ULONG in_len,
    APTR out, ULONG out_cap, ULONG *out_len, ULONG chunk)
{
    ULONG in_pos;
    ULONG take;
    ULONG produced;
    LONG rc;
    LONG flush;

    in_pos = 0;
    strm->next_out = (UBYTE *)out;
    strm->avail_out = out_cap;
    flush = Z_NO_FLUSH;

    for (;;) {
        if (strm->avail_in == 0 && in_pos < in_len) {
            take = in_len - in_pos;
            if (take > chunk) {
                take = chunk;
            }
            strm->next_in = ((UBYTE *)in) + in_pos;
            strm->avail_in = take;
            in_pos += take;
        }
        if (in_pos >= in_len && strm->avail_in == 0) {
            flush = Z_FINISH;
        }

        rc = Inflate(strm, flush);
        produced = out_cap - strm->avail_out;

        if (rc == Z_STREAM_END) {
            *out_len = produced;
            return TRUE;
        }
        if (rc != Z_OK || (flush == Z_FINISH && produced == out_cap)) {
            return FALSE;
        }
    }
}

static BOOL
zt_deflate_buffer(z_stream *strm, CONST_APTR in, ULONG in_len,
    APTR out, ULONG out_cap, ULONG *out_len, LONG flush)
{
    LONG rc;

    strm->next_in = (UBYTE *)in;
    strm->avail_in = in_len;
    strm->next_out = (UBYTE *)out;
    strm->avail_out = out_cap;
    rc = Deflate(strm, flush);
    *out_len = out_cap - strm->avail_out;
    if (rc != Z_STREAM_END && rc != Z_OK) {
        return FALSE;
    }
    return TRUE;
}

static VOID
zt_test_deflate_init(VOID)
{
    z_stream strm;
    UBYTE comp[128];
    UBYTE out[64];
    ULONG comp_len;
    ULONG out_len;
    LONG rc;

    zt_stream_clear(&strm);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateInit", rc);
        return;
    }
    if (!zt_deflate_buffer(&strm, zt_plain_hello,
            (ULONG)strlen((char *)zt_plain_hello),
            comp, sizeof(comp), &comp_len, Z_FINISH)) {
        DeflateEnd(&strm);
        zt_note("DeflateInit/Deflate", FALSE, NULL);
        return;
    }
    DeflateEnd(&strm);

    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateInit(after DeflateInit)", rc);
        return;
    }
    if (!zt_inflate_buffer(&strm, comp, comp_len, out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("DeflateInit roundtrip", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);
    out[out_len] = '\0';
    if (strcmp((char *)out, (char *)zt_plain_hello) != 0) {
        zt_note("DeflateInit roundtrip", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("DeflateInit/Deflate/Inflate", TRUE, NULL);
}

static VOID
zt_test_deflate_stream_ops(VOID)
{
    z_stream strm;
    z_stream copy;
    UBYTE comp_a[128];
    UBYTE comp_b[128];
    ULONG src_len;
    ULONG len_a;
    ULONG len_b;
    ULONG bound;
    ULONG partial;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);
    zt_stream_clear(&strm);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateReset setup", rc);
        return;
    }

    bound = DeflateBound(&strm, src_len);
    if (bound < src_len) {
        DeflateEnd(&strm);
        zt_note("DeflateBound", FALSE, (STRPTR)"too small");
        return;
    }
    zt_note("DeflateBound", TRUE, NULL);

    rc = DeflateTune(&strm, 8, 16, 32, 128);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note("DeflateTune", FALSE, NULL);
        return;
    }
    zt_note("DeflateTune", TRUE, NULL);

    strm.next_in = (UBYTE *)zt_plain_hello;
    strm.avail_in = src_len / 2;
    strm.next_out = comp_a;
    strm.avail_out = sizeof(comp_a);
    rc = Deflate(&strm, Z_SYNC_FLUSH);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note("DeflateReset", FALSE, (STRPTR)"partial deflate");
        return;
    }
    len_a = sizeof(comp_a) - strm.avail_out;

    rc = DeflateReset(&strm);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note("DeflateReset", FALSE, NULL);
        return;
    }
    if (!zt_deflate_buffer(&strm, zt_plain_hello, src_len,
            comp_a, sizeof(comp_a), &len_a, Z_FINISH)) {
        DeflateEnd(&strm);
        zt_note("DeflateReset", FALSE, (STRPTR)"after reset");
        return;
    }
    zt_note("DeflateReset", TRUE, NULL);

    zt_stream_clear(&strm);
    zt_stream_clear(&copy);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateCopy setup", rc);
        return;
    }
    rc = DeflateInit(&copy, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note_zerr("DeflateCopy dest setup", rc);
        return;
    }
    strm.next_in = (UBYTE *)zt_plain_hello;
    strm.avail_in = src_len / 2;
    strm.next_out = comp_a;
    strm.avail_out = sizeof(comp_a);
    rc = Deflate(&strm, Z_NO_FLUSH);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        DeflateEnd(&copy);
        zt_note("DeflateCopy", FALSE, (STRPTR)"partial deflate");
        return;
    }
    rc = DeflateCopy(&copy, &strm);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        DeflateEnd(&copy);
        zt_note("DeflateCopy", FALSE, NULL);
        return;
    }
    partial = (ULONG)(strm.next_out - comp_a);
    memcpy(comp_b, comp_a, partial);
    strm.next_in = ((UBYTE *)zt_plain_hello) + (src_len / 2);
    strm.avail_in = src_len - (src_len / 2);
    rc = Deflate(&strm, Z_FINISH);
    len_a = sizeof(comp_a) - strm.avail_out;
    copy.next_out = comp_b + partial;
    copy.avail_out = sizeof(comp_b) - partial;
    copy.next_in = ((UBYTE *)zt_plain_hello) + (src_len / 2);
    copy.avail_in = src_len - (src_len / 2);
    rc = Deflate(&copy, Z_FINISH);
    len_b = sizeof(comp_b) - copy.avail_out;
    DeflateEnd(&strm);
    DeflateEnd(&copy);
    if (rc != Z_STREAM_END || len_a == 0 || len_a != len_b
        || memcmp(comp_a, comp_b, len_a) != 0) {
        zt_note("DeflateCopy", FALSE, (STRPTR)"output mismatch");
        return;
    }
    zt_note("DeflateCopy", TRUE, NULL);

    zt_stream_clear(&strm);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateParams setup", rc);
        return;
    }
    strm.next_in = (UBYTE *)zt_plain_hello;
    strm.avail_in = src_len / 2;
    strm.next_out = comp_a;
    strm.avail_out = sizeof(comp_a);
    rc = Deflate(&strm, Z_NO_FLUSH);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note("DeflateParams", FALSE, (STRPTR)"first half");
        return;
    }
    rc = DeflateParams(&strm, Z_BEST_SPEED, Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        DeflateEnd(&strm);
        zt_note("DeflateParams", FALSE, NULL);
        return;
    }
    strm.next_in = ((UBYTE *)zt_plain_hello) + (src_len / 2);
    strm.avail_in = src_len - (src_len / 2);
    rc = Deflate(&strm, Z_FINISH);
    len_a = sizeof(comp_a) - strm.avail_out;
    DeflateEnd(&strm);
    if (rc != Z_STREAM_END || len_a == 0) {
        zt_note("DeflateParams", FALSE, (STRPTR)"second half");
        return;
    }
    len_b = sizeof(comp_b);
    if (Uncompress(comp_b, &len_b, comp_a, len_a) != Z_OK || len_b != src_len
        || memcmp(comp_b, zt_plain_hello, src_len) != 0) {
        zt_note("DeflateParams", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("DeflateParams", TRUE, NULL);
}

static VOID
zt_test_dictionary(VOID)
{
    z_stream dstrm;
    z_stream istrm;
    UBYTE comp[256];
    UBYTE plain[256];
    ULONG dict_len;
    ULONG src_len;
    ULONG comp_len;
    ULONG plain_len;
    LONG rc;

    dict_len = (ULONG)strlen((char *)zt_dict);
    src_len = (ULONG)strlen((char *)zt_dict_src);

    zt_stream_clear(&dstrm);
    rc = DeflateInit(&dstrm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateSetDictionary setup", rc);
        return;
    }
    rc = DeflateSetDictionary(&dstrm, zt_dict, dict_len);
    if (rc != Z_OK) {
        DeflateEnd(&dstrm);
        zt_note("DeflateSetDictionary", FALSE, NULL);
        return;
    }
    zt_note("DeflateSetDictionary", TRUE, NULL);
    if (!zt_deflate_buffer(&dstrm, zt_dict_src, src_len,
            comp, sizeof(comp), &comp_len, Z_FINISH)) {
        DeflateEnd(&dstrm);
        zt_note("DeflateSetDictionary", FALSE, (STRPTR)"deflate");
        return;
    }
    DeflateEnd(&dstrm);

    zt_stream_clear(&istrm);
    rc = InflateInit(&istrm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateSetDictionary setup", rc);
        return;
    }
    istrm.next_in = comp;
    istrm.avail_in = comp_len;
    istrm.next_out = plain;
    istrm.avail_out = sizeof(plain);
    rc = Inflate(&istrm, Z_FINISH);
    if (rc == Z_NEED_DICT) {
        rc = InflateSetDictionary(&istrm, zt_dict, dict_len);
        if (rc != Z_OK) {
            InflateEnd(&istrm);
            zt_note("InflateSetDictionary", FALSE, NULL);
            return;
        }
        zt_note("InflateSetDictionary", TRUE, NULL);
        rc = Inflate(&istrm, Z_FINISH);
    } else {
        zt_note("InflateSetDictionary", FALSE, (STRPTR)"no Z_NEED_DICT");
        InflateEnd(&istrm);
        return;
    }
    plain_len = sizeof(plain) - istrm.avail_out;
    InflateEnd(&istrm);
    if (rc != Z_STREAM_END) {
        zt_note("DeflateSetDictionary roundtrip", FALSE, (STRPTR)"inflate");
        return;
    }
    plain[plain_len] = '\0';
    if (strcmp((char *)plain, (char *)zt_dict_src) != 0) {
        zt_note("DeflateSetDictionary roundtrip", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("DeflateSetDictionary roundtrip", TRUE, NULL);
}

static VOID
zt_test_gzip_header(VOID)
{
    z_stream dstrm;
    z_stream istrm;
    gz_header dh;
    gz_header ih;
    UBYTE comp[256];
    UBYTE plain[256];
    ULONG src_len;
    ULONG comp_len;
    ULONG plain_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);
    memset(&dh, 0, sizeof(dh));
    memset(&ih, 0, sizeof(ih));
    dh.text = 1;
    dh.time = 12345;
    dh.os = 3;
    ih.text = -1;

    zt_stream_clear(&dstrm);
    rc = DeflateInit2(&dstrm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
        ZT_GZIP_WINDOW, 8, Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateSetHeader setup", rc);
        return;
    }
    rc = DeflateSetHeader(&dstrm, &dh);
    if (rc != Z_OK) {
        DeflateEnd(&dstrm);
        zt_note("DeflateSetHeader", FALSE, NULL);
        return;
    }
    zt_note("DeflateSetHeader", TRUE, NULL);
    if (!zt_deflate_buffer(&dstrm, zt_plain_hello, src_len,
            comp, sizeof(comp), &comp_len, Z_FINISH)) {
        DeflateEnd(&dstrm);
        zt_note("DeflateSetHeader", FALSE, (STRPTR)"deflate");
        return;
    }
    DeflateEnd(&dstrm);

    zt_stream_clear(&istrm);
    rc = InflateInit2(&istrm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateGetHeader setup", rc);
        return;
    }
    rc = InflateGetHeader(&istrm, &ih);
    if (rc != Z_OK) {
        InflateEnd(&istrm);
        zt_note("InflateGetHeader", FALSE, (STRPTR)"before inflate");
        return;
    }
    if (!zt_inflate_buffer(&istrm, comp, comp_len,
            plain, sizeof(plain) - 1, &plain_len)) {
        InflateEnd(&istrm);
        zt_note("InflateGetHeader", FALSE, (STRPTR)"inflate");
        return;
    }
    InflateEnd(&istrm);
    if (ih.done != 1 || ih.time != 12345) {
        zt_note("InflateGetHeader", FALSE, (STRPTR)"header fields");
        return;
    }
    plain[plain_len] = '\0';
    if (strcmp((char *)plain, (char *)zt_plain_hello) != 0) {
        zt_note("InflateGetHeader", FALSE, (STRPTR)"plain mismatch");
        return;
    }
    zt_note("InflateGetHeader", TRUE, NULL);
}

static VOID
zt_test_raw_prime(VOID)
{
    z_stream dstrm;
    z_stream istrm;
    UBYTE comp[64];
    UBYTE plain[64];
    ULONG src_len;
    ULONG comp_len;
    ULONG plain_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);

    zt_stream_clear(&dstrm);
    rc = DeflateInit2(&dstrm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
        ZT_RAW_WINDOW, 8, Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        zt_note_zerr("DeflatePrime setup", rc);
        return;
    }
    rc = DeflatePrime(&dstrm, 3, 5);
    if (rc != Z_OK) {
        DeflateEnd(&dstrm);
        zt_note("DeflatePrime", FALSE, NULL);
        return;
    }
    zt_note("DeflatePrime", TRUE, NULL);
    if (!zt_deflate_buffer(&dstrm, zt_plain_hello, src_len,
            comp, sizeof(comp), &comp_len, Z_FINISH)) {
        DeflateEnd(&dstrm);
        zt_note("DeflatePrime", FALSE, (STRPTR)"deflate");
        return;
    }
    DeflateEnd(&dstrm);

    zt_stream_clear(&istrm);
    rc = InflateInit2(&istrm, ZT_RAW_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflatePrime setup", rc);
        return;
    }
    /* the other five bits of that byte start the stream */
    rc = InflatePrime(&istrm, 5, comp[0] >> 3);
    if (rc != Z_OK) {
        InflateEnd(&istrm);
        zt_note("InflatePrime", FALSE, NULL);
        return;
    }
    zt_note("InflatePrime", TRUE, NULL);
    if ((comp[0] & 7) != 5
        || !zt_inflate_buffer(&istrm, comp + 1, comp_len - 1,
            plain, sizeof(plain) - 1, &plain_len)) {
        InflateEnd(&istrm);
        zt_note("InflatePrime", FALSE, (STRPTR)"inflate");
        return;
    }
    InflateEnd(&istrm);
    plain[plain_len] = '\0';
    if (strcmp((char *)plain, (char *)zt_plain_hello) != 0) {
        zt_note("DeflatePrime roundtrip", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("DeflatePrime roundtrip", TRUE, NULL);
}

static VOID
zt_test_inflate_stream_ops(VOID)
{
    z_stream dstrm;
    z_stream strm;
    z_stream copy;
    UBYTE comp[256];
    UBYTE out[128];
    UBYTE *dict;                /* 32K: not on the stack */
    ULONG out_len;
    ULONG dict_len;
    ULONG src_len;
    ULONG comp_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_dict_src);
    zt_stream_clear(&dstrm);
    rc = DeflateInit(&dstrm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("InflateGetDictionary setup", rc);
        return;
    }
    if (!zt_deflate_buffer(&dstrm, zt_dict_src, src_len,
            comp, sizeof(comp), &comp_len, Z_FINISH)) {
        DeflateEnd(&dstrm);
        zt_note("InflateGetDictionary", FALSE, (STRPTR)"deflate setup");
        return;
    }
    DeflateEnd(&dstrm);

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateReset setup", rc);
        return;
    }
    if (!zt_inflate_buffer(&strm, zt_gzip_hello, sizeof(zt_gzip_hello),
            out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("InflateReset", FALSE, (STRPTR)"first pass");
        return;
    }
    rc = InflateReset(&strm);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note("InflateReset", FALSE, NULL);
        return;
    }
    if (!zt_inflate_buffer(&strm, zt_gzip_hello, sizeof(zt_gzip_hello),
            out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("InflateReset", FALSE, (STRPTR)"second pass");
        return;
    }
    InflateEnd(&strm);
    zt_note("InflateReset", TRUE, NULL);

    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateReset2 setup", rc);
        return;
    }
    rc = InflateReset2(&strm, 15);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note("InflateReset2", FALSE, NULL);
        return;
    }
    if (!zt_inflate_buffer(&strm, zt_zlib_hello, sizeof(zt_zlib_hello),
            out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("InflateReset2", FALSE, (STRPTR)"inflate");
        return;
    }
    InflateEnd(&strm);
    zt_note("InflateReset2", TRUE, NULL);

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateCopy setup", rc);
        return;
    }
    zt_stream_clear(&copy);
    rc = InflateInit2(&copy, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note_zerr("InflateCopy dest setup", rc);
        return;
    }
    InflateEnd(&copy);
    strm.next_in = (UBYTE *)zt_gzip_hello;
    strm.avail_in = sizeof(zt_gzip_hello);
    strm.next_out = out;
    strm.avail_out = 6;
    rc = Inflate(&strm, Z_NO_FLUSH);
    if (rc != Z_OK || strm.avail_out != 0) {
        InflateEnd(&strm);
        zt_note("InflateCopy", FALSE, (STRPTR)"source inflate");
        return;
    }
    rc = InflateCopy(&copy, &strm);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note("InflateCopy", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);      /* the copy must not need it */
    memset(out + 6, 0, sizeof(out) - 6);
    copy.next_out = out + 6;
    copy.avail_out = sizeof(out) - 6;
    rc = Inflate(&copy, Z_FINISH);
    out_len = sizeof(out) - copy.avail_out;
    InflateEnd(&copy);
    if (rc != Z_STREAM_END
        || out_len != (ULONG)strlen((char *)zt_plain_hello)
        || memcmp(out, zt_plain_hello, out_len) != 0) {
        zt_note("InflateCopy", FALSE, (STRPTR)"mismatch");
        return;
    }
    zt_note("InflateCopy", TRUE, NULL);

    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateGetDictionary setup", rc);
        return;
    }
    strm.next_in = comp;
    strm.avail_in = comp_len;
    strm.next_out = out;
    strm.avail_out = 8;
    rc = Inflate(&strm, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_BUF_ERROR) {
        InflateEnd(&strm);
        zt_note("InflateGetDictionary", FALSE, (STRPTR)"partial inflate");
        return;
    }
    dict = (UBYTE *)AllocMem(32768UL, MEMF_ANY);
    if (dict == NULL) {
        InflateEnd(&strm);
        zt_note("InflateGetDictionary", FALSE, (STRPTR)"no mem");
        return;
    }
    dict_len = 32768UL;
    rc = InflateGetDictionary(&strm, dict, &dict_len);
    InflateEnd(&strm);
    if (rc != Z_OK || dict_len != 8UL
        || memcmp(dict, zt_dict_src, 8) != 0) {
        FreeMem(dict, 32768UL);
        zt_note("InflateGetDictionary", FALSE, (STRPTR)"mismatch");
        return;
    }
    FreeMem(dict, 32768UL);
    zt_note("InflateGetDictionary", TRUE, NULL);

    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateValidate setup", rc);
        return;
    }
    rc = InflateValidate(&strm, 1);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note("InflateValidate", FALSE, (STRPTR)"enable");
        return;
    }
    rc = InflateValidate(&strm, 0);
    InflateEnd(&strm);
    if (rc != Z_OK) {
        zt_note("InflateValidate", FALSE, (STRPTR)"disable");
        return;
    }
    zt_note("InflateValidate", TRUE, NULL);
}

/*
 * CRC32() and Adler32() against zt_ref_*, for every length around the sizes
 * where zlib changes method, at every alignment, and in two pieces.
 */
static VOID
zt_test_checksum_lengths(VOID)
{
    UBYTE *buf;
    ULONG off;
    ULONG len;
    ULONG k;
    ULONG crc;
    ULONG adler;
    char detail[64];

    buf = (UBYTE *)AllocMem(ZT_BENCH_64K, MEMF_ANY);
    if (buf == NULL) {
        zt_note("CRC32/Adler32 lengths", FALSE, (STRPTR)"no mem");
        return;
    }
    zt_fill(buf, ZT_BENCH_64K, ZT_RANDOM, ZT_SEED);
    for (off = 0; off < 4UL; off++) {
        for (len = 0; len < 130UL; len++) {
            crc = zt_ref_crc32(buf + off, len);
            adler = zt_ref_adler32(buf + off, len);
            k = len / 3UL;
            if (CRC32(0UL, buf + off, len) != crc
                || CRC32(CRC32(0UL, buf + off, k), buf + off + k, len - k)
                    != crc
                || CRC32Combine(CRC32(0UL, buf + off, k),
                    CRC32(0UL, buf + off + k, len - k), len - k) != crc
                || Adler32(1UL, buf + off, len) != adler
                || Adler32(Adler32(1UL, buf + off, k), buf + off + k,
                    len - k) != adler) {
                sprintf(detail, "offset=%lu length=%lu",
                    (unsigned long)off, (unsigned long)len);
                FreeMem(buf, ZT_BENCH_64K);
                zt_note("CRC32/Adler32 lengths", FALSE, (STRPTR)detail);
                return;
            }
        }
    }
    zt_note("CRC32/Adler32 lengths", TRUE, NULL);

    for (k = 0; k < ZT_KINDS; k++) {
        zt_fill(buf, ZT_BENCH_64K, k, ZT_SEED);
        if (CRC32(0UL, buf, ZT_BENCH_64K) != zt_kinds[k].crc
            || Adler32(1UL, buf, ZT_BENCH_64K) != zt_kinds[k].adler) {
            FreeMem(buf, ZT_BENCH_64K);
            zt_note("CRC32/Adler32 64K", FALSE, (STRPTR)zt_kinds[k].name);
            return;
        }
    }
    FreeMem(buf, ZT_BENCH_64K);
    zt_note("CRC32/Adler32 64K", TRUE, NULL);
}

/*
 * Data with a copy of every length from 3 to 258 bytes, each followed by a
 * byte that does not match: first from up to 32K back, then from 1 to 16
 * bytes back, where a copy overlaps itself.  It is read back in pieces of
 * several sizes; those of 4096 fill the 32K window exactly.
 */
#define ZT_MATCH_HEAD   4096UL
#define ZT_MATCH_SIZE   (ZT_MATCH_HEAD + 2UL * 33664UL)

static VOID
zt_test_match_lengths(VOID)
{
    static const LONG levels[4] = { 1L, 4L, 6L, 9L };
    static const ULONG slices[4] = {
        ZT_MATCH_SIZE, 4096UL, 1000UL, 32768UL
    };
    UBYTE *plain;
    UBYTE *comp;
    UBYTE *out;
    z_stream strm;
    ULONG comp_cap;
    ULONG comp_len;
    ULONG pos;
    ULONG len;
    ULONG dist;
    ULONG round;
    ULONG k;
    ULONG i;
    LONG rc;
    BOOL ok;
    char detail[64];

    comp_cap = CompressBound(ZT_MATCH_SIZE);
    plain = (UBYTE *)AllocMem(ZT_MATCH_SIZE, MEMF_ANY);
    comp = (UBYTE *)AllocMem(comp_cap, MEMF_ANY);
    out = (UBYTE *)AllocMem(ZT_MATCH_SIZE, MEMF_ANY);
    ok = (BOOL)(plain != NULL && comp != NULL && out != NULL);
    detail[0] = '\0';
    if (!ok) {
        strcpy(detail, "no mem");
    }

    if (ok) {
        zt_fill(plain, ZT_MATCH_SIZE, ZT_RANDOM, ZT_SEED);
        pos = ZT_MATCH_HEAD;
        for (round = 0; round < 2UL; round++) {
            for (len = 3UL; len <= 258UL; len++) {
                if (round == 0UL) {
                    dist = pos > 32000UL ? 32000UL : pos;
                    dist -= (len * 7UL) & 1023UL;
                } else {
                    dist = (len & 15UL) + 1UL;
                }
                for (i = 0; i < len; i++) {
                    plain[pos + i] = plain[pos + i - dist];
                }
                pos += len;
                plain[pos] = (UBYTE)(plain[pos - dist] ^ 0x55);
                pos++;
            }
        }
    }

    for (k = 0; ok && k < 4UL; k++) {
        comp_len = comp_cap;
        rc = Compress2(comp, &comp_len, plain, ZT_MATCH_SIZE, levels[k]);
        if (rc != Z_OK || comp_len > ZT_MATCH_SIZE / 2UL) {
            ok = FALSE;
            sprintf(detail, "level=%ld compress rc=%ld size=%lu",
                (long)levels[k], (long)rc, (unsigned long)comp_len);
            break;
        }
        for (i = 0; ok && i < 4UL; i++) {
            memset(out, 0, ZT_MATCH_SIZE);
            zt_stream_clear(&strm);
            strm.next_in = comp;
            strm.avail_in = comp_len;
            rc = InflateInit(&strm);
            if (rc == Z_OK) {
                strm.next_out = out;
                do {
                    pos = ZT_MATCH_SIZE - strm.total_out;
                    strm.avail_out = pos < slices[i] ? pos : slices[i];
                    rc = Inflate(&strm, Z_NO_FLUSH);
                } while (rc == Z_OK);
                InflateEnd(&strm);
            }
            if (rc != Z_STREAM_END || strm.total_out != ZT_MATCH_SIZE
                || memcmp(out, plain, ZT_MATCH_SIZE) != 0) {
                ok = FALSE;
                sprintf(detail, "level=%ld slice=%lu rc=%ld",
                    (long)levels[k], (unsigned long)slices[i], (long)rc);
            }
        }
    }

    if (plain != NULL) {
        FreeMem(plain, ZT_MATCH_SIZE);
    }
    if (comp != NULL) {
        FreeMem(comp, comp_cap);
    }
    if (out != NULL) {
        FreeMem(out, ZT_MATCH_SIZE);
    }
    zt_note("Match lengths and distances", ok, (STRPTR)detail);
}

/*
 * After damage in the first part, InflateSync() must find the flush point
 * and Inflate() must then give the second part.
 */
static VOID
zt_test_inflate_sync(VOID)
{
    z_stream strm;
    UBYTE comp[256];
    UBYTE out[128];
    ULONG src_len;
    ULONG half;
    ULONG comp_len;
    ULONG out_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_dict_src);
    half = src_len / 2UL;
    zt_stream_clear(&strm);
    rc = DeflateInit(&strm, Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK) {
        zt_note_zerr("InflateSync setup", rc);
        return;
    }
    strm.next_in = (UBYTE *)zt_dict_src;
    strm.avail_in = half;
    strm.next_out = comp;
    strm.avail_out = sizeof(comp);
    rc = Deflate(&strm, Z_FULL_FLUSH);
    if (rc == Z_OK) {
        strm.next_in = ((UBYTE *)zt_dict_src) + half;
        strm.avail_in = src_len - half;
        rc = Deflate(&strm, Z_FINISH);
    }
    comp_len = sizeof(comp) - strm.avail_out;
    DeflateEnd(&strm);
    if (rc != Z_STREAM_END) {
        zt_note("InflateSync", FALSE, (STRPTR)"deflate");
        return;
    }

    comp[2] |= 0x06;    /* block type 3 does not exist */
    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateSync inflate setup", rc);
        return;
    }
    strm.next_in = comp;
    strm.avail_in = comp_len;
    strm.next_out = out;
    strm.avail_out = sizeof(out);
    rc = Inflate(&strm, Z_NO_FLUSH);
    if (rc != Z_DATA_ERROR) {
        InflateEnd(&strm);
        zt_note("InflateSync", FALSE, (STRPTR)"damage not noticed");
        return;
    }
    rc = InflateSync(&strm);
    if (rc != Z_OK) {
        InflateEnd(&strm);
        zt_note("InflateSync", FALSE, (STRPTR)"flush point not found");
        return;
    }
    strm.next_out = out;
    strm.avail_out = sizeof(out);
    rc = Inflate(&strm, Z_FINISH);
    out_len = sizeof(out) - strm.avail_out;
    InflateEnd(&strm);
    if (rc != Z_STREAM_END || out_len != src_len - half
        || memcmp(out, zt_dict_src + half, out_len) != 0) {
        zt_note("InflateSync", FALSE, (STRPTR)"second part");
        return;
    }
    zt_note("InflateSync", TRUE, NULL);
}

#ifndef ZTEST_STATIC
/* what the InflateBack() callbacks work on */
struct zt_ib {
    UBYTE *in;
    ULONG in_len;
    UBYTE *out;
    ULONG out_len;
    ULONG out_cap;
};

static struct zt_ib zt_ib_data;
static BOOL zt_ib_bad;

static ULONG __SAVE_DS__ __STDARGS__
zt_ib_in(APTR desc, UBYTE **buf)
{
    ULONG n;

    if (desc != (APTR)&zt_ib_data) {
        zt_ib_bad = TRUE;   /* not our argument: buf is not one either */
        return 0;
    }
    n = zt_ib_data.in_len < 5UL ? zt_ib_data.in_len : 5UL;
    *buf = zt_ib_data.in;
    zt_ib_data.in += n;
    zt_ib_data.in_len -= n;
    return n;
}

static LONG __SAVE_DS__ __STDARGS__
zt_ib_out(APTR desc, UBYTE *buf, ULONG len)
{
    if (desc != (APTR)&zt_ib_data) {
        zt_ib_bad = TRUE;
        return 1;
    }
    if (len > zt_ib_data.out_cap - zt_ib_data.out_len) {
        return 1;
    }
    memcpy(zt_ib_data.out + zt_ib_data.out_len, buf, len);
    zt_ib_data.out_len += len;
    return 0;
}

static VOID
zt_test_inflate_back(VOID)
{
    z_stream dstrm;
    z_stream bstrm;
    UBYTE *window;
    UBYTE raw[128];
    UBYTE out[64];
    ULONG src_len;
    ULONG raw_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);
    zt_stream_clear(&dstrm);
    rc = DeflateInit2(&dstrm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
        ZT_RAW_WINDOW, 8, Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        zt_note_zerr("InflateBack setup", rc);
        return;
    }
    if (!zt_deflate_buffer(&dstrm, zt_plain_hello, src_len,
            raw, sizeof(raw), &raw_len, Z_FINISH)) {
        DeflateEnd(&dstrm);
        zt_note("InflateBack", FALSE, (STRPTR)"raw deflate");
        return;
    }
    DeflateEnd(&dstrm);

    window = (UBYTE *)AllocMem(ZT_IB_WINDOW_SZ, MEMF_ANY);
    if (window == NULL) {
        zt_note("InflateBackInit", FALSE, (STRPTR)"no window mem");
        return;
    }

    /* all the input at once, and the output in the window */
    zt_stream_clear(&bstrm);
    rc = InflateBackInit(&bstrm, ZT_IB_WINDOW, window);
    if (rc != Z_OK) {
        FreeMem(window, ZT_IB_WINDOW_SZ);
        zt_note("InflateBackInit", FALSE, NULL);
        return;
    }
    zt_note("InflateBackInit", TRUE, NULL);

    /* the input through zt_ib_in(), the output through zt_ib_out() */
    zt_ib_bad = FALSE;
    zt_ib_data.in = raw;
    zt_ib_data.in_len = raw_len;
    zt_ib_data.out = out;
    zt_ib_data.out_len = 0UL;
    zt_ib_data.out_cap = sizeof(out);
    rc = InflateBack(&bstrm, (in_func)zt_ib_in, &zt_ib_data,
        (out_func)zt_ib_out, &zt_ib_data);
    if (zt_ib_bad) {
        zt_note("InflateBack", FALSE,
            (STRPTR)"callbacks did not get their arguments on the stack");
    } else if (rc != Z_STREAM_END) {
        zt_note_zerr("InflateBack", rc);
    } else if (zt_ib_data.out_len != src_len
        || memcmp(out, zt_plain_hello, src_len) != 0) {
        zt_note("InflateBack", FALSE, (STRPTR)"mismatch");
    } else {
        zt_note("InflateBack", TRUE, NULL);
    }

    rc = InflateBackEnd(&bstrm);
    FreeMem(window, ZT_IB_WINDOW_SZ);
    zt_note("InflateBackEnd", (BOOL)(rc == Z_OK), NULL);
}
#endif

static VOID
zt_test_zlib_inflate(VOID)
{
    z_stream strm;
    UBYTE out[64];
    ULONG out_len;
    LONG rc;

    zt_stream_clear(&strm);
    rc = InflateInit(&strm);
    if (rc != Z_OK) {
        zt_note_zerr("InflateInit(zlib)", rc);
        return;
    }
    if (!zt_inflate_buffer(&strm, zt_zlib_hello, sizeof(zt_zlib_hello),
            out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("Inflate(zlib)", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);
    out[out_len] = '\0';
    if (strcmp((char *)out, (char *)zt_plain_hello) != 0) {
        zt_note("Inflate(zlib)", FALSE, NULL);
        return;
    }
    zt_note("Inflate(zlib)", TRUE, NULL);
}

static VOID
zt_test_gzip_whole(VOID)
{
    z_stream strm;
    UBYTE out[64];
    ULONG out_len;
    LONG rc;

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateInit2(gzip)", rc);
        return;
    }
    if (!zt_inflate_buffer(&strm, zt_gzip_hello, sizeof(zt_gzip_hello),
            out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("Inflate(gzip whole)", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);
    out[out_len] = '\0';
    if (strcmp((char *)out, (char *)zt_plain_hello) != 0) {
        zt_note("Inflate(gzip whole)", FALSE, NULL);
        return;
    }
    zt_note("Inflate(gzip whole)", TRUE, NULL);
}

static VOID
zt_test_gzip_chunked(VOID)
{
    z_stream strm;
    UBYTE out[64];
    ULONG out_len;
    LONG rc;

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateInit2(gzip chunked)", rc);
        return;
    }
    if (!zt_inflate_chunked(&strm, zt_gzip_hello, sizeof(zt_gzip_hello),
            out, sizeof(out) - 1, &out_len, 8)) {
        InflateEnd(&strm);
        zt_note("Inflate(gzip chunked)", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);
    out[out_len] = '\0';
    if (strcmp((char *)out, (char *)zt_plain_hello) != 0) {
        zt_note("Inflate(gzip chunked)", FALSE, NULL);
        return;
    }
    zt_note("Inflate(gzip chunked)", TRUE, NULL);
}

static VOID
zt_test_deflate_gzip_roundtrip(VOID)
{
    z_stream strm;
    UBYTE comp[128];
    UBYTE out[64];
    ULONG src_len;
    ULONG comp_len;
    ULONG out_len;
    LONG rc;

    src_len = (ULONG)strlen((char *)zt_plain_hello);

    zt_stream_clear(&strm);
    rc = DeflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
        ZT_GZIP_WINDOW, 8, Z_DEFAULT_STRATEGY);
    if (rc != Z_OK) {
        zt_note_zerr("DeflateInit2(gzip)", rc);
        return;
    }
    strm.next_in = (UBYTE *)zt_plain_hello;
    strm.avail_in = src_len;
    strm.next_out = comp;
    strm.avail_out = sizeof(comp);
    rc = Deflate(&strm, Z_FINISH);
    comp_len = sizeof(comp) - strm.avail_out;
    DeflateEnd(&strm);
    if (rc != Z_STREAM_END || comp_len < 10) {
        zt_note("Deflate(gzip)", FALSE, NULL);
        return;
    }

    zt_stream_clear(&strm);
    rc = InflateInit2(&strm, ZT_GZIP_WINDOW);
    if (rc != Z_OK) {
        zt_note_zerr("InflateInit2(after deflate)", rc);
        return;
    }
    if (!zt_inflate_buffer(&strm, comp, comp_len, out, sizeof(out) - 1, &out_len)) {
        InflateEnd(&strm);
        zt_note("Deflate/Inflate(gzip)", FALSE, NULL);
        return;
    }
    InflateEnd(&strm);
    out[out_len] = '\0';
    if (strcmp((char *)out, (char *)zt_plain_hello) != 0) {
        zt_note("Deflate/Inflate(gzip)", FALSE, NULL);
        return;
    }
    zt_note("Deflate/Inflate(gzip)", TRUE, NULL);
}

static VOID
zt_close(VOID)
{
#ifndef ZTEST_STATIC
    CloseLibrary(ZBase);
    ZBase = NULL;
#endif
}

int
main(int argc, char **argv)
{
    int i;

    zt_pass = 0;
    zt_fail = 0;
    zt_bench_mode = FALSE;
    zt_bench_only = FALSE;
    zt_bench_iters = 3UL;
    zt_bench_file = NULL;
    zt_bench_failed = 0UL;
    zt_stress_mode = FALSE;
    zt_stress_only = FALSE;
    zt_stress_mult = 1UL;
    zt_stress_seed = 0x5eed1234UL;

    for (i = 1; i < argc; i++) {
        if (argv[i] != NULL && strcmp(argv[i], "-bench-only") == 0) {
            zt_bench_mode = TRUE;
            zt_bench_only = TRUE;
            if (i + 1 < argc && argv[i + 1] != NULL
                && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                ULONG n;

                n = (ULONG)strtoul(argv[i + 1], NULL, 10);
                if (n > 0UL) {
                    zt_bench_iters = n;
                    i++;
                }
            }
        } else if (argv[i] != NULL && strcmp(argv[i], "-bench") == 0) {
            zt_bench_mode = TRUE;
            if (i + 1 < argc && argv[i + 1] != NULL
                && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                ULONG n;

                n = (ULONG)strtoul(argv[i + 1], NULL, 10);
                if (n > 0UL) {
                    zt_bench_iters = n;
                    i++;
                }
            }
        } else if (argv[i] != NULL && strcmp(argv[i], "-stress-only") == 0) {
            zt_stress_mode = TRUE;
            zt_stress_only = TRUE;
            if (i + 1 < argc && argv[i + 1] != NULL
                && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                ULONG n;

                n = (ULONG)strtoul(argv[i + 1], NULL, 10);
                if (n > 0UL) {
                    zt_stress_mult = n;
                    i++;
                }
            }
        } else if (argv[i] != NULL && strcmp(argv[i], "-stress") == 0) {
            zt_stress_mode = TRUE;
            if (i + 1 < argc && argv[i + 1] != NULL
                && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '9') {
                ULONG n;

                n = (ULONG)strtoul(argv[i + 1], NULL, 10);
                if (n > 0UL) {
                    zt_stress_mult = n;
                    i++;
                }
            }
        } else if (argv[i] != NULL && strcmp(argv[i], "-file") == 0) {
            if (i + 1 < argc && argv[i + 1] != NULL) {
                i++;
                zt_bench_file = argv[i];
            }
        } else if (argv[i] != NULL && strcmp(argv[i], "-seed") == 0) {
            if (i + 1 < argc && argv[i + 1] != NULL) {
                i++;
                zt_stress_seed = (ULONG)strtoul(argv[i], NULL, 10);
            }
        }
    }

    if (!zt_bench_only && !zt_stress_only) {
#ifdef ZTEST_STATIC
        Printf("ZTest: static zlib.lib harness\n");
#else
        Printf("ZTest: z.library full API harness\n");
#endif
        Printf("ZTest: sizeof(z_stream)=%lu\n", (unsigned long)sizeof(z_stream));
        Flush(Output());
    }

#ifndef ZTEST_STATIC
    if (!zt_test_open()) {
        Printf("ZTest: %lu passed, %lu failed (library missing)\n",
            zt_pass, zt_fail);
        return 20;
    }
#endif

    if (!zt_bench_only) {
        zt_print_build("ZTest");
    }
    if (zt_bench_mode) {
        zt_run_bench();
    }

    if (zt_bench_only) {
        zt_close();
        return zt_bench_failed > 0UL ? 10 : 0;
    }

    if (zt_stress_only) {
        zt_run_stress();
        zt_close();
        if (zt_stress_fail > 0) {
            return 10;
        }
        return 0;
    }

    zt_test_version();
    zt_test_zerror();
    zt_test_crc32();
    zt_test_adler32();
    zt_test_checksum_lengths();
    zt_test_match_lengths();
    zt_test_combine();
    zt_test_compress();
    zt_test_compress_extras();
    zt_test_deflate_init();
    zt_test_deflate_stream_ops();
    zt_test_dictionary();
    zt_test_gzip_header();
    zt_test_raw_prime();
    zt_test_inflate_stream_ops();
    zt_test_inflate_sync();
#ifndef ZTEST_STATIC
    zt_test_inflate_back();
#endif

    zt_test_zlib_inflate();
    zt_test_gzip_whole();
    zt_test_gzip_chunked();
    zt_test_deflate_gzip_roundtrip();

    if (zt_stress_mode) {
        zt_run_stress();
    }

    zt_close();

    Printf("ZTest: %lu passed, %lu failed\n", zt_pass, zt_fail);
    if (zt_stress_mode) {
        Printf("ZStress: %lu passed, %lu failed\n",
            zt_stress_pass, zt_stress_fail);
    }
    Flush(Output());

    if (zt_fail > 0 || zt_bench_failed > 0UL || (zt_stress_mode && zt_stress_fail > 0)) {
        return 10;
    }
    return 0;
}
