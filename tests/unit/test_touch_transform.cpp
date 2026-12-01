/**
 * @file tests/unit/test_touch_transform.cpp
 * @brief Unit tests for Wayland wl_output::transform to degree mapping.
 */

#include "../tests_common.h"

#ifdef __linux__

  #include "src/platform/common.h"

TEST(WaylandTransformTest, MapsWlOutputTransformToDegrees) {
  EXPECT_EQ(platf::wl_transform_to_degrees(0), 0);
  EXPECT_EQ(platf::wl_transform_to_degrees(1), 90);
  EXPECT_EQ(platf::wl_transform_to_degrees(2), 180);
  EXPECT_EQ(platf::wl_transform_to_degrees(3), 270);
  EXPECT_EQ(platf::wl_transform_to_degrees(4), 0);
  EXPECT_EQ(platf::wl_transform_to_degrees(5), 90);
  EXPECT_EQ(platf::wl_transform_to_degrees(6), 180);
  EXPECT_EQ(platf::wl_transform_to_degrees(7), 270);
  EXPECT_EQ(platf::wl_transform_to_degrees(-1), 0);
}

#endif
