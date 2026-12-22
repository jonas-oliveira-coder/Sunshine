/**
 * @file src/platform/linux/camera_receiver.h
 * @brief TCP-to-v4l2loopback virtual camera receiver for Moonlight clients.
 */
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "src/platform/common.h"

namespace platf::camera {
  constexpr uint16_t kCameraPort = 48017;
  constexpr uint32_t kFrameMagic = 0x4D43414Du;  // "MCAM"
  constexpr uint32_t kMaxFrameSize = 4u * 1024u * 1024u;

  /**
   * @brief Sanitize a client device name for PipeWire node naming.
   */
  std::string sanitize_device_name(std::string_view raw);

  /**
   * @brief Parse a 12-byte big-endian Moonlight camera frame header and return the payload length.
   * @return Payload size in bytes when magic and bounds are valid, otherwise std::nullopt.
   */
  std::optional<uint32_t> parse_frame_header(const uint8_t *header, size_t len);

  /**
   * @brief Start the background virtual camera receiver on TCP port 48017.
   *
   * @return Guard object that stops the receiver and closes sockets/devices on destruction.
   */
  std::unique_ptr<platf::deinit_t> start();
}  // namespace platf::camera
