/**
 * @file src/platform/linux/adb_tunnel.h
 * @brief ADB reverse port-forwarding monitor and UDP-over-TCP bridge for USB connections.
 */
#pragma once

// standard includes
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// local includes
#include "src/platform/common.h"

namespace platf::adb {
  constexpr uint16_t kTunnelBridgePort = 48015;
  constexpr uint16_t kChannelVideo = 47998;
  constexpr uint16_t kChannelControl = 47999;
  constexpr uint16_t kChannelAudio = 48000;

  /**
   * @brief Encode a UDP datagram into a multiplexed TCP tunnel frame.
   *
   * Frame layout (big-endian):
   *   [2 bytes channel_id][2 bytes length][payload]
   */
  std::vector<uint8_t> encode_udp_frame(uint16_t channel_id, const std::vector<uint8_t> &payload);

  /**
   * @brief Decode a multiplexed TCP tunnel frame into channel_id and payload.
   * @return true if the frame header is valid and the full payload is present.
   */
  bool decode_udp_frame(const std::vector<uint8_t> &frame, uint16_t &channel_id, std::vector<uint8_t> &payload);

  /**
   * @brief Parse `adb devices -l` output and return only ready physical USB device serials,
   * ignoring wireless/TCP/VPN ADB connections (such as `ip:port` or `._adb-tls-`).
   */
  std::vector<std::string> parse_ready_usb_devices(std::string_view devices_output);

  /**
   * @brief Build argv for invoking `adb`, prefixing `--host adb` when `adb_path` is `flatpak-spawn`.
   */
  std::vector<std::string> build_adb_command_argv(
    const std::string &adb_path,
    const std::vector<std::string> &args,
    bool in_flatpak
  );

  /**
   * @brief Start the background ADB reverse monitor and local TCP<->UDP bridge.
   *
   * Non-blocking. Fails silently if `adb` is not installed or no USB device is attached.
   * @return RAII handle that stops background threads and closes sockets on destruction.
   */
  std::unique_ptr<platf::deinit_t> start();
}  // namespace platf::adb
