/* Private orchestra optimizer pass selection. */
#pragma once

enum {
    /* Retained as a CLI/bitmask compatibility no-op; the old TREE pass was
       dead code after semantic lowering and has been removed. */
    CSOUND_OPT_LEGACY = 1 << 0,
    CSOUND_OPT_CONSTANT_FOLDING = 1 << 1,
    CSOUND_OPT_COPY_REMOVAL = 1 << 2,
    CSOUND_OPT_CSE = 1 << 3,
    CSOUND_OPT_UNUSED_TEMPORARY_REMOVAL = 1 << 4,
    CSOUND_OPT_AUDIO_MUL_ADD = 1 << 5,
    /* Passes that run without any --optimize option. */
    CSOUND_OPT_DEFAULT = CSOUND_OPT_LEGACY | CSOUND_OPT_COPY_REMOVAL
};
