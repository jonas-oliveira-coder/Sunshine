/**
 * @file tests/unit/test_usb_tunnel.cpp
 * @brief Test src/platform/linux/adb_tunnel.*.
 */

#ifdef __linux__

// test includes
#include "../tests_common.h"

// local includes
#include <src/platform/linux/adb_tunnel.h>

#include <cstdint>
#include <vector>

TEST(UsbTunnelTest, EncodesAndDecodesUdpFrameHeader) {
  std::vector<uint8_t> payload = {0xAA, 0xBB, 0xCC};
  auto framed = platf::adb::encode_udp_frame(47998, payload);
  uint16_t port = 0;
  std::vector<uint8_t> decoded;
  ASSERT_TRUE(platf::adb::decode_udp_frame(framed, port, decoded));
  EXPECT_EQ(port, 47998);
  EXPECT_EQ(decoded, payload);
}

TEST(UsbTunnelTest, RejectsTruncatedOrInvalidFrame) {
  std::vector<uint8_t> too_short = {0xBB, 0x7E, 0x00};
  uint16_t port = 0;
  std::vector<uint8_t> decoded;
  EXPECT_FALSE(platf::adb::decode_udp_frame(too_short, port, decoded));

  // Header claims 5 bytes, but only 2 bytes follow
  std::vector<uint8_t> truncated_payload = {0xBB, 0x7E, 0x00, 0x05, 0x01, 0x02};
  EXPECT_FALSE(platf::adb::decode_udp_frame(truncated_payload, port, decoded));
}

TEST(UsbTunnelTest, EncodesAndDecodesEmptyPayloadAndAllChannels) {
  for (uint16_t channel : {uint16_t {47998}, uint16_t {47999}, uint16_t {48000}}) {
    std::vector<uint8_t> empty_payload;
    auto framed = platf::adb::encode_udp_frame(channel, empty_payload);
    ASSERT_EQ(framed.size(), 4U);
    uint16_t port = 0;
    std::vector<uint8_t> decoded = {0xFF};
    ASSERT_TRUE(platf::adb::decode_udp_frame(framed, port, decoded));
    EXPECT_EQ(port, channel);
    EXPECT_TRUE(decoded.empty());
  }
}

#endif
