#include <cstdint>

#include <gtest/gtest.h>

#include "nalloc/internal/slab_density.h"

TEST(SlabDensity, PolicyAndCategoriesCoverExactOccupancyBoundaries) {
  const nalloc_slab_density_policy policy{48U, false, 0U};
  EXPECT_EQ(sizeof(policy), 4U);
  EXPECT_TRUE(nalloc_slab_density_policy_is_canonical(&policy, 64U));
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 0U),
            NALLOC_SLAB_DENSITY_FULL);
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 1U),
            NALLOC_SLAB_DENSITY_DENSE);
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 16U),
            NALLOC_SLAB_DENSITY_DENSE);
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 17U),
            NALLOC_SLAB_DENSITY_SPARSE);
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 63U),
            NALLOC_SLAB_DENSITY_SPARSE);
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 64U),
            NALLOC_SLAB_DENSITY_EMPTY);
}

TEST(SlabDensity, RejectsInvalidPolicyAndOccupancy) {
  nalloc_slab_density_policy policy{0U, false, 0U};
  EXPECT_FALSE(nalloc_slab_density_policy_is_canonical(&policy, 64U));
  policy.dense_min_live = 65U;
  EXPECT_FALSE(nalloc_slab_density_policy_is_canonical(&policy, 64U));
  policy.dense_min_live = 48U;
  policy.reserved = 1U;
  EXPECT_FALSE(nalloc_slab_density_policy_is_canonical(&policy, 64U));
  policy.reserved = 0U;
  EXPECT_EQ(nalloc_slab_density_classify(&policy, 64U, 65U),
            NALLOC_SLAB_DENSITY_INVALID);
  EXPECT_EQ(nalloc_slab_density_classify(nullptr, 64U, 0U),
            NALLOC_SLAB_DENSITY_INVALID);
}
