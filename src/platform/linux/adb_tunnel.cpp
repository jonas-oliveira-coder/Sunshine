/**
 * @file src/platform/linux/adb_tunnel.cpp
 * @brief ADB reverse port-forwarding monitor and UDP-over-TCP bridge for USB connections.
 */

// standard includes
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <set>
#include <sstream>
#include <string>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

// local includes
#include "adb_tunnel.h"
#include "src/logging.h"

using namespace std::literals;

namespace platf::adb {
  namespace {
    constexpr std::array<uint16_t, 6> kAdbReversePorts {47989, 47984, 48010, 48015, 48016, 48017};
    constexpr std::array<uint16_t, 3> kUdpChannels {kChannelVideo, kChannelControl, kChannelAudio};
    constexpr auto kAdbPollInterval = 3s;
    constexpr int kAdbCommandTimeoutMs = 2000;
    constexpr size_t kFrameHeaderSize = 4;
    constexpr size_t kMaxUdpPayload = 65507;

    class unique_fd {
    public:
      unique_fd() = default;
      explicit unique_fd(int fd): fd_(fd) {}
      ~unique_fd() {
        reset();
      }
      unique_fd(const unique_fd &) = delete;
      unique_fd &operator=(const unique_fd &) = delete;
      unique_fd(unique_fd &&other) noexcept: fd_(std::exchange(other.fd_, -1)) {}
      unique_fd &operator=(unique_fd &&other) noexcept {
        if (this != &other) {
          reset(std::exchange(other.fd_, -1));
        }
        return *this;
      }

      int get() const {
        return fd_;
      }

      explicit operator bool() const {
        return fd_ >= 0;
      }

      void reset(int new_fd = -1) {
        if (fd_ >= 0) {
          ::close(fd_);
        }
        fd_ = new_fd;
      }

    private:
      int fd_ = -1;
    };

    bool is_flatpak_sandbox() {
      const char *flatpak_id = std::getenv("FLATPAK_ID");
      return flatpak_id != nullptr && flatpak_id[0] != '\0';
    }

    std::string find_adb_executable() {
      if (is_flatpak_sandbox()) {
        if (::access("/usr/bin/flatpak-spawn", X_OK) == 0) {
          return "/usr/bin/flatpak-spawn";
        }
        return {};
      }
      if (::access("/usr/bin/adb", X_OK) == 0) {
        return "/usr/bin/adb";
      }
      const char *path_env = std::getenv("PATH");
      if (!path_env) {
        return {};
      }
      std::stringstream ss(path_env);
      std::string dir;
      while (std::getline(ss, dir, ':')) {
        if (dir.empty()) {
          continue;
        }
        std::string candidate = dir + "/adb";
        if (::access(candidate.c_str(), X_OK) == 0) {
          return candidate;
        }
      }
      return {};
    }

    bool run_adb_command(
      const std::string &adb_path,
      const std::vector<std::string> &args,
      std::string &stdout_out,
      std::stop_token stop
    ) {
      stdout_out.clear();
      int pipefd[2] = {-1, -1};
      if (::pipe2(pipefd, O_CLOEXEC) != 0) {
        return false;
      }
      unique_fd read_fd(pipefd[0]);
      unique_fd write_fd(pipefd[1]);

      std::vector<std::string> cmd_argv = build_adb_command_argv(adb_path, args, is_flatpak_sandbox());
      std::vector<char *> argv;
      argv.reserve(cmd_argv.size() + 1);
      for (auto &arg : cmd_argv) {
        argv.push_back(arg.data());
      }
      argv.push_back(nullptr);

      pid_t pid = ::fork();
      if (pid < 0) {
        return false;
      }
      if (pid == 0) {
        ::dup2(write_fd.get(), STDOUT_FILENO);
        int devnull = ::open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
          ::dup2(devnull, STDERR_FILENO);
          ::close(devnull);
        }
        read_fd.reset();
        write_fd.reset();

        // Close all inherited file descriptors >= 3 so a spawned adb daemon
        // never holds Sunshine's listening sockets (e.g. RTSP port 48010).
        if (::close_range(3, ~0U, 0) != 0) {
          long max_fd = ::sysconf(_SC_OPEN_MAX);
          if (max_fd < 0 || max_fd > 65536) {
            max_fd = 4096;
          }
          for (int fd = 3; fd < max_fd; ++fd) {
            ::close(fd);
          }
        }

        ::execv(adb_path.c_str(), argv.data());
        ::_exit(127);
      }

      write_fd.reset();

      int flags = ::fcntl(read_fd.get(), F_GETFL, 0);
      if (flags >= 0) {
        ::fcntl(read_fd.get(), F_SETFL, flags | O_NONBLOCK);
      }

      auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kAdbCommandTimeoutMs);
      bool timed_out_or_stopped = false;
      std::array<char, 1024> buf {};

      while (true) {
        if (stop.stop_requested() || std::chrono::steady_clock::now() >= deadline) {
          timed_out_or_stopped = true;
          break;
        }

        struct pollfd pfd {read_fd.get(), POLLIN, 0};
        int rc = ::poll(&pfd, 1, 100);
        if (rc < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (rc > 0 && (pfd.revents & (POLLIN | POLLHUP))) {
          ssize_t n = ::read(read_fd.get(), buf.data(), buf.size());
          if (n > 0) {
            stdout_out.append(buf.data(), static_cast<size_t>(n));
            continue;
          }
          if (n == 0) {
            break;
          }
          if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            break;
          }
        }
      }

      if (timed_out_or_stopped) {
        ::kill(pid, SIGKILL);
      }

      int status = 0;
      pid_t waited = -1;
      while ((waited = ::waitpid(pid, &status, 0)) < 0 && errno == EINTR) {}
      if (waited < 0 && errno == ECHILD) {
        return !timed_out_or_stopped;
      }

      return !timed_out_or_stopped && waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }

    void adb_monitor_loop(std::stop_token stop) {
      std::set<std::string> configured_serials;
      std::mutex wait_mutex;
      std::condition_variable_any wait_cv;

      while (!stop.stop_requested()) {
        std::string adb_path = find_adb_executable();
        if (!adb_path.empty()) {
          std::string devices_out;
          if (run_adb_command(adb_path, {"devices", "-l"}, devices_out, stop)) {
            std::vector<std::string> ready_serials = parse_ready_usb_devices(devices_out);
            std::set<std::string> ready_set(ready_serials.begin(), ready_serials.end());

            for (auto it = configured_serials.begin(); it != configured_serials.end();) {
              if (!ready_set.contains(*it)) {
                it = configured_serials.erase(it);
              } else {
                ++it;
              }
            }

            for (const auto &serial : ready_serials) {
              if (configured_serials.contains(serial)) {
                continue;
              }
              bool all_ok = true;
              for (uint16_t port : kAdbReversePorts) {
                std::string port_spec = "tcp:" + std::to_string(port);
                std::string rev_out;
                if (!run_adb_command(adb_path, {"-s", serial, "reverse", port_spec, port_spec}, rev_out, stop)) {
                  all_ok = false;
                  break;
                }
              }
              if (all_ok) {
                configured_serials.insert(serial);
                BOOST_LOG(info) << "ADB reverse tunnel configured for device " << serial;
              }
            }
          } else {
            configured_serials.clear();
          }
        }

        std::unique_lock lock(wait_mutex);
        wait_cv.wait_for(lock, stop, kAdbPollInterval, [] {
          return false;
        });
      }
    }

    sockaddr_in make_loopback_addr(uint16_t port) {
      sockaddr_in addr {};
      addr.sin_family = AF_INET;
      addr.sin_port = htons(port);
      addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      return addr;
    }

    unique_fd create_ephemeral_udp_socket() {
      unique_fd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
      if (!fd) {
        return {};
      }
      sockaddr_in addr = make_loopback_addr(0);
      if (::bind(fd.get(), reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) != 0) {
        return {};
      }
      return fd;
    }

    bool send_all_nonblocking(int tcp_fd, const uint8_t *data, size_t len, int stop_event_fd, int cancel_fd, std::stop_token stop) {
      size_t sent = 0;
      while (sent < len && !stop.stop_requested()) {
        ssize_t n = ::send(tcp_fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n > 0) {
          sent += static_cast<size_t>(n);
          continue;
        }
        if (n < 0 && errno == EINTR) {
          continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
          std::array<pollfd, 3> pfds {{
            {stop_event_fd, POLLIN, 0},
            {cancel_fd, POLLIN, 0},
            {tcp_fd, POLLOUT, 0},
          }};
          int rc = ::poll(pfds.data(), pfds.size(), 500);
          if (rc < 0 && errno != EINTR) {
            return false;
          }
          if ((pfds[0].revents & POLLIN) || (pfds[1].revents & POLLIN)) {
            return false;
          }
          if (pfds[2].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            return false;
          }
          continue;
        }
        return false;
      }
      return sent == len;
    }

    int channel_index(uint16_t channel_id) {
      for (size_t i = 0; i < kUdpChannels.size(); ++i) {
        if (kUdpChannels[i] == channel_id) {
          return static_cast<int>(i);
        }
      }
      return -1;
    }

    void handle_bridge_client(unique_fd client_fd, std::stop_token stop, int stop_event_fd, int cancel_fd) {
      int nodelay = 1;
      ::setsockopt(client_fd.get(), IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

      std::array<unique_fd, kUdpChannels.size()> udp_fds;
      for (size_t i = 0; i < kUdpChannels.size(); ++i) {
        udp_fds[i] = create_ephemeral_udp_socket();
        if (!udp_fds[i]) {
          return;
        }
      }

      std::vector<uint8_t> tcp_rx_buf;
      tcp_rx_buf.reserve(8192);
      std::array<uint8_t, 65536> scratch {};

      while (!stop.stop_requested()) {
        std::array<pollfd, 3 + kUdpChannels.size()> pfds {{
          {stop_event_fd, POLLIN, 0},
          {cancel_fd, POLLIN, 0},
          {client_fd.get(), POLLIN, 0},
          {udp_fds[0].get(), POLLIN, 0},
          {udp_fds[1].get(), POLLIN, 0},
          {udp_fds[2].get(), POLLIN, 0},
        }};

        int rc = ::poll(pfds.data(), pfds.size(), 1000);
        if (rc < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (rc == 0) {
          continue;
        }
        if ((pfds[0].revents & POLLIN) || (pfds[1].revents & POLLIN)) {
          break;
        }

        // TCP -> local UDP
        if (pfds[2].revents & (POLLERR | POLLHUP | POLLNVAL)) {
          break;
        }
        if (pfds[2].revents & POLLIN) {
          bool connection_closed = false;
          while (true) {
            ssize_t n = ::recv(client_fd.get(), scratch.data(), scratch.size(), 0);
            if (n > 0) {
              tcp_rx_buf.insert(tcp_rx_buf.end(), scratch.data(), scratch.data() + n);
            } else if (n == 0) {
              connection_closed = true;
              break;
            } else if (errno == EINTR) {
              continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
              break;
            } else {
              connection_closed = true;
              break;
            }
          }

          size_t offset = 0;
          while (tcp_rx_buf.size() - offset >= kFrameHeaderSize) {
            uint16_t ch = (static_cast<uint16_t>(tcp_rx_buf[offset]) << 8) | tcp_rx_buf[offset + 1];
            uint16_t len = (static_cast<uint16_t>(tcp_rx_buf[offset + 2]) << 8) | tcp_rx_buf[offset + 3];
            if (tcp_rx_buf.size() - offset < kFrameHeaderSize + len) {
              break;
            }
            int idx = channel_index(ch);
            if (idx >= 0) {
              sockaddr_in dst = make_loopback_addr(ch);
              ::sendto(
                udp_fds[static_cast<size_t>(idx)].get(),
                tcp_rx_buf.data() + offset + kFrameHeaderSize,
                len,
                0,
                reinterpret_cast<const sockaddr *>(&dst),
                sizeof(dst)
              );
            }
            offset += kFrameHeaderSize + len;
          }
          if (offset > 0) {
            tcp_rx_buf.erase(tcp_rx_buf.begin(), tcp_rx_buf.begin() + static_cast<std::ptrdiff_t>(offset));
          }

          if (connection_closed) {
            break;
          }
        }

        // Local UDP -> TCP
        for (size_t i = 0; i < kUdpChannels.size(); ++i) {
          if (pfds[3 + i].revents & POLLIN) {
            while (true) {
              ssize_t n = ::recvfrom(udp_fds[i].get(), scratch.data(), kMaxUdpPayload, 0, nullptr, nullptr);
              if (n > 0) {
                std::vector<uint8_t> payload(scratch.data(), scratch.data() + n);
                auto framed = encode_udp_frame(kUdpChannels[i], payload);
                if (!framed.empty() && !send_all_nonblocking(client_fd.get(), framed.data(), framed.size(), stop_event_fd, cancel_fd, stop)) {
                  return;
                }
              } else if (n < 0 && errno == EINTR) {
                continue;
              } else {
                break;
              }
            }
          }
        }
      }
    }

    void bridge_loop(std::stop_token stop, int stop_event_fd) {
      unique_fd listen_fd(::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
      if (!listen_fd) {
        return;
      }

      int reuse = 1;
      ::setsockopt(listen_fd.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

      sockaddr_in bind_addr = make_loopback_addr(kTunnelBridgePort);
      if (::bind(listen_fd.get(), reinterpret_cast<const sockaddr *>(&bind_addr), sizeof(bind_addr)) != 0) {
        BOOST_LOG(debug) << "ADB USB tunnel bridge failed to bind 127.0.0.1:" << kTunnelBridgePort << " (errno=" << errno << ")";
        return;
      }

      if (::listen(listen_fd.get(), 16) != 0) {
        return;
      }

      BOOST_LOG(info) << "ADB USB tunnel bridge listening on 127.0.0.1:" << kTunnelBridgePort;

      struct bridge_client_session {
        std::shared_ptr<std::atomic_bool> finished;
        unique_fd cancel_fd;
        std::jthread thread;
      };

      constexpr size_t kMaxBridgeClients = 16;
      std::vector<bridge_client_session> client_sessions;

      auto reap_finished_clients = [&]() {
        for (auto it = client_sessions.begin(); it != client_sessions.end();) {
          if (it->finished->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
              it->thread.join();
            }
            it = client_sessions.erase(it);
          } else {
            ++it;
          }
        }
      };

      auto stop_all_clients = [&]() {
        for (auto &session : client_sessions) {
          if (session.thread.joinable()) {
            session.thread.request_stop();
            if (session.cancel_fd) {
              uint64_t val = 1;
              [[maybe_unused]] ssize_t ignored = ::write(session.cancel_fd.get(), &val, sizeof(val));
            }
            session.thread.join();
          }
        }
        client_sessions.clear();
      };

      while (!stop.stop_requested()) {
        reap_finished_clients();

        std::array<pollfd, 2> pfds {{
          {stop_event_fd, POLLIN, 0},
          {listen_fd.get(), POLLIN, 0},
        }};

        int rc = ::poll(pfds.data(), pfds.size(), 1000);
        if (rc < 0) {
          if (errno == EINTR) {
            continue;
          }
          break;
        }
        if (rc == 0) {
          continue;
        }
        if (pfds[0].revents & POLLIN) {
          break;
        }
        if (pfds[1].revents & POLLIN) {
          unique_fd client_fd(::accept4(listen_fd.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
          if (client_fd) {
            reap_finished_clients();
            if (client_sessions.size() >= kMaxBridgeClients) {
              auto &oldest = client_sessions.front();
              if (oldest.thread.joinable()) {
                oldest.thread.request_stop();
                if (oldest.cancel_fd) {
                  uint64_t val = 1;
                  [[maybe_unused]] ssize_t ignored = ::write(oldest.cancel_fd.get(), &val, sizeof(val));
                }
                oldest.thread.join();
              }
              client_sessions.erase(client_sessions.begin());
            }

            unique_fd cancel_fd(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
            if (cancel_fd) {
              auto finished = std::make_shared<std::atomic_bool>(false);
              int cancel_raw_fd = cancel_fd.get();
              std::jthread thread([c_fd = std::move(client_fd), stop_event_fd, cancel_raw_fd, finished](std::stop_token client_stop) mutable {
                handle_bridge_client(std::move(c_fd), client_stop, stop_event_fd, cancel_raw_fd);
                finished->store(true, std::memory_order_release);
              });
              client_sessions.push_back(bridge_client_session {
                std::move(finished),
                std::move(cancel_fd),
                std::move(thread),
              });
            }
          }
        }
      }

      stop_all_clients();
    }

    class adb_tunnel_deinit_t: public platf::deinit_t {
    public:
      adb_tunnel_deinit_t() {
        stop_event_fd_.reset(::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC));
        if (!stop_event_fd_) {
          return;
        }

        monitor_thread_ = std::jthread([](std::stop_token stop) {
          adb_monitor_loop(stop);
        });
        bridge_thread_ = std::jthread([fd = stop_event_fd_.get()](std::stop_token stop) {
          bridge_loop(stop, fd);
        });
      }

      ~adb_tunnel_deinit_t() override {
        monitor_thread_.request_stop();
        bridge_thread_.request_stop();
        if (stop_event_fd_) {
          uint64_t val = 1;
          [[maybe_unused]] ssize_t ignored = ::write(stop_event_fd_.get(), &val, sizeof(val));
        }
        if (monitor_thread_.joinable()) {
          monitor_thread_.join();
        }
        if (bridge_thread_.joinable()) {
          bridge_thread_.join();
        }
      }

    private:
      unique_fd stop_event_fd_;
      std::jthread monitor_thread_;
      std::jthread bridge_thread_;
    };
  }  // namespace

  std::vector<uint8_t> encode_udp_frame(uint16_t channel_id, const std::vector<uint8_t> &payload) {
    if (payload.size() > 0xFFFFU) {
      return {};
    }
    const auto len = static_cast<uint16_t>(payload.size());
    std::vector<uint8_t> frame;
    frame.reserve(kFrameHeaderSize + len);
    frame.push_back(static_cast<uint8_t>((channel_id >> 8) & 0xFF));
    frame.push_back(static_cast<uint8_t>(channel_id & 0xFF));
    frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
    frame.push_back(static_cast<uint8_t>(len & 0xFF));
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
  }

  bool decode_udp_frame(const std::vector<uint8_t> &frame, uint16_t &channel_id, std::vector<uint8_t> &payload) {
    if (frame.size() < kFrameHeaderSize) {
      return false;
    }
    const uint16_t ch = (static_cast<uint16_t>(frame[0]) << 8) | frame[1];
    const uint16_t len = (static_cast<uint16_t>(frame[2]) << 8) | frame[3];
    if (frame.size() < kFrameHeaderSize + len) {
      return false;
    }
    channel_id = ch;
    payload.assign(frame.begin() + kFrameHeaderSize, frame.begin() + kFrameHeaderSize + len);
    return true;
  }

  std::vector<std::string> parse_ready_usb_devices(std::string_view devices_output) {
    std::vector<std::string> serials;
    std::istringstream iss {std::string(devices_output)};
    std::string line;
    while (std::getline(iss, line)) {
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      if (line.empty() || line.rfind("List of devices", 0) == 0) {
        continue;
      }
      std::istringstream line_ss(line);
      std::string serial;
      std::string state;
      if (!(line_ss >> serial >> state) || state != "device") {
        continue;
      }
      // Reject network/wireless/VPN ADB endpoints (e.g. 100.94.199.82:38877 or *_adb-tls-connect._tcp)
      if (serial.find(':') != std::string::npos || serial.find("._adb-tls-") != std::string::npos) {
        continue;
      }
      bool has_extra_metadata = false;
      bool has_usb_transport = false;
      std::string token;
      while (line_ss >> token) {
        has_extra_metadata = true;
        if (token.rfind("usb:", 0) == 0) {
          has_usb_transport = true;
          break;
        }
      }
      if (has_extra_metadata && !has_usb_transport) {
        continue;
      }
      serials.push_back(std::move(serial));
    }
    return serials;
  }

  std::vector<std::string> build_adb_command_argv(
    const std::string &adb_path,
    const std::vector<std::string> &args,
    bool in_flatpak
  ) {
    std::vector<std::string> argv;
    argv.reserve(args.size() + (in_flatpak ? 3 : 1));
    argv.push_back(adb_path);
    if (in_flatpak) {
      argv.emplace_back("--host");
      argv.emplace_back("adb");
    }
    argv.insert(argv.end(), args.begin(), args.end());
    return argv;
  }

  std::unique_ptr<platf::deinit_t> start() {
    return std::make_unique<adb_tunnel_deinit_t>();
  }
}  // namespace platf::adb
