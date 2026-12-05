# Contributing to Time Travelers: Recompilation

Thanks for wanting to help. A few ground rules.

## The short version

- Code is judged on quality, not on where it came from.
- You must understand and be able to explain every line you submit.
- PR descriptions and replies are written by you, not generated.
- Accuracy is the bar for anything that touches game behaviour.

## Code quality

What counts is whether a change meets or improves the project's patterns, and the only way to measure that is by
reading it. Low-quality code is not merged, whatever its origin.

Project rules that every change follows:

- Never edit or commit `profiles/tt/generated/`. Change the generator, the symbol table
  (`profiles/tt/config/tt_symbols.tsv`) or the host instead.
- Game addresses and game behaviour stay in `profiles/tt/`; the framework (`src/`, `include/`, `tools/`) takes no
  game-specific address ([`docs/PROFILE_GUIDE.md`](docs/PROFILE_GUIDE.md)).
- Every guest address in host code says where it was read (the EBOOT in Ghidra, a PPSSPP run, a trace), never typed
  in by hand without a note.
- Read the game's code (Ghidra) before guessing at HLE behaviour, and compare against PPSSPP when the two disagree.
- Run `ctest` after touching the host, and compare frames with the scripted reference run after touching the renderer.
- Code from projects whose license does not fit MIT (PPSSPP's source, for example) is not pasted or adapted
  ([`docs/SOURCE_PROVENANCE.md`](docs/SOURCE_PROVENANCE.md)); the setup's GPL-3.0 decryption helpers in
  `profiles/tt/launcher/gpl-tools/` stay separate programs.

## If you use AI tools

That's fine, with two rules:

1. **You must be able to explain your changes.** If a reviewer asks why a line exists and you can't answer, the PR is
   closed. "The AI wrote it" is not an explanation.
2. **Write your own PR description**: what you changed and why, in your words.

## Pull requests

- Keep PRs focused, ideally one change per PR.
- Explain **what** and **why**, and reference the issue if there is one.
- For anything that affects game behaviour, identical behaviour to the original game is the goal. Show that your change
  does not diverge from it (PPSSPP comparison, frame dumps, logs, screenshots, whatever fits).

## Bug reports

Use the issue forms and attach `TTNative.log` (or the setup's `setup.log`). See the FAQ in the [README](README.md).

## Legal

- Never include game code, assets, translated output (`profiles/tt/generated/`), disc images, decrypted files or save
  data in a PR, an issue or anywhere else in this project. No exceptions.
- By contributing you agree that your contributions are licensed under the [MIT License](LICENSE), like the rest of the
  project (contributions to `profiles/tt/launcher/gpl-tools/` under GPL-3.0).
