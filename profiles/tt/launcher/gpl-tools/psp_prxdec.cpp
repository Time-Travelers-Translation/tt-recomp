// psp_prxdec - decrypt a PSP executable (EBOOT.BIN / .PRX with a ~PSP header).
//
// Thin driver over the PRX decryption code from pspdecrypt (John-K/pspdecrypt, GPLv3),
// which is itself taken from PPSSPP. Only the PRX path is built, so no zlib/OpenSSL needed.
//
//   psp_prxdec <in> <out>
//
// Writes the decrypted module to <out>. KL4E / KL3E / 2RLZ compressed payloads are
// decompressed here; a gzip payload is written as-is and reported as "compression=gzip"
// (psp_eboot_decrypt.py inflates it with Python's zlib).
//
// Last stdout line is machine readable:
//   RESULT status=ok tag=XXXXXXXX compression=none|gzip|kl4e|kl3e|lzrc size=N
// Exit codes: 0 ok, 1 usage/IO error, 2 not a PSP executable, 3 decryption failed,
//             4 decompression failed.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "CommonTypes.h"
#include "PrxDecrypter.h"
extern "C" {
#include "kl4e.h"
#include "libLZR.h"
}

static const u32 ELF_MAGIC = 0x464C457F;  // "\x7FELF"
static const u32 PSP_MAGIC = 0x5053507E;  // "~PSP"
static const u32 SCE_MAGIC = 0x4543537E;  // "~SCE"

static u32 rd32(const u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }

static bool readFile(const char *path, std::vector<u8> &out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return false; }
    out.resize((size_t)n);
    bool ok = n == 0 || fread(out.data(), 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    return ok;
}

static bool writeFile(const char *path, const u8 *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <in: EBOOT.BIN/.PRX> <out>\n", argv[0]);
        return 1;
    }
    std::vector<u8> in;
    if (!readFile(argv[1], in)) {
        fprintf(stderr, "error: cannot read %s\n", argv[1]);
        return 1;
    }

    size_t off = 0;
    if (in.size() >= 8 && rd32(&in[0]) == SCE_MAGIC) {
        // ~SCE wrapper (some PSN titles): header size at +4, ~PSP follows.
        u32 hs = rd32(&in[4]);
        off = (hs >= 8 && hs < in.size()) ? hs : 0x40;
    }
    const u8 *src = in.data() + off;
    size_t srcSize = in.size() - off;

    if (srcSize >= 4 && rd32(src) == ELF_MAGIC) {
        if (!writeFile(argv[2], src, srcSize)) { fprintf(stderr, "error: cannot write %s\n", argv[2]); return 1; }
        printf("RESULT status=ok tag=none compression=none size=%zu (input was already a plain ELF)\n", srcSize);
        return 0;
    }
    if (srcSize < 0x150 || rd32(src) != PSP_MAGIC) {
        fprintf(stderr, "error: %s is not an encrypted PSP executable (no ~PSP header)\n", argv[1]);
        return 2;
    }

    u32 tag = rd32(src + 0xD0);
    u32 elfSize = rd32(src + 0x28);
    std::vector<u8> dec(srcSize + 0x100);
    int n = pspDecryptPRX(src, dec.data(), (u32)srcSize, nullptr, true);
    if (n <= 0) {
        fprintf(stderr, "error: decryption failed for tag %08X (unknown key or not a PRX)\n", tag);
        printf("RESULT status=fail tag=%08X\n", tag);
        return 3;
    }

    const char *comp = "none";
    std::vector<u8> outBuf;
    const u8 *outData = dec.data();
    size_t outSize = (size_t)n;

    if (n >= 4 && (!memcmp(dec.data(), "KL4E", 4) || !memcmp(dec.data(), "KL3E", 4) || !memcmp(dec.data(), "2RLZ", 4))) {
        size_t cap = (elfSize ? elfSize : (u32)n * 8) + 0x1000;
        outBuf.resize(cap);
        int r;
        if (!memcmp(dec.data(), "2RLZ", 4)) {
            comp = "lzrc";
            r = LZRDecompress(outBuf.data(), (unsigned)cap, dec.data() + 4, nullptr);
        } else {
            int isKl4e = !memcmp(dec.data(), "KL4E", 4);
            comp = isKl4e ? "kl4e" : "kl3e";
            r = decompress_kle(outBuf.data(), (int)cap, dec.data() + 4, nullptr, isKl4e);
        }
        if (r <= 0) {
            fprintf(stderr, "error: %s decompression failed (%d)\n", comp, r);
            printf("RESULT status=fail tag=%08X compression=%s\n", tag, comp);
            return 4;
        }
        outData = outBuf.data();
        outSize = (size_t)r;
    } else if (n >= 2 && dec[0] == 0x1F && dec[1] == 0x8B) {
        comp = "gzip";  // left for the caller
    }

    if (!writeFile(argv[2], outData, outSize)) {
        fprintf(stderr, "error: cannot write %s\n", argv[2]);
        return 1;
    }
    printf("RESULT status=ok tag=%08X compression=%s size=%zu\n", tag, comp, outSize);
    return 0;
}
