# Recompilation notes (US default.xex with Title Update 2)

The app runs one build: the US disc's executable with Title Update 2 applied. TU2 is required to play (the launcher's Play stays disabled without it, and boot refuses to start).

Tools: XenonRecomp `ddd128b` (hedge-dev), with our changes in `recomp/xenonrecomp.patch`. `tools/build_ipa.py` applies the patch to the clone `toolchain.yml` names and builds it on Windows with clang-cl + Ninja in the VS 18 Build Tools environment, configured with `-DXENON_RECOMP_TARGET_APPLE=ON`.

## Pipeline

1. `python tools/tu2.py` reads `default.xex` from the ISO into `out/private/default.xex`, takes the package whose STFS header carries the disc executable's media ID (`23801945`) out of `TU2.zip` (`game.tu2` in `toolchain.yml`; six packages, one per disc version), writes its files to `out/private/tu2`, applies `default.xexp` (`out/xexpatch.exe`, `tools/xexdump/xexpatch.cpp`) and dumps the image.
2. `python tools/recomp.py`:
   - `XenonAnalyse` → `out/recomp/switch_tables.toml` (827 tables), then appends `recomp/manual_switch_tables.toml` and the word-table switches `tools/find_inline_switches.py` finds (32)
   - `XenonRecomp recomp/prostreet.toml` → `out/recomp/ppc` (490 files), repeated while `tools/find_code_pointers.py` finds new code pointers
   - prints the recompiler's warnings and errors. Current result: **none**.
3. `python tools/build_guest.py --target <win|ios>` → `out/guest/<target>/`.

`out/xexdump.exe` (`tools/xexdump/xexdump.cpp`) dumps the decrypted image to `out/private/tu2/image.bin`.

## Image

TU2 is a relinked executable (May 2008, from EA's "X360DLCFinal" branch). Base `0x82000000`, size `0x1190000`, entry `0x82A8A190`, `.text 82140000` (size `0x9C63D4`), `.data 82B10000`.

Register save/restore helpers (unique byte-pattern hits, in `prostreet.toml`): restgprlr_14 `82A4A8B0`, savegprlr_14 `82A4A860`, restfpr_14 `82A4AF2C`, savefpr_14 `82A4AEE0`, restvmx_14 `82A4CCF8`, savevmx_14 `82A4CA60`, restvmx_64 `82A4CD8C`, savevmx_64 `82A4CAF4`.

setjmp/longjmp: not located yet.

## XenonRecomp changes (`recomp/xenonrecomp.patch`)

**Instructions added** (534 occurrences in this executable): `vaddsws`, `vandc`, `vsel128`, `vctuxs`, `vpkswss`/`vpkswss128`, `vpkuwus`/`vpkuwus128`, `vslo`, `vcmpgtuw`(.), `stfsu`, `eqv`(.), `bdnzt`, `dcbst`. `bdnzf` now tests the condition bit it names instead of always `eq`. Vector helpers live in `XenonUtils/ppc_context.h`.

**Jump tables in function analysis.** `Function::Analyze` used to end a block at every `bctr`, so functions without `.pdata` lost their switch cases (156 sites, ~4,600 errors). It now:
- follows the labels of known jump tables, keyed by the table's `bctr` address. Table entries are keyed by the start of the jump sequence, so the recompiler scans forward for the `bctr`.
- tolerates gaps in the block list (inline table data, other entry points), but only up to labels of tables whose `bctr` is in the already-accepted part of the function, grown to a fixed point. Without that limit, tail calls into other functions pulled in their tables and produced runaway functions of up to 3 MB.

**Analysed entries without a size.** A `functions` entry with `size = 0` is not emitted as a fixed-size block: `Function::Analyze` runs on it inside its section, like a `.pdata` function.

**Switches on 32 bits.** Jump tables were emitted as `switch (rN.u64)`, but the guarded bounds check (`cmplwi`) only compares the low word. When the index register held a sign-extended negative value (for example `r4 = -4`, then `addi r11,r4,6`), the high word was set, no case matched and execution reached `__builtin_unreachable()`. They are now `switch (rN.u32)`. `tools/build_xenonrecomp.bat` rebuilds the tools.

**Apple output.** `XENON_RECOMP_TARGET_APPLE` stops `__attribute__((alias))` emission, which Darwin doesn't support. Before this, the option followed the host OS rather than the output target.

## Config fixes in `recomp/`

- `prostreet.toml` `functions`: two hand-written routines whose jump tables jump backwards into their own earlier code: `82677BF0` (size `0x10B8`; ends at `.pdata` `82678CA8`) and `82742C00` (size `0x508`; the next entry is `82743108`).
- `prostreet.toml` `functions`: six leaf routines without `.pdata` that hold an unreachable `b` right after another branch (`8256BB40`, `823BA7E8`, `823BA930`, `82589278`, `825894D0`, `82A70378`). Function analysis follows branches only, so it took that gap for the routine's end; what followed became separate fragments, and a branch into the middle of one became `// ERROR <target>` and a bare `return`, with no warning. In five of them the lost branches went to the final `blr` (a return is right) or were unreachable. In `8256BB40` one was the loop's back edge: see the heap check crash in `docs/MILESTONES.md`.
- `prostreet.toml` `functions`: two more leaf routines, cut where the last instruction can fall through. `82A4AE40` (memset, size `0xA0`) ended at its first `bdzlr`, so the last 1 or 2 bytes stayed unset when length % 4 was 2 or 3. `825C6FD8` (size `0xB8`) ended at a `bgt` to the very next instruction and never stored its flag. No branch is lost in these, so the check below didn't see them; `tools/recomp.py` also fails on a routine that ends on a conditional return or branch (`cut_short`).
- `tools/recomp.py` now fails on such a lost branch. It leaves out those whose target is inside a `.pdata` function (25 today): exception-table words 8 bytes before a function, and handlers, taken for code; nothing calls them and the function itself is whole.
- `code_pointers.txt` (9 entries, written by `tools/recomp.py`): `.text` addresses reached only through code pointers. `tools/find_code_pointers.py` finds them in data, or in runs of two or more code pointers inside `.text`, after `blr`, `bctr`, `b`, padding or another pointer. `recomp.py` adds them as `size = 0` functions to a generated `recomp/.prostreet.gen.toml` and recompiles until no new ones appear (two rounds today). An indirect call to code that is still missing logs its address and aborts instead of jumping to 0. Words in `.reloc` are left out (`--skip-reloc`): the one at `830FDA74` reads as `82A505C4`, mid-function in `82A4FC78`, and analysing it as an entry ran XenonRecomp out of memory.
- `manual_switch_tables.toml`: two byte-offset tables XenonAnalyse misses: table `82071C58` (9 cases, dispatch at `82891420`) and table `82071A98` (12 cases, dispatch at `828BB6C8`). Only the leading, stride-aligned bytes are real entries.

## Verified

- All 490 generated files compile for `arm64-apple-ios17.0` with the iPhoneOS 27.2 SDK (syntax-only, no errors).
- No runaway functions: the largest generated function is about 10k lines.

## Imports

The game's newer XDK (TU2) imports `ExAllocatePoolTypeWithTag`, `ObReferenceObject`, `RtlCompareStringN` and `RtlUpcaseUnicodeChar` (implemented), and an I/O-device set (`IoCreateDevice`, ...) and `ObIsTitleObject` (stubs, `tools/gen_stubs.py`). `IoCreateDevice` fails, which makes the XDK's file-system device setup (`82A95578`) close its handle and return the error.

## Mid-function hooks

`[[midasm_hook]]` entries in `prostreet.toml` call into the runtime at one instruction:

| Hook | Address | What it sees |
|---|---|---|
| PsProjectionScale(f5, r7) | 821DEDA4 | the 3D projection's x scale (cot fov/2) right after sub_821DEB00 works it out; r7+8 is the view id (1, 5 the player's camera; 19-34 shadow/light views; 41-46 a cube map) |
| PsFrontEndScale(f13) | 822849A8 | the front end's 2D matrix x scale (sub_82284880), every frame |
| PsScreenQuad(f1-f4) | 82276CC4 | sub_82276CB0's quad in fractions of the screen (mirror / picture-in-picture) |
| PsGameTicks(r30) | 825E951C | the game time handed to a frame, in 1/3600 s ticks (sub_825E93A0; src/runtime/game_speed.cpp) |
