/**
 * @file src/platform/linux/kscreen_manager.cpp
 * @brief KDE Plasma KScreen display topology manager, physical failsafe backup, and layout memory.
 */

// standard includes
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// lib includes
#include <nlohmann/json.hpp>

// local includes
#include "kscreen_manager.h"
#include "src/logging.h"

namespace platf::kscreen {

  namespace {

    /**
     * @brief Run `kscreen-doctor` directly via fork/execvp without shell interpolation.
     * @param args Arguments to pass to `kscreen-doctor`.
     * @param stdout_out Optional pointer to receive captured stdout.
     * @return Exit status (0 on success), or -1 on spawn/wait error.
     */
    int run_kscreen_doctor(const std::vector<std::string> &args, std::string *stdout_out = nullptr) {
      int pipefd[2] {-1, -1};
      if (stdout_out != nullptr) {
        if (pipe(pipefd) != 0) {
          BOOST_LOG(error) << "kscreen_manager: pipe() failed: " << std::strerror(errno);
          return -1;
        }
      }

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

        std::vector<char *> argv;
        argv.reserve(args.size() + 2);
        std::string prog = "kscreen-doctor";
        argv.push_back(prog.data());
        for (const auto &a : args) {
          argv.push_back(const_cast<char *>(a.c_str()));
        }
        argv.push_back(nullptr);

        execvp("kscreen-doctor", argv.data());
        _exit(127);
      }

      if (stdout_out != nullptr) {
        close(pipefd[1]);
        stdout_out->clear();
        char buf[4096];
        ssize_t n = 0;
        while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
          stdout_out->append(buf, static_cast<size_t>(n));
        }
        close(pipefd[0]);
      }

      int status = 0;
      if (waitpid(pid, &status, 0) < 0) {
        BOOST_LOG(error) << "kscreen_manager: waitpid() failed: " << std::strerror(errno);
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
      info.state.rotation = json_int_or(item, "rotation", 1);
      info.state.scale = json_double_or(item, "scale", 1.0);
      info.state.priority = json_int_or(item, "priority", 0);
      result.push_back(std::move(info));
    }
    return result;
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
      if (out.name == virtual_output_name || out.name.starts_with("Sunshine-")) {
        continue;
      }
      physical.push_back(out.name);
    }
    return physical;
  }

  std::optional<kscreen_output_state_t> find_output_state(
    const std::vector<kscreen_output_info_t> &outputs,
    std::string_view output_name
  ) {
    for (const auto &out : outputs) {
      if (out.name == output_name) {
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
    auto physical = filter_physical_enabled_outputs(parsed, virtual_output_name);

    // Persist backup BEFORE disabling any physical output so crashes can always recover,
    // without clobbering an existing non-empty backup on re-entry.
    if (!preserve_or_write_physical_backup(backup_path, physical)) {
      BOOST_LOG(error) << "kscreen_manager: aborting device_only mode because physical backup write failed";
      return false;
    }

    std::vector<std::string> cmd_args;
    cmd_args.push_back("output." + virtual_output_name + ".enable");
    cmd_args.push_back("output." + virtual_output_name + ".priority.1");
    for (const auto &phys : physical) {
      cmd_args.push_back("output." + phys + ".disable");
    }

    if (run_kscreen_doctor(cmd_args) != 0) {
      BOOST_LOG(error) << "kscreen_manager: kscreen-doctor failed to switch to device_only mode; attempting restore";
      restore_physical_outputs(backup_path);
      return false;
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
    cmd_args.push_back("output." + output_name + ".position." + std::to_string(state.x) + "," + std::to_string(state.y));
    cmd_args.push_back("output." + output_name + ".rotation." + rotation_str);
    if (state.scale > 0.0) {
      std::ostringstream scale_ss;
      scale_ss << state.scale;
      cmd_args.push_back("output." + output_name + ".scale." + scale_ss.str());
    }
    if (state.priority > 0) {
      cmd_args.push_back("output." + output_name + ".priority." + std::to_string(state.priority));
    }

    if (run_kscreen_doctor(cmd_args) != 0) {
      BOOST_LOG(warning) << "kscreen_manager: failed to apply saved layout for " << output_name;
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

}  // namespace platf::kscreen
