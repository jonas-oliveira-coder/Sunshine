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

TEST(UsbTunnelTest, FiltersOutWirelessAndVpnAdbDevices) {
  constexpr const char *adb_output =
    "List of devices attached\n"
    "99ed585f063fca23       device usb:3-2 product:matisse3g model:SM_T531 device:matisse3g transport_id:1\n"
    "100.94.199.82:38877    device product:dm1qxxx model:SM_S911B device:dm1q transport_id:4\n"
    "adb-RXCX3006QCX-flwumT._adb-tls-connect._tcp\tdevice product:dm1qxxx model:SM_S911B transport_id:5\n"
    "RXCX3006QCX            offline usb:6-1 transport_id:3\n";

  const auto usb_serials = platf::adb::parse_ready_usb_devices(adb_output);
  ASSERT_EQ(usb_serials.size(), 1U);
  EXPECT_EQ(usb_serials[0], "99ed585f063fca23");
}

TEST(UsbTunnelTest, BuildsHostSpawnArgvInFlatpak) {
  const auto host_argv = platf::adb::build_adb_command_argv("/usr/bin/adb", {"devices", "-l"}, false);
  ASSERT_EQ(host_argv.size(), 3U);
  EXPECT_EQ(host_argv[0], "/usr/bin/adb");
  EXPECT_EQ(host_argv[1], "devices");
  EXPECT_EQ(host_argv[2], "-l");

  const auto flatpak_argv = platf::adb::build_adb_command_argv("/usr/bin/flatpak-spawn", {"devices", "-l"}, true);
  ASSERT_EQ(flatpak_argv.size(), 5U);
  EXPECT_EQ(flatpak_argv[0], "/usr/bin/flatpak-spawn");
  EXPECT_EQ(flatpak_argv[1], "--host");
  EXPECT_EQ(flatpak_argv[2], "adb");
  EXPECT_EQ(flatpak_argv[3], "devices");
  EXPECT_EQ(flatpak_argv[4], "-l");
}

#endif
