# Csound 7.1.0 beta release notes

## Upgrading hosts and opcode plugins from 7.0

Leave compatible plugins in their existing 7.0 directories. Csound 7.1
searches the same system and user paths, including
`~/.local/lib/csound/7.0/plugins64` on Linux,
`~/Library/csound/7.0/plugins64` on macOS and
`%LOCALAPPDATA%\csound\7.0\plugins64` on Windows for double-precision builds.
If you installed plugins in a `7.1` directory while testing an earlier beta,
move them back to the corresponding `7.0` directory. An explicit
`CS_USER_PLUGINDIR` still overrides the default user path.

On Linux, hosts linked to `libcsound64.so.7.0` or `libcsound.so.7.0`
continue to load the 7.1 engine. On macOS, the framework keeps its
`Versions/7.0` directory. On both platforms existing 7.0 hosts and plugins
can use the upgrade without rebuilding when architecture, precision and
dependencies match.

On Windows, 7.0.0 hosts and plugins that import `csound64.dll` or `csound.dll`
must relink against `csound7_64.lib` or `csound7.lib`, respectively. Runtime
loaders must request the corresponding new DLL name. Plugins using only the
Csound function table can continue to load. Keep Csound 6 and 7 in separate
installation directories. [Windows upgrade instructions](../BUILD.md#windows-library-names)

Plugins built with 7.1 headers require a 7.1 or later 7.x engine. The
[compatibility policy](../docs/ABI_API_COMPATIBILITY.md#installed-libraries-and-plugin-directories)
lists the paths for both sample precisions and the version fields for each platform.

## Python bindings

Use `ctcsound.CSOUNDMSG_INFO` to identify informational messages such as the
version banner and performance statistics.
