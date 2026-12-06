#define __BUILDING_LIBCSOUND

extern "C" {
#include "array_ops.h"
#include "arrays_internal.h"
#include "csound_standard_types.h"
}
#include "gtest/gtest.h"

namespace {
class SliceViewTests : public ::testing::Test {
protected:
  void SetUp() override
  {
    csound = csoundCreate(nullptr, nullptr);
    ASSERT_NE(nullptr, csound);
    csoundCreateMessageBuffer(csound, 0);
    csoundSetOption(csound, "-m4");
  }

  void TearDown() override
  {
    csound_free_array_storage(csound, &source);
    csound_free_array_storage(csound, &view);
    csound_free_array_storage(csound, &inner);
    csound_free_array_storage(csound, &other);
    csoundDestroy(csound);
  }

  void makeArray(ARRAYDAT &array, int32_t length)
  {
    array.arrayType = &CS_VAR_TYPE_K;
    ASSERT_EQ(OK, tabinit(csound, &array, length, nullptr));
    for (int32_t i = 0; i < length; ++i)
      array.data[i] = (cs_float)(10 * (i + 1));
  }

  CSOUND *csound = nullptr;
  ARRAYDAT source{};
  ARRAYDAT view{};
  ARRAYDAT inner{};
  ARRAYDAT other{};
};

TEST_F(SliceViewTests, CreatesAliasDescriptor)
{
  makeArray(source, 5);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 3,
                                         nullptr));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_FALSE(csound_array_has_views(csound, &view));
  EXPECT_TRUE(csound_array_has_views(csound, &source));
  EXPECT_EQ(1, view.dimensions);
  EXPECT_EQ(3, view.sizes[0]);
  EXPECT_EQ(0u, view.allocated);
  EXPECT_EQ(source.data + 1, view.data);
  EXPECT_EQ(source.arrayMemberSize, view.arrayMemberSize);
  EXPECT_EQ(3 * sizeof(cs_float), csound_array_allocated_bytes(csound, &view));

  view.data[0] = 99;
  EXPECT_EQ(99, source.data[1]);
  source.data[2] = 77;
  EXPECT_EQ(77, view.data[1]);
}

TEST_F(SliceViewTests, SourceMayBeFreedBeforeView)
{
  makeArray(source, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 0, 2,
                                         nullptr));
  csound_free_array_storage(csound, &source);
  EXPECT_EQ(nullptr, source.data);
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  view.data[1] = 42;
  EXPECT_EQ(42, view.data[1]);
  csound_free_array_storage(csound, &view);
  EXPECT_FALSE(csound_array_is_view(csound, &view));
}

TEST_F(SliceViewTests, ViewMayBeFreedBeforeSource)
{
  makeArray(source, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  csound_free_array_storage(csound, &view);
  EXPECT_FALSE(csound_array_has_views(csound, &source));
  source.data[1] = 13;
  EXPECT_EQ(13, source.data[1]);
}

TEST_F(SliceViewTests, SourceCanGrowAgainAfterLastViewIsFreed)
{
  makeArray(source, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  csound_free_array_storage(csound, &view);
  EXPECT_EQ(OK, tabinit(csound, &source, 8, nullptr));
  EXPECT_EQ(8, source.sizes[0]);
  EXPECT_GE(source.allocated, 8 * sizeof(cs_float));
}

TEST_F(SliceViewTests, PerfWriteAfterViewsEndAllowsANewView)
{
  makeArray(source, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  csound_free_array_storage(csound, &view);
  /* A performance write after the last view releases the sidecar rather than
     pinning the primitive array as write-owned. */
  ASSERT_EQ(OK, csound_array_prepare_write_impl(csound, &source, nullptr, 0));
  EXPECT_EQ(nullptr, source.storage);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 0, 2,
                                         nullptr));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
}

TEST_F(SliceViewTests, NestedViewsAddTheirOffsets)
{
  makeArray(source, 6);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 4,
                                         nullptr));
  ASSERT_EQ(OK, csound_array_view_create(csound, &inner, &view, 2, 2,
                                         nullptr));
  EXPECT_EQ(source.data + 3, inner.data);
  EXPECT_EQ(2, inner.sizes[0]);
  /* The intermediate view may be released; the inner view keeps the owner
     buffer alive and still points at the same memory. */
  csound_free_array_storage(csound, &view);
  EXPECT_TRUE(csound_array_is_view(csound, &inner));
  inner.data[0] = 55;
  EXPECT_EQ(55, source.data[3]);
}

TEST_F(SliceViewTests, UpdatesBoundsInPlace)
{
  makeArray(source, 6);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 2, 2,
                                         nullptr));
  cs_float *const data = view.data;
  ASSERT_EQ(OK, csound_array_view_update(csound, &view, &source, 0, 4));
  EXPECT_EQ(source.data, view.data);
  EXPECT_EQ(4, view.sizes[0]);
  EXPECT_EQ(4 * sizeof(cs_float), csound_array_allocated_bytes(csound, &view));
  EXPECT_NE(data, view.data);
}

TEST_F(SliceViewTests, RefusesToGrowSourceWithLiveViews)
{
  makeArray(source, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  EXPECT_EQ(NOTOK, tabinit(csound, &source, 5, nullptr));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_EQ(4, source.sizes[0]);
  EXPECT_EQ(4 * sizeof(cs_float), source.allocated);
}

TEST_F(SliceViewTests, RefusesWholeArrayReplacementOfSource)
{
  makeArray(source, 4);
  makeArray(other, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  EXPECT_EQ(NOTOK, csound_array_copy_independent(
                     csound, &source, &other, nullptr,
                     CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
  EXPECT_EQ(10, source.data[0]);
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_EQ(20, view.data[0]);
}

TEST_F(SliceViewTests, RefusesToReplaceSourceWithLiveViews)
{
  makeArray(source, 4);
  makeArray(other, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  /* Using a source that still has live slices as another view's destination
     must be refused rather than orphaning the earlier slice. */
  EXPECT_EQ(NOTOK, csound_array_view_create(csound, &source, &other, 0, 2,
                                            nullptr));
  EXPECT_TRUE(csound_array_has_views(csound, &source));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_EQ(20, view.data[0]);
  EXPECT_EQ(10, source.data[0]);
}

TEST_F(SliceViewTests, EmptyViewStaysEmpty)
{
  makeArray(source, 3);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 3, 0,
                                         nullptr));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_EQ(0, view.sizes[0]);
  EXPECT_EQ(0u, csound_array_allocated_bytes(csound, &view));
}

TEST_F(SliceViewTests, SharedAssignmentRebindsViewToSource)
{
  makeArray(source, 4);
  makeArray(other, 3);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  ASSERT_EQ(OK, csound_array_copy_shared(csound, &view, &other, nullptr));
  EXPECT_TRUE(csound_array_is_view(csound, &view));
  EXPECT_EQ(other.data, view.data);
  EXPECT_EQ(3, view.sizes[0]);
  EXPECT_FALSE(csound_array_has_views(csound, &source));
  EXPECT_TRUE(csound_array_has_views(csound, &other));
  view.data[0] = 77;
  EXPECT_EQ(77, other.data[0]);
  EXPECT_EQ(20, source.data[1]);
}

TEST_F(SliceViewTests, AssignmentDetachesViewDestination)
{
  makeArray(source, 4);
  makeArray(other, 4);
  ASSERT_EQ(OK, csound_array_view_create(csound, &view, &source, 1, 2,
                                         nullptr));
  ASSERT_EQ(OK, csound_array_copy_independent(
                  csound, &view, &other, nullptr,
                  CSOUND_ARRAY_COPY_ALLOW_ALLOCATION));
  EXPECT_FALSE(csound_array_is_view(csound, &view));
  EXPECT_GT(view.allocated, 0u);
  EXPECT_EQ(other.data[0], view.data[0]);
  EXPECT_EQ(20, source.data[1]);
  EXPECT_EQ(30, source.data[2]);
}

TEST_F(SliceViewTests, RejectsNonOwningAlias)
{
  makeArray(source, 4);
  int32_t aliasSize = 4;
  ARRAYDAT alias{};
  alias.arrayType = &CS_VAR_TYPE_K;
  alias.dimensions = 1;
  alias.sizes = &aliasSize;
  alias.arrayMemberSize = sizeof(cs_float);
  alias.data = source.data;
  alias.allocated = 0;
  EXPECT_EQ(NOTOK, csound_array_view_create(csound, &view, &alias, 0, 2,
                                            nullptr));
  EXPECT_FALSE(csound_array_is_view(csound, &view));
}

TEST_F(SliceViewTests, RejectsOutOfRangeBoundsAndSelfSlice)
{
  makeArray(source, 4);
  EXPECT_EQ(NOTOK, csound_array_view_create(csound, &view, &source, 3, 2,
                                            nullptr));
  EXPECT_EQ(NOTOK, csound_array_view_create(csound, &view, &view, 1, 1,
                                            nullptr));
  EXPECT_FALSE(csound_array_is_view(csound, &view));
}
} // namespace
