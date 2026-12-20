/**
 * @file src/platform/linux/mic_receiver.cpp
 * @brief TCP-to-PulseAudio/PipeWire virtual microphone receiver (input-only source).
 */

#include "mic_receiver.h"

#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <netinet/in.h>
#include <pulse/pulseaudio.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "src/logging.h"

namespace platf::mic {
  namespace {
    constexpr uint16_t kMicPort = 48016;

    struct module_load_state_t {
      pa_threaded_mainloop *loop {nullptr};
      uint32_t module_idx {PA_INVALID_INDEX};
      bool done {false};
    };

    struct op_done_state_t {
      pa_threaded_mainloop *loop {nullptr};
      bool done {false};
    };

    void context_state_cb(pa_context * /*c*/, void *userdata) {
      auto *loop = static_cast<pa_threaded_mainloop *>(userdata);
      pa_threaded_mainloop_signal(loop, 0);
    }

    void module_index_cb(pa_context * /*c*/, uint32_t idx, void *userdata) {
      auto *state = static_cast<module_load_state_t *>(userdata);
      state->module_idx = idx;
      state->done = true;
      pa_threaded_mainloop_signal(state->loop, 0);
    }

    void success_cb(pa_context * /*c*/, int /*success*/, void *userdata) {
      auto *state = static_cast<op_done_state_t *>(userdata);
      state->done = true;
      pa_threaded_mainloop_signal(state->loop, 0);
    }

    std::string sanitize_name(std::string_view raw) {
      std::string out;
      out.reserve(raw.size());
      for (unsigned char ch : raw) {
        if (std::isalnum(ch) || ch == '-' || ch == '_') {
          out.push_back(static_cast<char>(ch));
        } else if (ch == ' ' || ch == '.') {
          out.push_back('-');
        }
      }
      while (!out.empty() && out.front() == '-') {
        out.erase(out.begin());
      }
      while (!out.empty() && out.back() == '-') {
        out.pop_back();
      }
      if (out.empty()) {
        return "Dispositivo";
      }
      if (out.size() > 32) {
        out.resize(32);
      }
      return out;
    }

    bool read_header_line(int fd, std::string &out) {
      out.clear();
      char ch = 0;
      while (out.size() < 256) {
        ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) {
          return false;
        }
        if (ch == '\n') {
          if (!out.empty() && out.back() == '\r') {
            out.pop_back();
          }
          return true;
        }
        out.push_back(ch);
      }
      return false;
    }

    uint32_t load_pa_module(pa_threaded_mainloop *loop, pa_context *ctx, const char *name, const char *args) {
      module_load_state_t state {loop, PA_INVALID_INDEX, false};
      pa_operation *op = pa_context_load_module(ctx, name, args, module_index_cb, &state);
      if (!op) {
        return PA_INVALID_INDEX;
      }
      while (!state.done) {
        pa_threaded_mainloop_wait(loop);
      }
      pa_operation_unref(op);
      return state.module_idx;
    }

    void unload_pa_module(pa_threaded_mainloop *loop, pa_context *ctx, uint32_t idx) {
      if (idx == PA_INVALID_INDEX) {
        return;
      }
      op_done_state_t state {loop, false};
      pa_operation *op = pa_context_unload_module(ctx, idx, success_cb, &state);
      if (!op) {
        return;
      }
      while (!state.done) {
        pa_threaded_mainloop_wait(loop);
      }
      pa_operation_unref(op);
    }

    void handle_client(int client_fd, uint64_t session_num, std::atomic<bool> &stopping) {
      std::string header;
      if (!read_header_line(client_fd, header) || header.rfind("MIC ", 0) != 0) {
        ::close(client_fd);
        return;
      }

      const std::string device_label = sanitize_name(std::string_view(header).substr(4));
      const std::string source_name = "sunshine_mic_" + std::to_string(session_num) + "_" + device_label;
      const std::string display_name = device_label + "-Microfone-Sunshine";
      const std::string fifo_path = "/tmp/" + source_name + ".fifo";

      ::unlink(fifo_path.c_str());
      if (::mkfifo(fifo_path.c_str(), 0666) < 0) {
        BOOST_LOG(warning) << "[mic] Failed to create FIFO " << fifo_path << ": " << std::strerror(errno);
        ::close(client_fd);
        return;
      }

      // Open O_RDWR | O_NONBLOCK so module-pipe-source can open the read end without blocking
      int fifo_fd = ::open(fifo_path.c_str(), O_RDWR | O_NONBLOCK);
      if (fifo_fd < 0) {
        BOOST_LOG(warning) << "[mic] Failed to open FIFO " << fifo_path << ": " << std::strerror(errno);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      pa_threaded_mainloop *loop = pa_threaded_mainloop_new();
      if (!loop) {
        ::close(fifo_fd);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      pa_mainloop_api *api = pa_threaded_mainloop_get_api(loop);
      pa_context *ctx = pa_context_new(api, "SunshineMicReceiver");
      if (!ctx) {
        pa_threaded_mainloop_free(loop);
        ::close(fifo_fd);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      pa_context_set_state_callback(ctx, context_state_cb, loop);
      if (pa_threaded_mainloop_start(loop) < 0) {
        pa_context_unref(ctx);
        pa_threaded_mainloop_free(loop);
        ::close(fifo_fd);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      pa_threaded_mainloop_lock(loop);
      if (pa_context_connect(ctx, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0) {
        pa_threaded_mainloop_unlock(loop);
        pa_threaded_mainloop_stop(loop);
        pa_context_unref(ctx);
        pa_threaded_mainloop_free(loop);
        ::close(fifo_fd);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      while (true) {
        auto st = pa_context_get_state(ctx);
        if (st == PA_CONTEXT_READY) {
          break;
        }
        if (!PA_CONTEXT_IS_GOOD(st)) {
          pa_threaded_mainloop_unlock(loop);
          pa_threaded_mainloop_stop(loop);
          pa_context_unref(ctx);
          pa_threaded_mainloop_free(loop);
          ::close(fifo_fd);
          ::unlink(fifo_path.c_str());
          ::close(client_fd);
          return;
        }
        pa_threaded_mainloop_wait(loop);
      }

      const std::string pipe_args =
        "source_name=" + source_name +
        " file=" + fifo_path +
        " rate=48000 channels=1 format=s16le" +
        " source_properties=\"device.description='" + display_name + "'\"";
      const uint32_t pipe_mod = load_pa_module(loop, ctx, "module-pipe-source", pipe_args.c_str());
      pa_threaded_mainloop_unlock(loop);

      if (pipe_mod == PA_INVALID_INDEX) {
        BOOST_LOG(warning) << "[mic] Failed to load module-pipe-source for " << display_name;
        pa_threaded_mainloop_lock(loop);
        pa_context_disconnect(ctx);
        pa_threaded_mainloop_unlock(loop);
        pa_threaded_mainloop_stop(loop);
        pa_context_unref(ctx);
        pa_threaded_mainloop_free(loop);
        ::close(fifo_fd);
        ::unlink(fifo_path.c_str());
        ::close(client_fd);
        return;
      }

      BOOST_LOG(info) << "[mic] Virtual microphone (input-only) created: " << display_name;

      std::vector<uint8_t> buf(3840);
      while (!stopping.load(std::memory_order_acquire)) {
        ssize_t n = ::recv(client_fd, buf.data(), buf.size(), 0);
        if (n <= 0) {
          break;
        }
        ssize_t written = ::write(fifo_fd, buf.data(), static_cast<size_t>(n));
        if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
          break;
        }
      }

      pa_threaded_mainloop_lock(loop);
      unload_pa_module(loop, ctx, pipe_mod);
      pa_context_disconnect(ctx);
      pa_threaded_mainloop_unlock(loop);

      pa_threaded_mainloop_stop(loop);
      pa_context_unref(ctx);
      pa_threaded_mainloop_free(loop);
      ::close(fifo_fd);
      ::unlink(fifo_path.c_str());
      ::close(client_fd);
      BOOST_LOG(info) << "[mic] Virtual microphone removed: " << display_name;
    }

    class mic_receiver_deinit_t: public platf::deinit_t {
    public:
      mic_receiver_deinit_t() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) {
          BOOST_LOG(warning) << "[mic] Failed to create TCP socket on port " << kMicPort;
          return;
        }

        int opt = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(kMicPort);

        if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0 ||
            ::listen(listen_fd_, 8) < 0) {
          BOOST_LOG(warning) << "[mic] Failed to bind/listen on port " << kMicPort << ": " << std::strerror(errno);
          ::close(listen_fd_);
          listen_fd_ = -1;
          return;
        }

        BOOST_LOG(info) << "[mic] Virtual microphone receiver listening on port " << kMicPort;
        accept_thread_ = std::thread([this]() {
          uint64_t next_id = 1;
          while (!stopping_.load(std::memory_order_acquire)) {
            sockaddr_in peer {};
            socklen_t len = sizeof(peer);
            int client_fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&peer), &len);
            if (client_fd < 0) {
              if (stopping_.load(std::memory_order_acquire)) {
                break;
              }
              continue;
            }
            const uint64_t session_num = next_id++;
            std::lock_guard<std::mutex> lock(clients_mu_);
            client_threads_.emplace_back([this, client_fd, session_num]() {
              handle_client(client_fd, session_num, stopping_);
            });
          }
        });
      }

      ~mic_receiver_deinit_t() override {
        stopping_.store(true, std::memory_order_release);
        if (listen_fd_ >= 0) {
          ::shutdown(listen_fd_, SHUT_RDWR);
          ::close(listen_fd_);
          listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) {
          accept_thread_.join();
        }
        std::lock_guard<std::mutex> lock(clients_mu_);
        for (auto &t : client_threads_) {
          if (t.joinable()) {
            t.join();
          }
        }
      }

    private:
      int listen_fd_ {-1};
      std::atomic<bool> stopping_ {false};
      std::thread accept_thread_;
      std::mutex clients_mu_;
      std::vector<std::thread> client_threads_;
    };
  }  // namespace

  std::unique_ptr<platf::deinit_t> start() {
    return std::make_unique<mic_receiver_deinit_t>();
  }
}  // namespace platf::mic
