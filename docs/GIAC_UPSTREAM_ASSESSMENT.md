# Stage 4: Giac upstream compatibility and upgrade assessment (ESP32-S31)

Date: 2026-12-30. Assessed: commit `01e44381`. Nothing was upgraded. The counts, sizes and
observed behaviour are those of that commit; the backports of section 7 came after it.

Marks: **[V]** verified by reading, diffing, measuring or running. **[NV]** not verified, meaning inference or estimate.

## 1. Goal and verdict

Find how the bundled Giac differs from upstream and pick the safest way forward.

**Recommendation: keep the current KhiCAS-based snapshot, backport a few specific fixes from the KhiCAS fork, and do not upgrade to mainline 2.1.0.**

## 2. Version and patch inventory

### 2.1 Baselines

| Item | Value | Mark |
|---|---|---|
| Bundled version | `config.h`: `VERSION "1.4.9-57"`, `PACKAGE_VERSION "1.4.9"`; `lib/giac/library.json`: `1.4.9+khicas.57` | [V] |
| Direct parent | `github.com/KhiCAS/ti-ce-giac` at `8d24f392f3edcb4fbf44b11325e92ca37edee470`, as `lib/giac/NUMOS_CHANGES.md` says | [V] file match; [NV] that it was the exact download |
| KhiCAS fork head | `a2b5beb011fc03f22feff2ff9fb052f2d03281fe` (2026-12-01), 19 commits after the parent | [V] |
| Latest mainline on the author's server | 2.1.0-7 (server date 2026-12-18; `debian/changelog` 2026-12-15) | [V] |
| Also on the server | 2.0.0-21 (2026-10-13), 1.9.0-999 (2025-04-25), 1.4.9-57 (2018-03-13) | [V] |

Source: https://www-fourier.univ-grenoble-alpes.fr/~parisse/debian/dists/stable/main/source/

SHA-256 of the downloaded archives [V]:
- `giac_1.4.9-57.tar.gz` `4d288d49b9f44a6060eb6a7cb6b86debe4ab572d6ff80060ad80ec27a831d162`
- `giac_1.9.0-999.tar.gz` `e9d98f9708b3af4e77fcd5f19c05a7c97903c8a055795e2241e9b27f529aaaef`
- `giac_2.1.0-7.tar.gz` `a392ec533115de8773489f10297b3e6c8b30bc96ab4603846ae099660e491620`

**Mainline 1.4.9-57 is not the bundled code.** The same version number covers the desktop code. Of 121 files with a counterpart, only 29 are identical to the import [V].

### 2.2 Difference from the KhiCAS parent

Compared by content, ignoring CRLF [V]:

| State | Shared paths | Identical | Differ | No counterpart |
|---|---|---|---|---|
| Import `a52832ed` (2026-04-09) | 144 | 128 | 16 | 9 |
| Head `01e44381` | 144 | 99 | 45 | 10 (the 9 plus `numos_periodic.h`) |

`NUMOS_CHANGES.md` says 126 identical and 18 differing at import. The two extra files it lists, `memmgr.h` and `myostream.h`, differ only if line endings are counted [NV for the cause].

Modified files at head [V]: `alg_ext.h config.h csturm.h debug.h first.h gen.h giacPCH.h global.h gmp_replacements.h identificateur.h input_lexer.cc input_lexer.h input_parser.cc intg.h kalg_ext.cc kcsturm.cc kderive.cc kgausspol.cc kgen.cc kglobal.cc kidentificateur.cc kifactor.cc kintg.cc kintgab.cc kmaple.cc kmisc.cc kmodfactor.cc kmodpoly.cc kplot.cc kprog.cc krpn.cc kseries.cc ksolve.cc ksubst.cc ksym2poly.cc kthreaded.cc kusual.cc kvecteur.cc memmgr.h monomial.h myostream.h poly.h static_lexer.h static_lexer_.h usual.h`

Local-only files [V]: `console.h k_csdk.h keypadc.h main.h menuGUI.h numos_periodic.h platform_stubs.cpp sys/rtc.h textGUI.h umap.h`

- **Size of the patch:** `a52832ed..01e44381` under `lib/giac` is 61 files, +6797/-480, licence headers included. The largest is `ksolve.cc` [V].
- **Local commits:** 69 commits since the import touch `lib/giac` [V]. `NUMOS_CHANGES.md` describes the changes by topic.
- **Local hunks:** 308 against the KhiCAS parent in shared files, licence headers removed, port changes made before the import included [V].

### 2.3 Build configuration differences

| Item | KhiCAS parent | NumOS | Mark |
|---|---|---|---|
| STL | `USTL`, `std` remapped to `ustl` | `#undef USTL`, toolchain STL | [V] `config.h` |
| Exceptions | not examined | `-fexceptions`, but `NO_STDEXCEPT` is defined, so `setsizeerr()` does nothing | [V] |
| Big integers | GMP replacement header | libtommath `1.3.0+git.416.652d70a` | [V] NumOS side |
| Flags | calculator builds (TICE and others) | `GIAC_KHICAS NO_GUI GIAC_GENERIC EMBEDDED USE_GMP_REPLACEMENTS UMAP DOUBLEVAL` | [V] |
| `GIAC_KHICAS` | | 0 occurrences in the bundled sources: the flag does nothing. The profile comes from which `k*` files are compiled | [V] by text search |
| Optimisation | not examined | firmware `-Os -frtti` (`tools/s31/build.py:271`), host `-O1` | [V] |
| Excluded files | | `kdisplay* k_* fx* ti* Xcas* Fl_* Graph* hist* test.cpp` | [V] |
| Allocation | | on the board, `GiacAlloc.cpp` overrides global `new/delete` for the whole firmware, PSRAM first | [V] |

Documentation drift [V]:
- The licence headers in modified files and several docs still name ESP32-S3.
- Stage 5 of the acceptance plan also names ESP32-S3, but the board is S31.

## 3. API compatibility matrix

The engine reaches Giac only from `src/math/giac/` [V]. It uses 162 distinct `giac::` names and reads `gen` internals directly: `.type` 487 times, `._VECTptr` 370, `._SYMBptr` 238, `._FRACptr` 101 [V].

| Area | KhiCAS head | Mainline 2.1.0 | Mark |
|---|---|---|---|
| Public headers | same file set; `gen.h`, `global.h`, `identificateur.h`, `usual.h` changed | many differ; desktop set | [V] diff |
| Context structure (`class global`) | 14 lines added to `global.h`, inside `USTL` | 59 members against 51 here. New: `_auto_assume_`, `_convert_rootof_`, `_parse_e_`, `_default_color_`, `_io_graph_`, `_show_axes_`, `_show_point_`, `_turtle_stack_`. None of ours are missing | [V] by member-name extraction |
| Expression type enum (`gen_types`) | same | identical | [V] for 2.1.0, 1.9.0, 1.4.9 |
| `gen` memory layout | payload first [NV for head] | **type/subtype first; ours is payload first** | [V] |
| Symbol handling | `I__IDNT` renamed `j__IDNT` in `identificateur.h` | static lexer tables regenerated | [V] / [NV] effect |
| Signatures: `solve`, `derive`, `subst`, `_simplify`, `ratnormal`, `eval`, `evalf_double` | not compared | textually identical | [V] for these only |
| Names the engine uses | | absent from 2.1.0 headers: `erfi`, `at_erfi`, and our `numos_*` additions | [V] text search; [NV] that it compiles |
| Error reporting | adds `gen_oom()`, a preallocated interrupt/out-of-memory error | still returns error values; whether it is compatible with our `NO_STDEXCEPT` paths is unknown | [V] / [NV] |
| Memory ownership | leak fixes; new allocator pool sizes | reference-counted `gen`, not audited | [V] / [NV] |
| Platform abstractions | TICE and GUI oriented | the text `KHICAS` still occurs (321 times), but the parent's `k*.cc` profile is not shipped as our file set | [V] counts; [NV] whether 2.1.0 can be built in our profile |

Transfer of our 308 local hunks, by `patch --dry-run -l`. This shows textual applicability, not correctness [V]:

| Target | Hunks that apply |
|---|---|
| KhiCAS head | 302 (98 %) |
| Mainline 1.4.9-57 | 217 (70 %) |
| Mainline 1.9.0-999 | 192 (62 %) |
| Mainline 2.1.0-7 | 188 (61 %) |

A further 2 hunks are in files with no upstream counterpart. A three-way merge of all 19 KhiCAS commits into our head gives **6 conflicts in 5 files**: `input_lexer.cc` 1, `kgausspol.cc` 2, `kgen.cc` 1, `kmodfactor.cc` 1, `kseries.cc` 1 [V]. It was not compiled.

## 4. Mathematical regression matrix

**Upstream behaviour was not run, so there is no measured bundled-against-upstream comparison.** I did not build downloaded code. The "bundled" column is observed; the upstream column comes from reading source.

Method [V]: a small probe linked against the host `libnumos_giac.a` (x86-64, `-O1`), calling raw Giac with `eval` level 1. This is not the application path: the engine adds real-root rewriting and checks on top.

| Area | Bundled, observed | Upstream (source reading) |
|---|---|---|
| Solve | `x^3-3x+2` gives `[-2,1]`; `sin(x)=1/2` gives `[pi/6,5pi/6]`; `x^5+x+1` gives `[-0.754877666247]`; 2x2 linear system correct | `solve.cc` differs widely; our exact real-root isolation and candidate checks do not exist upstream [NV] |
| Simplification | `(x^2-1)/(x-1)` gives `x+1`; `sqrt(2*sqrt(5)+10)` gives huge unreduced numbers (known) | 2.1.0 limits the cyclotomic order; `NUMOS_CHANGES.md` records that this alone did not end many cases |
| Differentiation | `x^x`, `asin(x)`, `surd(x,3)` correct | `derive.cc` differs; not evaluated |
| Integration | `x*e^x` correct; `int(1/x,-1,1)` gives `undef`; `int(x^(-1/3)/(x+5),0,8)` gives a `rootof` expression and "A root can be missing" | 28 local hunks in `kintg.cc`, 17 apply to 2.1.0 |
| Polynomials | `factor`, `quo`, `gcd`, `ifactor` correct on the samples | KhiCAS `e186f94` adds approximate-root factoring of degrees 1 to 3, accepted only after exact division: factor output and order may change |
| Complex | `(1+i)^10=32i`, `csolve(x^2+1)` gives `[i,-i]`; `(-8)^(1/3)` is the principal root | our `ext_factor` fixes are local; absence upstream [NV] |
| Special functions | `erf(1.0)` numeric; `Gamma(5)`, `Zeta(2.0)`, `Beta(2,3)`, `Ei(1.0)`, `Si(1.0)` come back unevaluated in this probe, possibly a probe artefact | not compared; check through the application |
| Domain restrictions | raw Giac: `asin(2)` complex, `ln(0)=-infinity`, `1/0=oo`, `sqrt(x^2)=abs(x)` | real-mode rules are NumOS code (`GiacRealRoots.inc`, `GiacRealDomain.inc`) |
| Numeric | `evalf(sqrt(2),30)` fails: "Longfloat library not available" | desktop upstream uses MPFR [NV] |

Existing host tests on the bundled engine [V]:

| Binary | Result | Time |
|---|---|---|
| `giac_contract_test` | 1144 checks, 0 failed | 18 s |
| `giac_service_test` | 22540 checks, 0 failed | 10 s |
| `giac_stage3_test` | 2537 checks, **16 failed**, matching the known list in `NUMOS_CHANGES.md` | 17 s |

This is the reference any backport or upgrade must reproduce. Mainline 2.1.0 also ships 87 `check/*.cas` scripts usable as a future comparison corpus [V].

## 5. Regression analysis

No usable mainline changelog exists: `NEWS` and `ChangeLog` stop around 2000 and `debian/changelog` says only "New upstream version" [V]. Upstream fixes between 1.4.9 and 2.1.0 therefore cannot be listed reliably [NV]. Removed or renamed functions and changed default simplification in mainline were not enumerated.

### The 19 KhiCAS commits since the parent

| Commits | Content | Verdict |
|---|---|---|
| `f4a540e` reads of freed memory | lexer part: **already fixed here** (`input_lexer.cc:4393`); parser `=>` rule: a dangling `c_str()` was still in our `input_parser.cc`; `push_back(front())` parts concern uSTL only | backport the parser line [V]; reachability through the UI [NV] |
| `eae2461` leaks | `new identificateur` never freed in `isolate_sinh/cosh/tanh` (`ksolve.cc` near 243-256) and in `kprog.cc`; `new polynome` never freed in `exact_div` (`kvecteur.cc` near 2694). Allocator parts are uSTL/TICE | backport the leaks [V] present in source; bytes lost on the board [NV] |
| `3e403f6` console and calculation fixes | (a) a negative reciprocal prints `-1` instead of `-1/(`, giving unbalanced text (`ksymbolic.cc`, then still in our code; 2.1.0 has it fixed); (b) guards against error values after an interrupt; (c) `series` condition `p.empty()`, which 2.1.0 also changed; (d) a change to boolean printing | backport (a). (a) was not reproduced with 11 probe inputs; see section 7. (b) belongs with cancellation. (c) we already guard around it. Skip (d) |
| `c5528bb` preallocated interrupt error | only matters once something sets `ctrl_c`; nothing does today | defer to a cancellation task |
| `f460a88` numeric results and printing | sprintf part is under `TICE`; the int threshold is equivalent for 32-bit `int`; the 16-bit digit modulus does not apply to libtommath with 28/60-bit digits. `iegcd(2^25,3)` and `smod(2^40,100003)` are correct here | not applicable [V] on host; [NV] on board |
| `de2207c` Laplace sign | inside `#ifdef TICE` | not applicable [V] |
| `8fed76e` TICE floats | TICE formatting | not applicable [NV, partly read] |
| `b18df23` malloc pool | TICE memory tuning; changes `gen.h`, `kgen.cc` | reject |
| `e186f94` hybrid factorisation | new behaviour, conflicts with our factoring guards | defer; possible help with "towers are not factored" [NV] |
| `3304574 4b582f2 8af37b3 527ee0b 5d72247 4eed1ed 73f3d0c 5579961` | `kdisplay.*` only, not compiled | not applicable [V] |
| `1c5c15c`, `a2b5beb` | identifier rename; GUI command registration | not needed |

### Known local bugs and upstream

| Local issue | Upstream status |
|---|---|
| `gentypeerr` reads freed memory | the parts of 2.1.0 `symbolic.cc` I read show the same pointer pattern, so probably not fixed [NV] |
| Empty series | 2.1.0 has `&& !p.empty()` [V]; our guards already cover the recorded crashes |
| `alg_lvar_f` | already taken from 2.1.0 [V] per `NUMOS_CHANGES.md` |
| 16 red stage-3 checks | unknown; needs an upstream build [NV] |

### Risks a mainline upgrade would add
- Fixes for crashes, hangs and false "complete" or "no solution" answers would have to be ported again: 120 of 308 hunks do not apply to 2.1.0 [V].
- Hunks that do apply may sit in code whose meaning changed [NV].
- Solver output form and order may change, and the engine parses the tree directly [NV].

## 6. Upgrade strategy

### Current footprint

From the firmware map file of the same commit [V]. Attribution by object path, approximate.

| Part | Giac | libtommath | `src/math/giac` |
|---|---|---|---|
| Flash code | 1,743,080 B | 19,458 B | 263,286 B |
| Flash read-only data | 331,512 B | | 30,693 B |
| Unwind tables (`.eh_frame`) | 184,136 B | | 33,404 B |
| Static RAM (data + bss) | 8,540 B | | |

Giac takes about 2.26 MB of flash. `firmware.bin` is 7,049,504 B in a 10,485,760 B application partition, leaving 3,436,256 B (33 %). Flash is 16 MB. Task stack is set to 64 KB. PSRAM size, heap peaks and calculation times on the real board are **not measured**: `tools/s31/README.md` says the firmware has not run on real hardware.

### Comparison

| | 1. Keep as is | 2. Full upgrade to 2.1.0 | 3. Selective backport | 4. Minimal local patch set |
|---|---|---|---|---|
| Effort | none | very large: new profile, at least 120 hunks to rework, re-verify everything | small: 3 localised changes | large, gradual |
| Flash | 2.26 MB Giac | unknown. Matching files have 263k lines against 120k (2.2x). Linear scaling would give about 5 MB and a 9.8 MB firmware, near the limit [NV, very rough] | change negligible [NV] | unchanged or slightly smaller [NV] |
| RAM | 8.5 KB static | unknown; larger context and tables [NV] | slightly fewer leaks [NV] | unchanged [NV] |
| Performance | baseline | unknown | unchanged [NV] | unknown |
| Compatibility risk | none new; known bugs stay | very high | low | medium |
| Maintenance | patch grows with each bug | new large merge, then the same patching | low, with a recorded upstream head to watch | lowest in the long run |

**Choice: strategy 3, with strategy 4 as a rule for new work.** Put new checks in `src/math/giac/` where possible, and record each Giac edit in `NUMOS_CHANGES.md`.

Rejected: full upgrade, because it is a port to a different profile with unmeasured size, unknown benefit and 39 % of local hunks not transferring. Also rejected: merging all 19 KhiCAS commits, because it brings in TICE memory tuning and new factoring behaviour for no proven gain.

**Revisit a full upgrade when** there is a concrete mathematical defect that 2.1.0 is shown to fix on a host build and that cannot be backported, and the board has measured flash, heap and time budgets.

## 7. Backports

Done on top of commit `8a51d172`; details and tests are in
[`lib/giac/NUMOS_CHANGES.md`](../lib/giac/NUMOS_CHANGES.md).

| Upstream | Taken | Result |
|---|---|---|
| `3e403f6` | reciprocal printing | [V] reproduced with directly built expressions (`-1x+1)`, `1/a/b`), then fixed |
| `eae2461` | leaks in `ksolve.cc`, `kvecteur.cc`, `kprog.cc` | [V] allocations grew on a host before the fix and are stable after it; [NV] bytes on the board |
| `f4a540e` | the `=>` rule in `input_parser.cc` | [V] AddressSanitizer reported the read before the fix; [NV] whether the calculator's input can produce `=>` |

The script and input/output corpus that were proposed to record the baseline were not made.

## 8. Migration risk register

| ID | Risk | Likelihood / impact | Check or mitigation |
|---|---|---|---|
| R1 | A backport changes solver or print output | low / high | the host test suites |
| R2 | The leak fix in `isolate_*` disturbs identifiers used by returned expressions or by the periodic wrapper | low / high | ASan, `giac_periodic_probe` |
| R3 | Host results hide board differences (`-Os` against `-O1`, 32-bit, software `long double`, 28-bit digits, PSRAM) | medium / high | run the corpus on the board once it works |
| R4 | A full upgrade overflows the 10 MB partition | unknown / blocking | link-size spike before any decision |
| R5 | A full upgrade silently brings back crashes or false "no solution" | high / high | every local fix needs its test green first |
| R6 | `gen` layout change breaks tables or raw casts (mainline is type first) | high on upgrade / high | ABI audit in stage 5 or 6 |
| R7 | The snapshot cannot be exactly reproduced (18 pre-import changes have no history) | certain / medium | keep the pinned KhiCAS commit |
| R8 | A running calculation cannot be stopped | present / medium | separate task with `c5528bb` and the `3e403f6` guards |
| R9 | `NO_STDEXCEPT` makes some upstream error paths silent after a backport | medium / medium | check each backported error path |

## 9. Limits of this assessment

The upstream side of section 4 comes from reading source; no upstream build was run. The decision
not to upgrade rests on that. A future upgrade needs a compiled upstream build, its behaviour on a
corpus of inputs, and size and board measurements.

Out of scope: cancellation of running calculations, the hybrid factorisation of `e186f94`, long
floats, moving Giac patches into the engine layer.

Sources:
- [Giac source directory](https://www-fourier.univ-grenoble-alpes.fr/~parisse/debian/dists/stable/main/source/)
- [KhiCAS ti-ce-giac](https://github.com/KhiCAS/ti-ce-giac)
