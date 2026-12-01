/**
 * @file tests/unit/test_touch_transform.cpp
 * @brief Unit tests for Wayland wl_output::transform to degree mapping.
 */

#include "../tests_common.h"

#include "src/input.h"

TEST(TouchTransformTest, RotatesNormalizedCoordinatesCorrectly) {
  auto r0 = input::apply_touch_rotation(0.2f, 0.8f, 0);
  EXPECT_NEAR(r0.first, 0.2f, 1e-4f);
  EXPECT_NEAR(r0.second, 0.8f, 1e-4f);

  auto r90 = input::apply_touch_rotation(0.2f, 0.8f, 90);
  EXPECT_NEAR(r90.first, 0.2f, 1e-4f);
  EXPECT_NEAR(r90.second, 0.2f, 1e-4f);

  auto r90_asym = input::apply_touch_rotation(0.2f, 0.7f, 90);
  EXPECT_NEAR(r90_asym.first, 0.3f, 1e-4f);
  EXPECT_NEAR(r90_asym.second, 0.2f, 1e-4f);

  auto r180 = input::apply_touch_rotation(0.2f, 0.8f, 180);
  EXPECT_NEAR(r180.first, 0.8f, 1e-4f);
  EXPECT_NEAR(r180.second, 0.2f, 1e-4f);

  auto r270 = input::apply_touch_rotation(0.2f, 0.7f, 270);
  EXPECT_NEAR(r270.first, 0.7f, 1e-4f);
  EXPECT_NEAR(r270.second, 0.8f, 1e-4f);
}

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
