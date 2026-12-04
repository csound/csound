# Csound 7.01 beta release notes

## User opcode plugins

Csound 7.1 uses a new user plugin directory. It does not scan the 7.0 user
directory by default. For example, a double-precision macOS build searches
`~/Library/csound/7.1/plugins64` rather than
`~/Library/csound/7.0/plugins64`. On Linux, the matching paths are
`~/.local/lib/csound/7.1/plugins64` and
`~/.local/lib/csound/7.0/plugins64`.

Rebuild or install your plugins into the 7.1 directory. To keep using plugins
from the 7.0 directory, set `CS_USER_PLUGINDIR` to its absolute path before
starting Csound. This replaces the default 7.1 user directory for that run.
The loader checks each plugin's version and sample precision.
A compatible 7.0 plugin can load in 7.1, though its other linked libraries
must also be available.

The framework's `Versions/Current` link selects bundled plugins inside the
framework. It does not redirect these separate user plugin directories.
