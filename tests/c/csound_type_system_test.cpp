/* 
 * File:   main.c
 * Author: stevenyi
 *
 * Created on June 7, 2012, 4:03 PM
 */

#define __BUILDING_LIBCSOUND

#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include <type_traits>
#include <vector>
#include <string>
#include "csound_type_system.h"
#include "csound_standard_types.h"
#include "arrays_internal.h"
#include "csoundCore.h"
#include "arrays.h"
extern "C" {
#include "aops.h"
#include "csound_orc_structs.h"
#include "array_ops.h"
#include "find_opcode.h"
#include "struct_ops.h"
int32_t struct_alias(CSOUND *, STRUCT_ALIAS *);
int32_t struct_alias_deinit(CSOUND *, STRUCT_ALIAS *);
}
#include "gtest/gtest.h"

namespace {

// Builtin types live in read-only storage. All access paths must preserve const.
static_assert(std::is_same<decltype(CS_TYPE_ITEM::cstype),
                           const CS_TYPE *>::value,
              "Type pool entries must not expose writable type descriptors");
using GetArgumentType = const CS_TYPE *(*)(const void *);
static_assert(std::is_same<decltype(&GetTypeForArg),
                           GetArgumentType>::value,
              "Plugin argument type lookup must preserve const input and output");
static_assert(std::is_same<decltype(&csoundGetTypeForArg),
                           GetArgumentType>::value,
              "Core argument type lookup must preserve const input and output");

using AddVariableType = int32_t (*)(CSOUND *, TYPE_POOL *, const CS_TYPE *);
static_assert(std::is_same<decltype(&csoundAddVariableType),
                           AddVariableType>::value,
              "Type registration must accept read-only descriptors");
static_assert(std::is_same<decltype(CSOUND::AddVariableType),
                           AddVariableType>::value,
              "Plugin type registration must accept read-only descriptors");

int32_t initErrorCalls;
int32_t perfErrorCalls;
int32_t rangeConstructorCalls;
int32_t rangeInitializerCalls;
size_t structAllocationCount;
size_t structAllocationBytes;
void *(*allocateStructMemory)(CSOUND *, size_t);
size_t structFreeCount;
void (*freeStructMemory)(CSOUND *, void *);

void *countStructAllocation(CSOUND *csound, size_t bytes)
{
    structAllocationCount++;
    return allocateStructMemory(csound, bytes);
}

void *countStructAllocationBytes(CSOUND *csound, size_t bytes)
{
    structAllocationBytes += bytes;
    return allocateStructMemory(csound, bytes);
}

void countStructFree(CSOUND *csound, void *memory)
{
    structFreeCount++;
    freeStructMemory(csound, memory);
}

int32_t countInitError(CSOUND *, const char *, ...)
{
    initErrorCalls++;
    return NOTOK;
}

int32_t countPerfError(CSOUND *, OPDS *, const char *, ...)
{
    perfErrorCalls++;
    return NOTOK;
}

void initializeRangeProbe(CSOUND *, CS_VARIABLE *, cs_float *memory)
{
    rangeInitializerCalls++;
    *memory = FL(0.0);
}

CS_VARIABLE *createRangeProbe(void *cs, const CS_TYPE *, const void *,
                              INSDS *ctx)
{
    CSOUND *csound = static_cast<CSOUND *>(cs);
    rangeConstructorCalls++;
    CS_VARIABLE *var = static_cast<CS_VARIABLE *>(
      csound->Calloc(csound, sizeof(CS_VARIABLE)));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(cs_float));
    var->initializeVariableMemory = initializeRangeProbe;
    var->ctx = ctx;
    return var;
}

}

class TypeSystemTests : public ::testing::Test {
public:
    TypeSystemTests ()
    {
    }

    virtual ~TypeSystemTests ()
    {
    }

    virtual void SetUp ()
    {
      csound = csoundCreate (0, 0);
      csoundCreateMessageBuffer (csound, 0);
      csoundSetOption (csound, "--logfile=NULL");
    }

    virtual void TearDown ()
    {
        csoundDestroyMessageBuffer (csound);
        csoundDestroy (csound);
        csound = nullptr;
    }

    CSOUND* csound {nullptr};
};

TEST_F(TypeSystemTests, GenericAssignmentCopiesWrappedTypeWithoutAllocating)
{
    char assignment[] = "=";
    char plainName[] = "AssignmentProbe";
    char wrappedName[] = ":AssignmentProbe;";
    OENTRY *entry = find_opcode_new(csound, assignment, wrappedName, wrappedName);
    ASSERT_NE(nullptr, entry);
    ASSERT_STREQ("=.generic", entry->opname);
    ASSERT_NE(nullptr, entry->init);
    ASSERT_NE(nullptr, entry->perf);

    CS_TYPE plain = CS_VAR_TYPE_K;
    CS_TYPE wrapped = CS_VAR_TYPE_K;
    plain.varTypeName = plainName;
    wrapped.varTypeName = wrappedName;
    CS_VAR_MEM source{&wrapped, FL(12.0)};
    CS_VAR_MEM destination{&plain, FL(0.0)};
    ASSIGN copy{};
    copy.a = &source.value;
    copy.r = &destination.value;
    copy.h.perf = entry->perf;

    structAllocationCount = 0;
    allocateStructMemory = csound->Malloc;
    csound->Malloc = countStructAllocation;
    const int32_t initResult = entry->init(csound, &copy);
    const cs_float initialized = destination.value;
    source.value = FL(21.0);
    const int32_t perfResult = entry->perf(csound, &copy);
    csound->Malloc = allocateStructMemory;

    EXPECT_EQ(CSOUND_SUCCESS, initResult);
    EXPECT_EQ(FL(12.0), initialized);
    EXPECT_EQ(CSOUND_SUCCESS, perfResult);
    EXPECT_EQ(FL(21.0), destination.value);
    EXPECT_EQ(0u, structAllocationCount);
}

namespace {
const CS_TYPE* constructorType = nullptr;
const void* constructorTypeArg = nullptr;
INSDS* constructorContext = nullptr;

CS_VARIABLE* createConstructorProbe(void* cs, const CS_TYPE* type,
                                    const void* typeArg, INSDS* ctx)
{
    CSOUND* csound = static_cast<CSOUND*>(cs);
    constructorType = type;
    constructorTypeArg = typeArg;
    constructorContext = ctx;
    CS_VARIABLE* var = static_cast<CS_VARIABLE*>(
      csound->Calloc(csound, sizeof(CS_VARIABLE)));
    var->memBlockSize = CS_FLOAT_ALIGN(sizeof(cs_float));
    return var;
}

CS_VARIABLE* createInvalidSizeProbe(void* cs, const CS_TYPE* type,
                                    const void* typeArg, INSDS* ctx)
{
    CSOUND* csound = static_cast<CSOUND*>(cs);
    IGN(type);
    IGN(typeArg);
    IGN(ctx);
    return static_cast<CS_VARIABLE*>(
      csound->Calloc(csound, sizeof(CS_VARIABLE)));
}
}

TEST_F (TypeSystemTests, testCreateVariableForTypeSeparatesArguments)
{
    CS_TYPE probeType{
      const_cast<char*>("ConstructorProbe"),
      const_cast<char*>("constructor callback probe"),
      CS_ARG_TYPE_BOTH,
      createConstructorProbe,
      nullptr,
      nullptr,
      nullptr,
      0
    };
    int32_t typeArg = 42;
    INSDS context{};

    constructorType = nullptr;
    constructorTypeArg = nullptr;
    constructorContext = nullptr;
    CS_VARIABLE* var = csoundCreateVariableForType(
      csound, &probeType, &typeArg, &context);

    ASSERT_NE(nullptr, var);
    EXPECT_EQ(&probeType, constructorType);
    EXPECT_EQ(&typeArg, constructorTypeArg);
    EXPECT_EQ(&context, constructorContext);
    EXPECT_EQ(&probeType, var->varType);
    csound->Free(csound, var);
}

TEST_F (TypeSystemTests, testCreateVariableForTypeRejectsInvalidSize)
{
    CS_TYPE probeType{
      const_cast<char*>("InvalidSizeProbe"),
      const_cast<char*>("invalid variable size probe"),
      CS_ARG_TYPE_BOTH,
      createInvalidSizeProbe,
      nullptr,
      nullptr,
      nullptr,
      0
    };

    EXPECT_EQ(nullptr, csoundCreateVariableForType(
                         csound, &probeType, nullptr, nullptr));
}

TEST_F (TypeSystemTests, testStandardCopyCallbacksDefendAgainstNullPointers)
{
    const CS_TYPE* types[] = {
      &CS_VAR_TYPE_A,
      &CS_VAR_TYPE_K,
      &CS_VAR_TYPE_I,
      &CS_VAR_TYPE_S,
      &CS_VAR_TYPE_P,
      &CS_VAR_TYPE_R,
      &CS_VAR_TYPE_C,
      &CS_VAR_TYPE_W,
      &CS_VAR_TYPE_F,
      &CS_VAR_TYPE_B,
      &CS_VAR_TYPE_b,
      &CS_VAR_TYPE_ARRAY,
      &CS_VAR_TYPE_OPCODEREF,
      &CS_VAR_TYPE_OPCODEOBJ,
      &CS_VAR_TYPE_INSTR,
      &CS_VAR_TYPE_INSTR_INSTANCE,
      &CS_VAR_TYPE_COMPLEX
    };
    cs_float value = FL(0.0);

    for (const CS_TYPE* type : types) {
      ASSERT_NE(nullptr, type->copyValue);
      type->copyValue(csound, type, nullptr, &value, nullptr);
      type->copyValue(csound, type, &value, nullptr, nullptr);
    }
}

TEST_F (TypeSystemTests, testStringCopyDoesNotPropagateSpareCapacity)
{
    STRINGDAT source{};
    STRINGDAT copy{};
    source.size = 1024 * 1024;
    source.data = static_cast<char *>(csound->Calloc(csound, source.size));
    strcpy(source.data, "x");

    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, &copy, &source, nullptr);
    EXPECT_STREQ("x", copy.data);
    EXPECT_EQ(2u, copy.size);
    EXPECT_EQ(1024u * 1024u, source.size);
    source.data[0] = 'y';
    EXPECT_STREQ("x", copy.data);
    CS_VAR_TYPE_S.freeVariableMemory(csound, &copy);
    CS_VAR_TYPE_S.freeVariableMemory(csound, &source);
}

TEST_F (TypeSystemTests, testStringCopyReusesOwnedCapacity)
{
    STRINGDAT source{};
    STRINGDAT copy{};
    char text[] = "short";
    source.data = text;
    source.size = sizeof(text);
    source.refcount = -1;
    copy.size = 1024;
    copy.data = static_cast<char *>(csound->Calloc(csound, copy.size));
    char *buffer = copy.data;

    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, &copy, &source, nullptr);
    EXPECT_EQ(buffer, copy.data);
    EXPECT_EQ(1024u, copy.size);
    EXPECT_STREQ("short", copy.data);
    text[0] = '\0';
    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, &copy, &source, nullptr);
    EXPECT_EQ(buffer, copy.data);
    EXPECT_STREQ("", copy.data);
    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, &copy, &copy, nullptr);
    EXPECT_EQ(buffer, copy.data);
    CS_VAR_TYPE_S.freeVariableMemory(csound, &copy);
}

TEST_F (TypeSystemTests, testStringCopyDetachesBorrowedCapacity)
{
    char borrowed[1024] = "original";
    char text[] = "x";
    STRINGDAT source{};
    source.data = text;
    source.size = sizeof(text);
    source.refcount = -1;
    STRINGDAT copy{};
    copy.data = borrowed;
    copy.size = sizeof(borrowed);
    copy.refcount = -1;

    CS_VAR_TYPE_S.copyValue(csound, &CS_VAR_TYPE_S, &copy, &source, nullptr);
    EXPECT_STREQ("original", borrowed);
    EXPECT_NE(borrowed, copy.data);
    EXPECT_EQ(0, copy.refcount);
    EXPECT_EQ(2u, copy.size);
    EXPECT_STREQ("x", copy.data);
    CS_VAR_TYPE_S.freeVariableMemory(csound, &copy);
}

TEST_F (TypeSystemTests, testTypeSystem)
{
  TYPE_POOL* pool = csound->typePool;
  CS_VAR_POOL* varPool = csound->engineState.varPool;
  
  CS_VARIABLE* var = csoundCreateVariable(csound, pool, &CS_VAR_TYPE_A,
                                          const_cast<char*>("a1"), NULL);
  ASSERT_TRUE (var != NULL);
  
  csoundAddVariable(csound, varPool, var);
  
  CS_VARIABLE* var2 = csoundFindVariableWithName(csound, varPool, "a1");
  ASSERT_TRUE (var2 != NULL);
  ASSERT_STREQ (var2->varType->varTypeName, "a");
  ASSERT_STREQ (var2->varName, "a1");
  
  ASSERT_TRUE (csoundFindVariableWithName(csound, varPool, "a2") == NULL);
}

TEST_F (TypeSystemTests, testGetVarSimpleName)
{
    ASSERT_STREQ ("a1", csoundGetVarSimpleName(csound, "a1"));
    ASSERT_STREQ ("a1", csoundGetVarSimpleName(csound, "[a]1"));
    ASSERT_STREQ ("StestString", csoundGetVarSimpleName(csound, "StestString"));
    ASSERT_STREQ ("StestString", csoundGetVarSimpleName(csound, "[S]testString"));
}

TEST_F (TypeSystemTests, testVariablePoolAlignment)
{
    CS_VAR_POOL* pool = csoundCreateVarPool(csound);
    const CS_TYPE* types[] = {
      &CS_VAR_TYPE_K, &CS_VAR_TYPE_A, &CS_VAR_TYPE_S, &CS_VAR_TYPE_K
    };
    const char* names[] = {"kFirst", "aOdd", "SValue", "kLast"};
    csound->ksmps = 3;

    auto checkLayout = [&]() {
        size_t bytes = pool->poolSize +
          pool->varCount * CS_FLOAT_ALIGN(CS_VAR_TYPE_OFFSET);
        EXPECT_EQ(0u, bytes % alignof(OPDS));
        cs_float* data = static_cast<cs_float*>(csound->Calloc(csound, bytes));
        size_t previousEnd = 0;
        for (CS_VARIABLE* var = pool->head; var; var = var->next) {
            size_t valueOffset = var->memBlockIndex * sizeof(cs_float);
            size_t headerOffset = valueOffset - CS_VAR_TYPE_OFFSET;
            EXPECT_GE(headerOffset, previousEnd);
            EXPECT_EQ(0u, headerOffset % alignof(CS_VAR_MEM));
            EXPECT_EQ(0u, valueOffset % alignof(CS_VAR_MEM));
            previousEnd = valueOffset + var->memBlockSize;
            EXPECT_LE(previousEnd, bytes);
            auto* header = reinterpret_cast<CS_VAR_MEM*>(
              reinterpret_cast<char*>(data) + headerOffset);
            header->varType = var->varType;
            memset(data + var->memBlockIndex, 0, var->memBlockSize);
        }
        for (CS_VARIABLE* var = pool->head; var; var = var->next) {
            auto* header = reinterpret_cast<CS_VAR_MEM*>(
              reinterpret_cast<char*>(data + var->memBlockIndex) -
              CS_VAR_TYPE_OFFSET);
            EXPECT_EQ(var->varType, header->varType);
        }
        csound->Free(csound, data);
    };

    for (int i = 0; i < 4; ++i) {
        CS_VARIABLE* var = csoundCreateVariable(
          csound, csound->typePool, types[i], const_cast<char*>(names[i]), nullptr);
        ASSERT_NE(nullptr, var);
        ASSERT_EQ(0, csoundAddVariable(csound, pool, var));
        checkLayout();
        var->memBlock = static_cast<CS_VAR_MEM*>(csound->Calloc(
          csound, CS_VAR_TYPE_OFFSET + var->memBlockSize));
        var->memBlock->varType = var->varType;
    }
    EXPECT_EQ(sizeof(cs_float), static_cast<size_t>(pool->head->memBlockSize));
    EXPECT_EQ(3 * sizeof(cs_float),
              static_cast<size_t>(pool->head->next->memBlockSize));
    csoundRecalculateVarPoolMemory(csound, pool);
    checkLayout();

    csound->ksmps = 5;
    csoundReallocateVarPoolMemory(csound, pool);
    int32_t resizedPoolSize = pool->poolSize;
    csoundRecalculateVarPoolMemory(csound, pool);
    EXPECT_EQ(resizedPoolSize, pool->poolSize);
    EXPECT_EQ(5 * sizeof(cs_float),
              static_cast<size_t>(pool->head->next->memBlockSize));
    checkLayout();

    for (CS_VARIABLE* var = pool->head; var; var = var->next)
        csound->Free(csound, var->memBlock);
    csoundFreeVarPool(csound, pool);
}

TEST_F (TypeSystemTests, testArrayCopyPreservesDestinationCapacity)
{
    int32_t sourceSize = 2;
    cs_float sourceData[] = {FL(11.0), FL(22.0)};
    ARRAYDAT source{};
    ARRAYDAT destination{};

    source.dimensions = 1;
    source.sizes = &sourceSize;
    source.arrayMemberSize = sizeof(cs_float);
    source.arrayType = &CS_VAR_TYPE_I;
    source.data = sourceData;
    source.allocated = sizeof(sourceData);

    destination.dimensions = 1;
    destination.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    destination.sizes[0] = 8;
    destination.arrayMemberSize = sizeof(cs_float);
    destination.arrayType = &CS_VAR_TYPE_I;
    destination.allocated = sizeof(cs_float) * 8;
    destination.data = static_cast<cs_float *>(
      csound->Calloc(csound, destination.allocated));
    cs_float *originalAllocation = destination.data;

    ASSERT_EQ(OK, csound_array_copy_independent(
                    csound, &destination, &source, nullptr,
                    CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(originalAllocation, destination.data);
    EXPECT_EQ(sizeof(cs_float) * 8, destination.allocated);
    ASSERT_EQ(1, destination.dimensions);
    ASSERT_NE(nullptr, destination.sizes);
    EXPECT_EQ(2, destination.sizes[0]);
    EXPECT_EQ(FL(11.0), destination.data[0]);
    EXPECT_EQ(FL(22.0), destination.data[1]);

    csound_free_array_storage(csound, &destination);
}

TEST_F (TypeSystemTests, testIndependentArrayCopyReportsTypeMismatch)
{
    int32_t sourceSize = 1;
    cs_float sourceData[] = {FL(1.0)};
    ARRAYDAT source{};
    ARRAYDAT destination{};

    source.dimensions = 1;
    source.sizes = &sourceSize;
    source.arrayMemberSize = sizeof(cs_float);
    source.arrayType = &CS_VAR_TYPE_I;
    source.data = sourceData;
    source.allocated = sizeof(sourceData);
    destination.arrayType = &CS_VAR_TYPE_S;

    EXPECT_EQ(NOTOK, csound_array_copy_independent(
                       csound, &destination, &source, nullptr,
                       CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(nullptr, destination.data);
    EXPECT_EQ(0u, destination.allocated);
}

TEST_F (TypeSystemTests, testTabinitRejectsNegativeSizeWithoutMutation)
{
    ARRAYDAT array{};

    array.arrayType = &CS_VAR_TYPE_I;
    ASSERT_EQ(OK, tabinit(csound, &array, 2, nullptr));
    ASSERT_NE(nullptr, array.data);
    ASSERT_NE(nullptr, array.sizes);
    array.data[0] = FL(11.0);
    cs_float *const data = array.data;
    int32_t *const sizes = array.sizes;
    const size_t allocated = array.allocated;

    EXPECT_EQ(NOTOK, tabinit(csound, &array, -1, nullptr));
    EXPECT_EQ(data, array.data);
    EXPECT_EQ(sizes, array.sizes);
    EXPECT_EQ(allocated, array.allocated);
    EXPECT_EQ(1, array.dimensions);
    EXPECT_EQ(2, array.sizes[0]);
    EXPECT_EQ(FL(11.0), array.data[0]);

    csound_free_array_storage(csound, &array);
}

TEST_F (TypeSystemTests, testTabinitStorageFailureLeavesArrayReusable)
{
    ARRAYDAT array{};

    EXPECT_EQ(NOTOK, tabinit(csound, &array, 2, nullptr));
    EXPECT_EQ(0, array.dimensions);
    EXPECT_EQ(nullptr, array.sizes);
    EXPECT_EQ(nullptr, array.data);
    EXPECT_EQ(0u, array.allocated);

    array.arrayType = &CS_VAR_TYPE_I;
    ASSERT_EQ(OK, tabinit(csound, &array, 2, nullptr));
    EXPECT_EQ(1, array.dimensions);
    EXPECT_EQ(2, array.sizes[0]);
    EXPECT_NE(nullptr, array.data);

    csound_free_array_storage(csound, &array);
}

TEST_F (TypeSystemTests, testTabinitLikeRejectsInvalidSourceWithoutMutation)
{
    ARRAYDAT source{};
    ARRAYDAT destination{};

    destination.arrayType = &CS_VAR_TYPE_I;
    ASSERT_EQ(OK, tabinit(csound, &destination, 2, nullptr));
    ASSERT_NE(nullptr, destination.data);
    ASSERT_NE(nullptr, destination.sizes);
    destination.data[0] = FL(13.0);
    cs_float *const data = destination.data;
    int32_t *const sizes = destination.sizes;
    const size_t allocated = destination.allocated;
    source.arrayType = &CS_VAR_TYPE_I;
    source.dimensions = -1;

    EXPECT_EQ(NOTOK, tabinit_like(csound, &destination, &source));
    EXPECT_EQ(data, destination.data);
    EXPECT_EQ(sizes, destination.sizes);
    EXPECT_EQ(allocated, destination.allocated);
    EXPECT_EQ(1, destination.dimensions);
    EXPECT_EQ(2, destination.sizes[0]);
    EXPECT_EQ(FL(13.0), destination.data[0]);

    csound_free_array_storage(csound, &destination);
}

TEST_F (TypeSystemTests, testTabinitLikeFailureLeavesUntypedArrayUnchanged)
{
    CS_TYPE invalidElementType{};
    int32_t sourceSizes[] = {1};
    cs_float sourceData = FL(0.0);
    ARRAYDAT source{};
    ARRAYDAT destination{};

    source.arrayType = &invalidElementType;
    source.dimensions = 1;
    source.sizes = sourceSizes;
    source.data = &sourceData;

    EXPECT_EQ(NOTOK, tabinit_like(csound, &destination, &source));
    EXPECT_EQ(nullptr, destination.arrayType);
    EXPECT_EQ(0, destination.dimensions);
    EXPECT_EQ(nullptr, destination.sizes);
    EXPECT_EQ(0, destination.arrayMemberSize);
    EXPECT_EQ(nullptr, destination.data);
    EXPECT_EQ(0u, destination.allocated);
    EXPECT_EQ(nullptr, destination.storage);
}

TEST_F (TypeSystemTests, testTrimRejectsInt32MaxPlusOne)
{
    cs_float requestedSize = (cs_float)2147483648.0;
    int32_t size = 1;

    EXPECT_EQ(NOTOK, csound_array_size_to_int32(requestedSize, &size));
    EXPECT_EQ(1, size);
}

TEST_F (TypeSystemTests, testConcurrentStructuredArrayCopiesShareOneStorage)
{
    constexpr int32_t readerCount = 8;
    CS_TYPE elementType = CS_VAR_TYPE_I;
    ARRAYDAT source{};
    std::vector<ARRAYDAT> destinations(readerCount);
    std::vector<std::thread> readers;
    std::atomic<int32_t> ready{0};
    std::atomic<bool> start{false};

    elementType.userDefinedType = 1;
    source.dimensions = 1;
    source.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    source.sizes[0] = 1;
    source.arrayMemberSize = sizeof(cs_float);
    source.arrayType = &elementType;
    source.data = static_cast<cs_float *>(
      csound->Calloc(csound, sizeof(cs_float)));
    source.data[0] = FL(17.0);
    source.allocated = sizeof(cs_float);

    for (ARRAYDAT &destination : destinations) {
        destination.arrayType = &elementType;
        readers.emplace_back([&, destinationPtr = &destination]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                        destinationPtr, &source, nullptr);
        });
    }
    while (ready.load(std::memory_order_acquire) != readerCount) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (std::thread &reader : readers) {
        reader.join();
    }

    ASSERT_NE(nullptr, source.storage);
    for (ARRAYDAT &destination : destinations) {
        EXPECT_EQ(source.storage, destination.storage);
        EXPECT_EQ(source.data, destination.data);
        ASSERT_NE(nullptr, destination.data);
        EXPECT_EQ(FL(17.0), destination.data[0]);
        csound_free_array_storage(csound, &destination);
    }
    csound_free_array_storage(csound, &source);
}

TEST_F (TypeSystemTests, testStructuredArrayWritePreparationUsesExplicitPolicy)
{
    CS_TYPE elementType = CS_VAR_TYPE_I;
    ARRAYDAT source{};
    ARRAYDAT shared{};

    elementType.userDefinedType = 1;
    source.dimensions = 1;
    source.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    source.sizes[0] = 1;
    source.arrayMemberSize = sizeof(cs_float);
    source.arrayType = &elementType;
    source.data = static_cast<cs_float *>(
      csound->Calloc(csound, sizeof(cs_float)));
    source.data[0] = FL(23.0);
    source.allocated = sizeof(cs_float);
    shared.arrayType = &elementType;

    CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                &shared, &source, nullptr);
    ASSERT_NE(nullptr, source.storage);
    ASSERT_EQ(source.storage, shared.storage);
    cs_float *const originalData = source.data;
    auto *const originalStorage = source.storage;

    EXPECT_EQ(NOTOK, csound_array_try_prepare_write(
                       csound, &source, nullptr));
    EXPECT_EQ(originalStorage, source.storage);
    EXPECT_EQ(originalData, source.data);
    EXPECT_EQ(originalStorage, shared.storage);

    EXPECT_EQ(OK, csound_array_prepare_write(
                    csound, &source, nullptr));
    EXPECT_EQ(nullptr, source.storage);
    EXPECT_NE(originalData, source.data);
    EXPECT_EQ(sizeof(cs_float), source.allocated);
    EXPECT_EQ(FL(23.0), source.data[0]);
    EXPECT_EQ(originalStorage, shared.storage);
    EXPECT_EQ(originalData, shared.data);

    EXPECT_EQ(OK, csound_array_try_prepare_write(
                    csound, &shared, nullptr));
    EXPECT_NE(originalStorage, shared.storage);
    EXPECT_TRUE(csound_array_storage_matches(csound, &shared));
    EXPECT_EQ(originalData, shared.data);

    csound_free_array_storage(csound, &source);
    csound_free_array_storage(csound, &shared);
}

TEST_F (TypeSystemTests, testOpcodeWritePreparationRequiresPerfContext)
{
    ARRAYDAT array{};

    EXPECT_EQ(NOTOK, csound_array_prepare_opcode_write(
                       csound, &array, nullptr, 0,
                       "performance write failed"));
    EXPECT_EQ(OK, csound_array_prepare_opcode_write(
                    csound, &array, nullptr, 1,
                    "initialization write failed"));
}

TEST_F (TypeSystemTests, testArrayGetErrorsUseExplicitPhase)
{
    ARRAYDAT array{};
    ARRAY_GET get{};
    OPTXT optext{};
    auto *const originalInitError = csound->InitError;
    auto *const originalPerfError = csound->PerfError;

    optext.t.inArgCount = 2;
    get.h.optext = &optext;
    get.arrayDat = &array;
    initErrorCalls = 0;
    perfErrorCalls = 0;
    csound->InitError = countInitError;
    csound->PerfError = countPerfError;

    const int32_t initResult = array_get_init(csound, &get);
    const int32_t perfResult = array_get(csound, &get);
    get.arrayDat = nullptr;
    const int32_t nullInitResult = array_get_init(csound, &get);
    const int32_t nullPerfResult = array_get(csound, &get);

    csound->InitError = originalInitError;
    csound->PerfError = originalPerfError;
    EXPECT_EQ(NOTOK, initResult);
    EXPECT_EQ(NOTOK, perfResult);
    EXPECT_EQ(NOTOK, nullInitResult);
    EXPECT_EQ(NOTOK, nullPerfResult);
    EXPECT_EQ(2, initErrorCalls);
    EXPECT_EQ(2, perfErrorCalls);
}

TEST_F (TypeSystemTests, testArraySetValidationErrorsUseExplicitPhase)
{
    cs_float data[2]{};
    cs_float value = FL(1.0);
    cs_float index = FL(-1.0);
    cs_float secondIndex = FL(0.0);
    int32_t sizes[] = {1, 1};
    ARRAYDAT array{};
    ARRAY_SET set{};
    OPTXT optext{};
    INSDS context{};
    array.data = data;
    array.sizes = sizes;
    array.arrayType = &CS_VAR_TYPE_I;
    array.arrayMemberSize = sizeof(cs_float);
    array.allocated = sizeof(data);
    set.h.optext = &optext;
    set.h.insdshead = &context;
    set.arrayDat = &array;
    set.value = &value;
    set.indexes[0] = &index;
    set.indexes[1] = &secondIndex;
    auto *const originalInitError = csound->InitError;
    auto *const originalPerfError = csound->PerfError;
    initErrorCalls = perfErrorCalls = 0;
    csound->InitError = countInitError;
    csound->PerfError = countPerfError;

    // Missing index, wrong rank, negative index, multidimensional bounds.
    const int32_t argumentCounts[] = {2, 3, 3, 4};
    const int32_t dimensions[] = {1, 2, 1, 2};
    for (int i = 0; i < 4; i++) {
        optext.t.inArgCount = argumentCounts[i];
        array.dimensions = dimensions[i];
        index = i == 3 ? FL(1.0) : FL(-1.0);
        EXPECT_EQ(NOTOK, array_set_init(csound, &set));
        EXPECT_EQ(NOTOK, array_set(csound, &set));
    }
    csound->InitError = originalInitError;
    csound->PerfError = originalPerfError;
    EXPECT_EQ(4, initErrorCalls);
    EXPECT_EQ(4, perfErrorCalls);
    EXPECT_EQ(FL(0.0), data[0]);
}

TEST_F (TypeSystemTests, testManagedArrayCapacityInitializesOnlyNewElements)
{
    const CS_TYPE *elementType;
    ARRAYDAT array{};

    ASSERT_EQ(CSOUND_SUCCESS,
              csoundCompileOrc(csound, "struct RangeValue value:i\n", 0));
    elementType = csoundGetTypeWithVarTypeName(
      csound->typePool, ":RangeValue;");
    ASSERT_NE(nullptr, elementType);
    ASSERT_TRUE(elementType->userDefinedType);
    array.arrayType = elementType;

    ASSERT_EQ(OK, csound_array_ensure_capacity(csound, &array, 1, nullptr));
    ASSERT_GT(array.arrayMemberSize, 0);
    ASSERT_EQ((size_t)array.arrayMemberSize, array.allocated);
    auto elementAt = [&array](size_t index) {
        return reinterpret_cast<CS_STRUCT_VAR *>(
          reinterpret_cast<char *>(array.data) +
          index * (size_t)array.arrayMemberSize);
    };
    ASSERT_NE(nullptr, elementAt(0)->members);
    ASSERT_EQ(1, elementAt(0)->memberCount);
    elementAt(0)->members[0]->value = FL(41.0);
    auto *firstMembers = elementAt(0)->members;

    EXPECT_EQ(NOTOK, csound_array_initialize_element_range(
                       csound, &array, array.allocated, 1, 2, nullptr));
    EXPECT_EQ(firstMembers, elementAt(0)->members);
    EXPECT_EQ(FL(41.0), elementAt(0)->members[0]->value);

    ASSERT_EQ(OK, csound_array_ensure_capacity(csound, &array, 3, nullptr));
    EXPECT_EQ(firstMembers, elementAt(0)->members);
    EXPECT_EQ(FL(41.0), elementAt(0)->members[0]->value);
    ASSERT_NE(nullptr, elementAt(1)->members);
    ASSERT_NE(nullptr, elementAt(2)->members);
    auto *secondMembers = elementAt(1)->members;

    EXPECT_EQ(OK, csound_array_ensure_capacity(csound, &array, 2, nullptr));
    EXPECT_EQ(firstMembers, elementAt(0)->members);
    EXPECT_EQ(secondMembers, elementAt(1)->members);

    csound_free_array_storage(csound, &array);
}

TEST_F (TypeSystemTests, InitAggregateCopiesHaveBoundedAllocation)
{
    csoundSetOption(csound, "-n");
    csoundSetOption(csound, "-d");
    std::string source =
      "struct CopyItem value:i\n"
      "struct CopyBox items:CopyItem[]\n"
      "items:CopyItem[] init 4096\n"
      "original:CopyBox init items\n";
    for (int i = 0; i < 32; i++) {
        source += "copy" + std::to_string(i) + ":CopyBox init original\n";
        source += "arrayCopy" + std::to_string(i) +
                  ":CopyItem[] init items\n";
    }
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, source.c_str(), 0));
    allocateStructMemory = csound->Calloc;
    structAllocationBytes = 0;
    csound->Calloc = countStructAllocationBytes;
    int result = csoundStart(csound);
    csound->Calloc = allocateStructMemory;

    ASSERT_EQ(CSOUND_SUCCESS, result);
    // Deep copies of these unchanged arrays exceed this budget even before
    // allocator overhead. The limit leaves room for either sample precision.
    EXPECT_LT(structAllocationBytes, 4u * 1024u * 1024u);
}

TEST_F (TypeSystemTests, InitAggregateCopiesDetachBeforeMutation)
{
    csoundSetOption(csound, "-n");
    csoundSetOption(csound, "-d");
    const char *source = R"(
struct CopyItem value:i
struct CopyBox items:CopyItem[]
items:CopyItem[] init 2
original:CopyBox init items
copied:CopyBox init original
arrayCopy:CopyItem[] init items
changed:CopyItem init 11
arrayCopy[0] init changed
copied.items[1] init changed
chnset original.items[0].value, "original-first"
chnset original.items[1].value, "original-last"
chnset copied.items[0].value, "copied-first"
chnset copied.items[1].value, "copied-last"
chnset arrayCopy[0].value, "array-first"
chnset arrayCopy[1].value, "array-last"
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, source, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "original-first", nullptr));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "original-last", nullptr));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "copied-first", nullptr));
    EXPECT_EQ(FL(11.0), csoundGetControlChannel(csound, "copied-last", nullptr));
    EXPECT_EQ(FL(11.0), csoundGetControlChannel(csound, "array-first", nullptr));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "array-last", nullptr));
}

TEST_F (TypeSystemTests, InitCopiesSurviveLaterPerformanceWrites)
{
    csoundSetOption(csound, "-n");
    csoundSetOption(csound, "-d");
    const char *source = R"(
struct RateItem value:k
struct RateBox items:RateItem[]
items@global:RateItem[] init 1
original@global:RateBox init items
snapshot@global:RateBox init original
instr Change
  index:k init 0
  copied:RateBox = original
  replacement:RateItem init 11
  original.items[index] = replacement
  chnset snapshot.items[index].value, "snapshot"
  chnset copied.items[index].value, "copied"
  chnset original.items[index].value, "original"
endin
schedule("Change", 0, 1)
)";
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(csound, source, 0));
    ASSERT_EQ(CSOUND_SUCCESS, csoundStart(csound));
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "snapshot", nullptr));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "copied", nullptr));
    EXPECT_EQ(FL(11.0), csoundGetControlChannel(csound, "original", nullptr));
    ASSERT_EQ(0, csoundPerformKsmps(csound));
    EXPECT_EQ(FL(0.0), csoundGetControlChannel(csound, "snapshot", nullptr));
    EXPECT_EQ(FL(11.0), csoundGetControlChannel(csound, "copied", nullptr));
}

TEST_F (TypeSystemTests, StructFieldsShareOneAllocation)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(
      csound, "struct MemoryProbe first:i, second:k, signal:a\n", 0));
    const CS_TYPE *type = csoundGetTypeWithVarTypeName(
      csound->typePool, ":MemoryProbe;");
    ASSERT_NE(nullptr, type);
    CS_VARIABLE *variable = csoundCreateVariableForType(
      csound, type, nullptr, nullptr);
    ASSERT_NE(nullptr, variable);
    CS_STRUCT_VAR value{};

    allocateStructMemory = csound->Calloc;
    structAllocationCount = 0;
    csound->Calloc = countStructAllocation;
    variable->initializeVariableMemory(
      csound, variable, reinterpret_cast<cs_float *>(&value));
    csound->Calloc = allocateStructMemory;

    EXPECT_EQ(1u, structAllocationCount);
    ASSERT_EQ(3, value.memberCount);
    for (int i = 0; i < value.memberCount; i++) {
        EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(value.members[i]) %
                        alignof(CS_VAR_MEM));
        EXPECT_EQ(FL(0.0), value.members[i]->value);
    }

    type->freeVariableMemory(csound, &value);
    EXPECT_EQ(nullptr, value.members);
    csound->Free(csound, variable);
}

TEST_F (TypeSystemTests, StructAliasCleanupPreservesSharedFields)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(
      csound, "struct AliasValue text:S, values:i[]\n", 0));
    const CS_TYPE *type = csoundGetTypeWithVarTypeName(
      csound->typePool, ":AliasValue;");
    ASSERT_NE(nullptr, type);
    CS_VARIABLE *variable = csoundCreateVariableForType(
      csound, type, nullptr, nullptr);
    ASSERT_NE(nullptr, variable);
    CS_STRUCT_VAR source{}, destination{};
    variable->initializeVariableMemory(
      csound, variable, reinterpret_cast<cs_float *>(&source));
    variable->initializeVariableMemory(
      csound, variable, reinterpret_cast<cs_float *>(&destination));

    auto *sourceValues = reinterpret_cast<ARRAYDAT *>(&source.members[1]->value);
    auto *oldValues = reinterpret_cast<ARRAYDAT *>(&destination.members[1]->value);
    ASSERT_EQ(OK, tabinit(csound, sourceValues, 2, nullptr));
    ASSERT_EQ(OK, tabinit(csound, oldValues, 3, nullptr));
    sourceValues->data[0] = FL(42.0);

    STRUCT_ALIAS alias{};
    alias.src = &source;
    alias.dst = &destination;
    ASSERT_EQ(OK, struct_alias(csound, &alias));
    EXPECT_EQ(source.members, destination.members);
    ASSERT_EQ(OK, struct_alias_deinit(csound, &alias));
    EXPECT_EQ(nullptr, alias.oldMembers);
    EXPECT_EQ(FL(42.0), sourceValues->data[0]);
    EXPECT_STREQ("", reinterpret_cast<STRINGDAT *>(
                        &destination.members[0]->value)->data);

    type->freeVariableMemory(csound, &destination);
    EXPECT_EQ(FL(42.0), sourceValues->data[0]);
    type->freeVariableMemory(csound, &source);
    csound->Free(csound, variable);
}

TEST_F (TypeSystemTests, LegacyStructFieldsFreeSeparateAllocations)
{
    CS_STRUCT_VAR value{};
    value.memberCount = 2;
    value.ownsMembers = 1;
    value.members = static_cast<CS_VAR_MEM **>(
      csound->Calloc(csound, 2 * sizeof(CS_VAR_MEM *)));
    for (int i = 0; i < value.memberCount; i++) {
        value.members[i] = static_cast<CS_VAR_MEM *>(
          csound->Calloc(csound, sizeof(CS_VAR_MEM)));
        value.members[i]->varType = &CS_VAR_TYPE_I;
    }

    freeStructMemory = csound->Free;
    structFreeCount = 0;
    csound->Free = countStructFree;
    csound_free_struct_members(csound, &value);
    csound->Free = freeStructMemory;

    EXPECT_EQ(3u, structFreeCount);
    EXPECT_EQ(nullptr, value.members);
    EXPECT_EQ(0, value.memberCount);
    EXPECT_EQ(0, value.ownsMembers);
}

TEST_F (TypeSystemTests, StructConstructorsKeepSmallArgumentBlocks)
{
    ASSERT_EQ(CSOUND_SUCCESS, csoundCompileOrc(
      csound, "struct Pair first:i, second:i\n", 0));
    char name[] = "init.Pair";
    char output[] = ":Pair;";
    char fields[] = "ii";
    char defaults[] = "";

    for (char *inputs : {fields, defaults}) {
        const OENTRY *constructor = csound->FindOpcode(
          csound, 1, name, output, inputs);
        ASSERT_NE(nullptr, constructor);
        // One output and two fields need three argument pointers.
        EXPECT_LE(constructor->dsblksiz,
                  CS_FLOAT_ALIGN(sizeof(OPDS) + 3 * sizeof(cs_float *)));
    }
}

TEST_F (TypeSystemTests, testArrayCapacityReusesPreparedElementVariable)
{
    CS_TYPE probeType{
      const_cast<char *>("RangeProbe"),
      const_cast<char *>("range initialization probe"),
      CS_ARG_TYPE_BOTH,
      createRangeProbe,
      nullptr,
      nullptr,
      nullptr,
      0
    };
    ARRAYDAT array{};

    array.arrayType = &probeType;
    rangeConstructorCalls = 0;
    rangeInitializerCalls = 0;

    ASSERT_EQ(OK, csound_array_ensure_capacity(csound, &array, 3, nullptr));
    EXPECT_EQ(1, rangeConstructorCalls);
    EXPECT_EQ(3, rangeInitializerCalls);
    array.data[0] = FL(41.0);

    ASSERT_EQ(OK, csound_array_ensure_capacity(csound, &array, 5, nullptr));
    EXPECT_EQ(2, rangeConstructorCalls);
    EXPECT_EQ(5, rangeInitializerCalls);
    EXPECT_EQ(FL(41.0), array.data[0]);

    csound_free_array_storage(csound, &array);
}

TEST_F (TypeSystemTests, testArrayCopyReusesPreparedElementVariable)
{
    CS_TYPE probeType{
      const_cast<char *>("RangeProbe"),
      const_cast<char *>("range initialization probe"),
      CS_ARG_TYPE_BOTH,
      createRangeProbe,
      nullptr,
      nullptr,
      nullptr,
      0
    };
    ARRAYDAT source{};
    ARRAYDAT destination{};

    source.arrayType = &probeType;
    ASSERT_EQ(OK, csound_array_ensure_capacity(csound, &source, 3, nullptr));
    source.dimensions = 1;
    source.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    source.sizes[0] = 3;
    source.data[0] = FL(41.0);
    rangeConstructorCalls = 0;
    rangeInitializerCalls = 0;

    ASSERT_EQ(OK, csound_array_copy_independent(
                    csound, &destination, &source, nullptr,
                    CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(1, rangeConstructorCalls);
    EXPECT_EQ(3, rangeInitializerCalls);
    EXPECT_EQ(FL(41.0), destination.data[0]);

    rangeConstructorCalls = 0;
    rangeInitializerCalls = 0;
    source.data[0] = FL(42.0);
    EXPECT_EQ(OK, csound_array_copy_independent(
                    csound, &destination, &source, nullptr,
                    CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(0, rangeConstructorCalls);
    EXPECT_EQ(0, rangeInitializerCalls);
    EXPECT_EQ(FL(42.0), destination.data[0]);

    csound_free_array_storage(csound, &destination);
    csound_free_array_storage(csound, &source);
}

TEST_F (TypeSystemTests, testAudioArrayStrideChecksLocalKsmpsDirection)
{
    INSDS narrowContext{};
    INSDS wideContext{};
    ARRAYDAT wideSource{};
    ARRAYDAT narrowSource{};
    ARRAYDAT destination{};
    ARRAYDAT rejectedDestination{};
    ARRAYDAT existingDestination{};

    narrowContext.ksmps = 1;
    wideContext.ksmps = 32;

    wideSource.dimensions = 1;
    wideSource.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    wideSource.sizes[0] = 1;
    wideSource.arrayType = &CS_VAR_TYPE_A;
    ASSERT_EQ(OK, csound_array_ensure_capacity(
                    csound, &wideSource, 1, &wideContext));
    wideSource.data[0] = FL(0.25);

    destination.arrayType = &CS_VAR_TYPE_A;
    ASSERT_EQ(OK, csound_array_copy_independent(
                    csound, &destination, &wideSource, &narrowContext,
                    CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(wideSource.arrayMemberSize, destination.arrayMemberSize);
    ASSERT_NE(nullptr, destination.data);
    EXPECT_EQ(FL(0.25), destination.data[0]);

    ASSERT_EQ(OK, csound_array_ensure_capacity(
                    csound, &wideSource, 2, &narrowContext));
    EXPECT_EQ(FL(0.25), wideSource.data[0]);
    ASSERT_EQ(0u, (size_t)wideSource.arrayMemberSize % sizeof(cs_float));
    const size_t samplesPerElement =
      (size_t)wideSource.arrayMemberSize / sizeof(cs_float);
    for (size_t sample = 0; sample < samplesPerElement; sample++) {
        EXPECT_EQ(FL(0.0), wideSource.data[samplesPerElement + sample]);
    }

    narrowSource.dimensions = 1;
    narrowSource.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    narrowSource.sizes[0] = 1;
    narrowSource.arrayType = &CS_VAR_TYPE_A;
    ASSERT_EQ(OK, csound_array_ensure_capacity(
                    csound, &narrowSource, 1, &narrowContext));
    narrowSource.data[0] = FL(0.5);
    cs_float *const originalData = narrowSource.data;
    const size_t originalAllocated = narrowSource.allocated;

    EXPECT_EQ(NOTOK, csound_array_ensure_capacity(
                       csound, &narrowSource, 2, &wideContext));
    EXPECT_EQ(originalData, narrowSource.data);
    EXPECT_EQ(originalAllocated, narrowSource.allocated);
    EXPECT_EQ(FL(0.5), narrowSource.data[0]);

    rejectedDestination.arrayType = &CS_VAR_TYPE_A;
    EXPECT_EQ(NOTOK, csound_array_copy_independent(
                       csound, &rejectedDestination, &narrowSource,
                       &wideContext, CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(nullptr, rejectedDestination.data);
    EXPECT_EQ(0u, rejectedDestination.allocated);

    existingDestination.dimensions = 1;
    existingDestination.sizes = static_cast<int32_t *>(
      csound->Calloc(csound, sizeof(int32_t)));
    existingDestination.sizes[0] = 1;
    existingDestination.arrayType = &CS_VAR_TYPE_A;
    ASSERT_EQ(OK, csound_array_ensure_capacity(
                    csound, &existingDestination, 1, &narrowContext));
    existingDestination.data[0] = FL(0.75);
    cs_float *const existingData = existingDestination.data;
    const size_t existingAllocated = existingDestination.allocated;

    EXPECT_EQ(NOTOK, csound_array_copy_independent(
                       csound, &existingDestination, &narrowSource,
                       &wideContext, CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
    EXPECT_EQ(existingData, existingDestination.data);
    EXPECT_EQ(existingAllocated, existingDestination.allocated);
    EXPECT_EQ(FL(0.75), existingDestination.data[0]);

    csound_free_array_storage(csound, &wideSource);
    csound_free_array_storage(csound, &narrowSource);
    csound_free_array_storage(csound, &destination);
    csound_free_array_storage(csound, &rejectedDestination);
    csound_free_array_storage(csound, &existingDestination);
}

TEST_F (TypeSystemTests, testStructuredArrayCopyAndWriteClaimAreSerialized)
{
    constexpr int32_t iterationCount = 500;
    const CS_TYPE *elementType;

    ASSERT_EQ(CSOUND_SUCCESS,
              csoundCompileOrc(csound,
                               "struct ConcurrentValue value:i\n", 0));
    elementType = csoundGetTypeWithVarTypeName(
      csound->typePool, ":ConcurrentValue;");
    ASSERT_NE(nullptr, elementType);
    ASSERT_TRUE(elementType->userDefinedType);

    for (int32_t iteration = 0; iteration < iterationCount; iteration++) {
        ARRAYDAT source{};
        ARRAYDAT initialView{};
        ARRAYDAT destination{};
        CS_VARIABLE *elementVariable;
        CS_STRUCT_VAR *sourceValue;
        CS_STRUCT_VAR *destinationValue;
        std::atomic<int32_t> ready{0};
        std::atomic<bool> start{false};
        std::atomic<int32_t> writeResult{NOTOK};

        source.dimensions = 1;
        source.sizes = static_cast<int32_t *>(
          csound->Calloc(csound, sizeof(int32_t)));
        source.sizes[0] = 1;
        source.arrayType = elementType;
        elementVariable = csoundCreateVariableForType(
          csound, elementType, nullptr, nullptr);
        ASSERT_NE(nullptr, elementVariable);
        ASSERT_NE(nullptr, elementVariable->initializeVariableMemory);
        source.arrayMemberSize = elementVariable->memBlockSize;
        source.data = static_cast<cs_float *>(
          csound->Calloc(csound, (size_t)source.arrayMemberSize));
        elementVariable->initializeVariableMemory(
          csound, elementVariable, source.data);
        csound->Free(csound, elementVariable);
        source.allocated = (size_t)source.arrayMemberSize;
        sourceValue = reinterpret_cast<CS_STRUCT_VAR *>(source.data);
        ASSERT_NE(nullptr, sourceValue->members);
        sourceValue->members[0]->value = FL(31.0);
        initialView.arrayType = elementType;
        destination.arrayType = elementType;

        CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                    &initialView, &source, nullptr);
        ASSERT_NE(nullptr, source.storage);
        csound_free_array_storage(csound, &initialView);

        std::thread copier([&]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            CS_VAR_TYPE_ARRAY.copyValue(csound, &CS_VAR_TYPE_ARRAY,
                                        &destination, &source, nullptr);
        });
        std::thread writer([&]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            writeResult.store(csound_array_try_prepare_write(
                                csound, &source, nullptr),
                              std::memory_order_release);
        });

        while (ready.load(std::memory_order_acquire) != 2) {
            std::this_thread::yield();
        }
        start.store(true, std::memory_order_release);
        copier.join();
        writer.join();

        ASSERT_NE(nullptr, source.data);
        ASSERT_NE(nullptr, destination.data);
        sourceValue = reinterpret_cast<CS_STRUCT_VAR *>(source.data);
        destinationValue = reinterpret_cast<CS_STRUCT_VAR *>(
          destination.data);
        ASSERT_NE(nullptr, sourceValue->members);
        ASSERT_NE(nullptr, destinationValue->members);
        EXPECT_EQ(FL(31.0), sourceValue->members[0]->value);
        EXPECT_EQ(FL(31.0), destinationValue->members[0]->value);
        EXPECT_TRUE(csound_array_storage_matches(csound, &source));
        EXPECT_TRUE(csound_array_storage_matches(csound, &destination));
        if (writeResult.load(std::memory_order_acquire) == OK) {
            EXPECT_NE(source.data, destination.data);
        }
        else {
            EXPECT_EQ(NOTOK, writeResult.load(std::memory_order_acquire));
            EXPECT_EQ(source.data, destination.data);
            EXPECT_EQ(source.storage, destination.storage);
        }

        csound_free_array_storage(csound, &source);
        csound_free_array_storage(csound, &destination);
    }
}

#ifdef CSOUND_BUILTIN_TYPE_CHECKS
/* IS_ASIG_ARG() and the others compare pointers inside the library and look
   names up in a plugin. Both must give the same answer for every type. */
TEST_F (TypeSystemTests, ArgumentChecksAgreeWithTheNamedTypes)
{
    const struct { const char *name; const CS_TYPE *type; } builtin[] = {
        {"a", &CS_VAR_TYPE_A}, {"S", &CS_VAR_TYPE_S}, {"k", &CS_VAR_TYPE_K},
        {"i", &CS_VAR_TYPE_I}, {"f", &CS_VAR_TYPE_F},
        {"[", &CS_VAR_TYPE_ARRAY}};

    for (int pass = 0; pass < 2; pass++) {
        for (const auto &one : builtin) {
            EXPECT_EQ(csound->GetType(csound, one.name), one.type);
            /* another type cannot take the name */
            CS_TYPE other = *one.type;
            EXPECT_EQ(csound->AddVariableType(csound, csound->typePool, &other),
                      0);
            EXPECT_EQ(csound->GetType(csound, one.name), one.type);
        }
        int types = 0;
        for (CS_TYPE_ITEM *item = csound->typePool->head; item != nullptr;
             item = item->next, types++) {
            CS_VAR_MEM slot = {};
            slot.varType = item->cstype;
            const cs_float *arg = &slot.value;
            const CS_TYPE *type = item->cstype;
            SCOPED_TRACE(type->varTypeName);
            EXPECT_EQ(IS_ASIG_ARG(arg), type == csound->GetType(csound, "a"));
            EXPECT_EQ(IS_STR_ARG(arg), type == csound->GetType(csound, "S"));
            EXPECT_EQ(IS_KSIG_ARG(arg), type == csound->GetType(csound, "k"));
            EXPECT_EQ(IS_INIT_ARG(arg), type == csound->GetType(csound, "i"));
            EXPECT_EQ(IS_FSIG_ARG(arg), type == csound->GetType(csound, "f"));
            EXPECT_EQ(IS_ARRAY_ARG(arg), type == csound->GetType(csound, "["));
        }
        EXPECT_GE(types, 18);
        csoundReset(csound);
    }
}
#endif

//void test_array_name_variable_clashing(void)
//{
//    CSOUND* csound = csoundCreate(NULL);
//    
//    TYPE_POOL* pool = csound->typePool;
//    CS_VAR_POOL* varPool = csound->engineState.varPool;
//
//    csoundAddStandardTypes(csound, pool);
//    
//    CS_VARIABLE* var = csoundCreateVariable(csound, pool, (CS_TYPE*)&CS_VAR_TYPE_A, "a1", NULL);
//    CU_ASSERT_PTR_NOT_NULL(var);
//    //printf("Var type created: %s\n", var->varType->varTypeName);
//
//    csoundAddVariable(varPool, var);
//    
//    CS_VARIABLE* var2 = csoundFindVariableWithName(csound, varPool, "a1");
//    CU_ASSERT_PTR_EQUAL(var, var2);
//    // should return "a1", as "[a;1" is originally a1[]
//    var2 = csoundFindVariableWithName(csound, varPool, "[a;1");
//    CU_ASSERT_PTR_EQUAL(var, var2);
//    
//}
