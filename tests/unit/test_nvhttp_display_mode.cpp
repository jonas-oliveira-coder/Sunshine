/**
 * @file tests/unit/test_nvhttp_display_mode.cpp
 * @brief Test displayMode parsing and active-session protocol helpers.
 */

// test includes
#include "../tests_common.h"

// local includes
#include <src/nvhttp.h>
#include <src/rtsp.h>

TEST(NvHttpDisplayModeTest, ParsesDisplayModeAndTargetSession) {
  EXPECT_EQ(nvhttp::parse_display_mode("mirror_pc"), rtsp_stream::display_mode_e::mirror_pc);
  EXPECT_EQ(nvhttp::parse_display_mode("extend_virtual"), rtsp_stream::display_mode_e::extend_virtual);
  EXPECT_EQ(nvhttp::parse_display_mode("device_only"), rtsp_stream::display_mode_e::device_only);
  EXPECT_EQ(nvhttp::parse_display_mode("join_session"), rtsp_stream::display_mode_e::join_session);
  EXPECT_EQ(nvhttp::parse_display_mode("unknown"), rtsp_stream::display_mode_e::extend_virtual);
  EXPECT_EQ(nvhttp::parse_display_mode(""), rtsp_stream::display_mode_e::extend_virtual);

  EXPECT_EQ(nvhttp::display_mode_to_string(rtsp_stream::display_mode_e::mirror_pc), "mirror_pc");
  EXPECT_EQ(nvhttp::display_mode_to_string(rtsp_stream::display_mode_e::extend_virtual), "extend_virtual");
  EXPECT_EQ(nvhttp::display_mode_to_string(rtsp_stream::display_mode_e::device_only), "device_only");
  EXPECT_EQ(nvhttp::display_mode_to_string(rtsp_stream::display_mode_e::join_session), "join_session");
}

TEST(NvHttpDisplayModeTest, LaunchSessionDefaultsAndInvalidTargetLookup) {
  rtsp_stream::launch_session_t session {};
  EXPECT_EQ(session.display_mode, rtsp_stream::display_mode_e::extend_virtual);
  EXPECT_EQ(session.target_session_id, 0u);
  EXPECT_FALSE(rtsp_stream::has_active_session(0));
  EXPECT_FALSE(rtsp_stream::has_active_session(999999));
  EXPECT_EQ(rtsp_stream::find_session_group_key(0), nullptr);
  EXPECT_EQ(rtsp_stream::find_session_group_key(999999), nullptr);
}
