/**
 * @file test_core.c
 * @brief Unit tests for BlockForge core primitives, alignment arithmetic, and lifecycle.
 */

#include <string.h>
#include <sys/types.h>

#include "blockforge/core.h"
#include "blockforge/version.h"
#include "test_framework.h"

static void test_version(void)
{
    const char *ver = bf_version_string();
    ASSERT_NOT_NULL(ver);
    ASSERT_EQ(strcmp(ver, "0.1.0"), 0);
    ASSERT_EQ(BLOCKFORGE_VERSION_MAJOR, 0);
    ASSERT_EQ(BLOCKFORGE_VERSION_MINOR, 1);
    ASSERT_EQ(BLOCKFORGE_VERSION_PATCH, 0);
}

static void test_alignment_macros(void)
{
    /* Power of two checks */
    ASSERT_FALSE(BF_IS_POWER_OF_TWO(0));
    ASSERT_TRUE(BF_IS_POWER_OF_TWO(1));
    ASSERT_TRUE(BF_IS_POWER_OF_TWO(2));
    ASSERT_TRUE(BF_IS_POWER_OF_TWO(64));
    ASSERT_TRUE(BF_IS_POWER_OF_TWO(512));
    ASSERT_TRUE(BF_IS_POWER_OF_TWO(4096));
    ASSERT_FALSE(BF_IS_POWER_OF_TWO(3));
    ASSERT_FALSE(BF_IS_POWER_OF_TWO(4095));
    ASSERT_FALSE(BF_IS_POWER_OF_TWO(4097));

    /* Alignment upwards */
    ASSERT_EQ(BF_ALIGN_UP(0ULL, 4096ULL), 0ULL);
    ASSERT_EQ(BF_ALIGN_UP(1ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_UP(4095ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_UP(4096ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_UP(4097ULL, 4096ULL), 8192ULL);

    /* Alignment downwards */
    ASSERT_EQ(BF_ALIGN_DOWN(0ULL, 4096ULL), 0ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(1ULL, 4096ULL), 0ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(4095ULL, 4096ULL), 0ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(4096ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(4097ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(8191ULL, 4096ULL), 4096ULL);
    ASSERT_EQ(BF_ALIGN_DOWN(8192ULL, 4096ULL), 8192ULL);

    /* Alignment predicate */
    ASSERT_TRUE(BF_IS_ALIGNED(0ULL, 4096ULL));
    ASSERT_TRUE(BF_IS_ALIGNED(4096ULL, 4096ULL));
    ASSERT_TRUE(BF_IS_ALIGNED(8192ULL, 4096ULL));
    ASSERT_FALSE(BF_IS_ALIGNED(1ULL, 4096ULL));
    ASSERT_FALSE(BF_IS_ALIGNED(4095ULL, 4096ULL));
    ASSERT_FALSE(BF_IS_ALIGNED(4097ULL, 4096ULL));

    /* Cache line checks */
    ASSERT_EQ(BF_ALIGN_UP(1ULL, BF_CACHE_LINE_SIZE), 64ULL);
    ASSERT_EQ(BF_ALIGN_UP(64ULL, BF_CACHE_LINE_SIZE), 64ULL);
    ASSERT_EQ(BF_ALIGN_UP(65ULL, BF_CACHE_LINE_SIZE), 128ULL);
}

static void test_status_strings(void)
{
    ASSERT_NOT_NULL(bf_status_str(BF_STATUS_OK));
    ASSERT_NOT_NULL(bf_status_str(BF_ERR_IO));
    ASSERT_NOT_NULL(bf_status_str(BF_ERR_ALIGNMENT));
    ASSERT_NOT_NULL(bf_status_str(BF_ERR_OUT_OF_BOUNDS));
    ASSERT_NOT_NULL(bf_status_str(BF_ERR_CORRUPT));
    ASSERT_NOT_NULL(bf_status_str((bf_status_t)9999));

    ASSERT_EQ(strcmp(bf_status_str((bf_status_t)9999), "Unknown error status"), 0);
}

static void test_lifecycle(void)
{
    ASSERT_OK(bf_init());
    /* Re-initializing should succeed idempotently */
    ASSERT_OK(bf_init());
    bf_shutdown();
}

static void test_arch_assumptions(void)
{
    /* 64-bit pointers */
    ASSERT_EQ(sizeof(void *), 8U);
    /* 64-bit size_t */
    ASSERT_EQ(sizeof(size_t), 8U);
    /* 64-bit file offsets (LFS) */
    ASSERT_EQ(sizeof(off_t), 8U);
    /* Integer widths */
    ASSERT_EQ(sizeof(uint64_t), 8U);
    ASSERT_EQ(sizeof(uint32_t), 4U);
    ASSERT_EQ(sizeof(uint16_t), 2U);
    ASSERT_EQ(sizeof(uint8_t), 1U);
}

int main(void)
{
    TEST_SUITE_INIT("Core Foundation Tests");

    RUN_TEST(test_version);
    RUN_TEST(test_alignment_macros);
    RUN_TEST(test_status_strings);
    RUN_TEST(test_lifecycle);
    RUN_TEST(test_arch_assumptions);

    TEST_SUITE_SUMMARY();
}
