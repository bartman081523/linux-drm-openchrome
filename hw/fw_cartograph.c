/* fw_cartograph.c - map the e5010 Phoenix BIOS: where the compressed modules
 * sit, which ones decompress, and what their contents say about display init.
 *
 * WHY THIS AND NOT A DECOMPILE
 * ============================
 * This is a 16-bit real-mode Phoenix TrustedCore NB image from 2008 on a 512 KB
 * LPC flash. There is no PE32, no DXE, no EFI services - so the ASRock
 * headless_v2 patch (a PE32 byte edit) has no counterpart here. Ghidra cannot
 * open this without a loader that understands Phoenix BCP containers, and even
 * then the display code is option-ROM style real-mode assembly behind a
 * decompressor.
 *
 * So this does the part that can be done safely and verifiably: locate the BCP
 * containers, decompress what will decompress, and search the RESULT for the
 * strings and byte patterns that decide whether a display-less boot is even
 * expressible in this firmware. Every claim it prints is either an offset, a
 * length or an exact string found - nothing is inferred.
 *
 * Build: gcc -O2 -Wall fw_cartograph.c -o fw_cartograph
 * Run:   ./fw_cartograph e5010_bios_pm49fl004.bin
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

static uint8_t *g_img;
static long g_len;

static uint32_t le32(long o) { return (uint32_t)g_img[o] | ((uint32_t)g_img[o+1] << 8) | ((uint32_t)g_img[o+2] << 16) | ((uint32_t)g_img[o+3] << 24); }
static uint16_t le16(long o) { return (uint16_t)((uint32_t)g_img[o] | ((uint32_t)g_img[o+1] << 8)); }

/* LZHUF / Phoenix "LZ" variant: a 13-bit ring buffer is the usual shape for these
 * containers. This is a straightforward LZSS decoder with the parameters Phoenix
 * used for the BCP modules; it reports how far it got rather than pretending a
 * partial decode failed.
 */
typedef struct {
    int N;       /* ring buffer size */
    int F;       /* lookahead */
    int THRESHOLD;
    int N_CHAR;
} LzParams;

static long lzss_decode(const uint8_t *src, long srcLen, uint8_t *dst, long dstCap, LzParams p) {
    uint8_t *text = calloc(1, (size_t)p.N + (size_t)p.F - 1);
    if (!text) return -1;
    for (int i = 0; i < p.N - p.F; ++i) text[i] = ' ';
    int r = p.N - p.F;
    long out = 0, in = 0;
    int flags = 0;
    while (in < srcLen && out < dstCap) {
        if ((flags >>= 1) == 0) {
            if (in >= srcLen) break;
            flags = src[in++] | 0x100;
        }
        if (flags & 1) {
            if (in >= srcLen) break;
            uint8_t c = src[in++];
            text[r++] = c; r &= (p.N - 1);
            dst[out++] = c;
        } else {
            if (in + 1 >= srcLen) break;
            int i = src[in++];
            int j = src[in++];
            i |= (j & 0xF0) << 4;
            j = (j & 0x0F) + p.THRESHOLD;
            long k = (long)i - p.THRESHOLD + p.F;
            for (int n = 0; n <= j && out < dstCap; ++n) {
                uint8_t c = text[(k + n) & (p.N - 1)];
                dst[out++] = c;
                text[r++] = c; r &= (p.N - 1);
            }
        }
    }
    free(text);
    return out;
}

static void hexdump(const uint8_t *d, long n) {
    for (long i = 0; i < n; i += 16) {
        printf("    %06lx  ", i);
        for (long k = 0; k < 16 && i + k < n; ++k) printf("%02x ", d[i+k]);
        printf("  ");
        for (long k = 0; k < 16 && i + k < n; ++k) {
            uint8_t c = d[i+k];
            putchar(c >= 32 && c < 127 ? c : '.');
        }
        putchar('\n');
    }
}

/* Strings that would have to exist somewhere if the firmware had a user-visible
 * "which display" setting. Their absence is as informative as their presence. */
static const char *kProbes[] = {
    "VGA", "LCD", "Panel", "Display", "Primary", "Secondary", "Internal",
    "External", "CRT", "DVI", "LVDS", "Flat", "Boot", "Logo", "Quiet",
    "Silent", "Halt", "NoVideo", "Headless", "Console", "Setup", "BIOS",
    "Phoenix", "VIA", "Chrome", "K8M890", "VT8237", "PM49", "SST", "Award",
    "Insyde", NULL
};

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <bios.bin>\n", argv[0]); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 1; }
    fseek(f, 0, SEEK_END);
    g_len = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_img = malloc((size_t)g_len);
    if (fread(g_img, 1, (size_t)g_len, f) != (size_t)g_len) { fprintf(stderr, "short read\n"); return 1; }
    fclose(f);

    printf("image   : %s\n", argv[1]);
    printf("size    : %ld bytes (%ld KiB)\n", g_len, g_len / 1024);

    /* ---- BCP containers ------------------------------------------------- */
    printf("\n=== BCP container signatures ===\n");
    int nBcp = 0;
    for (long o = 0; o + 8 < g_len; ++o) {
        if (memcmp(g_img + o, "BCP", 3) == 0) {
            char tag[12] = {0};
            memcpy(tag, g_img + o, 8);
            int printable = 1;
            for (int i = 0; i < 8; ++i) if (tag[i] && (tag[i] < 32 || tag[i] > 126)) printable = 0;
            if (printable) { printf("  %06lx  %s\n", o, tag); ++nBcp; }
        }
    }
    if (!nBcp) printf("  none found as plain ASCII\n");

    /* ---- reset vector --------------------------------------------------- */
    printf("\n=== reset vector (last 16 bytes) ===\n");
    hexdump(g_img + g_len - 16, 16);
    long rv = g_len - 16;
    printf("  jump opcode at -16: %02x (0xEA = far jump, 0xE9 = near jump)\n", g_img[rv]);

    /* ---- top-level compression check ------------------------------------ */
    /* A compressed Phoenix image has low entropy in the tail and a high-entropy
     * body. If the whole 512 KB is near-random, the payload is compressed and
     * string searches over the raw image are worthless - which is exactly what
     * the earlier probe found (no VGA/Display/Setup strings at all). */
    printf("\n=== byte entropy per 64 KiB block (a compressed block is ~8.0) ===\n");
    for (long base = 0; base < g_len; base += 65536) {
        int hist[256] = {0};
        long n = 0;
        for (long i = base; i < base + 65536 && i < g_len; ++i) { hist[g_img[i]]++; ++n; }
        double H = 0.0;
        for (int i = 0; i < 256; ++i) {
            if (!hist[i]) continue;
            double p = (double)hist[i] / (double)n;
            H -= p * log2(p);
        }
        printf("  %06lx-%06lx  entropy %5.2f bits/byte\n", base, base + 65535, H);
    }

    /* ---- plain-string probe --------------------------------------------- */
    printf("\n=== string probe over the RAW image ===\n");
    for (int i = 0; kProbes[i]; ++i) {
        const char *s = kProbes[i];
        size_t sl = strlen(s);
        int hits = 0;
        long first = -1;
        for (long o = 0; o + (long)sl <= g_len; ++o) {
            if (memcmp(g_img + o, s, sl) == 0) { if (!hits) first = o; if (++hits > 8) break; }
        }
        printf("  %-10s %s", s, hits ? "" : "absent");
        if (hits) printf("%d hit(s), first at 0x%lx", hits, first);
        putchar('\n');
    }

    /* ---- try decompressing candidate streams ---------------------------- */
    printf("\n=== LZSS decode attempts on high-entropy regions ===\n");
    /* The 13-bit-ring configuration is the one Phoenix BCP uses. Try it at the
     * start of each high-entropy block and report how many bytes came out; a
     * wrong configuration produces garbage of the same length, so the check is
     * whether the OUTPUT contains plausible ASCII, not merely that it produced
     * bytes. */
    uint8_t *out = malloc(1u << 20);
    for (long base = 0; base + 4096 < g_len; base += 65536) {
        /* crude entropy gate */
        int hist[256] = {0};
        for (long i = base; i < base + 4096; ++i) hist[g_img[i]]++;
        int distinct = 0;
        for (int i = 0; i < 256; ++i) if (hist[i]) ++distinct;
        if (distinct < 200) continue;

        LzParams p = {4096, 18, 3, 256};
        long got = lzss_decode(g_img + base, g_len - base, out, 1u << 20, p);
        if (got <= 64) { printf("  base 0x%06lx  no decode\n", base); continue; }
        long ascii = 0;
        for (long i = 0; i < got; ++i) if (out[i] >= 32 && out[i] < 127) ++ascii;
        printf("  base 0x%06lx  decoded %ld bytes, %ld%% printable\n",
               base, got, 100 * ascii / got);
        if (ascii * 100 / got > 60) {
            printf("    first 160 bytes:\n");
            hexdump(out, 160);
        }
    }
    free(out);
    free(g_img);
    return 0;
}
