/**
 * @file tests/unit/platform/linux/test_camera_receiver.cpp
 * @brief Unit tests for Moonlight virtual camera receiver frame parsing.
 */

#include "../../../tests_common.h"

#ifdef __linux__

  #include "src/platform/linux/camera_receiver.h"

  #include <array>

TEST(CameraReceiverTest, ParsesValidFrameHeader) {
  const std::array<uint8_t, 12> hdr {
    0x4D, 0x43, 0x41, 0x4D,  // "MCAM"
    0x00, 0x00, 0x12, 0x34,  // length = 0x1234 (4660)
    0x00, 0x00, 0x00, 0x00   // flags
  };
  const auto len = platf::camera::parse_frame_header(hdr.data(), hdr.size());
  ASSERT_TRUE(len.has_value());
  EXPECT_EQ(*len, 0x1234u);
}

TEST(CameraReceiverTest, RejectsInvalidMagicZeroOrOversizedLength) {
  const std::array<uint8_t, 12> bad_magic {
    0x00, 0x43, 0x41, 0x4D,
    0x00, 0x00, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00
  };
  EXPECT_FALSE(platf::camera::parse_frame_header(bad_magic.data(), bad_magic.size()).has_value());

  const std::array<uint8_t, 12> zero_len {
    0x4D, 0x43, 0x41, 0x4D,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00
  };
  EXPECT_FALSE(platf::camera::parse_frame_header(zero_len.data(), zero_len.size()).has_value());

  const std::array<uint8_t, 12> too_big {
    0x4D, 0x43, 0x41, 0x4D,
    0x01, 0x00, 0x00, 0x00,  // 16 MB > kMaxFrameSize
    0x00, 0x00, 0x00, 0x00
  };
  EXPECT_FALSE(platf::camera::parse_frame_header(too_big.data(), too_big.size()).has_value());
  EXPECT_FALSE(platf::camera::parse_frame_header(too_big.data(), 8).has_value());
}

TEST(CameraReceiverTest, SanitizesDeviceNames) {
  EXPECT_EQ(platf::camera::sanitize_device_name("SM-T531"), "SM-T531");
  EXPECT_EQ(platf::camera::sanitize_device_name("  Galaxy.S23 Ultra!  "), "Galaxy-S23 Ultra");
  EXPECT_EQ(platf::camera::sanitize_device_name("..."), "Moonlight");
}

#endif
