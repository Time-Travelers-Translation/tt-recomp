# Source provenance and license boundaries

PSPRecomp separates independently written framework/profile code from third-party components with their own licenses.

## Framework

The reusable PSPRecomp runtime, decoder, analyzer and code generator in the repository root are distributed under the MIT License. Game-specific addresses and implementations are not accepted in the reusable core.

The project may use public hardware documentation, observable program behavior and other implementations as technical references. Reference material is used to understand behavior and architecture; source code from incompatible copyleft projects is not imported into the MIT framework.

## Decryption

The MIT framework and the profiles' runtime code contain no EBOOT/PRX or PGD decryption. Users provide their own legally obtained disc.

The one exception is kept apart under its own licence: the Time Travelers setup runs two small decryption programs, `profiles/tt/launcher/gpl-tools/` (`psp_prxdec`, `tt_pgd_decrypt`), which are GPL-3.0 because they build on pspdecrypt (GPL-3.0, fetched at a pinned commit, not stored here). They are a separate CMake project, are shipped as separate executables with their source, and are only started as processes by the setup; nothing MIT links them. The setup itself (`profiles/tt/launcher/TtRecomp.Setup`) is MIT and was written independently of the GPL-3.0 setups of the One Piece Unlimited Cruise recompilations, which served only as a behavioral reference.

## Profile code

A profile owns its generated AOT corpus, address-specific lowering, HLE behavior and native fast paths. Those files remain isolated under `profiles/<id>` so they do not become hidden dependencies of the generic framework.

## Third-party components

Third-party source, binary dependencies, shader code and notices stay beside the profile that needs them. Their original copyright and license notices must be preserved. All of them are listed in `THIRD-PARTY-NOTICES.md` at the repository root.

## Contribution rule

Do not paste or adapt source from a project whose license is incompatible with the destination file. Reimplement required behavior from specifications, observations or independently documented semantics, and record the source of third-party material when it is intentionally included under a compatible license.

## Release workflows and documents

The release workflows (`.github/workflows/`) and the project documents (`README.md`, `CONTRIBUTING.md`, `STATUS.md`,
`THIRD-PARTY-NOTICES.md`, `profiles/tt/launcher/README.md`, `.github/ISSUE_TEMPLATE/`) use those of the One Piece
Unlimited Cruise recompilations as templates, with their wording kept where it fits and adapted for this game.
`toolchain.yml` keeps their toolchain workflow's job and step layout and the command-line interface of its scripts.
Code is a different matter: the setup (`profiles/tt/launcher/TtRecomp.Setup`) and every script the workflows run
(`profiles/tt/launcher/*.sh`, `*.ps1`) were written for this repository, and no code from those GPL-3.0 projects is
used in the MIT tree.
