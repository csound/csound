#ifndef CSOUND_DATA_STRUCTURES_INTERNAL_H
#define CSOUND_DATA_STRUCTURES_INTERNAL_H

#include <stdint.h>
#include "csound_data_structures.h"

static inline uint32_t cs_name_hash(const char *name)
{
    uint32_t hash = UINT32_C(2166136261);
    for (; *name != '\0'; ++name)
        hash = (hash ^ (unsigned char)*name) * UINT32_C(16777619);
    return hash;
}

/* Release the table's key when the caller owns it. */
void cs_hash_table_remove_owned(CSOUND *csound, CS_HASH_TABLE *table,
                                const char *key);

#endif
