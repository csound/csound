/*
 csound_data_structures.c:

 Copyright (C) 2013 Steven Yi

 This file is part of Csound.

 The Csound Library is free software; you can redistribute it
 and/or modify it under the terms of the GNU Lesser General Public
 License as published by the Free Software Foundation; either
 version 2.1 of the License, or (at your option) any later version.

 Csound is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU Lesser General Public License for more details.

 You should have received a copy of the GNU Lesser General Public
 License along with Csound; if not, write to the Free Software
 Foundation, Inc., 31 Milk Street, #960789, Boston, MA, 02196, USA
 */
#include "csoundCore.h"
#include "csound_data_structures_internal.h"

/* FUNCTIONS FOR CONS_CELL */
CONS_CELL* cs_cons(CSOUND* csound, void* val, CONS_CELL* cons) {
    CONS_CELL* cell = csound->Malloc(csound, sizeof(CONS_CELL));
    cell->value = val;
    cell->next = cons;

    return cell;
}

CONS_CELL* cs_cons_append(CONS_CELL* cons1, CONS_CELL* cons2) {
    if (cons1 == NULL) return cons2;
    if (cons2 == NULL) return cons1;

    CONS_CELL* c = cons1;

    while (c->next != NULL) c = c->next;

    c->next = cons2;

    return cons1;
}

int32_t cs_cons_length(CONS_CELL* head) {
    CONS_CELL* current = head;
    int32_t count = 0;
    while (current != NULL) {
      count++;
      current = current->next;
    }
    return count;
}

void cs_cons_free(CSOUND* csound, CONS_CELL* head) {
    CONS_CELL *current, *next;

    if (head == NULL) return;

    current = head;

    while (current != NULL) {
      next = current->next;
      csound->Free(csound, current);
      current = next;
    }
}


void cs_cons_free_complete(CSOUND* csound, CONS_CELL* head) {

    CONS_CELL *current, *next;

    if (head == NULL) return;

    current = head;

    while (current != NULL) {
      next = current->next;
      csound->Free(csound, current->value);
      csound->Free(csound, current);
      current = next;
    }
}

/* FUNCTION FOR HASH SET */

CS_HASH_TABLE* cs_hash_table_create(CSOUND* csound) {
    CS_HASH_TABLE* table =
      (CS_HASH_TABLE*) csound->Calloc(csound, sizeof(CS_HASH_TABLE));
    table->count = 0;
    table->table_size = 64;
    table->buckets = csound->Calloc(csound,
                                  sizeof(CS_HASH_TABLE_ITEM*) * table->table_size);

    return table;
}

/* Each new bucket receives nodes from one old bucket on doubling.
   Keep their chain order and all item/key addresses. */
static int32_t cs_hash_table_grow(CSOUND *csound, CS_HASH_TABLE *table)
{
    int32_t oldSize = table->table_size;
    if (table->count < oldSize - oldSize / 4)
        return 1;
    if (UNLIKELY(oldSize > INT32_MAX / 2))
        return 0;
    int32_t newSize = oldSize * 2;
    CS_HASH_TABLE_ITEM **oldBuckets = table->buckets;
    if (UNLIKELY((size_t)newSize > SIZE_MAX / sizeof(*oldBuckets)))
        return 0;
    CS_HASH_TABLE_ITEM **buckets =
        csound->Calloc(csound, (size_t)newSize * sizeof(*buckets));
    if (UNLIKELY(buckets == NULL))
        return 0;
    for (int32_t i = 0; i < oldSize; i++) {
        CS_HASH_TABLE_ITEM **low = &buckets[i];
        CS_HASH_TABLE_ITEM **high = &buckets[i + oldSize];
        CS_HASH_TABLE_ITEM *item = oldBuckets[i];
        while (item != NULL) {
            if (cs_name_hash(item->key) % newSize == (uint32_t)i) {
                *low = item;
                low = &item->next;
            } else {
                *high = item;
                high = &item->next;
            }
            item = item->next;
        }
        *low = NULL;
        *high = NULL;
    }
    table->table_size = newSize;
    table->buckets = buckets;
    csound->Free(csound, oldBuckets);
    return 1;
}

static CS_HASH_TABLE_ITEM **cs_hash_table_find_link(CS_HASH_TABLE *table,
                                                   const char *key,
                                                   uint32_t hash)
{
    CS_HASH_TABLE_ITEM **link = &table->buckets[hash % table->table_size];
    while (*link != NULL && strcmp(key, (*link)->key) != 0)
        link = &(*link)->next;
    return link;
}

static CS_HASH_TABLE_ITEM *cs_hash_table_find(CS_HASH_TABLE *table,
                                             const char *key)
{
    return key != NULL ? *cs_hash_table_find_link(table, key, cs_name_hash(key))
                       : NULL;
}

void *cs_hash_table_get(CSOUND *csound, CS_HASH_TABLE *table, char *key)
{
    IGN(csound);
    CS_HASH_TABLE_ITEM *item = cs_hash_table_find(table, key);
    return item != NULL ? item->value : NULL;
}

char *cs_hash_table_get_key(CSOUND *csound, CS_HASH_TABLE *table, char *key)
{
    IGN(csound);
    CS_HASH_TABLE_ITEM *item = cs_hash_table_find(table, key);
    return item != NULL ? item->key : NULL;
}

static CS_HASH_TABLE_ITEM **cs_hash_table_insert_link(CSOUND *csound,
                                                     CS_HASH_TABLE *table,
                                                     const char *key,
                                                     uint32_t hash,
                                                     CS_HASH_TABLE_ITEM **link)
{
    int32_t oldSize = table->table_size;
    if (UNLIKELY(!cs_hash_table_grow(csound, table)))
        return NULL;
    return table->table_size == oldSize ? link
                                        : cs_hash_table_find_link(table, key, hash);
}

static char *cs_hash_table_put_value(CSOUND *csound, CS_HASH_TABLE *table,
                                     char *key, void *value)
{
    if (key == NULL)
        return NULL;
    uint32_t hash = cs_name_hash(key);
    CS_HASH_TABLE_ITEM **link = cs_hash_table_find_link(table, key, hash);
    if (*link != NULL) {
        (*link)->value = value;
        return (*link)->key;
    }

    char *copy = csoundStrdup(csound, key);
    if (UNLIKELY(copy == NULL))
        return NULL;
    CS_HASH_TABLE_ITEM *item = csound->Malloc(csound, sizeof(*item));
    if (UNLIKELY(item == NULL)) {
        csound->Free(csound, copy);
        return NULL;
    }
    link = cs_hash_table_insert_link(csound, table, key, hash, link);
    if (UNLIKELY(link == NULL)) {
        csound->Free(csound, item);
        csound->Free(csound, copy);
        return NULL;
    }
    item->key = copy;
    item->value = value;
    item->next = NULL;
    *link = item;
    table->count++;
    return copy;
}

void cs_hash_table_put(CSOUND *csound, CS_HASH_TABLE *table, char *key,
                       void *value)
{
    cs_hash_table_put_value(csound, table, key, value);
}

char *cs_hash_table_put_key(CSOUND *csound, CS_HASH_TABLE *table, char *key)
{
    return cs_hash_table_put_value(csound, table, key, NULL);
}

static char *cs_hash_table_remove_item(CSOUND *csound, CS_HASH_TABLE *table,
                                       const char *key)
{
    if (key == NULL)
        return NULL;
    CS_HASH_TABLE_ITEM **link = cs_hash_table_find_link(table, key, cs_name_hash(key));
    CS_HASH_TABLE_ITEM *item = *link;
    if (item == NULL)
        return NULL;
    char *stored = item->key;
    *link = item->next;
    table->count--;
    csound->Free(csound, item);
    return stored;
}

void cs_hash_table_remove(CSOUND *csound, CS_HASH_TABLE *table, char *key)
{
    cs_hash_table_remove_item(csound, table, key);
}

void cs_hash_table_remove_owned(CSOUND *csound, CS_HASH_TABLE *table,
                                const char *key)
{
    csound->Free(csound, cs_hash_table_remove_item(csound, table, key));
}

CONS_CELL* cs_hash_table_keys(CSOUND* csound, CS_HASH_TABLE* hashTable) {
    CONS_CELL* head = NULL;

    int32_t i = 0;

    for (i = 0; i < hashTable->table_size; i++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[i];

      while (item != NULL) {
        head = cs_cons(csound, item->key, head);
        item = item->next;
      }
    }
    return head;
}

CONS_CELL* cs_hash_table_values(CSOUND* csound, CS_HASH_TABLE* hashTable) {
    CONS_CELL* head = NULL;

    int32_t i = 0;

    for (i = 0; i < hashTable->table_size; i++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[i];

      while (item != NULL) {
        head = cs_cons(csound, item->value, head);
        item = item->next;
      }
    }
    return head;
}

void cs_hash_table_merge(CSOUND *csound, CS_HASH_TABLE *target,
                         CS_HASH_TABLE *source)
{
    if (target == source)
        return;
    for (int32_t i = 0; i < source->table_size; i++) {
        CS_HASH_TABLE_ITEM *item;
        while ((item = source->buckets[i]) != NULL) {
            uint32_t hash = cs_name_hash(item->key);
            CS_HASH_TABLE_ITEM **link = cs_hash_table_find_link(target, item->key, hash);
            CS_HASH_TABLE_ITEM *existing = *link;
            if (existing == NULL) {
                link = cs_hash_table_insert_link(csound, target, item->key, hash, link);
                if (UNLIKELY(link == NULL))
                    return;
            }

            source->buckets[i] = item->next;
            source->count--;
            if (existing != NULL) {
                existing->value = item->value;
                if (existing->key != item->key)
                    csound->Free(csound, item->key);
                csound->Free(csound, item);
            } else {
                item->next = NULL;
                *link = item;
                target->count++;
            }
        }
    }
}

void cs_hash_table_free(CSOUND* csound, CS_HASH_TABLE* hashTable) {
    int32_t i;

    for (i = 0; i < hashTable->table_size; i++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[i];

      while(item != NULL) {
        CS_HASH_TABLE_ITEM* next = item->next;
        csound->Free(csound, item->key);
        csound->Free(csound, item);
        item = next;
      }
    }
    csound->Free(csound, hashTable->buckets);
    csound->Free(csound, hashTable);
}

void cs_hash_table_mfree_complete(CSOUND* csound, CS_HASH_TABLE* hashTable) {

    int32_t i;

    for (i = 0; i < hashTable->table_size; i++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[i];

      while(item != NULL) {
        CS_HASH_TABLE_ITEM* next = item->next;
        csound->Free(csound, item->key);
        csound->Free(csound, item->value);
        csound->Free(csound, item);
        item = next;
      }
    }
    csound->Free(csound, hashTable->buckets);
    csound->Free(csound, hashTable);
}

void cs_hash_table_free_complete(CSOUND* csound, CS_HASH_TABLE* hashTable) {

    int32_t i;

    for (i = 0; i < hashTable->table_size; i++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[i];

      while(item != NULL) {
        CS_HASH_TABLE_ITEM* next = item->next;
        csound->Free(csound, item->key);

        /* NOTE: This needs to be free, not csound->Free.
           To use csoundFree on keys, use cs_hash_table_free_complete
           TODO: Check if this is even necessary anymore... */
        free(item->value);
        csound->Free(csound, item);
        item = next;
      }
    }
    csound->Free(csound, hashTable->buckets);
    csound->Free(csound, hashTable);
}

char *cs_inverse_hash_get(CSOUND* csound, CS_HASH_TABLE* hashTable, int32_t n)
{
    int32_t k;
    IGN(csound);
    for (k=0; k<hashTable->table_size;k++) {
      CS_HASH_TABLE_ITEM* item = hashTable->buckets[k];
      while (item) {
        if (n==*(int*)item->value) return item->key;
        item = item->next;
      }
    }
    return "";
}
