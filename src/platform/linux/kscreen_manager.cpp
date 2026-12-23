/**
 * @file src/platform/linux/kscreen_manager.cpp
 * @brief KDE Plasma KScreen display topology manager, physical failsafe backup, and layout memory.
 */

// standard includes
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "kscreen_manager.h"
#include "src/logging.h"

namespace platf::kscreen {

  namespace {

    constexpr int kKscreenCommandTimeoutMs = 5000;

    /**
     * @brief Run `kscreen-doctor` directly via fork/execvp without shell interpolation.
     * @param args Arguments to pass to `kscreen-doctor`.
     * @param stdout_out Optional pointer to receive captured stdout.
     * @return Exit status (0 on success), or -1 on spawn/wait/timeout error.
     */
    int run_kscreen_doctor(const std::vector<std::string> &args, std::string *stdout_out = nullptr) {
      int pipefd[2] {-1, -1};
      if (stdout_out != nullptr) {
        if (pipe2(pipefd, O_CLOEXEC) != 0) {
          BOOST_LOG(error) << "kscreen_manager: pipe2() failed: " << std::strerror(errno);
          return -1;
        }
      }

      // Build argv before fork() so the child process performs no heap allocations.
      std::vector<std::string> cmd_argv = build_kscreen_command_argv(args, is_flatpak_sandbox(std::getenv("FLATPAK_ID")));
      if (const char *appdir = std::getenv("APPDIR"); appdir != nullptr && appdir[0] != '\0') {
        // Clear AppImage-bundled Qt/lib overrides before invoking host kscreen-doctor.
        const std::vector<std::string> env_prefix {"env", "-u", "LD_LIBRARY_PATH", "-u", "QT_PLUGIN_PATH"};
        cmd_argv.insert(cmd_argv.begin(), env_prefix.begin(), env_prefix.end());
      }
      std::vector<char *> argv;
      argv.reserve(cmd_argv.size() + 1);
      for (auto &a : cmd_argv) {
        argv.push_back(a.data());
      }
      argv.push_back(nullptr);

      pid_t pid = fork();
      if (pid < 0) {
        BOOST_LOG(error) << "kscreen_manager: fork() failed: " << std::strerror(errno);
        if (pipefd[0] != -1) {
          close(pipefd[0]);
          close(pipefd[1]);
        }
        return -1;
      }

      if (pid == 0) {
        if (stdout_out != nullptr) {
          close(pipefd[0]);
          dup2(pipefd[1], STDOUT_FILENO);
          close(pipefd[1]);
        }

        execvp(argv[0], argv.data());
        _exit(127);
      }

      const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kKscreenCommandTimeoutMs);
      bool timed_out = false;

      if (stdout_out != nullptr) {
        close(pipefd[1]);
        stdout_out->clear();

        int flags = fcntl(pipefd[0], F_GETFL, 0);
        if (flags >= 0) {
          fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK);
        }

        char buf[4096];
        while (true) {
          auto remaining_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()
          ).count();
          if (remaining_ms <= 0) {
            timed_out = true;
            break;
          }

          struct pollfd pfd {
            pipefd[0], POLLIN | POLLHUP, 0
          };
          int pr = poll(&pfd, 1, static_cast<int>(remaining_ms));
          if (pr < 0) {
            if (errno == EINTR) {
              continue;
            }
            break;
          }
          if (pr == 0) {
            timed_out = true;
            break;
          }

          bool eof = false;
          while (true) {
            ssize_t n = read(pipefd[0], buf, sizeof(buf));
            if (n > 0) {
              stdout_out->append(buf, static_cast<size_t>(n));
            } else if (n == 0) {
              eof = true;
              break;
            } else if (errno == EINTR) {
              continue;
            } else {
              if (errno != EAGAIN && errno != EWOULDBLOCK) {
                eof = true;
              }
              break;
            }
          }
          if (eof) {
            break;
          }
        }
        close(pipefd[0]);
      }

      int status = 0;
      pid_t waited = 0;
      while (!timed_out) {
        waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
          break;
        }
        if (waited < 0) {
          if (errno == EINTR) {
            continue;
          }
          if (errno == ECHILD) {
            // SIGCHLD may be ignored/auto-reaped by the daemon; pipe EOF already completed.
            return 0;
          }
          BOOST_LOG(error) << "kscreen_manager: waitpid() failed: " << std::strerror(errno);
          return -1;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
          timed_out = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }

      if (timed_out) {
        BOOST_LOG(warning) << "kscreen_manager: kscreen-doctor timed out after " << kKscreenCommandTimeoutMs << "ms";
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        return -1;
      }

      if (!WIFEXITED(status)) {
        return -1;
      }
      return WEXITSTATUS(status);
    }

    /**
     * @brief Atomically write a JSON object to `path` via a temporary sibling file.
     */
    bool write_json_atomic(const std::filesystem::path &path, const nlohmann::json &doc) {
      std::error_code ec;
      if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
          BOOST_LOG(error) << "kscreen_manager: failed to create directory " << path.parent_path() << ": " << ec.message();
          return false;
        }
      }

      auto tmp_path = std::filesystem::path(path.string() + ".tmp");
      {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
          BOOST_LOG(error) << "kscreen_manager: failed to open " << tmp_path << " for writing";
          return false;
        }
        out << doc.dump(2) << '\n';
        out.flush();
        if (!out.good()) {
          BOOST_LOG(error) << "kscreen_manager: failed while writing " << tmp_path;
          return false;
        }
      }

      std::filesystem::rename(tmp_path, path, ec);
      if (ec) {
        BOOST_LOG(error) << "kscreen_manager: failed to rename " << tmp_path << " to " << path << ": " << ec.message();
        std::filesystem::remove(tmp_path, ec);
        return false;
      }
      return true;
    }

    /**
     * @brief Read and parse a JSON file, returning an empty object if missing or invalid.
     */
    nlohmann::json read_json_or_empty(const std::filesystem::path &path) {
      std::error_code ec;
      if (!std::filesystem::exists(path, ec)) {
        return nlohmann::json::object();
      }
      std::ifstream in(path, std::ios::binary);
      if (!in.is_open()) {
        return nlohmann::json::object();
      }
      std::ostringstream ss;
      ss << in.rdbuf();
      auto parsed = nlohmann::json::parse(ss.str(), nullptr, false);
      if (parsed.is_discarded() || !parsed.is_object()) {
        return nlohmann::json::object();
      }
      return parsed;
    }

    /**
     * @brief Safely read a boolean field from a JSON object without throwing on null or mismatched types.
     */
    bool json_bool_or(const nlohmann::json &obj, const char *key, bool fallback) {
      auto it = obj.find(key);
      if (it == obj.end() || !it->is_boolean()) {
        return fallback;
      }
      return it->get<bool>();
    }

    /**
     * @brief Safely read an integer field from a JSON object without throwing on null or mismatched types.
     */
    int json_int_or(const nlohmann::json &obj, const char *key, int fallback) {
      auto it = obj.find(key);
      if (it == obj.end() || !it->is_number_integer()) {
        return fallback;
      }
      return it->get<int>();
    }

    /**
     * @brief Safely read a floating-point field from a JSON object without throwing on null or mismatched types.
     */
    double json_double_or(const nlohmann::json &obj, const char *key, double fallback) {
      auto it = obj.find(key);
      if (it == obj.end() || !it->is_number()) {
        return fallback;
      }
      return it->get<double>();
    }

  }  // namespace

  std::string virtual_output_name_for_client(std::string_view unique_id) {
    // 32-bit FNV-1a hash for deterministic cross-process naming.
    std::uint32_t hash = 2166136261u;
    for (unsigned char c : unique_id) {
      hash ^= c;
      hash *= 16777619u;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "Sunshine-%08x", hash);
    return std::string(buf);
  }

  std::vector<kscreen_output_info_t> parse_kscreen_doctor_json(std::string_view json_str) {
    std::vector<kscreen_output_info_t> result;
    auto doc = nlohmann::json::parse(json_str, nullptr, false);
    if (doc.is_discarded() || !doc.is_object() || !doc.contains("outputs") || !doc["outputs"].is_array()) {
      return result;
    }

    for (const auto &item : doc["outputs"]) {
      if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) {
        continue;
      }
      kscreen_output_info_t info;
      info.name = item["name"].get<std::string>();
      info.connected = json_bool_or(item, "connected", false);
      info.enabled = json_bool_or(item, "enabled", false);
      if (auto pos_it = item.find("pos"); pos_it != item.end() && pos_it->is_object()) {
        info.state.x = json_int_or(*pos_it, "x", 0);
        info.state.y = json_int_or(*pos_it, "y", 0);
      }
      if (auto size_it = item.find("size"); size_it != item.end() && size_it->is_object()) {
        info.width = json_int_or(*size_it, "width", 0);
        info.height = json_int_or(*size_it, "height", 0);
      }
      info.state.rotation = json_int_or(item, "rotation", 1);
      info.state.scale = json_double_or(item, "scale", 1.0);
      info.state.priority = json_int_or(item, "priority", 0);
      result.push_back(std::move(info));
    }
    return result;
  }

  std::string resolve_output_name(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view output_name
  ) {
    for (const auto &out : outputs) {
      if (out.name == output_name) {
        return out.name;
      }
    }
    if (output_name.starts_with("Sunshine-")) {
      const std::string prefixed = "Virtual-" + std::string(output_name);
      for (const auto &out : outputs) {
        if (out.name == prefixed) {
          return out.name;
        }
      }
    } else if (output_name.starts_with("Virtual-Sunshine-")) {
      const std::string_view unprefixed = output_name.substr(std::string_view("Virtual-").size());
      for (const auto &out : outputs) {
        if (out.name == unprefixed) {
          return out.name;
        }
      }
    }
    return std::string(output_name);
  }

  std::vector<std::string> filter_physical_enabled_outputs(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name
  ) {
    std::vector<std::string> physical;
    for (const auto &out : outputs) {
      if (!out.connected || !out.enabled) {
        continue;
      }
      if (
        out.name == virtual_output_name ||
        out.name.starts_with("Sunshine-") ||
        out.name.starts_with("Virtual-Sunshine-") ||
        out.name.starts_with("Virtual-virtual-xdp-kde-")
      ) {
        continue;
      }
      physical.push_back(out.name);
    }
    return physical;
  }

  namespace {
    int logical_dimension(int px, double scale) {
      if (px <= 0) {
        return 0;
      }
      const double safe_scale = (scale > 0.0) ? scale : 1.0;
      return static_cast<int>(std::lround(static_cast<double>(px) / safe_scale));
    }

    bool is_virtual_sunshine_name(std::string_view name) {
      return name.starts_with("Sunshine-") ||
             name.starts_with("Virtual-Sunshine-") ||
             name.starts_with("Virtual-virtual-xdp-kde-");
    }
  }  // namespace

  int compute_non_overlapping_x(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name
  ) {
    const std::string resolved_vname = resolve_output_name(outputs, virtual_output_name);
    int max_right = 0;
    for (const auto &out : outputs) {
      if (!out.connected || !out.enabled) {
        continue;
      }
      if (
        out.name == virtual_output_name ||
        out.name == resolved_vname ||
        is_virtual_sunshine_name(out.name)
      ) {
        continue;
      }
      const int right = out.state.x + logical_dimension(out.width, out.state.scale);
      if (right > max_right) {
        max_right = right;
      }
    }
    return max_right;
  }

  std::pair<int, int> compute_contiguous_position(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view virtual_output_name,
    const kscreen_output_state_t &proposed
  ) {
    const std::string resolved_vname = resolve_output_name(outputs, virtual_output_name);
    int vw = 1920;
    int vh = 1080;
    for (const auto &out : outputs) {
      if (out.name == virtual_output_name || out.name == resolved_vname) {
        const int lw = logical_dimension(out.width, out.state.scale);
        const int lh = logical_dimension(out.height, out.state.scale);
        if (lw > 0 && lh > 0) {
          vw = lw;
          vh = lh;
        }
        break;
      }
    }

    bool has_physical = false;
    bool overlaps = false;
    bool touches = false;
    int best_right = 0;
    int anchor_y = 0;

    for (const auto &out : outputs) {
      if (!out.connected || !out.enabled) {
        continue;
      }
      if (
        out.name == virtual_output_name ||
        out.name == resolved_vname ||
        is_virtual_sunshine_name(out.name)
      ) {
        continue;
      }
      const int ox = out.state.x;
      const int oy = out.state.y;
      const int ow = logical_dimension(out.width, out.state.scale);
      const int oh = logical_dimension(out.height, out.state.scale);
      if (ow <= 0 || oh <= 0) {
        continue;
      }

      if (!has_physical || (ox + ow) > best_right) {
        best_right = ox + ow;
        anchor_y = oy;
      }
      has_physical = true;

      const int px = proposed.x;
      const int py = proposed.y;
      const bool x_overlap = (px < ox + ow) && (px + vw > ox);
      const bool y_overlap = (py < oy + oh) && (py + vh > oy);
      if (x_overlap && y_overlap) {
        overlaps = true;
      }

      const bool x_touch = (px == ox + ow) || (px + vw == ox);
      const bool y_touch = (py == oy + oh) || (py + vh == oy);
      if ((x_touch && y_overlap) || (y_touch && x_overlap)) {
        touches = true;
      }
    }

    if (!has_physical) {
      return {proposed.x, proposed.y};
    }
    if (!overlaps && touches) {
      return {proposed.x, proposed.y};
    }
    return {best_right, anchor_y};
  }

  bool ensure_virtual_output_contiguous(const std::string &output_name) {
    if (output_name.empty()) {
      return false;
    }
    const auto outputs = query_kscreen_outputs();
    if (outputs.empty()) {
      return false;
    }
    const std::string resolved_name = resolve_output_name(outputs, output_name);
    const auto current = find_output_state(outputs, resolved_name);
    const kscreen_output_state_t proposed = current.value_or(kscreen_output_state_t {});
    const auto [target_x, target_y] = compute_contiguous_position(outputs, resolved_name, proposed);

    if (current.has_value() && current->x == target_x && current->y == target_y) {
      return true;
    }

    BOOST_LOG(info) << "kscreen_manager: positioning " << resolved_name
                    << " to " << target_x << "," << target_y << " to avoid overlap/gap";
    if (run_kscreen_doctor({"output." + resolved_name + ".position." + std::to_string(target_x) + "," + std::to_string(target_y)}) != 0) {
      BOOST_LOG(warning) << "kscreen_manager: failed to reposition " << resolved_name;
      return false;
    }
    return true;
  }

  std::optional<kscreen_output_state_t> find_output_state(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view output_name
  ) {
    const std::string resolved = resolve_output_name(outputs, output_name);
    for (const auto &out : outputs) {
      if (out.name == resolved) {
        return out.state;
      }
    }
    return std::nullopt;
  }

  bool write_physical_backup(const std::filesystem::path &backup_path, const std::vector<std::string> &outputs) {
    nlohmann::json doc = nlohmann::json::object();
    doc["outputs"] = outputs;
    return write_json_atomic(backup_path, doc);
  }

  bool preserve_or_write_physical_backup(
    const std::filesystem::path &backup_path,
    const std::vector<std::string> &current_physical
  ) {
    auto existing = read_physical_backup(backup_path);
    if (existing.empty()) {
      return write_physical_backup(backup_path, current_physical);
    }

    // Preserve existing non-empty backup on re-entry; only append newly seen physical outputs.
    bool changed = false;
    for (const auto &phys : current_physical) {
      bool already_present = false;
      for (const auto &ex : existing) {
        if (ex == phys) {
          already_present = true;
          break;
        }
      }
      if (!already_present) {
        existing.push_back(phys);
        changed = true;
      }
    }
    return changed ? write_physical_backup(backup_path, existing) : true;
  }

  std::vector<std::string> read_physical_backup(const std::filesystem::path &backup_path) {
    auto doc = read_json_or_empty(backup_path);
    std::vector<std::string> outputs;
    if (!doc.contains("outputs") || !doc["outputs"].is_array()) {
      return outputs;
    }
    for (const auto &item : doc["outputs"]) {
      if (item.is_string()) {
        outputs.push_back(item.get<std::string>());
      }
    }
    return outputs;
  }

  bool enable_device_only_mode(const std::string &virtual_output_name, const std::filesystem::path &backup_path) {
    std::string json_out;
    if (run_kscreen_doctor({"-j"}, &json_out) != 0) {
      BOOST_LOG(error) << "kscreen_manager: failed to query kscreen-doctor -j";
      return false;
    }

    auto parsed = parse_kscreen_doctor_json(json_out);
    if (parsed.empty()) {
      BOOST_LOG(error) << "kscreen_manager: kscreen-doctor -j returned no outputs; aborting device_only mode";
      return false;
    }
    const std::string resolved_vname = resolve_output_name(parsed, virtual_output_name);
    auto physical = filter_physical_enabled_outputs(parsed, resolved_vname);

    // Persist backup BEFORE disabling any physical output so crashes can always recover,
    // without clobbering an existing non-empty backup on re-entry.
    if (!preserve_or_write_physical_backup(backup_path, physical)) {
      BOOST_LOG(error) << "kscreen_manager: aborting device_only mode because physical backup write failed";
      return false;
    }

    // 1) Enable virtual output as primary first and wait ~200ms so KWin registers it as active/primary.
    std::vector<std::string> enable_args {
      "output." + resolved_vname + ".enable",
      "output." + resolved_vname + ".rotation.none",
      "output." + resolved_vname + ".priority.1",
    };

    if (run_kscreen_doctor(enable_args) != 0) {
      BOOST_LOG(error) << "kscreen_manager: kscreen-doctor failed to enable virtual output " << resolved_vname;
      return false;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    // 2) Disable each physical output individually; log a warning and continue if KWin refuses on one.
    for (const auto &phys : physical) {
      if (run_kscreen_doctor({"output." + phys + ".disable"}) != 0) {
        BOOST_LOG(warning) << "kscreen_manager: failed to disable physical output " << phys << "; continuing";
      }
    }

    // 3) Re-query outputs; if any physical output is still enabled, move virtual output past max_right
    // so it never overlaps 0,0 and never mirrors the physical screen.
    auto post_outputs = query_kscreen_outputs();
    if (!filter_physical_enabled_outputs(post_outputs, resolved_vname).empty()) {
      const int max_right = compute_non_overlapping_x(post_outputs, resolved_vname);
      BOOST_LOG(warning) << "kscreen_manager: physical output(s) still enabled after disable; moving "
                         << resolved_vname << " to " << max_right << ",0 to prevent overlap/mirroring";
      if (run_kscreen_doctor({"output." + resolved_vname + ".position." + std::to_string(max_right) + ",0"}) != 0) {
        BOOST_LOG(warning) << "kscreen_manager: failed to reposition " << resolved_vname << " to " << max_right << ",0";
      }
    }

    return true;
  }

  bool restore_physical_outputs(const std::filesystem::path &backup_path) {
    std::error_code ec;
    if (!std::filesystem::exists(backup_path, ec)) {
      return true;
    }

    auto physical = read_physical_backup(backup_path);
    if (physical.empty()) {
      std::filesystem::remove(backup_path, ec);
      return true;
    }

    std::vector<std::string> cmd_args;
    cmd_args.reserve(physical.size());
    for (const auto &phys : physical) {
      cmd_args.push_back("output." + phys + ".enable");
    }

    if (run_kscreen_doctor(cmd_args) != 0) {
      BOOST_LOG(error) << "kscreen_manager: failed to restore physical outputs via kscreen-doctor; keeping backup " << backup_path;
      return false;
    }

    std::filesystem::remove(backup_path, ec);
    if (ec) {
      BOOST_LOG(warning) << "kscreen_manager: restored physical outputs, but failed to remove backup " << backup_path << ": " << ec.message();
    }
    return true;
  }

  bool ensure_physical_outputs_enabled() {
    auto outputs = query_kscreen_outputs();
    std::vector<std::string> cmd_args;
    for (const auto &out : outputs) {
      if (!out.enabled &&
          !out.name.starts_with("Virtual-Sunshine-") &&
          !out.name.starts_with("Sunshine-") &&
          !out.name.starts_with("Virtual-virtual-xdp-kde-")) {
        cmd_args.push_back("output." + out.name + ".enable");
      }
    }
    if (cmd_args.empty()) {
      return true;
    }
    if (run_kscreen_doctor(cmd_args) != 0) {
      BOOST_LOG(warning) << "kscreen_manager: failed to re-enable physical outputs";
      return false;
    }
    return true;
  }

  std::vector<kscreen_output_info_t> query_kscreen_outputs() {
    std::string json_out;
    if (run_kscreen_doctor({"-j"}, &json_out) != 0) {
      BOOST_LOG(error) << "kscreen_manager: failed to query kscreen-doctor -j";
      return {};
    }
    return parse_kscreen_doctor_json(json_out);
  }

  bool apply_output_state(const std::string &output_name, const kscreen_output_state_t &state) {
    if (output_name.empty()) {
      return false;
    }

    const auto outputs = query_kscreen_outputs();
    const std::string resolved_name = outputs.empty() ? output_name : resolve_output_name(outputs, output_name);

    const char *rotation_str = "none";
    switch (state.rotation) {
      case 2:
        rotation_str = "left";
        break;
      case 4:
        rotation_str = "inverted";
        break;
      case 8:
        rotation_str = "right";
        break;
      default:
        rotation_str = "none";
        break;
    }

    std::vector<std::string> cmd_args;
    cmd_args.push_back("output." + resolved_name + ".position." + std::to_string(state.x) + "," + std::to_string(state.y));
    cmd_args.push_back("output." + resolved_name + ".rotation." + rotation_str);
    if (state.scale > 0.0) {
      std::ostringstream scale_ss;
      scale_ss << state.scale;
      cmd_args.push_back("output." + resolved_name + ".scale." + scale_ss.str());
    }
    if (state.priority > 0) {
      cmd_args.push_back("output." + resolved_name + ".priority." + std::to_string(state.priority));
    }

    if (run_kscreen_doctor(cmd_args) != 0) {
      BOOST_LOG(warning) << "kscreen_manager: failed to apply saved layout for " << resolved_name;
      return false;
    }
    return true;
  }

  bool reset_output_rotation(const std::string &output_name) {
    if (output_name.empty()) {
      return false;
    }

    const auto outputs = query_kscreen_outputs();
    const std::string resolved_name = outputs.empty() ? output_name : resolve_output_name(outputs, output_name);

    if (run_kscreen_doctor({"output." + resolved_name + ".rotation.none"}) != 0) {
      BOOST_LOG(warning) << "kscreen_manager: failed to reset rotation for " << resolved_name;
      return false;
    }
    return true;
  }

  void save_extended_layout(
    std::string_view unique_id,
    const std::string &output_name,
    const std::filesystem::path &layouts_path,
    const kscreen_output_state_t &state
  ) {
    auto doc = read_json_or_empty(layouts_path);
    doc[std::string(unique_id)] = nlohmann::json {
      {"output_name", output_name},
      {"x", state.x},
      {"y", state.y},
      {"rotation", state.rotation},
      {"scale", state.scale},
      {"priority", state.priority},
    };
    write_json_atomic(layouts_path, doc);
  }

  std::optional<kscreen_output_state_t> load_extended_layout(
    std::string_view unique_id,
    const std::filesystem::path &layouts_path
  ) {
    auto doc = read_json_or_empty(layouts_path);
    std::string key(unique_id);
    if (!doc.contains(key) || !doc[key].is_object()) {
      return std::nullopt;
    }
    const auto &entry = doc[key];
    kscreen_output_state_t state;
    state.x = json_int_or(entry, "x", 0);
    state.y = json_int_or(entry, "y", 0);
    state.rotation = json_int_or(entry, "rotation", 1);
    state.scale = json_double_or(entry, "scale", 1.0);
    state.priority = json_int_or(entry, "priority", 0);
    return state;
  }

  namespace {
    std::atomic<int> g_device_only_ref_count {0};
  }

  void acquire_device_only_session() {
    g_device_only_ref_count.fetch_add(1, std::memory_order_acq_rel);
  }

  bool release_device_only_session(const std::filesystem::path &backup_path) {
    int prev = g_device_only_ref_count.load(std::memory_order_acquire);
    while (prev > 0) {
      if (g_device_only_ref_count.compare_exchange_weak(prev, prev - 1, std::memory_order_acq_rel)) {
        if (prev == 1) {
          return restore_physical_outputs(backup_path);
        }
        return true;
      }
    }
    return true;
  }

  int active_device_only_sessions() {
    return g_device_only_ref_count.load(std::memory_order_acquire);
  }

  bool is_flatpak_sandbox(const char *flatpak_id_env) {
    return flatpak_id_env != nullptr && flatpak_id_env[0] != '\0';
  }

  std::vector<std::string> build_kscreen_command_argv(const std::vector<std::string> &args, bool in_flatpak) {
    std::vector<std::string> argv;
    argv.reserve(args.size() + (in_flatpak ? 3 : 1));
    if (in_flatpak) {
      argv.emplace_back("flatpak-spawn");
      argv.emplace_back("--host");
    }
    argv.emplace_back("kscreen-doctor");
    argv.insert(argv.end(), args.begin(), args.end());
    return argv;
  }

}  // namespace platf::kscreen
