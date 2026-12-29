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
shared files already contained differences and nine compatibility files had
no counterpart. The public snapshot is therefore the strongest reproducible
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
