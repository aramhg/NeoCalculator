# Giac/KhiCAS provenance and NumOS changes

This directory is a modified vendored snapshot of Giac/KhiCAS. It is not
upstream Giac 1.9.0, as the former `library.json` value suggested. Embedded
metadata in `src/config.h` reports Giac 1.4.9 (`VERSION` is `1.4.9-57`).

## Best-established upstream

The closest public source located by this audit is the KhiCAS
`ti-ce-giac` repository at commit
`8d24f392f3edcb4fbf44b11325e92ca37edee470` (2026-02-24, "revert to giac
printing for double"). At NumOS import commit `a52832ed` (2026-04-09), 144
paths were shared with that snapshot and 126 were byte-identical. Eighteen
shared files already differed and nine compatibility files had no counterpart.
Compared by content, ignoring line endings, 128 are identical and 16 differ:
`memmgr.h` and `myostream.h` of the eighteen differ only in line endings
(recounted 2026-12-30). The public snapshot is therefore the strongest reproducible
baseline found, not a claim of exact archive identity.

The precise download URL, original archive checksum, and authorship/date of
the 18 pre-import changes are not recoverable from this repository's history.
Those facts remain explicitly unresolved; no version or author was guessed.

Giac and these modifications are distributed under GPL-3.0-or-later. The
complete GPLv3 text is at [`../../LICENSE-SOFTWARE`](../../LICENSE-SOFTWARE).
Modified upstream files carry a short notice referring here. Files added for
the port carry an equivalent added-file notice.

## File classification

Compared with the baseline above, these 18 shared files were already modified
when the full tree entered NumOS on 2026-04-09:

`config.h`, `debug.h`, `first.h`, `gen.h`, `giacPCH.h`, `global.h`,
`gmp_replacements.h`, `identificateur.h`, `input_lexer.cc`, `kgen.cc`,
`kglobal.cc`, `kidentificateur.cc`, `kifactor.cc`, `kmaple.cc`, `memmgr.h`,
`monomial.h`, `myostream.h`, and `poly.h`.

These 17 shared files were byte-identical at import and first acquired
functional NumOS differences after import:

`input_lexer.h`, `input_parser.cc`, `kgausspol.cc`, `kintg.cc`, `kintgab.cc`,
`kmisc.cc`, `kmodfactor.cc`, `kmodpoly.cc`, `kplot.cc`, `kprog.cc`, `krpn.cc`,
`kseries.cc`, `ksolve.cc`, `ksubst.cc`, `kthreaded.cc`, `kusual.cc`, and
`usual.h`.

Eight of the 18 already-divergent files were also changed again after import:

`first.h`, `gen.h`, `global.h`, `input_lexer.cc`, `kgen.cc`, `kglobal.cc`,
`kidentificateur.cc`, and `kmaple.cc`.

These nine port/integration files have no path in the `ti-ce-giac` snapshot:

`console.h`, `k_csdk.h`, `keypadc.h`, `main.h`, `menuGUI.h`,
`platform_stubs.cpp`, `sys/rtc.h`, `textGUI.h`, and `umap.h`.

"Local-only" here means absent from `ti-ce-giac`; it is not an authorship
claim. Five shims (`console.h`, `k_csdk.h`, `main.h`, `menuGUI.h`, and
`textGUI.h`) implement interfaces also exposed by the sibling KhiCAS
`ti-ce` front end. They are not byte copies of those files, but their API
names and compatibility purpose derive from that integration surface. The
other four are NumOS-side platform/build shims. All nine are treated
conservatively as GPL-3.0-or-later integration code.

The classifications describe functional differences before the uniform 2026
licensing notices were added. They are disjoint by state at import: 18
already-divergent shared files, 17 shared files that first diverged later,
and nine paths absent from `ti-ce-giac`. The eight-file list above records
later work inside the first category and therefore is intentionally not a
fourth disjoint category.

Generated `input_lexer.cc` and `input_parser.cc` are authoritative vendored
build inputs here and contain NumOS changes. Their referenced
`input_lexer.ll` and `input_parser.yy` inputs are absent both from this vendor
snapshot and from the identified `ti-ce-giac` baseline; this repository has
no Flex/Bison regeneration workflow for them. Replacing either generated
file from another source would require reapplying both the port changes and
the top-of-file modification notice. The `.bak` files are unmodified
baseline artifacts and are not used as regeneration inputs.

## Change history reconstructed from Git

TUTOR-ENGINE-02A closeout (2026-09-14): in the fractional-power solver's
auxiliary-variable loop, `ksolve.cc` constructs the generated `c__N` directly
as an `identificateur` instead of parsing its name. Parsing interned every
new name in the permanent lexer symbol table; `purgenoassume` removed its
context assumption but could not release that interned identifier. Repeated
ordinary radical solves retained 164 PSRAM bytes per call on the WROOM
candidate (157 requested C++ bytes / four allocations in the host probe).
The change keeps the same counter, identifier spelling, equations, assumptions
and cleanup; it changes ownership only. No counter/context reset is used.
`tests/host/giac_radical_lifetime.cpp` detects the old repeated growth, and the
closeout report records the physical failure, correction and retest. No
upstream code or language resources were imported for this correction.

TUTOR-ENGINE-01 (2026-09-10, local candidate): `kgen.cc` now obtains the
complex display flag through `offsetof(ref_complex,re)` and the actual
`display` field. Subtracting one `int` from `re` read padding on LLP64,
where the reference count is 64 bits; repeated native exact complex results
randomly printed polar syntax. The explicit field address is unchanged in
meaning on ESP32/WASM. No upstream code or language resources were imported.

| NumOS commit | Date | Relevant change |
| --- | --- | --- |
| `070630be` | 2026-04-07 | Initial Giac integration metadata and `umap.h`. |
| `a52832ed` | 2026-04-09 | Full vendored tree imported with port work already present. |
| `0aa2ef3b` | 2026-04-09 | First portability, plotting, program, substitution, and stub changes. |
| `d5399b1a` | 2026-04-09 | ESP32 compile port and build integration. |
| `ad5cdb3e` | 2026-04-10 | `kgen.cc` factor-related changes. |
| `13f5aaca` | 2026-04-10 | Lexer, global/program, and platform-stub changes. |
| `3b04f2aa` | 2026-04-11 | Algebra, calculus, factorization, series, and solve porting. |
| `b479e79d` | 2026-04-12 | Infinity/constants and limits/series work. |
| `321aac87` | 2026-04-12 | Geometry/limits work and LibTomMath integration. |
| `f4157aa0` | 2026-04-12 | Further series/limit handling. |
| `a39a887b` | 2026-04-14 | Final main port pass: value representation, parser, integration, infinity, RPN, and solve changes. |
| `43296361` | 2026-07-13 | Native build seam and `extra_script.py`. |
| `36cb67eb` | 2026-07-24 | SDL2/WebAssembly integration. |

The functional changes fall into five broad groups: ESP32/native portability
and stubs; `DOUBLEVAL`/pointer representation; lexer/parser treatment of
infinity; symbolic limits, integration, summation, solve, and factorization;
and PlatformIO/native build integration. Consult `git show <commit> --
lib/giac` for the authoritative patch at each step.

## Reproducing the comparison

```sh
git clone https://github.com/KhiCAS/ti-ce-giac.git
git -C ti-ce-giac checkout 8d24f392f3edcb4fbf44b11325e92ca37edee470
git diff --no-index -- ti-ce-giac lib/giac/src
git log --follow -- lib/giac/src/<file>
```

Directory-wide diffs include upstream files intentionally omitted from the
embedded subset. Compare shared paths or blob hashes when reproducing the
126-of-144 import result.

## TUTOR-ENGINE-02C: exact trig constants and degree conversions

The pinned `kusual.cc` static `cst_two_pi`, `cst_pi_over_2` and
`cst_inv_pi` owned values referenced the dynamically initialized `cst_pi`
in another translation unit. In the tested native link order, the first two
were initialized from zero: `acos(1/2)` became `-pi/6`, and periodic solve
lost full-turn terms. Build those three values directly from the existing
function-local `_IDNT_pi()` identifier, avoiding cross-TU initialization order.

The same embedded branch retained alias-layout casts for `rad2deg_e` and
`deg2rad_e`, including raw function addresses. The direct public DEG solve
probe crashed. Replace just those two references with owned symbolic products,
matching the already-established owned-value portability correction in this
vendor snapshot. No solve algorithm or tutor answer injection is added.

Reproducer: `tests/host/tutor_trig_probe.cpp`; pre/post evidence under ignored
`out/tutor-engine-02c/representation-*.log`. Post-fix public and adapter paths
agree on pi/3 for acos(1/2), 60 in DEG; all-period public solutions contain the
appropriate 2*pi/360 or pi/180 terms. GPL-3.0-or-later provenance is unchanged.

## TUTOR-ENGINE-03A: scoped periodic parameter provenance

`numos_periodic_solve` wraps the existing public `_solve` entry. Only during
that call, the three real sine/cosine/tangent isolation producers report the
fresh identifier that they construct as their integer parameter. The wrapper
quotes it before use (without assigning or purging user values) and restores
the prior quoted-variable list and both legacy global solve counters on every
exit, including C++ unwinding. A near-overflow counter declines the request.
Ordinary unwrapped Giac operations have no observer and retain their behavior.

The integer domain comes from these specific producers' all-solution formulas,
not the spelling `n_N`: this port has no typed integer annotation on the returned
identifier. No solve algorithm, inverse value, period, or branch construction
is changed. NumOS admits only one real sin/cos/tan with a nonconstant affine
argument and an authored, domain-safe rational constant target, then checks
that every output is affine in the recorded parameter. Parity/non-affine or
unobserved parameter output declines complete conversion.

The wrapper is serialized by the existing GiacEngine call guard, not a new
context or a thread-safe vendor API. `all_trig_sol`, angle and complex flags
are scoped separately by the engine. `tests/host/giac_periodic_probe.cpp` and
`tests/host/periodic_results_checks.cpp` cover the producer, collisions,
restoration, complete branch conversion and exact set comparison. No external
source was imported; GPL-3.0-or-later provenance is unchanged.

## Assumptions are not the value of a name (`kusual.cc`)

A definite integral assumes its variable to be between the bounds. The lookup of
names that end in `_s`, `_d` and the like took that assumption for the value, so the
integral by `x_s` was a text with `assume[[`. Vectors of subtype `_ASSUME__VECT` are
left alone there.

## Trigonometric values of rational multiples of pi (`ksubst.cc`, `ksym2poly.cc`, `kgen.cc`)

`simplify()` did not end for `pi*sin(pi/7)` or the slope of sin at 10 degrees. The
exponentials left `i` or a square root beside a root of unity of another order, and
joining these number fields has no practical bound.

- `ksubst.cc`, `cossinexp2rootof()`: all such values, `i` and square roots of integers
  are written in one cyclotomic field. Square roots use Gauss sums, tan has a sum
  without division. The order is at most 10000 and the degree at most 250 (at
  480 the stack grew to 50 KB on the host, the board has 64). Above
  smaller degrees with a division (24), another root (4) or a nested root (8),
  `simplify_parts()` simplifies the terms of the sum, the argument of a function and the
  factors without a division or another root alone, not those that have a nested root (`simplify(sqrt(2*sqrt(5)+10))` has numbers of 50 digits). These degrees were measured:
  larger ones bring calculations without an end back. A result that would keep `rootof`
  is not used. For large orders `tsimplify_noexpln()` is skipped, it needs powers with
  exponents in the thousands.
- `ksubst.cc`, `simplify()`: for large orders half angles are not tried, nothing below brings
  them back. A result of these new steps that is more than twice as large as the input is
  not used: `(x-cos(6*pi/13))^4` stays as it is.
- `ksym2poly.cc`, `alg_lvar_f()`: taken over from Giac 2.1.0 (`sym2poly.cc`, GPL-3.0-or-later),
  with `_prod` for `_product`. The arguments of `rootof` were calculated with, `pi/[1,0]`
  became infinity and pi was lost as a variable.
- `kgen.cc`, `symgcd()`: above degree 16 the common divisor of the content is taken, and
  not a larger one from `egcd()` over an algebraic extension. Any common divisor is
  correct there, fractions may stay less reduced.

Giac 2.1.0 also limits the order in `cossinexp2rootof()`. That alone still did not end for many
of these values and lost forms like `sin(cos(pi/7)-cos(2*pi/7)+cos(3*pi/7))=sin(1/2)`, so it is
not used.

Known limit: with another root R, `R*sin(t)^2+R*cos(t)^2-R+x` keeps its terms and is not `x`.

Tests: `slopesInDegreesEnd()` and `rootsOfUnityEnd()` in `tests/s31/giac_service_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## Roots far from 0 (`ksolve.cc`)

`solve` checked its candidates with a fixed residual (1e-6) in doubles, and `proot` stops at
fixed limits made for roots near 1. True roots far from 0 were dropped: `e^x=10^20`.

- `numos_proot()`: when `proot` does not give all roots of a polynomial, they are improved
  together (Aberth) from circles given by the sizes of the coefficients. If roots can still be
  missing, "switching to approx. solutions" is logged, and the answer is not called complete.
  A complex pair closer to the axis than 1e-12 is not taken for real roots.
- `numos_algebraic_value()`: with only whole numbers and roots inside, a residual is calculated
  to 256 and 512 bits; that of a root falls with the precision.
- `numos_box`, `numos_bounds`: any other residual is compared with its rounding. Every part of
  the equation gets the bounds of its real and imaginary part, from the error of the root and
  of each step. So `sqrt(u)=-1` has no root where u is only rounding, and `x^3-sqrt(2)*x=10^12`
  keeps its complex roots. Where a denominator can be 0 the point is no root; of a function of
  x with rational coefficients this is decided by the common divisor. In real mode a part
  outside of its domain excludes the point.
- The rule of these checks: a candidate is dropped in silence only when it is proven to be no
  root. One that is dropped or kept because of rounding logs the text above, so the answer is
  not called complete. `judge()` decides a point from domains, poles and `factors()` (a product
  where only powers of one polynomial can be 0) before the residual is looked at.
- The roots that `numos_proot()` returns are improved by up to 3 steps of Newton. One that may
  still be off by more than 4e-12 of its size is reported as possibly missing.
- An odd root of a part round 0 has a known size; `exp(c*ln(y))`, the form the solver makes of
  such a root, is read as `y^c` where y may be 0.
- `recursive_normal()` is not asked to divide by a root of pi or of a logarithm
  (`numos_heavy()`, `numos_divides()`): it can go on without end,
  `(pi*x-8)/(x+10^6*sqrt(x)-9)=10^6` was refused after 17 s.
- Where the exact equation had only roots that are none and the search finds nothing, the
  answer is empty, not undef: `sqrt(sqrt(x))=sqrt(sqrt(-11))` was refused.
- At the end of a domain a root is proven only if the equation is exactly 0 there
  (`zero_at_end()`, exact roots only).
- A residual of exact numbers that falls by 2^12, but not by 2^64, from 256 to 512 bits (as
  under a fifth root) is a root only if the bounds agree, and then not proven.
- Complex mode: an even root of a part on both sides of 0 is not real, so the bounds say
  nothing there. Taken as real it showed false real roots and refuted true ones.
- The exact values of a candidate know `i` and the square root of a negative number in
  complex mode, and are taken from the unevaluated substitution: `eval()` gives 0 for
  `sqrt(sqrt(2)*10^17-1-sqrt(2)*10^17)`. So `sqrt(x-sqrt(2)*10^20)=i*sqrt(3)` shows its root.
- `numos_abs_root()`: the sign of g in `abs(g)` comes from the same bounds, not from `evalf`,
  which gives `abs(x+3*sqrt(x)-8*10^13)=-1/1000` two roots.
- `numos_accurate()`: a root whose `evalf` is wrong, as `sqrt(10^30+1)-10^15`, becomes a number.

Known limits: a residual below 1e-6 is still accepted, unless a denominator or a domain
excludes the point: `x+10^(-6)*sqrt(x)=0` has a false root. `2^(x+1)-10^30` over its own square
still has a false root. The elimination of several fractional powers can give no candidate at
all for a root, as for `(x-sqrt(3))^(1/3)+((x-sqrt(3))*(x^5+2*sqrt(2)*x+99*10^12))^(1/3)=0`.

## Complex roots of equations with two terms (`ksolve.cc`)

`x^5+x=0` had only the root 0 in complex mode: for `a*x^(m+n)+b*x^m` the shortcut of
`solve_cleaned()` takes a linear factor as one n-th root of `-b/a`, and took the factor x.
That factor is skipped now.

## Real roots of polynomials with rational coefficients (`kcsturm.cc`, `csturm.h`, `ksolve.cc`)

`solve` rounded the coefficients before it looked for the roots, so `x^3-3x+2=-10^(-20)` got two
roots that do not exist. In real mode `numos_real_roots()` now isolates the roots in whole
numbers by the method of Vincent, Akritas and Strzebonski.

- The method follows `VAS_positive_roots` of `csturm.cc`, (C) B. Parisse, Institut Fourier, with
  credits to A. G. Akritas and S. Kehagias, GPL-3.0-or-later; read in KhiCAS for Casio 1.4.9-57
  (`zcsturm.cc`, 2022-04-27) and Giac 2.1.0 (`csturm.cc`, 2026-12-15). Written anew for NumOS:
  bounds in bits instead of doubles, precision relative to the root, no recursion, a limit on the
  work, and an unresolved interval is a failure.
- After a failure `numos_proot()` answers, and the answer is not called complete.
- The same function corrects quadratics whose square root was rounded, and composite polynomials
  where the sign of a-sqrt(b) was lost.
- Complex mode is unchanged: two close roots can still be wrong there.

Tests of both parts: `tests/s31/giac_stage3_test.cpp`.

## Candidates with pi or e, and radicands on the cut of a root (`ksolve.cc`)

- Roots of equations with fractional powers that hold pi or e were not tested at all:
  `sqrt(x-pi*10^15)=i*sqrt(3)` showed one in real mode, `1/sqrt(x-e*10)=i/sqrt(3)` one that is
  none. `numos_refuted()` now drops those where the bounds prove that the equation is not 0 or
  not defined, and only where there is one candidate and `x` is under roots and
  powers alone.
- A candidate where `eval()` gives `oo`, as for `1/sqrt(x-sqrt(2)*10)=-i/2` in complex mode,
  was dropped in silence and the answer was "no solution". It is now tested like the others.
- In complex mode a rounded root of `x^3+e*x^2+10^6=-3` leaves the radicand of
  `sqrt(x^3+e*x^2+10^6)=i*sqrt(3)` on either side of the cut of the root. Such a root was
  dropped. If the equation can be 0 with the radicand taken as negative, it is shown, and the
  answer is not complete. Nothing is dropped as proven by this test.

Tests: groups `untestedRoots` and `rootsOnTheCut` in `tests/s31/giac_stage3_test.cpp`.

## Real odd roots of negative numbers

For reals `b^(p/q)` with an odd `q` is the real root also of a negative `b`. The engine hands
Giac `surd()` for it (`src/math/giac/GiacRealRoots.inc`); these places in Giac did not treat
`surd`/`NTHROOT` as the real root:

- `ksolve.cc`, `lvarfracpow()`: a `surd` inside a `surd` was not replaced by its own auxiliary
  unknown, and `surd(surd(x,3)+1,5)=2` had "no solution".
- `kalg_ext.cc`, `sturmsign()`: an odd root of a name was taken as positive, so
  `abs(x^(1/3)+1)` lost its `abs` and `sign(x^(1/3))` was 1.
- `kgen.cc`, `symb_abs()`: `abs(NTHROOT(n,b))` with an odd `n` is `NTHROOT(n,abs(b))`.
- `kseries.cc`: limits and series replace `surd` by a principal power. Where the radicand is
  negative at the point it is first written as `-surd(-b,n)` (`numos_mirror_surds()`).
- `kintg.cc`: `surd2pow()` no longer logs its replacement, the text was taken for an error.

Tests: group `odd roots of negative numbers` in `tests/s31/giac_stage3_test.cpp`, `calculus` in
`tests/s31/giac_service_test.cpp`, `oddRoots` in `tests/s31/giac_contract_test.cpp`.
## Equations that ended the program in the solver (`ksym2poly.cc`, `kgausspol.cc`, `ksolve.cc`)

Three causes, all in equations with fractional powers of a polynomial `u` with pi, e or roots
of numbers in it. Each is refused now with an error, so that no answer says "no solution".
The factorizations and the elimination behind them are not repaired. `setsizeerr()` does
nothing under `NO_STDEXCEPT`, therefore `std::runtime_error` is thrown directly.

- `factor()` over an algebraic extension with pi inside builds expressions whose leaves are
  its own polynomials, and `gcd()` of two of them goes to `rationalgcd()`. They have no
  variables there, became polynomials of no variable, and adding one to another read through a
  null pointer: `sqrt(u)-u^(1/3)=0` with `u=x^2+100*sqrt(pi)`. `rationalgcd()` refuses such
  arguments. A returned error value was taken for the gcd, and `factor()` did not end.
- `factor()` can also leave terms without exponents in a polynomial of 3 variables;
  `degree()` in `mulpoly()` read them through a null pointer: `sqrt(u)+abs(u)=0` with
  `u=sqrt(2)*x^3-pi*x+e`. `mulpoly()` refuses them.
- `solve_fracpow()` called itself through `gsolve()` until the stack was full, about 2000
  levels: `u^(3/2)-x^3-sqrt(2)*x-1=0` with `u=x^3-sqrt(2)*x-1`. It stops after 16.

Tests: `gcdOfInternalForm()` in `tests/s31/giac_contract_test.cpp`.

### Extensions with parameters (`kgausspol.cc`, `kalg_ext.cc`)

- In complex mode `ext_factor()` added i to the extension of `sqrt(pi)`. `common_EXT()` has no
  names for the parameters there, and `r2sym()` read past its empty variable list:
  `x^2-sqrt(pi)=0` ended the program. For real coefficients `ext_factor()` now returns the
  real factors, and the formula gives the complex roots. Factors over i are not split.
- `common_EXT()` with parameters in only one of the two extensions raises an error before
  that read: `u^(1/4)-u^(1/3)=0` with `u=x^2+sqrt(pi)*x+sqrt(2)`, and
  `x^2-(1+i)*sqrt(pi)=0`.
- A term without exponents met in `Add_gen()` raises an error, as in `mulpoly()`.

Tests: `rootsBesideParameters()` in `tests/s31/giac_service_test.cpp`, `solveStillCrashes()`
in `tests/s31/giac_stage3_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## factor() over roots and i (`kgausspol.cc`)

`ext_factor()` replaces `i` by the root of `x^2+1` and merges it with the extensions of the other
coefficients into one field.

- `common_EXT()` rewrites a minimal polynomial that is shared as an element of the new field.
  Handed to it again it was overwritten by the generator, and `i` became `a/6`:
  `factor(x^2+sqrt(2)*x+i)` was a factorization of another polynomial, and `solve` in complex
  mode said "no solution". `numos_minpoly()` passes the minimal polynomial inside instead.
- A coefficient met before the last extension was merged stayed outside the common field, so
  `factor(x^2+i*x+sqrt(2)/3)` was 0. The merging runs twice.

Test: `factorWithI()` in `tests/s31/giac_contract_test.cpp`. GPL-3.0-or-later provenance is
unchanged.

## factor() never returns another polynomial (`ksym2poly.cc`, `kgausspol.cc`)

- `r2sym()` chooses between the two roots of a quadratic by their values. A `sqrt(2)` left
  beside the parameters was taken for a parameter, and the first root was returned:
  `factor(x^2-sqrt(pi+1)*x-sqrt(2)*sqrt(pi))` had `+sqrt(2)*sqrt(pi)`, and `solve` found no
  root. Such numbers are evaluated now.
- `ext_factor()` merges an extension of numbers before the other coefficients, so
  `factor(sqrt(3)*(x+1)*(x+i))` is not 0. With parameters in the extension the old order is
  kept.
- `numos_ext_factor()`: with roots of two parameters, as `sqrt(ln(2))` and `sqrt(pi)`, factors
  are lost. A rest of degree 1 or 2 is divided out and kept, otherwise the polynomial is kept whole.
- `numos_differs()`: the result of `factor()` over roots is compared with the input at three
  points; where it differs, the input is returned.

Not covered: these towers are still not factored.
Test: `factorNeverChanges()` in
`tests/s31/giac_contract_test.cpp`. GPL-3.0-or-later provenance is unchanged.

## Further crashes (`ksym2poly.cc`, `kalg_ext.cc`, `kvecteur.cc`)

- `common_algext()` went on after a number beside the extensions and read it as one:
  `simplify(abs(((-8/27)^(3/2))^(-1/2)))`.
- `polynome2vecteur()` wrote outside its vector for a remainder of too high a degree; it
  reports a failure now: `simplify((cos(pi/10)+pi)^4)` stays unsimplified.
- `proot_real1()` made its identity with `midn()`, which is a 1x1 error over
  `LIST_SIZE_LIMIT` entries, from degree 29 on:
  `solve((x^(1/3)+1)^(-1/7)+x^2=4)` in complex mode. No root of it is proven still.
- `_partfrac()` returns its input where the fractions differ from it, as `factor()` does.

- `symb_abs()` (`kgen.cc`, real mode) returned the argument for the root of a negative constant:
  `abs(sqrt(1-pi))` was `sqrt(1-pi)`, and the repaired `abs(((-8/27)^(3/2))^(-1/2))` a complex
  number.

Tests: `crashesBecomeAnswers()` in `tests/s31/giac_contract_test.cpp`. GPL-3.0-or-later
provenance is unchanged.

## Denesting in `^(1/2)` (`kgen.cc`, `kusual.cc`)

`pow()` had its own copy of the denesting of `sqrt(a+b*sqrt(c))`, without the case of a
negative radicand: `(sqrt(3)-2)^(1/2)` was `i*(sqrt(2)+sqrt(6))/2`. Both use
`numos_denest_sqrt()` now. Test: `negativeNestedRoots()` in `tests/s31/giac_contract_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## Multiple roots beside two parameter roots (`ksolve.cc`, `kgausspol.cc`, `kalg_ext.cc`)

Where the factorization over roots such as `sqrt(pi)` and `sqrt(ln(2))` fails, `solve` finds
the roots of the coefficients as numbers.

- `numos_proot()`: a double root came as a conjugate pair and was dropped in real mode, or as
  two wrong values, and the answer was complete. With roots closer to each other than 1000
  times their rounding error (`numos_close_roots()`) the answer is partial. The values are
  not joined: a mean of two different roots was a number that is no root.
- `numos_ext_factor()`: where factors are lost, `solve` keeps the polynomial whole, so that
  equations with two terms per factor keep their roots and "no solution". Elsewhere it stays
  an error: `partfrac()` of a polynomial left whole ran for minutes.
- `common_EXT()`: a factorization inside a factorization with parameters is refused:
  `partfrac(1/((x-sqrt(pi))*(x^2-sqrt(2))))` ran out of control and ended the program.

Test: `multipleRootsBesideParameters()` in `tests/s31/giac_contract_test.cpp`.

## A name read as a function in `solve` (`ksolve.cc`)

`lvarfracpow()` and `in_solve()` read the function of every variable found, also of a name such
as `x`: stray memory, and a segfault once in some hundred runs. Test: `rootsBesideNames()` in
`tests/s31/giac_contract_test.cpp` runs both places. The crash depends on the memory layout, so
that test passes without the guard too; `nameIsNoRoot()` there makes it certain for
`lvarfracpow()`.

## The factor check and `rootof()` (`ksym2poly.cc`, `ksolve.cc`)

`numos_differs()` counts a difference only where it is far above the rounding error of the
terms, and where the root of a `rootof()` evaluates to a root (`numos_terms()`); else the
product is kept. It refused the factorization of a linear expression for which `proot` gave no
root, and `solve` went on without end. `solve` says that a root can be missing where the
elimination finds nothing with irrational constants. Test: `rootsAfterElimination()` in
`tests/s31/giac_contract_test.cpp`.

In `solve`, `ext_factor()` merges the extensions in the old order (`kgausspol.cc`): in the new
one a complex nested radical did not end. Tests: `complexNestedRadical()`,
`shiftedRadicalQa()`.

- `ksolve.cc`, solve: a form made to test a root that has a decimal which the equation did not have
  refutes nothing. `recursive_normal()` made one of `sqrt(500000000001^2*pi^2)`, its terms
  cancelled, and a root was dropped. In `GiacEngine.cpp`, "no solution" after dropped `rootof()`
  candidates is not called complete. Test: `rootsNotToBeDenied()` in
  `tests/s31/giac_contract_test.cpp`.

## Values whose parts exceed DBL_MAX (`kgen.cc`, `gen.h`, `ksubst.cc`, `kusual.cc`, `kifactor.cc`, `gmp_replacements.h`)

`sqrt(10^400+1)/10^200` is 1 but was shown as `oo`: a part had no double.

- `kgen.cc`, `gen.h`: `numos_evalf(g)` is `evalf` in which a value that came out as 0,
  infinity, undefined or subnormal is calculated again as `m*2^e` (sums, differences,
  products, quotients, powers, roots, `ln`, negation, complex numbers). One hook in
  `gen::evalf`, active only under `numos_evalf()`: with these values in every `evalf` the
  simplifier factored over algebraic extensions, `(22+pi+10^401)*sqrt(sqrt(3))/5` took 5 s
  in place of 5 ms. Sums whose terms cancel over 12 bits are left alone, results below
  `DBL_MIN/256` become 0, more than 4 nested repairs stop (each level doubled the time).
- `ksubst.cc`, `branch_evalf()`: uses `numos_evalf()`. For `3*ln(10)*(ln(7*10^399)+6)` it
  was nan, and `int(nan)` ended in a crash.
- `kusual.cc`, `zint2simpldoublpos()`: a square that `pfacprem()` found with doubles is
  dropped when the number has no double. `(10^309+1)^(1/3)` crashed.
- `gmp_replacements.h`: `mpz_get_d()` takes 1024 bits, not 1023: `10^308` has 1024.
- `kifactor.cc`, `pfacprem()`: from 2^1023 on no square is looked for, as before the
  change above. Else `sqrt(27*10^313-5)/sqrt(25)` became a decimal and lost its root.
- `numos_lost` counts the parts that left the range. After one, a sum, product, quotient,
  power or root which cannot be calculated again is undefined, not the number that doubles
  gave: `10^400*sin(10^-400)+1` was 1. A function keeps its value: `cos(10^-400)` is 1.
- `src/math/giac/GiacEngine.cpp` uses these functions for approximations and real numbers.

Known limits:

- Giac chooses the sign of some roots with doubles (`r2sym()` in `ksym2poly.cc`), and
  `simplify()` gave `-sqrt(10^400+3)/sqrt(29)` a positive result. The value compared there,
  `theta^2-(a+b)`, cancels 199 digits, so it is not repaired in Giac. Instead
  `simplifiedSafely()` in `GiacEngine.cpp` compares both forms with `numos_evalf()` where its
  `measure()` has no number, and keeps the input form if they differ: such a result is not
  simplified. With a free name, `(-sqrt(10^400+3)/sqrt(29))*x`, the sign is still lost.
- Some calculations with such numbers take about 30 s in `simplify()`, where they crashed
  before. Giac cannot be interrupted.
- `1.5*10^400/10^399` is "too large", `e^1000/(10^400+1)` has no approximation.
- A sum keeps its value beside a term that is below the range for certain, as
  `1+2*e^(-1000)`: `numos_vanishes()` bounds its size through products, quotients, powers,
  roots, `abs`, `exp`, `cosh`, `sin`, `cos` and `atan`. A term is left out when its
  bound is 100 bits below the largest of the others. `realNumber()` of such a value is 0.
  `x*e^(-1000)` and `e^(-1000)` have no decimal, nor has a list with such an entry.
- `ksolve.cc` drops a root whose residual overflows: `sqrt(x^2+10^308)=x+1` has no root
  in the answer, nor with any constant from about 10^155. `GiacEngine.cpp` does not call
  such a result complete.
- Giac 2.1.0 has the same `evalf_FRAC()` and no fix for this.

Tests: `longFractions()` in `tests/s31/giac_service_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## The eighth of a turn in degrees (`kusual.cc`)

`sqrt()` writes `sqrt(a+a*sin(u))` as `sqrt(2a)*|cos(u/2-pi/4)|`, and `atan()` writes
`atan((1+tan(u))/(1-tan(u)))` as `atan(tan(pi/4+u))`. Both took `pi/4` in radians also in
degrees: `sqrt(1+sin(20))` was 1.39596 in place of 1.15846. `numos_eighth_turn()` gives it
in the unit of the angle mode. Radians are unchanged.

Known and not changed here: in degrees Giac also mixes units when it goes between complex
exponentials, hyperbolic functions, logarithms and `sin`/`cos`: `cosh(i*sqrt(2))`,
`re(e^(i*sqrt(2)))`, `re((-2)^sqrt(2))` and `im(ln(1+i))` are wrong. Its commands
`acos2atan`, `shift_phase` and `ataninv2atan`, which the calculator does not call, add
`pi/2` in radians too.

Tests: `halfAngleInDegrees()` in `tests/s31/giac_stage3_test.cpp` and `eighthTurns()` in
`tests/s31/giac_service_test.cpp`. GPL-3.0-or-later provenance is unchanged.

## Truncating an empty series (`kseries.cc`)

`ptruncate()` read the first term of a series that had none: its test was "truncation is
on, or the series is empty". A series is empty when its terms cancel to exactly 0, and
its square or higher power ended the program with a null pointer: `limit((floor(x)-1)^2,
x,1,1)`, and in radians `simplify()`, `int()` and `solve()` of
`sqrt(1-1/(1+atan((1+x)/(1-x))^2))`. Giac 2.1.0 has the same repair; 1.4.9 does not.

Test: `emptySeries()` in `tests/s31/giac_contract_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## A logarithm of an empty series (`kseries.cc`)

The argument of `ln()` can cancel to exactly 0 beside the point: `floor(x)-1` right of 1,
`floor(1/x)` at infinity. The `ln` branch of `series__SPOL1()` then read and erased the first
term of an empty series, and the program ended. The expansion now fails, so `limit()` and
`series()` give an error or stay undefined. Two places took such a failure for a value:

- `mrv_lead_term()` rewrote a `ln` with the series of its argument when only the coefficient
  was tested; the failed series `1*w^undef` passed. `series(ln(ln(floor(x)-1)),x=1,3,1)`
  gave only the order term.
- `sparse_poly12gen_expand()` did `return false`, which is the number 0, when a coefficient
  had no expansion: `series(exp(x)*ln(floor(1/x)),x=+infinity,3)` was 0. It is an error now.

Two more reads of a first term that need not exist are guarded: `pdiv()` when the division
is exact, and the two-sided analytic branch of `in_limit()` when the series cancels to 0.

Not changed: `limit()` of a product of `exp(-x)` and such a logarithm is still 0.

Tests: `logOfEmptySeries()` and `failedExpansion()` in `tests/s31/giac_stage3_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## `im(ln(f))` in degrees and grads (`kgen.cc`)

`reim()` and `im()` took `im(ln(f))` from `arg(f)`, which answers in the angle unit. For a
symbolic `f` it returned `180*(1.0-sign(f))*3.14...*0.5/pi`: 180 in place of pi for `f<0`,
and floats on which `simplify(sqrt(ln(x)^2/(ln(x)^2+1)))` did not end. `numos_ln_im()` gives
radians: `(1-sign(f))*pi/2` for a form that is real for real names, with the rules of `arg()`
for a product and a rational power. Radians and `arg()` are unchanged.

Not changed, and still in the angle unit with floats: `arg()` of a symbolic value, and
`im(ln(f))` for any other `f`, such as `sqrt(x)-1`, `ln(x)` or a complex one.

Tests: `argumentOfLogInDegrees()` in `tests/s31/giac_stage3_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## No `undef` from `simplify()` for a defined input (`ksubst.cc`)

`tsimplify()` can give `undef` for a form that has a value, for example
`abs(ln(pi*x)+1)`. `_simplify()` then returns its input, one element or side at a time for a
list or an equation. An input that itself has `undef`, or that divides by (or takes `ln` of) a
subexpression that simplifies to 0, keeps `undef`; so does an interrupted calculation.
Which forms are simplified, and how, is unchanged. The input returned is the evaluated one,
so a wrong value of the evaluator, such as `abs(ln(ln(x))+1)` for a symbolic `x`, shows.

Tests: `simplifyKeepsDefinedInput()` in `tests/s31/giac_stage3_test.cpp`.
GPL-3.0-or-later provenance is unchanged.

## Near conjugates of algebraic numbers (`ksym2poly.cc`)

`minimal_polynomial()` returned the first root of the minimal polynomial within 1e-6 of the
number. The conjugates of `10^7*sqrt(2)+sqrt(3)` differ by 2.4e-7, so `factor()` and `normal()`
gave `+sqrt(3)` for `x-sqrt(2)*10^7-sqrt(3)`, and `x^2=sqrt(2)*10^12+sqrt(3)` had "no solution".
Of several near roots one is now chosen with an accurate value of the number
(`numos_ext_value()`, the generator refined in whole numbers); of two equal doubles of a
quadratic the sign of `2*a*v+b` tells which; otherwise none is taken and `r2sym()` writes the
number through the generator.

## Roots that were lost or false in `solve` (`ksolve.cc`)

- `numos_algebraic_value()` knows `pi` and `e^n` (in whole numbers, `numos_constant()`), `i` also
  in real mode, fractions of roots and powers up to 2000. `1/sqrt(x-e*10^15)=i/sqrt(3)` showed a
  root, the radicand `e*10^15-3-e*10^15` being lost in doubles.
- The residual of an exact candidate is calculated with more bits the longer its numbers are:
  `sqrt(x^2+10^(401/2))=x+1` had "no solution".
- With `i` in the equation a root computed without imaginary part is, only if it would be
  refuted, tried again with a width there: `-10^6-1.4e-12*i` of `x^3+10^6*x^2+i*sqrt(2)=0`.
- `numos_refuted()` is off while the equation solved is the one with fractions for rounded
  numbers.

Tests: groups `nearConjugates`, `rootsBesideTheRealAxis`, `constantsThatCancel` and
`rootsOfHugeResiduals` in `tests/s31/giac_stage3_test.cpp`.

## Odd roots: poles, one-sided limits, lost roots (`kintg.cc`, `kseries.cc`, `ksolve.cc`)

- `surd(0,-n)` is unsigned infinity, it was 0. Not inside `_integrate` (`numos_in_area`): the
  antiderivatives have `x*surd(x,-n)`, which goes to 0, and with an infinite value there `limit()`
  did not always end.
- `numos_jump_in_degrees()`: `limit()` refuses degrees. The jumps of an antiderivative inside the
  range are taken in radians with the angles converted. If that fails too the area up to infinity
  is left unchecked, as it was.
- `numos_odd_root_area()` does two things only: a pole leaves no area (undefined, or infinity
  where it has one sign), and a single power of one root is integrated piece by piece with
  `-surd(-u,n)`. All other integrals go the usual way. A pole is only what
  the exact leading term `c*t^m*abs(ln(t))^k` says (`numos_end()`): m<-1, or m=-1 and k>=-1.
  `int(x^(-4/3),x,0,1)` was -3; `x^(-20/21)` and `x^(-6/7)*ln(x)^2` have an area. Where the term is
  not known a simple zero of a smooth denominator still counts (`numos_crossed_pole()`), all else
  goes the usual way. No decision from the growth of the function.
- `numos_principal_root_area()`: the same for a pole inside an area up to infinity with complex
  values on, `int(x^(1/3)/(x-5)^2,x,0,inf)` was -0.2.
- `numos_degree_limit()`: in degrees a limit with odd roots and angles is taken in radians, with the
  angles converted. `sin(x)/surd(x,3)` was 0 at 0 only because `surd(0,-3)` was 0.
- A jump of the antiderivative is subtracted where the range descends, `int(1/(x-2)^2,x,inf,0)`.
- With an infinite end the singular points are not searched in a long antiderivative with
  `abs()`, `sign()` or a root, where the search does not end.
- `limit()` beside a zero of a radicand: `numos_leading_limit()` answers from the exact leading term
  (`numos_leading()`: coefficient and order of sums, products and powers; no answer where terms
  cancel). Else the principal powers are used as before; only if they
  give no infinite limit the roots are written for each side (`numos_mirror_surds()`). No sign is
  taken from values beside the point, and an infinite limit without a proof stays as it was.
- Inside `_integrate` none of this is used: an antiderivative has its roots as
  principal powers on both sides.
- `find_singularities()` sees the zero of a radicand: `surd(x,-3)` has no denominator.
- An integral up to infinity was not checked for points inside, infinity counting as a second
  name, and under the assumption of an infinite end `solve` found none:
  `int(x^(-2),x,-infinity,infinity)` was 0.
- Complex `solve` of a polynomial of degree 8 to 59: the proven real roots replace those of
  `proot` where they differ.
- `numos_divisor_zero()`: a number at which a divisor of the equation is 0 is no root,
  `(x^2-3/pi)*(x+e^10)/sqrt(x^2-3/pi)=0`. Only for exact candidates.
- Exact equations whose coefficients were rounded inside `solve` are no longer called complete
  and keep their roots: a factorization that ends in decimals is not used;
  `numos_quadratic()` takes the roots of such a quadratic as q/a and c/q; a composite polynomial
  is rebuilt from the equation; `numos_shift()` moves roots that are close together and far from 0
  beside 0 before the coefficients become doubles, `(x-10000)*(x-10001)*(x-10002)+pi/100`.

## A limit over an odd root of a quotient of roots (`kseries.cc`, `in_limit`)

`limit(1/surd(surd(x,2)/surd(x+4,3),3),x,0,-1)` and two forms like it did not end: the limits of
the two sides call each other. Where substitution does not give the limit, an odd root whose
radicand has a root and is divided by a root is an error now, in real mode only. This also
refuses such limits that could be found. The causes are not repaired.
Test: `limitOfNestedRootsEnds()` in `tests/s31/giac_stage3_test.cpp`.

## Claims of `solve()` that are taken back (`src/math/giac/GiacSolveDoubts.inc`)

The equation as written is checked in long doubles. An answer is refused (not "no solution",
"all values" or a root) where a constant of it can be 0, where a root does not fit it or
makes a divisor vanish, and where nothing can be said about `f^g` with a constant `f` that is
not positive. It is not called complete where `f` holds the unknown, where a polynomial has
more sign changes than roots found, or where its powers are over the range of a double. A
root at which an exact divisor is 0 is dropped. These checks do not repair Giac: many of
these equations are refused now although their answer is known.

## A quadratic over two roots (`kgausspol.cc`, `numos_ext_factor`)

In complex mode `x^2+sqrt(101)*x+sqrt(3)=0` ended in `vector::reserve` inside the resultant of
`algfactor()`. In `solve` a quadratic is now kept whole there, and the formula gives its
roots. Test: `quadraticOverTwoRoots()` in `tests/s31/giac_stage3_test.cpp`.

## Known limitations at the end of stage 3

`giac_stage3_test` stays red in these 16 checks. None of them is a "complete" or "no solution"
that is false.

- A wrong root in an answer that is shown as partial (10): numbers that only look like roots,
  from the numeric search: `sin(x)/x=1`, `(e^x-1)/x=1`, `x/ln(x+1)=1`, `(1-cos(x))/x^2=1/2`,
  `sin(x)^2=1+10^-20`; a pole taken as a root, `x/tan(x)=0`; `2^x=2^(x+1)` in degrees; two
  systems with a divisor that is 0 at the answer; and
  `int(abs(x)^(3/2)/(1+x^4),x,-infinity,infinity)`, which gives no value (about 1.70).
- A zero that `simplify()` does not see (4): `sqrt(x+1)*(sin(2*pi/9)^2+cos(2*pi/9)^2)-sqrt(x+1)`
  and the same with `pi/7`; `x*(tan(u)-sin(u)/cos(u))` for `u=2*pi/17` and `7*pi/45`.
- No end (2): `simplify()` of `x*(tan(5*pi/18)+sqrt(2))/(sin(7*pi/36)-sqrt(3))` and of
  `x*(tan(13*pi/36)+1)/(cos(pi/9)-sqrt(3))`.

Also open, outside these checks:

- The refusals of `GiacSolveDoubts.inc` are cautious: a constant that only nearly cancels,
  such as `sqrt(10^20+1)-10^10`, is taken for one that can be 0.
- Its sign count of a polynomial runs in `long double`, which the board does in software; a
  degree near 30 with many turning points was not timed there.
- `limit()` of an odd root of a quotient of roots is still slow or does not end for two long
  forms, and the guard refuses some such limits at infinity that could be found.
- `int(x^(-1/3)/(x+5),x,0,8)` gives `-infinity` (true 0.797).
- `int(3*surd(x,3)/(x+5),x,-2,1)` does not end.
- `x*ln(4)=2*x*ln(2)+1` is refused, although it has no solution.
- A calculation inside Giac cannot be cancelled.

## Roots of a shifted polynomial (`ksolve.cc`)

`numos_shift()` keeps roots far from 0 that rounding lost, but not all of them: three cubics
with roots near 10^10 and 10^12 ended as "no solution" or with one root, both as complete.
An answer for which a shift was used is never complete now, and never "no solution": the
engine refuses that one. Test: `rootsOfAShiftedPolynomial()` in
`tests/s31/giac_stage3_test.cpp`.

## Error messages after an exception (`ksymbolic.cc`)

`symbolic::eval()` and `evalf()` left `last_evaled_argptr` pointing at an argument that the
unwinding of an exception destroyed, and the next `gentypeerr()` printed it (a read of
freed memory, `solve_fracpow()` -> `derive()`). A scope object restores it and the function
name on every exit. Test: `errorStateAfterAnException()` in
`tests/s31/giac_contract_test.cpp`.

## -2^31 divided by -1 (`kgen.cc`, `kvecteur.cc`, `ksym2poly.cc`)

With real values `solve()` ended in SIGFPE on `x^2+S = 3*x+S`,
`S = sqrt(sin(pi/5)+sqrt(cos(pi/7)))`: the elimination of `minimal_polynomial()` divided
-2^31 by -1, which traps on x86 (the board does not trap, but gets a wrong quotient and
remainder). `operator%` answers 0 for a divisor -1 and `operator-` makes a long integer of
-(-2^31). `minimal_polynomial()` also gives up where its elimination met that division: its
closed form made this solve take 50 s, without it 3 s. Tests: `smallestIntByMinusOne()` in
`tests/s31/giac_contract_test.cpp`, `sameCoefficientOnBothSides()` in
`tests/s31/giac_stage3_test.cpp`.

Known limitation, not fixed: `x*6*asin(1/2) = pi*x+1` and `x*4*atan(1)/pi = x+1` list a
division by zero as a root of an answer that is not complete.

Known limitation, not fixed: with real and with complex values
`x^2+sqrt(2*sin(pi/5)+2*sqrt(cos(pi/7)))/sqrt(2) = 3*x+sqrt(sin(pi/5)+sqrt(cos(pi/7)))`
does not end.

## KhiCAS fork after the import (checked 2026-12-30)

The head of `ti-ce-giac` was `a2b5beb011fc03f22feff2ff9fb052f2d03281fe` (2026-12-01),
19 commits after the parent. Giac was not upgraded, neither to it nor to mainline 2.1.0;
the comparison is in [`docs/GIAC_UPSTREAM_ASSESSMENT.md`](../../docs/GIAC_UPSTREAM_ASSESSMENT.md).
`GIAC_KHICAS`, which the builds define, occurs nowhere in the bundled sources and does nothing:
the profile comes from which `k*` files are compiled.

## Backports from the KhiCAS fork

- `3e403f61130c5085c557d988e4f8b2039d267890`, reciprocal printing only (`ksymbolic.cc`):
  `1/(-(x+1))` printed as `-1x+1)`, and `1/(a/b)` and `b*1/(a/b)` without their brackets.
  Test: `reciprocalPrints()` in `tests/s31/giac_contract_test.cpp`.
- `eae2461f10671e23ced8a1cef69c3723bc6326ac`, three leaks only (`ksolve.cc`, `kvecteur.cc`,
  `kprog.cc`): the period parameters of `isolate_sinh/cosh/tanh`, the quotient of
  `exact_div()`, the new names of `replace_keywords()`. Its allocator changes are for uSTL and
  the TI calculator. Test: `tests/host/giac_leak_lifetime.cpp`.
- `f4a540e1e979fe816cf87b2adc80a0eaaeed9d59`, parser part only (`input_parser.cc`; there is
  no `.yy` here): the rule `expr => name` read the name through a pointer into a destroyed
  string. Its lexer fix was already here. Test: `tests/host/giac_store_unit.cpp`, built with
  AddressSanitizer.
