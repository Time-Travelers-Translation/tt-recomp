// tt_pgd_decrypt - decrypt a PSP PGD (DNAS) file, as the firmware does after sceIoIoctl(fd, 0x04100001, key).
//
// Copyright (C) 2026 the Time Travelers: Recompilation contributors.
// This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public
// License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later
// version. It links pspdecrypt's libkirk (amctrl.c, kirk_engine.c, AES, SHA1; GPL-3.0). See LICENSE.
//
//   tt_pgd_decrypt <in.pgd> <out> [--vkey <32 hex digits>]
//
// Without --vkey the version key is recovered from the header's MAC (amctrl bbmac_getkey), so no game-specific key is
// needed. Time Travelers' PSP_GAME/INSDIR/TT1MEM.DNS (591,537,680 bytes) decrypts to a 582,436,942-byte CRI CPK.
//
// Last stdout line is machine readable:
//   RESULT status=ok size=N block_size=N vkey=<hex>
// Exit codes: 0 ok, 1 usage/IO error, 2 not a PGD file, 3 header check failed.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "CommonTypes.h"
extern "C" {
#include "libkirk/kirk_engine.h"
#include "libkirk/amctrl.h"
}

namespace {

constexpr std::size_t kHeaderSize = 0x90;

bool parse_hex_key(const char *text, u8 (&key)[16]) {
    if (std::strlen(text) != 32) return false;
    for (int i = 0; i < 16; ++i) {
        unsigned value = 0;
        if (std::sscanf(text + i * 2, "%2x", &value) != 1) return false;
        key[i] = static_cast<u8>(value);
    }
    return true;
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 3 && !(argc == 5 && std::strcmp(argv[3], "--vkey") == 0)) {
        std::fprintf(stderr, "usage: %s <in.pgd> <out> [--vkey <32 hex digits>]\n", argv[0]);
        return 1;
    }
    u8 vkey[16]{};
    const bool have_vkey = argc == 5;
    if (have_vkey && !parse_hex_key(argv[4], vkey)) {
        std::fprintf(stderr, "error: --vkey needs 32 hex digits\n");
        return 1;
    }

    FILE *in = std::fopen(argv[1], "rb");
    if (in == nullptr) {
        std::fprintf(stderr, "error: cannot read %s\n", argv[1]);
        return 1;
    }
    u8 header[kHeaderSize]{};
    if (std::fread(header, 1, kHeaderSize, in) != kHeaderSize || std::memcmp(header, "\0PGD", 4) != 0) {
        std::fprintf(stderr, "error: %s is not a PGD file (no \\0PGD header)\n", argv[1]);
        std::fclose(in);
        return 2;
    }

    kirk_init();
    // Flag 2: the DNAS fixed key PGD files on a UMD use (the firmware's sceIo path does the same).
    PGD_DESC *pgd = pgd_open(header, 2, have_vkey ? vkey : nullptr);
    if (pgd == nullptr || pgd->block_size == 0u || pgd->data_size == 0u) {
        std::fprintf(stderr, "error: PGD header check failed (wrong key or damaged file)\n");
        std::printf("RESULT status=fail\n");
        std::fclose(in);
        return 3;
    }

    FILE *out = std::fopen(argv[2], "wb");
    if (out == nullptr) {
        std::fprintf(stderr, "error: cannot write %s\n", argv[2]);
        pgd_close(pgd);
        std::fclose(in);
        return 1;
    }
    std::fseek(in, static_cast<long>(pgd->data_offset), SEEK_SET);
    u32 remaining = pgd->data_size;
    for (u32 block = 0; block < pgd->block_nr && remaining != 0u; ++block) {
        std::memset(pgd->block_buf, 0, pgd->block_size);
        const std::size_t got = std::fread(pgd->block_buf, 1, pgd->block_size, in);
        if (got == 0) {
            std::fprintf(stderr, "error: %s ends inside block %u\n", argv[1], block);
            pgd_close(pgd);
            std::fclose(in);
            std::fclose(out);
            return 1;
        }
        pgd_decrypt_block(pgd, static_cast<int>(block));
        const u32 take = remaining < pgd->block_size ? remaining : pgd->block_size;
        if (std::fwrite(pgd->block_buf, 1, take, out) != take) {
            std::fprintf(stderr, "error: cannot write %s\n", argv[2]);
            pgd_close(pgd);
            std::fclose(in);
            std::fclose(out);
            return 1;
        }
        remaining -= take;
    }
    std::fclose(out);
    std::fclose(in);

    std::string hex;
    char digits[3];
    for (const u8 byte : pgd->vkey) {
        std::snprintf(digits, sizeof(digits), "%02x", byte);
        hex += digits;
    }
    std::printf("RESULT status=ok size=%u block_size=%u vkey=%s\n", pgd->data_size, pgd->block_size, hex.c_str());
    pgd_close(pgd);
    return 0;
}
