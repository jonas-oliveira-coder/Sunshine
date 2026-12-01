/**
 * @file tests/unit/test_nvhttp_display_mode.cpp
 * @brief Test displayMode parsing and active-session protocol helpers.
 */

// test includes
#include "../tests_common.h"

// standard includes
#include <sstream>
#include <string>
#include <vector>

// lib includes
#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/xml_parser.hpp>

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

TEST(NvHttpDisplayModeTest, MakeLaunchSessionParsesDisplayModeAndTargetSessionId) {
  SimpleWeb::CaseInsensitiveMultimap default_args {
    {"rikey", "00112233445566778899AABBCCDDEEFF"},
    {"rikeyid", "1"},
    {"mode", "1920x1080x60"},
  };
  const auto default_session = nvhttp::test_support::make_launch_session(false, default_args);
  ASSERT_NE(default_session, nullptr);
  EXPECT_EQ(default_session->display_mode, rtsp_stream::display_mode_e::extend_virtual);
  EXPECT_EQ(default_session->target_session_id, 0u);

  SimpleWeb::CaseInsensitiveMultimap join_args {
    {"rikey", "00112233445566778899AABBCCDDEEFF"},
    {"rikeyid", "2"},
    {"mode", "1920x1080x60"},
    {"displayMode", "join_session"},
    {"targetSessionId", "42"},
  };
  const auto join_session = nvhttp::test_support::make_launch_session(false, join_args);
  ASSERT_NE(join_session, nullptr);
  EXPECT_EQ(join_session->display_mode, rtsp_stream::display_mode_e::join_session);
  EXPECT_EQ(join_session->target_session_id, 42u);

  SimpleWeb::CaseInsensitiveMultimap negative_args {
    {"rikey", "00112233445566778899AABBCCDDEEFF"},
    {"rikeyid", "3"},
    {"mode", "1920x1080x60"},
    {"displayMode", "device_only"},
    {"targetSessionId", "-5"},
  };
  const auto device_session = nvhttp::test_support::make_launch_session(false, negative_args);
  ASSERT_NE(device_session, nullptr);
  EXPECT_EQ(device_session->display_mode, rtsp_stream::display_mode_e::device_only);
  EXPECT_EQ(device_session->target_session_id, 0u);
}

TEST(NvHttpDisplayModeTest, SerializesActiveSessionsXmlAndRejectsMissingJoinTargetWith404) {
  const std::vector<rtsp_stream::active_session_info_t> sessions {
    {
      .id = 7,
      .client_name = "Tablet",
      .display_mode = rtsp_stream::display_mode_e::extend_virtual,
      .output_name = "SUNSHINE-V1",
    },
    {
      .id = 9,
      .client_name = "Phone",
      .display_mode = rtsp_stream::display_mode_e::mirror_pc,
      .output_name = "DP-1",
    },
  };

  const auto xml = nvhttp::test_support::serialize_active_sessions_xml(sessions);
  boost::property_tree::ptree parsed;
  std::istringstream ss(xml);
  boost::property_tree::read_xml(ss, parsed);

  const auto &active_sessions = parsed.get_child("root.ActiveSessions");
  std::vector<std::string> ids;
  for (const auto &[tag, child] : active_sessions) {
    if (tag == "Session") {
      ids.push_back(child.get<std::string>("<xmlattr>.id"));
      if (ids.back() == "7") {
        EXPECT_EQ(child.get<std::string>("<xmlattr>.clientName"), "Tablet");
        EXPECT_EQ(child.get<std::string>("<xmlattr>.displayMode"), "extend_virtual");
        EXPECT_EQ(child.get<std::string>("<xmlattr>.outputName"), "SUNSHINE-V1");
      } else {
        EXPECT_EQ(child.get<std::string>("<xmlattr>.id"), "9");
        EXPECT_EQ(child.get<std::string>("<xmlattr>.clientName"), "Phone");
        EXPECT_EQ(child.get<std::string>("<xmlattr>.displayMode"), "mirror_pc");
        EXPECT_EQ(child.get<std::string>("<xmlattr>.outputName"), "DP-1");
      }
    }
  }
  ASSERT_EQ(ids.size(), 2u);

  rtsp_stream::launch_session_t missing_target {};
  missing_target.display_mode = rtsp_stream::display_mode_e::join_session;
  missing_target.target_session_id = 999999;
  int status_code = 0;
  std::string status_message;
  EXPECT_FALSE(nvhttp::test_support::validate_join_target_or_404(missing_target, status_code, status_message));
  EXPECT_EQ(status_code, 404);
  EXPECT_FALSE(status_message.empty());

  rtsp_stream::launch_session_t normal_launch {};
  normal_launch.display_mode = rtsp_stream::display_mode_e::extend_virtual;
  EXPECT_TRUE(nvhttp::test_support::validate_join_target_or_404(normal_launch, status_code, status_message));
  EXPECT_EQ(status_code, 200);
}
