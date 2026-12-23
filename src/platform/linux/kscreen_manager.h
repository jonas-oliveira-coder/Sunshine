/**
 * @file src/platform/linux/kscreen_manager.h
 * @brief KDE Plasma KScreen display topology manager, physical failsafe backup, and layout memory.
 */
#pragma once

// standard includes
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace platf::kscreen {

  /**
   * @brief Persisted geometry and configuration state for a KScreen output.
   */
  struct kscreen_output_state_t {
    int x = 0;
    int y = 0;
    int rotation = 1;
    double scale = 1.0;
    int priority = 0;
  };

  /**
   * @brief Parsed output entry from `kscreen-doctor -j`.
   */
  struct kscreen_output_info_t {
    std::string name;
    bool connected = false;
    bool enabled = false;
    int width = 0;
    int height = 0;
    kscreen_output_state_t state;
  };

  /**
   * @brief Compute a deterministic virtual output name (`"Sunshine-" + 8 hex chars`) for a client unique_id.
   */
  std::string virtual_output_name_for_client(std::string_view unique_id);

  /**
   * @brief Parse the JSON output of `kscreen-doctor -j`.
   */
  std::vector<kscreen_output_info_t> parse_kscreen_doctor_json(std::string_view json_str);

  /**
   * @brief Resolve an output name against parsed `kscreen-doctor -j` outputs,
   * matching exact names as well as `Sunshine-<hex>` <-> `Virtual-Sunshine-<hex>`.
   */
  std::string resolve_output_name(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view output_name
  );

  /**
   * @brief Filter connected, enabled physical outputs (excluding the virtual output and any (Virtual-)Sunshine-* output).
   */
  std::vector<std::string> filter_physical_enabled_outputs(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name
  );

  /**
   * @brief Compute the rightmost edge (`max(x + logical_width)`) among still-enabled physical outputs
   * so a virtual output can be placed without overlapping `0,0` or mirroring a physical screen.
   */
  int compute_non_overlapping_x(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name
  );

  /**
   * @brief Compute a contiguous, non-overlapping `(x, y)` position for `virtual_output_name`.
   *
   * If `proposed` already touches at least one enabled physical output without overlapping any,
   * returns `{proposed.x, proposed.y}`. Otherwise snaps to `{max_right, anchor_y}` of the
   * rightmost enabled physical output so KDE KScreen never sees overlaps or gaps.
   */
  std::pair<int, int> compute_contiguous_position(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name,
    const kscreen_output_state_t &proposed
  );

  /**
   * @brief Ensure a virtual output is positioned contiguously without overlapping or leaving a gap
   * relative to enabled physical outputs via `kscreen-doctor`.
   */
  bool ensure_virtual_output_contiguous(const std::string &output_name);

  /**
   * @brief Find the state of a named output in parsed `kscreen-doctor -j` results.
   */
  std::optional<kscreen_output_state_t> find_output_state(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view output_name
  );

  /**
   * @brief Atomically write the list of physical output names to a backup JSON file.
   */
  bool write_physical_backup(const std::filesystem::path &backup_path, const std::vector<std::string> &outputs);

  /**
   * @brief Preserve any existing non-empty physical backup and merge newly enabled physical outputs.
   */
  bool preserve_or_write_physical_backup(
    const std::filesystem::path &backup_path,
    const std::vector<std::string> &current_physical
  );

  /**
   * @brief Read the list of physical output names from a backup JSON file.
   */
  std::vector<std::string> read_physical_backup(const std::filesystem::path &backup_path);

  /**
   * @brief Back up currently enabled physical outputs, set virtual output as primary, and disable physical outputs.
   */
  bool enable_device_only_mode(const std::string &virtual_output_name, const std::filesystem::path &backup_path);

  /**
   * @brief Re-enable physical outputs from the backup file (if present) and remove the backup file on success.
   */
  bool restore_physical_outputs(const std::filesystem::path &backup_path);

  /**
   * @brief Enable any currently disabled physical outputs via kscreen-doctor.
   *
   * Used when entering non-exclusive modes so KWin's per-output saved topology
   * from a prior device_only session cannot leave physical displays disabled.
   *
   * @return `true` when physical outputs are enabled (or none were disabled).
   */
  bool ensure_physical_outputs_enabled();

  /**
   * @brief Acquire a reference-counted lease for an active device_only session.
   */
  void acquire_device_only_session();

  /**
   * @brief Release a reference-counted lease for an active device_only session,
   * restoring physical outputs only when the last lease is released.
   */
  bool release_device_only_session(const std::filesystem::path &backup_path);

  /**
   * @brief Return the current number of active device_only session leases (for testing/diagnostics).
   */
  int active_device_only_sessions();

  /**
   * @brief RAII guard that holds a device_only session lease for its lifetime.
   */
  class device_only_guard_t {
  public:
    explicit device_only_guard_t(std::filesystem::path backup_path):
        _backup_path(std::move(backup_path)),
        _active(true) {
      acquire_device_only_session();
    }

    ~device_only_guard_t() {
      release();
    }

    device_only_guard_t(const device_only_guard_t &) = delete;
    device_only_guard_t &operator=(const device_only_guard_t &) = delete;

    device_only_guard_t(device_only_guard_t &&other) noexcept:
        _backup_path(std::move(other._backup_path)),
        _active(other._active) {
      other._active = false;
    }

    device_only_guard_t &operator=(device_only_guard_t &&other) noexcept {
      if (this != &other) {
        release();
        _backup_path = std::move(other._backup_path);
        _active = other._active;
        other._active = false;
      }
      return *this;
    }

    void release() {
      if (_active) {
        _active = false;
        release_device_only_session(_backup_path);
      }
    }

  private:
    std::filesystem::path _backup_path;
    bool _active = false;
  };

  /**
   * @brief Check whether Sunshine is running inside a Flatpak sandbox.
   * @param flatpak_id_env Value of the FLATPAK_ID environment variable.
   */
  bool is_flatpak_sandbox(const char *flatpak_id_env);

  /**
   * @brief Build argv for invoking `kscreen-doctor`, prefixing `flatpak-spawn --host` when inside Flatpak.
   */
  std::vector<std::string> build_kscreen_command_argv(const std::vector<std::string> &args, bool in_flatpak);

  /**
   * @brief Query current KScreen outputs by running `kscreen-doctor -j`.
   */
  std::vector<kscreen_output_info_t> query_kscreen_outputs();

  /**
   * @brief Apply a saved position, rotation, scale, and priority to an output via `kscreen-doctor`.
   */
  bool apply_output_state(const std::string &output_name, const kscreen_output_state_t &state);

  /**
   * @brief Reset an output's rotation to normal (`rotation.none`) via `kscreen-doctor`.
   */
  bool reset_output_rotation(const std::string &output_name);

  /**
   * @brief Save the extended virtual display layout for a client unique_id.
   * @note Must only be called for `extend_virtual` sessions, never `device_only`.
   */
  void save_extended_layout(
    std::string_view unique_id,
    const std::string &output_name,
    const std::filesystem::path &layouts_path,
    const kscreen_output_state_t &state
  );

  /**
   * @brief Load a previously saved extended virtual display layout for a client unique_id.
   */
  std::optional<kscreen_output_state_t> load_extended_layout(
    std::string_view unique_id,
    const std::filesystem::path &layouts_path
  );

}  // namespace platf::kscreen
