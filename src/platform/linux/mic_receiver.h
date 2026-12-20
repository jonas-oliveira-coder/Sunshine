/**
 * @file src/platform/linux/mic_receiver.h
 * @brief TCP-to-PulseAudio/PipeWire virtual microphone receiver for Moonlight clients.
 */
#pragma once

#include <memory>

#include "src/platform/common.h"

namespace platf::mic {
  /**
   * @brief Start the background virtual microphone receiver on TCP port 48016.
   *
   * @return Guard object that stops the receiver and cleans up virtual sources on destruction.
   */
  std::unique_ptr<platf::deinit_t> start();
}  // namespace platf::mic
