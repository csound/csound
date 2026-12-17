/*
 * File:   csound_data_structures_test.c
 * Author: stevenyi
 *
 * Created on June 7, 2012, 4:03 PM
 */

#define __BUILDING_LIBCSOUND

#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>
#include "csoundCore.h"
#include "gtest/gtest.h"

extern "C" size_t csound_tracked_block_count(CSOUND *);

class CsoundDataStructuresTests : public ::testing::Test {
public:
  CsoundDataStructuresTests ()
  {   
  }

  virtual ~CsoundDataStructuresTests ()
  {
  }

  virtual void SetUp ()
  {
    csound = csoundCreate (NULL,NULL);
    csoundCreateMessageBuffer (csound, 0);
    csoundSetOption (csound, "--logfile=NULL");
  }

  virtual void TearDown ()
  {
    csoundDestroy (csound);
  }

  CSOUND* csound {nullptr};
};


TEST_F (CsoundDataStructuresTests, testCsCons)
{
  CONS_CELL* head = NULL;
  const char *a = "A", *b = "B", *c = "C";
    
  ASSERT_EQ (cs_cons_length(head), 0);

  head = cs_cons(csound, (void *) a, head);
  ASSERT_EQ (cs_cons_length(head), 1);
  ASSERT_STREQ ((char*)head->value, "A");
  ASSERT_EQ (head->value, a);

  head = cs_cons(csound, (void *) b, head);
  ASSERT_EQ (cs_cons_length(head), 2);
  ASSERT_STREQ ((char*)head->value, "B");
  ASSERT_EQ (head->value, b);
  ASSERT_EQ (head->next->value, a);
    
  head = cs_cons(csound, (void *) c, head);
  ASSERT_EQ (cs_cons_length(head), 3);
  ASSERT_STREQ ((char*)head->value, "C");
  ASSERT_EQ (head->value, c);
}

TEST_F (CsoundDataStructuresTests, testCsConsAppend)
{
  CONS_CELL *list1 = NULL, *list2 = NULL;
    
  list1 = cs_cons(csound, const_cast<char*>("a"), list1);
  list1 = cs_cons(csound, const_cast<char*>("b"), list1);
  list1 = cs_cons(csound, const_cast<char*>("c"), list1);

  list2 = cs_cons(csound, const_cast<char*>("d"), list2);
  list2 = cs_cons(csound, const_cast<char*>("e"), list2);
  list2 = cs_cons(csound, const_cast<char*>("f"), list2);
    
  ASSERT_EQ (cs_cons_length(list1), 3);
  ASSERT_EQ (cs_cons_length(list2), 3);
    
  list1 = cs_cons_append(list1, list2);
    
  ASSERT_EQ (cs_cons_length(list1), 6);
  ASSERT_EQ (cs_cons_length(list2), 3);
}

TEST_F (CsoundDataStructuresTests, HashTableStartsSmall)
{
  CS_HASH_TABLE* table = cs_hash_table_create(csound);

  EXPECT_LE(table->table_size, 64);
  EXPECT_EQ(table->count, 0);
}

TEST_F (CsoundDataStructuresTests, HashTableKeepsEntriesWhenItGrows)
{
  CS_HASH_TABLE* table = cs_hash_table_create(csound);
  const int initialCapacity = table->table_size;
  const int entryCount = initialCapacity * 2;
  std::vector<int> values(entryCount);
  char key[32];
  char *firstKey = nullptr;

  for (int index = 0; index < entryCount; index++) {
    values[index] = index;
    snprintf(key, sizeof(key), "key_%d", index);
    cs_hash_table_put(csound, table, key, &values[index]);
    if (index == 0)
      firstKey = cs_hash_table_get_key(csound, table, key);
  }

  ASSERT_NE(firstKey, nullptr);
  EXPECT_GT(table->table_size, initialCapacity);
  EXPECT_EQ(table->count, entryCount);
  for (int index = 0; index < entryCount; index++) {
    snprintf(key, sizeof(key), "key_%d", index);
    EXPECT_EQ(cs_hash_table_get(csound, table, key), &values[index]);
  }

  snprintf(key, sizeof(key), "key_%d", 0);
  cs_hash_table_put(csound, table, key, &values[1]);
  EXPECT_EQ(table->count, entryCount);
  EXPECT_EQ(cs_hash_table_get(csound, table, key), &values[1]);
  EXPECT_EQ(cs_hash_table_get_key(csound, table, key), firstKey);

  cs_hash_table_remove(csound, table, firstKey);
  EXPECT_EQ(table->count, entryCount - 1);
  EXPECT_EQ(cs_hash_table_get(csound, table, key), nullptr);
  EXPECT_STREQ(firstKey, key);
  csound->Free(csound, firstKey);
  cs_hash_table_free(csound, table);
}

TEST_F(CsoundDataStructuresTests, FailedResizeLeavesOriginalBucketsIntact)
{
  CS_HASH_TABLE *table = cs_hash_table_create(csound);
  const int capacity = table->table_size;
  const int full = capacity / 4 * 3;
  char key[32];
  for (int i = 0; i < full; i++) {
    snprintf(key, sizeof(key), "voice_%d_gain", i);
    cs_hash_table_put_key(csound, table, key);
  }

  auto *buckets = table->buckets;
  char next[] = "voice_new_gain";
  const auto before = csound_tracked_block_count(csound);
  auto allocate = csound->Calloc;
  csound->Calloc = [](CSOUND *, size_t) -> void * { return nullptr; };
  EXPECT_EQ(cs_hash_table_put_key(csound, table, next), nullptr);
  csound->Calloc = allocate;

  EXPECT_EQ(csound_tracked_block_count(csound), before);
  EXPECT_EQ(table->count, full);
  EXPECT_EQ(table->table_size, capacity);
  EXPECT_EQ(table->buckets, buckets);
  for (int i = 0; i < full; i++) {
    snprintf(key, sizeof(key), "voice_%d_gain", i);
    EXPECT_STREQ(cs_hash_table_get_key(csound, table, key), key);
  }
  EXPECT_STREQ(cs_hash_table_put_key(csound, table, next), next);
  EXPECT_GT(table->table_size, capacity);
  cs_hash_table_free(csound, table);
}

TEST_F(CsoundDataStructuresTests, NamedInstrumentNumbersSurviveHashGrowth)
{
  constexpr int instrumentCount = 70;
  std::string orchestra;
  for (int i = instrumentCount; i > 0; i--)
    orchestra += "instr voice_" + std::to_string(i) + "\nendin\n";
  ASSERT_EQ(csoundCompileOrc(csound, orchestra.c_str(), 0), CSOUND_SUCCESS);

  auto *names = csound->engineState.instrumentNames;
  ASSERT_NE(names, nullptr);
  EXPECT_GT(names->table_size, 64);
  for (int i = 1; i <= instrumentCount; i++) {
    auto name = "voice_" + std::to_string(instrumentCount + 1 - i);
    const auto *entry = static_cast<INSTRNAME *>(cs_hash_table_get(csound, names, name.data()));
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry->instno, i);
    EXPECT_STREQ(cs_inverse_hash_get(csound, names, i), name.c_str());
  }
}

TEST_F(CsoundDataStructuresTests, DestroyGlobalVariableReleasesHashKey)
{
  if (csound->namedGlobals == nullptr)
    ASSERT_EQ(csoundCreateGlobalVariable(csound, "hash-test-setup", 1), CSOUND_SUCCESS);
  const auto before = csound_tracked_block_count(csound);
  ASSERT_EQ(csoundCreateGlobalVariable(csound, "hash-test", 1), CSOUND_SUCCESS);
  ASSERT_EQ(csoundDestroyGlobalVariable(csound, "hash-test"), CSOUND_SUCCESS);
  EXPECT_EQ(csound_tracked_block_count(csound), before);
}

TEST_F (CsoundDataStructuresTests, testCsHashTable)
{
  const char* testValue = "test";
  CS_HASH_TABLE* hashTable = cs_hash_table_create(csound);
    
  cs_hash_table_put(csound, hashTable, const_cast<char*>("a"),
                    const_cast<char*>("1"));
  cs_hash_table_put(csound, hashTable, const_cast<char*>("b"),
                    const_cast<char*>("2"));
  cs_hash_table_put(csound, hashTable, const_cast<char*>("c"),
                    const_cast<char*>("3"));
    
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("a")), "1");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("b")), "2");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("c")), "3");
    
  cs_hash_table_remove(csound, hashTable, const_cast<char*>("c"));
    
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("a")), "1");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("b")), "2");
  ASSERT_TRUE ((char*)cs_hash_table_get(csound, hashTable,
                                        const_cast<char*>("c")) == NULL);
    
  cs_hash_table_put(csound, hashTable, const_cast<char*>(testValue), NULL);
    
  ASSERT_STREQ ((char*)cs_hash_table_get_key(csound, hashTable,
                                             const_cast<char*>("test")), "test");
  ASSERT_TRUE (cs_hash_table_get_key(csound, hashTable,
                                     const_cast<char*>("test")) != testValue);
}

TEST_F (CsoundDataStructuresTests, testCsHasTableMerge)
{
  CS_HASH_TABLE* hashTable = cs_hash_table_create(csound);
  CS_HASH_TABLE* hashTable2 = cs_hash_table_create(csound);

  cs_hash_table_put(csound, hashTable, const_cast<char*>("a"),
                    const_cast<char*>("1"));
  cs_hash_table_put(csound, hashTable, const_cast<char*>("b"),
                    const_cast<char*>("2"));
  cs_hash_table_put(csound, hashTable, const_cast<char*>("c"),
                    const_cast<char*>("3"));

  cs_hash_table_put(csound, hashTable2, const_cast<char*>("b"),
                    const_cast<char*>("4"));
  cs_hash_table_put(csound, hashTable2, const_cast<char*>("c"),
                    const_cast<char*>("5"));
  cs_hash_table_put(csound, hashTable2, const_cast<char*>("d"),
                    const_cast<char*>("6"));  

  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("a")), "1");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("b")), "2");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("c")), "3");

  char shared[] = "b";
  char moved[] = "d";
  char *targetKey = cs_hash_table_get_key(csound, hashTable, shared);
  char *sourceKey = cs_hash_table_get_key(csound, hashTable2, moved);
  cs_hash_table_merge(csound, hashTable, hashTable2);
  EXPECT_EQ(hashTable->count, 4);
  EXPECT_EQ(hashTable2->count, 0);
  EXPECT_EQ(cs_hash_table_get_key(csound, hashTable, shared), targetKey);
  EXPECT_EQ(cs_hash_table_get_key(csound, hashTable, moved), sourceKey);
  EXPECT_EQ(cs_hash_table_get_key(csound, hashTable2, shared), nullptr);
  EXPECT_EQ(cs_hash_table_get_key(csound, hashTable2, moved), nullptr);
  EXPECT_STREQ(cs_hash_table_put_key(csound, hashTable2, moved), moved);
  EXPECT_EQ(hashTable2->count, 1);

  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("a")), "1");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("b")), "4");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("c")), "5");
  ASSERT_STREQ ((char*)cs_hash_table_get(csound, hashTable,
                                         const_cast<char*>("d")), "6");     
}

TEST_F (CsoundDataStructuresTests, testCsHashTableGetPutKey)
{
  CS_HASH_TABLE* hashTable = cs_hash_table_create(csound);
  auto a = cs_hash_table_put_key(csound, hashTable, const_cast<char*>("test"));
  auto b = cs_hash_table_put_key(csound, hashTable, const_cast<char*>("test"));
  auto c = cs_hash_table_get_key(csound, hashTable, const_cast<char*>("test"));
  auto d = cs_hash_table_get_key(csound, hashTable,
                                 const_cast<char*>("some other value"));
    
  ASSERT_EQ (a, b);
  ASSERT_EQ (b, c);
  ASSERT_TRUE (d == NULL);
}
