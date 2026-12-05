# gpl-tools: the setup's decryption helpers (GPL-3.0)

Two small programs the setup runs to decrypt the player's own disc. They use the PSP's keys, from
[pspdecrypt](https://github.com/John-K/pspdecrypt) (GPL-3.0, commit `c156627db7634d395c380c0a9589130f603307fc`), so
they are licensed GPL-3.0 (`LICENSE`) and kept apart from the MIT code: the setup only executes them.

| Program | Input | Output |
|---|---|---|
| `psp_prxdec <EBOOT.BIN> <EBOOT.elf>` | KIRK-encrypted PSP executable (`~PSP`) | plain ELF (KL4E, KL3E, LZRC or gzip unpacked) |
| `tt_pgd_decrypt <file> <out> [--vkey <hex>]` | PGD (DNAS) file (`\0PGD`) | plaintext; the version key comes from the header MAC unless given |

For Time Travelers (`NPJH50597` v1.04): `EBOOT.BIN` (tag `D91613F0`) gives the 3,977,689-byte `smp_rom` ELF
(SHA-256 `384d0903…af62636`); `PSP_GAME/INSDIR/TT1MEM.DNS` gives a 582,436,942-byte CRI CPK.

The corresponding source for a release is this folder plus that pspdecrypt commit; the release workflow publishes
both with the setup.

`psp_prxdec.cpp` is a small driver around pspdecrypt's `PrxDecrypter` (KIRK, then KL4E, KL3E, LZRC or gzip unpacking).
