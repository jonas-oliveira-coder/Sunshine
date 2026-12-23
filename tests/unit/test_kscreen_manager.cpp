/**
 * @file tests/unit/test_kscreen_manager.cpp
 * @brief Unit tests for KDE KScreen manager, physical backup failsafe, and layout memory.
 */

#include "../tests_common.h"

#ifdef __linux__

  #include "src/platform/linux/kscreen_manager.h"

  #include <filesystem>
  #include <fstream>

TEST(KScreenManagerTest, DeterministicNameAndIsolatedLayoutPersistence) {
  auto name1 = platf::kscreen::virtual_output_name_for_client("client-abc");
  auto name2 = platf::kscreen::virtual_output_name_for_client("client-abc");
  EXPECT_EQ(name1, name2);
  EXPECT_TRUE(name1.starts_with("Sunshine-"));
  EXPECT_EQ(name1.size(), std::string("Sunshine-").size() + 8);

  auto name_other = platf::kscreen::virtual_output_name_for_client("client-xyz");
  EXPECT_NE(name1, name_other);

  auto tmp = std::filesystem::temp_directory_path() / "test_layouts.json";
  std::filesystem::remove(tmp);

  platf::kscreen::kscreen_output_state_t st {1920, 0, 1, 1.0, 2};
  platf::kscreen::save_extended_layout("client-abc", name1, tmp, st);

  auto loaded = platf::kscreen::load_extended_layout("client-abc", tmp);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->x, 1920);
  EXPECT_EQ(loaded->y, 0);
  EXPECT_EQ(loaded->rotation, 1);
  EXPECT_DOUBLE_EQ(loaded->scale, 1.0);
  EXPECT_EQ(loaded->priority, 2);

  // Another client should not see client-abc's layout
  EXPECT_FALSE(platf::kscreen::load_extended_layout("client-xyz", tmp).has_value());

  std::filesystem::remove(tmp);
}

TEST(KScreenManagerTest, BackupFileRoundTripForCrashRecovery) {
  auto backup = std::filesystem::temp_directory_path() / "test_backup.json";
  std::filesystem::remove(backup);

  ASSERT_TRUE(platf::kscreen::write_physical_backup(backup, {"eDP-1", "HDMI-A-1"}));
  auto outputs = platf::kscreen::read_physical_backup(backup);
  ASSERT_EQ(outputs.size(), 2u);
  EXPECT_EQ(outputs[0], "eDP-1");
  EXPECT_EQ(outputs[1], "HDMI-A-1");

  std::filesystem::remove(backup);
}

TEST(KScreenManagerTest, ParsesKScreenDoctorJsonAndFiltersPhysicalOutputs) {
  constexpr const char *sample_json = R"({
    "outputs": [
      {
        "name": "eDP-1",
        "connected": true,
        "enabled": true,
        "pos": { "x": 0, "y": 0 },
        "rotation": 1,
        "scale": 1.25,
        "priority": 1
      },
      {
        "name": "HDMI-A-1",
        "connected": true,
        "enabled": false,
        "pos": { "x": 0, "y": 0 },
        "rotation": 1,
        "scale": 1.0,
        "priority": 0
      },
      {
        "name": "Sunshine-1234abcd",
        "connected": true,
        "enabled": true,
        "pos": { "x": 1920, "y": 0 },
        "rotation": 1,
        "scale": 1.0,
        "priority": 2
      }
    ]
  })";

  auto parsed = platf::kscreen::parse_kscreen_doctor_json(sample_json);
  ASSERT_EQ(parsed.size(), 3u);

  auto phys = platf::kscreen::filter_physical_enabled_outputs(parsed, "Sunshine-1234abcd");
  ASSERT_EQ(phys.size(), 1u);
  EXPECT_EQ(phys[0], "eDP-1");

  auto vstate = platf::kscreen::find_output_state(parsed, "Sunshine-1234abcd");
  ASSERT_TRUE(vstate.has_value());
  EXPECT_EQ(vstate->x, 1920);
  EXPECT_EQ(vstate->priority, 2);
}

TEST(KScreenManagerTest, PreservesNonEmptyBackupOnReentryAndMergesNewOutputs) {
  auto backup = std::filesystem::temp_directory_path() / "test_backup_reentry.json";
  std::filesystem::remove(backup);

  ASSERT_TRUE(platf::kscreen::preserve_or_write_physical_backup(backup, {"eDP-1", "HDMI-A-1"}));
  // Re-entry when physical monitors are already disabled returns empty list -> must preserve existing backup
  ASSERT_TRUE(platf::kscreen::preserve_or_write_physical_backup(backup, {}));
  auto outputs = platf::kscreen::read_physical_backup(backup);
  ASSERT_EQ(outputs.size(), 2u);
  EXPECT_EQ(outputs[0], "eDP-1");
  EXPECT_EQ(outputs[1], "HDMI-A-1");

  // If a new physical monitor appeared, it is merged without losing the existing ones
  ASSERT_TRUE(platf::kscreen::preserve_or_write_physical_backup(backup, {"DP-2"}));
  outputs = platf::kscreen::read_physical_backup(backup);
  ASSERT_EQ(outputs.size(), 3u);
  EXPECT_EQ(outputs[2], "DP-2");

  std::filesystem::remove(backup);
}

TEST(KScreenManagerTest, NullAndMismatchedJsonFieldsDoNotThrow) {
  constexpr const char *weird_json = R"({
    "outputs": [
      {
        "name": "eDP-1",
        "connected": null,
        "enabled": "yes",
        "pos": { "x": null, "y": "bad" },
        "rotation": null,
        "scale": "1.5",
        "priority": false
      }
    ]
  })";

  auto parsed = platf::kscreen::parse_kscreen_doctor_json(weird_json);
  ASSERT_EQ(parsed.size(), 1u);
  EXPECT_EQ(parsed[0].name, "eDP-1");
  EXPECT_FALSE(parsed[0].connected);
  EXPECT_FALSE(parsed[0].enabled);
  EXPECT_EQ(parsed[0].state.x, 0);
  EXPECT_EQ(parsed[0].state.y, 0);
  EXPECT_EQ(parsed[0].state.rotation, 1);
  EXPECT_DOUBLE_EQ(parsed[0].state.scale, 1.0);
  EXPECT_EQ(parsed[0].state.priority, 0);

  auto tmp = std::filesystem::temp_directory_path() / "test_layouts_null.json";
  std::filesystem::remove(tmp);
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << R"({"client-null": {"x": null, "y": "bad", "rotation": true, "scale": null, "priority": "1"}})";
  }
  auto loaded = platf::kscreen::load_extended_layout("client-null", tmp);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded->x, 0);
  EXPECT_EQ(loaded->y, 0);
  EXPECT_EQ(loaded->rotation, 1);
  EXPECT_DOUBLE_EQ(loaded->scale, 1.0);
  EXPECT_EQ(loaded->priority, 0);

  std::filesystem::remove(tmp);
}

TEST(KScreenManagerTest, DeviceOnlySessionRefCountOnlyRestoresOnLastRelease) {
  auto backup = std::filesystem::temp_directory_path() / "test_backup_refcount.json";
  std::filesystem::remove(backup);
  ASSERT_TRUE(platf::kscreen::write_physical_backup(backup, {}));
  ASSERT_TRUE(std::filesystem::exists(backup));

  const int baseline = platf::kscreen::active_device_only_sessions();
  {
    platf::kscreen::device_only_guard_t guard1(backup);
    EXPECT_EQ(platf::kscreen::active_device_only_sessions(), baseline + 1);
    {
      platf::kscreen::device_only_guard_t guard2(backup);
      EXPECT_EQ(platf::kscreen::active_device_only_sessions(), baseline + 2);
    }
    EXPECT_EQ(platf::kscreen::active_device_only_sessions(), baseline + 1);
    // First release must NOT restore/remove the backup while a second session is active
    EXPECT_TRUE(std::filesystem::exists(backup));
  }

  EXPECT_EQ(platf::kscreen::active_device_only_sessions(), baseline);
  if (baseline == 0) {
    // Last release triggers restore_physical_outputs(), which cleans up the empty backup file
    EXPECT_FALSE(std::filesystem::exists(backup));
  }
  std::filesystem::remove(backup);
}

TEST(KScreenManagerTest, EmptyKScreenDoctorJsonReturnsEmptyList) {
  EXPECT_TRUE(platf::kscreen::parse_kscreen_doctor_json("").empty());
  EXPECT_TRUE(platf::kscreen::parse_kscreen_doctor_json("{}").empty());
  EXPECT_TRUE(platf::kscreen::parse_kscreen_doctor_json(R"({"outputs": []})").empty());
}

TEST(KScreenManagerTest, ResolvesVirtualPrefixedOutputNamesAndFiltersThem) {
  constexpr const char *sample_json = R"({
    "outputs": [
      {
        "name": "eDP-1",
        "connected": true,
        "enabled": true,
        "pos": { "x": 0, "y": 0 },
        "rotation": 1,
        "scale": 1.0,
        "priority": 1
      },
      {
        "name": "Virtual-Sunshine-e9cb8efd",
        "connected": true,
        "enabled": true,
        "pos": { "x": 1920, "y": 0 },
        "rotation": 2,
        "scale": 1.0,
        "priority": 2
      }
    ]
  })";

  auto parsed = platf::kscreen::parse_kscreen_doctor_json(sample_json);
  ASSERT_EQ(parsed.size(), 2u);

  EXPECT_EQ(platf::kscreen::resolve_output_name(parsed, "Sunshine-e9cb8efd"), "Virtual-Sunshine-e9cb8efd");
  EXPECT_EQ(platf::kscreen::resolve_output_name(parsed, "Virtual-Sunshine-e9cb8efd"), "Virtual-Sunshine-e9cb8efd");
  EXPECT_EQ(platf::kscreen::resolve_output_name(parsed, "Sunshine-00000000"), "Sunshine-00000000");

  auto phys = platf::kscreen::filter_physical_enabled_outputs(parsed, "Sunshine-e9cb8efd");
  ASSERT_EQ(phys.size(), 1u);
  EXPECT_EQ(phys[0], "eDP-1");

  auto vstate = platf::kscreen::find_output_state(parsed, "Sunshine-e9cb8efd");
  ASSERT_TRUE(vstate.has_value());
  EXPECT_EQ(vstate->x, 1920);
  EXPECT_EQ(vstate->rotation, 2);
}

TEST(KScreenManagerTest, FilterExcludesVirtualOutputsAndComputesNonOverlappingX) {
  constexpr const char *sample_json = R"({
    "outputs": [
      {
        "name": "DP-9",
        "connected": true,
        "enabled": true,
        "pos": { "x": 0, "y": 0 },
        "size": { "width": 768, "height": 1366 },
        "rotation": 8,
        "scale": 1.0,
        "priority": 2
      },
      {
        "name": "eDP-1",
        "connected": true,
        "enabled": true,
        "pos": { "x": 768, "y": 225 },
        "size": { "width": 1920, "height": 1080 },
        "rotation": 1,
        "scale": 1.25,
        "priority": 1
      },
      {
        "name": "Virtual-Sunshine-e9cb8efd",
        "connected": true,
        "enabled": true,
        "pos": { "x": 0, "y": 0 },
        "size": { "width": 1920, "height": 1080 },
        "rotation": 1,
        "scale": 1.0,
        "priority": 1
      },
      {
        "name": "Sunshine-deadbeef",
        "connected": true,
        "enabled": true,
        "pos": { "x": 3000, "y": 0 },
        "size": { "width": 1280, "height": 720 },
        "rotation": 1,
        "scale": 1.0,
        "priority": 3
      }
    ]
  })";

  auto parsed = platf::kscreen::parse_kscreen_doctor_json(sample_json);
  ASSERT_EQ(parsed.size(), 4u);
  EXPECT_EQ(parsed[0].width, 768);
  EXPECT_EQ(parsed[0].height, 1366);

  auto phys = platf::kscreen::filter_physical_enabled_outputs(parsed, "Virtual-Sunshine-e9cb8efd");
  ASSERT_EQ(phys.size(), 2u);
  EXPECT_EQ(phys[0], "DP-9");
  EXPECT_EQ(phys[1], "eDP-1");

  EXPECT_EQ(platf::kscreen::compute_non_overlapping_x(parsed, "Virtual-Sunshine-e9cb8efd"), 768 + 1536);

  // Virtual-Sunshine at 0,0 overlaps DP-9 -> must snap to rightmost physical edge (2304, 225)
  const auto snapped = platf::kscreen::compute_contiguous_position(
    parsed,
    "Virtual-Sunshine-e9cb8efd",
    platf::kscreen::kscreen_output_state_t {0, 0, 1, 1.0, 1}
  );
  EXPECT_EQ(snapped.first, 2304);
  EXPECT_EQ(snapped.second, 225);

  // Already touching eDP-1 on the right without overlap -> keep proposed position
  const auto kept = platf::kscreen::compute_contiguous_position(
    parsed,
    "Virtual-Sunshine-e9cb8efd",
    platf::kscreen::kscreen_output_state_t {2304, 225, 1, 1.0, 1}
  );
  EXPECT_EQ(kept.first, 2304);
  EXPECT_EQ(kept.second, 225);

  // Disconnected with a gap (e.g. x=3000) -> snap back to 2304, 225
  const auto closed_gap = platf::kscreen::compute_contiguous_position(
    parsed,
    "Virtual-Sunshine-e9cb8efd",
    platf::kscreen::kscreen_output_state_t {3000, 225, 1, 1.0, 1}
  );
  EXPECT_EQ(closed_gap.first, 2304);
  EXPECT_EQ(closed_gap.second, 225);
}

TEST(KScreenManagerTest, BuildsHostSpawnArgvInFlatpak) {
  EXPECT_FALSE(platf::kscreen::is_flatpak_sandbox(nullptr));
  EXPECT_FALSE(platf::kscreen::is_flatpak_sandbox(""));
  EXPECT_TRUE(platf::kscreen::is_flatpak_sandbox("dev.lizardbyte.app.Sunshine"));

  const auto host_argv = platf::kscreen::build_kscreen_command_argv({"-j"}, false);
  ASSERT_EQ(host_argv.size(), 2u);
  EXPECT_EQ(host_argv[0], "kscreen-doctor");
  EXPECT_EQ(host_argv[1], "-j");

  const auto flatpak_argv = platf::kscreen::build_kscreen_command_argv({"-j"}, true);
  ASSERT_EQ(flatpak_argv.size(), 4u);
  EXPECT_EQ(flatpak_argv[0], "flatpak-spawn");
  EXPECT_EQ(flatpak_argv[1], "--host");
  EXPECT_EQ(flatpak_argv[2], "kscreen-doctor");
  EXPECT_EQ(flatpak_argv[3], "-j");
}

TEST(KScreenManagerTest, ExcludesPortalVirtualOutputFromPhysicalOutputs) {
  constexpr const char *sample_json = R"({
    "outputs": [
      { "name": "eDP-1", "connected": true, "enabled": true, "pos": {"x": 0, "y": 0}, "size": {"width": 1920, "height": 1080} },
      { "name": "Virtual-virtual-xdp-kde-dev.lizardbyte.app.Sunshine", "connected": true, "enabled": true, "pos": {"x": 1920, "y": 0}, "size": {"width": 1920, "height": 1080} }
    ]
  })";
  const auto parsed = platf::kscreen::parse_kscreen_doctor_json(sample_json);
  const auto phys = platf::kscreen::filter_physical_enabled_outputs(parsed, "Virtual-virtual-xdp-kde-dev.lizardbyte.app.Sunshine");
  ASSERT_EQ(phys.size(), 1u);
  EXPECT_EQ(phys[0], "eDP-1");
}

#endif
