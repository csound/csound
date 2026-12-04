# Numeric types in Csound 7

Use `cs_float` for samples, opcode arguments, and values passed to the Csound
API. Use `cs_double` for calculations that normally need double precision.
Include `csound.h` in hosts or `csdl.h` in plugins; both expose these types.
Standalone code can include `csound_types.h`.

`MYFLT` remains a typedef alias for `cs_float` in Csound 7. Existing C and C++
code still compiles, and does not warn yet: the deprecation attributes for
`MYFLT` are present but currently disabled in `csound_types.h`, and are
intended to be re-enabled in a future release. Replace the type name with
`cs_float` to be ready for that; projects that treat warnings as errors
should migrate or allow deprecated declarations once the attributes return.
`MYFLT` is now a typedef, so do not test it with `#ifdef` or redefine it.

## Build options

| CMake options | `cs_float` | `cs_double` |
| --- | --- | --- |
| `USE_DOUBLE=ON`, `USE_FLOAT=OFF` (default) | `double` | `double` |
| `USE_DOUBLE=OFF`, `USE_FLOAT=OFF` | `float` | `double` |
| `USE_DOUBLE=OFF`, `USE_FLOAT=ON` | `float` | `float` |

`USE_FLOAT` and `USE_DOUBLE` cannot both be enabled. For single precision:

```sh
cmake -S . -B build -G Ninja -DUSE_DOUBLE=OFF -DUSE_FLOAT=ON
ninja -C build
```

For ESP32-P4 and ESP32-S3, `CSOUND_ESP32_TARGET` selects the chip's toolchain
and single-precision defaults. See the [ESP32 build guide](../platform/esp32/README.md).

The installed `float-version.h` records the build options. Hosts and plugins
must use the headers from the library they load. Changing precision changes
the ABI; rebuild hosts and plugins when changing it. `USE_FLOAT` also reduces
the precision and range of internal calculations and time values.

Plugins built with `USE_FLOAT` mark that ABI in `csoundModuleInfo()`.
The loader checks the supplied precision metadata before calling plugin
entry points.
`LINKAGE`, `FLINKAGE`, their built-in variants, and `modload.h` supply the
metadata. Hand-written `csoundModuleInfo()` functions must return
`CSOUND_MODULE_INFO` from `csdl.h`.

The default and mixed precision modes keep their old metadata values.
Native plugins must export `csoundModuleInfo()` and return a nonzero value
that passes the loader's version and precision checks. The loader rejects
missing or zero metadata before calling the plugin's entry points.
Partial metadata can skip sample-size or version checks, so always return
the full `CSOUND_MODULE_INFO` value.
Metadata without the `USE_FLOAT` flag still selects the 64-bit `cs_double`
ABI, so `USE_FLOAT` engines reject it. Rebuild plugins with the new headers
and matching options.
Older native loaders also reject plugins that carry the new `USE_FLOAT` flag.

## Fixed-width floating-point types

Reserve `cs_float32` (binary32) and `cs_float64` (binary64) for data whose
layout or interface requires the same width in every build. Non-sliding PVS
frames and PVOC files use `cs_float32`. ATS files use `cs_float64`.
Use the type required by an external library at its interface and convert
to Csound's build-selected types there. Bundled libraries keep their own
types.

Use `cs_float` and `cs_double` for DSP calculations and state. In full-float
builds such as ESP32, both use binary32. Use compensation to retain small
updates and scale intermediate values to keep them in range. For
fixed-point arithmetic, use an integer type and an explicit scale, for
example for phase or fractional sample positions.

C's usual promotion and floating-point literal rules still apply.

## Precision lint

The `Precision types` job in the `Lint` workflow reports explicit `float`
and `double` keywords in tracked C-family sources and headers, including
macros and inactive platform branches. It runs without a Csound build.
Each finding gives the file, line, and column. The scan omits bundled
third-party code and the declarations that define `cs_float32` and
`cs_float64`.
Review findings at fixed-width interfaces before changing their types.

With `python3-clang-19` installed on Ubuntu 24.04, run the same check locally.

```sh
/usr/bin/python3 scripts/check_precision_types.py
```

## Helper names and bindings

Use `CS_FLOAT2LONG`, `CS_FLOAT2LRND`, `CS_FLOAT2LONG64`, `CS_FLOAT2LRND64`,
`CS_FLOAT2UINT64`, `CS_FLOAT_INT_TYPE`, and `csoundUndenormalizeCsFloat`
in place of their `MYFLT` names. The old names remain aliases for CS7.
The existing platform limits on these helpers still apply.

`csoundGetSizeOfCsFloat()` and `csoundGetSizeOfCsDouble()` return the sizes
used by the loaded library. `csoundGetSizeOfMYFLT()` remains available.
The plugin API exposes `GetSizeOfCsFloat` and its old name `GetSizeOfMYFLT`
in the same function-pointer slot.

Python exposes `cs_float` and `cs_double` as ctypes types and keeps `MYFLT`
as an alias. The binding gets both sizes from the loaded library. The Java
wrapper keeps the `CsoundMYFLTArray` class name for source compatibility.

For C functions that write to a `cs_double` pointer, use `cs_modf` in place
of `modf` and `"%" CS_DOUBLE_SCAN` in scanf formats. These select the matching
single- or double-precision function or format.
