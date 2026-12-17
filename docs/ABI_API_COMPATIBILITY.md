# API and ABI compatibility

Preserve supported host and plugin interfaces within a released major version,
including Csound 7.x. API compatibility keeps existing source code usable.
ABI compatibility keeps existing binaries working without a rebuild, on the
same platform and with matching [precision settings](numeric-types.md).

## Installed libraries and plugin directories

Keep the Linux library names, macOS framework paths and default plugin
directories shipped in 7.0.0 for the entire 7.x series. The compatibility
identifier `7.0` stays fixed when the release advances to 7.1.0 or a later
minor or patch. Set the release
number and compatibility identifiers in [CsoundVersion.cmake](../cmake/CsoundVersion.cmake).

| Platform | Library identity throughout 7.x | Exact release |
| --- | --- | --- |
| Linux | ELF SONAME `libcsound64.so.7.0` (double) or `libcsound.so.7.0` (single) | The real library filename includes the release, e.g. `libcsound64.so.7.1.0`. Install the SONAME and linker symlinks. |
| macOS | `CsoundLib64.framework/Versions/7.0/CsoundLib64` or the single-precision `CsoundLib.framework/Versions/7.0/CsoundLib`. Keep the framework's top-level binary and `Versions/Current` links usable. | The Mach-O current version and framework bundle versions carry the release. Advance the Mach-O compatibility version when adding public interfaces, and retain it for implementation-only fixes. |
| Windows | Use `csound7_64.dll` or `csound7.dll` from 7.1 onward. The 7.0.0 DLL names overlapped with Csound 6. Existing clients importing those names need to relink or update their runtime lookup. | The DLL file and product versions carry `major.minor.patch.0`. See the [Windows upgrade instructions](../BUILD.md#windows-library-names). |

Linux system plugins stay in `csound/plugins64-7.0` or `csound/plugins-7.0`
under the library directory. macOS framework plugins stay in
`Versions/7.0/Resources/Opcodes64` or `Opcodes`. Windows installers keep
their existing `plugins64` or `plugins` directory. User plugins have the
following default paths.

| Platform | Double-precision samples | Single-precision samples |
| --- | --- | --- |
| Linux | `~/.local/lib/csound/7.0/plugins64` | `~/.local/lib/csound/7.0/plugins` |
| macOS | `~/Library/csound/7.0/plugins64` | `~/Library/csound/7.0/plugins` |
| Windows | `%LOCALAPPDATA%\csound\7.0\plugins64` | `%LOCALAPPDATA%\csound\7.0\plugin` |

Plugins continue to report the actual header major, minor and precision through
`csoundModuleInfo()`. A 7.0 plugin can run on 7.1 when its architecture,
precision and linked dependencies match. A plugin built with 7.1 headers
requires a host at 7.1 or later in the same major series. Build against the
oldest supported headers when shipping one plugin for several releases.

Use the exact release for package and SDK metadata. A prerelease package may
add a qualifier such as `-beta.1`. Keep Android JNI libraries and iOS static
XCFrameworks in their platform-native layouts.

When bumping the release, update `vcpkg.json` and regenerate the version
header used by direct Android NDK builds. From the repository root, run
`cmake -DCSOUND_VERSION_HEADER=platform/android/CsoundAndroid/jni/version.h -P cmake/CsoundVersion.cmake`.

Run `python3 tests/upgrade_7_0.py <staged-directory>` before a release.
Pass the Linux x86-64 library directory, the parent of the macOS framework,
or the Windows ARM64 `bin` directory. The test fetches a checksum-pinned
7.0.0 archive, or accepts a local copy with `--archive`. It runs the released
host on Linux and macOS and the relinked host on Windows. All three exercise
the released opcode plugin through the default user search path.

## Preserve public interfaces

- Keep existing public function names, exported symbols, parameter and return
  types, and calling conventions.
- Preserve public struct member types, order, alignment and size. Even adding
  a member at the end can break callers that allocate or embed the struct.
- Keep existing function-table entries at their current offsets. Preserve
  public enum values and flags that hosts or plugins pass across the interface.
- Respect documented ownership, lifetimes, units and return values. A change
  can break callers even when the binary layout stays the same.

## Extend the plugin function table through reserved slots

The public part of `CSOUND` in [csoundCore.h](../include/csoundCore.h) includes
reserved function-pointer slots. Add new entries at the start of the reserved
block and reduce the remaining reserve by the same number of slots. Keep the
table's total size and every existing entry's offset unchanged.

When the reserve runs out, make a compatibility decision before growing the
table. Plugins using a new entry must require a Csound version that provides it.

## Preserve the private CSOUND layout

`CSOUND` is opaque to hosts, but its public function table is part of the plugin
ABI. Its private data section also has ABI layout requirements. The
`__BUILDING_LIBCSOUND` guard controls visibility, not binary compatibility.
Rearranging private fields changes their offsets and breaks the ABI.

Within a released major version:

- Preserve every existing private field's type, size, alignment, order, and
  offset. Do not remove fields or insert new ones among them.
- Append new private fields only at the end of the entire private data
  section, after all existing fields. The end of a topic group is not the end
  of the struct.
- Keep the public function table's size fixed by using its reserved slots as
  described above. Growing it would shift the private section too.

Appending private fields to the engine-allocated `CSOUND` is permitted. This
does not relax the rule for public structs that callers allocate or embed.
Any change to an existing layout needs the compatibility decision described
below, even if all newly rebuilt code works.

## Check other implementation details

Static helpers and [private headers in H/](../H/README.md) can change when they
do not affect an ABI layout or a supported interface. Engine use alone does
not make a type private. For example, `INSDS` and `OPDS` are visible to plugins.

## Make compatibility decisions explicit

Before merging a break, explain the affected callers in the PR and obtain an
explicit maintainer decision on the target release and compatibility plan.
Prefer a new entry point, versioned type or compatibility wrapper when possible.

For interface or layout changes, compare exported symbols and relevant layouts
against the released version with the same build settings. Include existing
private `CSOUND` field offsets in that comparison. Running newly rebuilt hosts
or plugins does not prove that existing binaries still work.
