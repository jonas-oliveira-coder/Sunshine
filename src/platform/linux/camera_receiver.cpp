/**
 * @file src/platform/linux/camera_receiver.cpp
 * @brief TCP-to-PipeWire (+ v4l2loopback fallback) virtual camera receiver for Moonlight clients.
 */

#include "camera_receiver.h"

#include <arpa/inet.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <mutex>
#include <netinet/in.h>
#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

#include "src/logging.h"

namespace platf::camera {
  std::string sanitize_device_name(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
      if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == ' ') {
        out.push_back(static_cast<char>(ch));
      } else if (ch == '.') {
        out.push_back('-');
      }
    }
    while (!out.empty() && (out.front() == '-' || out.front() == ' ')) {
      out.erase(out.begin());
    }
    while (!out.empty() && (out.back() == '-' || out.back() == ' ')) {
      out.pop_back();
    }
    if (out.empty()) {
      return "Moonlight";
    }
    if (out.size() > 48) {
      out.resize(48);
    }
    return out;
  }

  std::optional<uint32_t> parse_frame_header(const uint8_t *header, size_t len) {
    if (!header || len < 12) {
      return std::nullopt;
    }
    const uint32_t magic =
      (static_cast<uint32_t>(header[0]) << 24) |
      (static_cast<uint32_t>(header[1]) << 16) |
      (static_cast<uint32_t>(header[2]) << 8) |
      static_cast<uint32_t>(header[3]);
    if (magic != kFrameMagic) {
      return std::nullopt;
    }
    const uint32_t payload_len =
      (static_cast<uint32_t>(header[4]) << 24) |
      (static_cast<uint32_t>(header[5]) << 16) |
      (static_cast<uint32_t>(header[6]) << 8) |
      static_cast<uint32_t>(header[7]);
    if (payload_len == 0 || payload_len > kMaxFrameSize) {
      return std::nullopt;
    }
    return payload_len;
  }

  namespace {
    bool recv_exact(int fd, uint8_t *buf, size_t len, const std::atomic<bool> &running) {
      size_t offset = 0;
      while (offset < len && running.load()) {
        ssize_t n = ::recv(fd, buf + offset, len - offset, 0);
        if (n == 0) {
          return false;
        }
        if (n < 0) {
          if (errno == EINTR) {
            continue;
          }
          return false;
        }
        offset += static_cast<size_t>(n);
      }
      return offset == len;
    }

    bool read_optional_device_line(
      int fd,
      std::string &device_name,
      uint8_t first_header[12],
      bool &has_prefetched_header,
      const std::atomic<bool> &running
    ) {
      has_prefetched_header = false;
      uint8_t prefix[4];
      if (!recv_exact(fd, prefix, sizeof(prefix), running)) {
        return false;
      }
      if (std::memcmp(prefix, "DEVI", 4) == 0) {
        std::string line(reinterpret_cast<const char *>(prefix), 4);
        char ch = 0;
        while (line.size() < 128 && running.load()) {
          ssize_t n = ::recv(fd, &ch, 1, 0);
          if (n <= 0) {
            return false;
          }
          if (ch == '\n') {
            break;
          }
          if (ch != '\r') {
            line.push_back(ch);
          }
        }
        if (line.rfind("DEVICE:", 0) == 0) {
          device_name = sanitize_device_name(std::string_view(line).substr(7));
        }
        return true;
      }

      std::memcpy(first_header, prefix, 4);
      if (!recv_exact(fd, first_header + 4, 8, running)) {
        return false;
      }
      has_prefetched_header = true;
      return true;
    }

    class pw_camera_source_t {
    public:
      bool init(const std::string &device_name, int width, int height) {
        pw_init(nullptr, nullptr);
        width_ = width;
        height_ = height;

        loop_ = pw_thread_loop_new("moonlight-camera", nullptr);
        if (!loop_) {
          return false;
        }

        std::string node_name = "moonlight-camera-" + device_name;
        for (char &c : node_name) {
          if (c == ' ') {
            c = '-';
          } else {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
          }
        }
        const std::string desc = "Moonlight Camera (" + device_name + ")";

        auto *props = pw_properties_new(
          PW_KEY_MEDIA_TYPE, "Video",
          PW_KEY_MEDIA_CATEGORY, "Source",
          PW_KEY_MEDIA_ROLE, "Camera",
          PW_KEY_NODE_NAME, node_name.c_str(),
          PW_KEY_NODE_DESCRIPTION, desc.c_str(),
          PW_KEY_NODE_NICK, device_name.c_str(),
          nullptr
        );

        static const pw_stream_events events = {
          .version = PW_VERSION_STREAM_EVENTS,
          .state_changed = &pw_camera_source_t::on_state_changed,
          .param_changed = &pw_camera_source_t::on_param_changed,
          .process = &pw_camera_source_t::on_process,
        };

        pw_thread_loop_lock(loop_);
        stream_ = pw_stream_new_simple(
          pw_thread_loop_get_loop(loop_),
          desc.c_str(),
          props,
          &events,
          this
        );
        if (!stream_) {
          pw_thread_loop_unlock(loop_);
          return false;
        }

        uint8_t pod_buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
        spa_video_info_raw video_info {};
        video_info.format = SPA_VIDEO_FORMAT_YUY2;
        video_info.size = SPA_RECTANGLE(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        video_info.framerate = SPA_FRACTION(60, 1);

        const spa_pod *params[1];
        params[0] = spa_format_video_raw_build(&b, SPA_PARAM_EnumFormat, &video_info);

        const int res = pw_stream_connect(
          stream_,
          PW_DIRECTION_OUTPUT,
          PW_ID_ANY,
          static_cast<pw_stream_flags>(PW_STREAM_FLAG_DRIVER | PW_STREAM_FLAG_MAP_BUFFERS),
          params,
          1
        );
        pw_thread_loop_unlock(loop_);

        if (res < 0) {
          return false;
        }
        if (pw_thread_loop_start(loop_) < 0) {
          return false;
        }
        BOOST_LOG(info) << "camera_receiver: PipeWire virtual camera published as \"" << desc << "\" (" << width << "x" << height << ")";
        return true;
      }

      void push_frame(const std::vector<uint8_t> &yuyv) {
        if (!loop_ || !stream_) {
          return;
        }
        {
          std::lock_guard<std::mutex> lock(frame_mutex_);
          latest_frame_ = yuyv;
        }
        if (streaming_.load()) {
          pw_thread_loop_lock(loop_);
          pw_stream_trigger_process(stream_);
          pw_thread_loop_unlock(loop_);
        }
      }

      ~pw_camera_source_t() {
        if (loop_) {
          pw_thread_loop_stop(loop_);
        }
        if (stream_) {
          pw_stream_destroy(stream_);
          stream_ = nullptr;
        }
        if (loop_) {
          pw_thread_loop_destroy(loop_);
          loop_ = nullptr;
        }
      }

    private:
      static void on_state_changed(void *userdata, enum pw_stream_state old, enum pw_stream_state state, const char *error) {
        auto *self = static_cast<pw_camera_source_t *>(userdata);
        self->streaming_.store(state == PW_STREAM_STATE_STREAMING);
        BOOST_LOG(info) << "camera_receiver: PipeWire state " << pw_stream_state_as_string(old)
                        << " -> " << pw_stream_state_as_string(state)
                        << (error ? (std::string(" (") + error + ")") : "");
      }

      static void on_param_changed(void *userdata, uint32_t id, const struct spa_pod *param) {
        auto *self = static_cast<pw_camera_source_t *>(userdata);
        if (!param || id != SPA_PARAM_Format) {
          return;
        }
        uint8_t pod_buf[1024];
        spa_pod_builder b = SPA_POD_BUILDER_INIT(pod_buf, sizeof(pod_buf));
        const uint32_t frame_bytes = static_cast<uint32_t>(self->width_) * static_cast<uint32_t>(self->height_) * 2u;
        const spa_pod *params[1];
        params[0] = static_cast<const spa_pod *>(spa_pod_builder_add_object(
          &b,
          SPA_TYPE_OBJECT_ParamBuffers,
          SPA_PARAM_Buffers,
          SPA_PARAM_BUFFERS_buffers,
          SPA_POD_CHOICE_RANGE_Int(4, 2, 8),
          SPA_PARAM_BUFFERS_blocks,
          SPA_POD_Int(1),
          SPA_PARAM_BUFFERS_size,
          SPA_POD_Int(static_cast<int32_t>(frame_bytes)),
          SPA_PARAM_BUFFERS_stride,
          SPA_POD_Int(self->width_ * 2),
          SPA_PARAM_BUFFERS_align,
          SPA_POD_Int(16),
          SPA_PARAM_BUFFERS_dataType,
          SPA_POD_CHOICE_FLAGS_Int((1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr))
        ));
        pw_stream_update_params(self->stream_, params, 1);
        BOOST_LOG(info) << "camera_receiver: PipeWire negotiated SPA_PARAM_Buffers (" << frame_bytes << " bytes)";
      }

      static void on_process(void *userdata) {
        auto *self = static_cast<pw_camera_source_t *>(userdata);
        self->queue_one_locked();
      }

      void queue_one_locked() {
        if (!stream_ || !streaming_.load()) {
          return;
        }
        pw_buffer *pw_buf = pw_stream_dequeue_buffer(stream_);
        if (!pw_buf) {
          return;
        }
        spa_buffer *spa_buf = pw_buf->buffer;
        if (!spa_buf || spa_buf->n_datas < 1 || !spa_buf->datas[0].data) {
          pw_stream_queue_buffer(stream_, pw_buf);
          return;
        }

        const uint32_t expected_size = static_cast<uint32_t>(width_) * static_cast<uint32_t>(height_) * 2u;
        const uint32_t max_size = spa_buf->datas[0].maxsize;
        const uint32_t copy_size = std::min(expected_size, max_size);

        {
          std::lock_guard<std::mutex> lock(frame_mutex_);
          if (latest_frame_.size() >= copy_size) {
            std::memcpy(spa_buf->datas[0].data, latest_frame_.data(), copy_size);
          } else {
            std::memset(spa_buf->datas[0].data, 0, copy_size);
          }
        }

        spa_buf->datas[0].chunk->offset = 0;
        spa_buf->datas[0].chunk->stride = width_ * 2;
        spa_buf->datas[0].chunk->size = copy_size;
        pw_stream_queue_buffer(stream_, pw_buf);
        if (!logged_first_frame_.exchange(true)) {
          BOOST_LOG(info) << "camera_receiver: pushed first PipeWire video frame (" << copy_size << " bytes)";
        }
      }

      pw_thread_loop *loop_ {nullptr};
      pw_stream *stream_ {nullptr};
      std::atomic<bool> streaming_ {false};
      std::atomic<bool> logged_first_frame_ {false};
      std::mutex frame_mutex_;
      std::vector<uint8_t> latest_frame_;
      int width_ {640};
      int height_ {480};
    };

    int open_v4l2_output_device(std::string &out_path) {
      for (int idx = 0; idx < 16; ++idx) {
        std::string path = "/dev/video" + std::to_string(idx);
        int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
          continue;
        }
        struct v4l2_capability cap {};
        if (::ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
          const uint32_t caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
          if ((caps & V4L2_CAP_VIDEO_OUTPUT) != 0) {
            out_path = path;
            return fd;
          }
        }
        ::close(fd);
      }
      return -1;
    }

    bool configure_v4l2_yuyv(int fd, int width, int height) {
      struct v4l2_format fmt {};
      fmt.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
      fmt.fmt.pix.width = static_cast<__u32>(width);
      fmt.fmt.pix.height = static_cast<__u32>(height);
      fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
      fmt.fmt.pix.field = V4L2_FIELD_NONE;
      fmt.fmt.pix.bytesperline = static_cast<__u32>(width * 2);
      fmt.fmt.pix.sizeimage = static_cast<__u32>(width * height * 2);
      return ::ioctl(fd, VIDIOC_S_FMT, &fmt) == 0;
    }

    struct mjpeg_decoder_t {
      const AVCodec *codec {nullptr};
      AVCodecContext *ctx {nullptr};
      AVPacket *pkt {nullptr};
      AVFrame *frame {nullptr};
      SwsContext *sws {nullptr};
      int sws_w {0};
      int sws_h {0};
      int sws_fmt {AV_PIX_FMT_NONE};

      bool init() {
        codec = avcodec_find_decoder(AV_CODEC_ID_MJPEG);
        if (!codec) {
          return false;
        }
        ctx = avcodec_alloc_context3(codec);
        pkt = av_packet_alloc();
        frame = av_frame_alloc();
        if (!ctx || !pkt || !frame) {
          return false;
        }
        return avcodec_open2(ctx, codec, nullptr) >= 0;
      }

      bool decode_to_yuyv(
        const uint8_t *jpeg,
        size_t len,
        int rotation_degrees,
        int &out_w,
        int &out_h,
        std::vector<uint8_t> &yuyv
      ) {
        pkt->data = const_cast<uint8_t *>(jpeg);
        pkt->size = static_cast<int>(len);
        if (avcodec_send_packet(ctx, pkt) < 0) {
          return false;
        }
        if (avcodec_receive_frame(ctx, frame) < 0) {
          return false;
        }
        const int src_w = frame->width;
        const int src_h = frame->height;
        if (src_w <= 0 || src_h <= 0) {
          return false;
        }

        const bool swap_dims = (rotation_degrees == 90 || rotation_degrees == 270);
        out_w = swap_dims ? src_h : src_w;
        out_h = swap_dims ? src_w : src_h;

        if (!sws || sws_w != src_w || sws_h != src_h || sws_fmt != frame->format) {
          sws = sws_getCachedContext(
            sws,
            src_w,
            src_h,
            static_cast<AVPixelFormat>(frame->format),
            src_w,
            src_h,
            AV_PIX_FMT_YUYV422,
            SWS_FAST_BILINEAR,
            nullptr,
            nullptr,
            nullptr
          );
          sws_w = src_w;
          sws_h = src_h;
          sws_fmt = frame->format;
        }
        if (!sws) {
          return false;
        }

        const size_t frame_bytes = static_cast<size_t>(src_w) * static_cast<size_t>(src_h) * 2u;
        if (rotation_degrees == 0) {
          yuyv.resize(frame_bytes);
          uint8_t *dst_data[4] = {yuyv.data(), nullptr, nullptr, nullptr};
          int dst_linesize[4] = {src_w * 2, 0, 0, 0};
          sws_scale(sws, frame->data, frame->linesize, 0, src_h, dst_data, dst_linesize);
        } else {
          tmp_yuyv.resize(frame_bytes);
          uint8_t *dst_data[4] = {tmp_yuyv.data(), nullptr, nullptr, nullptr};
          int dst_linesize[4] = {src_w * 2, 0, 0, 0};
          sws_scale(sws, frame->data, frame->linesize, 0, src_h, dst_data, dst_linesize);
          rotate_yuyv(tmp_yuyv, src_w, src_h, rotation_degrees, yuyv);
        }
        av_frame_unref(frame);
        return true;
      }

      static void rotate_yuyv(const std::vector<uint8_t> &src, int w, int h, int deg, std::vector<uint8_t> &dst) {
        dst.resize(src.size());
        if (deg == 180) {
          const int total_pairs = (w * h) / 2;
          for (int i = 0; i < total_pairs; ++i) {
            const int s = (total_pairs - 1 - i) * 4;
            const int d = i * 4;
            dst[d + 0] = src[s + 2];
            dst[d + 1] = src[s + 1];
            dst[d + 2] = src[s + 0];
            dst[d + 3] = src[s + 3];
          }
          return;
        }
        // 90 or 270: rotate in 2x2 luma/chroma blocks
        const int dw = h;
        for (int y = 0; y < h; ++y) {
          for (int x = 0; x < w; x += 2) {
            const int s = (y * w + x) * 2;
            const uint8_t y0 = src[s + 0];
            const uint8_t u = src[s + 1];
            const uint8_t y1 = src[s + 2];
            const uint8_t v = src[s + 3];
            const int nx0 = (deg == 90) ? (h - 1 - y) : y;
            const int ny0 = (deg == 90) ? x : (w - 1 - x);
            const int ny1 = (deg == 90) ? (x + 1) : (w - 2 - x);
            const int d0 = (ny0 * dw + nx0) * 2;
            const int d1 = (ny1 * dw + nx0) * 2;
            if ((nx0 & 1) == 0) {
              dst[d0 + 0] = y0;
              dst[d0 + 1] = u;
              dst[d1 + 0] = y1;
              dst[d1 + 1] = u;
            } else {
              dst[d0 + 0] = y0;
              dst[d0 + 1] = v;
              dst[d1 + 0] = y1;
              dst[d1 + 1] = v;
            }
          }
        }
      }

      std::vector<uint8_t> tmp_yuyv;

      ~mjpeg_decoder_t() {
        if (sws) {
          sws_freeContext(sws);
        }
        if (frame) {
          av_frame_free(&frame);
        }
        if (pkt) {
          av_packet_free(&pkt);
        }
        if (ctx) {
          avcodec_free_context(&ctx);
        }
      }
    };

    void handle_client(int client_fd, const std::atomic<bool> &running) {
      mjpeg_decoder_t decoder;
      if (!decoder.init()) {
        BOOST_LOG(warning) << "camera_receiver: failed to initialize MJPEG decoder";
        ::close(client_fd);
        return;
      }

      std::string device_name = "Moonlight";
      uint8_t header[12];
      bool has_prefetched = false;
      if (!read_optional_device_line(client_fd, device_name, header, has_prefetched, running)) {
        ::close(client_fd);
        return;
      }

      std::string v4l2_path;
      int v4l2_fd = open_v4l2_output_device(v4l2_path);
      if (v4l2_fd >= 0) {
        BOOST_LOG(info) << "camera_receiver: V4L2 fallback active on " << v4l2_path;
      }

      std::unique_ptr<pw_camera_source_t> pw_source;
      int configured_w = 0;
      int configured_h = 0;
      std::vector<uint8_t> jpeg_buf;
      std::vector<uint8_t> yuyv_buf;

      while (running.load()) {
        if (!has_prefetched) {
          if (!recv_exact(client_fd, header, sizeof(header), running)) {
            break;
          }
        }
        has_prefetched = false;

        const auto payload_len = parse_frame_header(header, sizeof(header));
        if (!payload_len) {
          BOOST_LOG(warning) << "camera_receiver: invalid frame header; closing client";
          break;
        }
        const int rotation_degrees = static_cast<int>(
          (static_cast<uint32_t>(header[8]) << 24) |
          (static_cast<uint32_t>(header[9]) << 16) |
          (static_cast<uint32_t>(header[10]) << 8) |
          static_cast<uint32_t>(header[11])
        );
        jpeg_buf.resize(*payload_len);
        if (!recv_exact(client_fd, jpeg_buf.data(), jpeg_buf.size(), running)) {
          break;
        }

        int w = 0;
        int h = 0;
        if (!decoder.decode_to_yuyv(jpeg_buf.data(), jpeg_buf.size(), rotation_degrees, w, h, yuyv_buf)) {
          continue;
        }

        if (!pw_source || w != configured_w || h != configured_h) {
          pw_source = std::make_unique<pw_camera_source_t>();
          if (!pw_source->init(device_name, w, h)) {
            BOOST_LOG(warning) << "camera_receiver: failed to publish PipeWire camera for " << device_name;
            pw_source.reset();
          }
          if (v4l2_fd >= 0) {
            configure_v4l2_yuyv(v4l2_fd, w, h);
          }
          configured_w = w;
          configured_h = h;
        }

        if (pw_source) {
          pw_source->push_frame(yuyv_buf);
        }
        if (v4l2_fd >= 0) {
          if (const ssize_t written = ::write(v4l2_fd, yuyv_buf.data(), yuyv_buf.size()); written < 0) {
            BOOST_LOG(debug) << "camera_receiver: v4l2 write failed: " << std::strerror(errno);
          }
        }
      }

      pw_source.reset();
      if (v4l2_fd >= 0) {
        ::close(v4l2_fd);
      }
      ::close(client_fd);
    }

    class camera_receiver_deinit_t: public platf::deinit_t {
    public:
      camera_receiver_deinit_t() {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (listen_fd_ < 0) {
          BOOST_LOG(warning) << "camera_receiver: failed to create socket: " << std::strerror(errno);
          return;
        }
        int yes = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

        sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(kCameraPort);

        if (::bind(listen_fd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
          BOOST_LOG(warning) << "camera_receiver: failed to bind port " << kCameraPort << ": " << std::strerror(errno);
          ::close(listen_fd_);
          listen_fd_ = -1;
          return;
        }
        if (::listen(listen_fd_, 4) != 0) {
          BOOST_LOG(warning) << "camera_receiver: listen failed: " << std::strerror(errno);
          ::close(listen_fd_);
          listen_fd_ = -1;
          return;
        }

        BOOST_LOG(info) << "camera_receiver: listening for Moonlight virtual camera on TCP port " << kCameraPort;
        running_.store(true);
        accept_thread_ = std::thread([this]() {
          while (running_.load()) {
            sockaddr_in peer {};
            socklen_t peer_len = sizeof(peer);
            int client_fd = ::accept(listen_fd_, reinterpret_cast<sockaddr *>(&peer), &peer_len);
            if (client_fd < 0) {
              if (!running_.load()) {
                break;
              }
              if (errno == EINTR) {
                continue;
              }
              break;
            }
            std::thread([this, client_fd]() {
              handle_client(client_fd, running_);
            }).detach();
          }
        });
      }

      ~camera_receiver_deinit_t() override {
        running_.store(false);
        if (listen_fd_ >= 0) {
          ::shutdown(listen_fd_, SHUT_RDWR);
          ::close(listen_fd_);
          listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) {
          accept_thread_.join();
        }
      }

    private:
      std::atomic<bool> running_ {false};
      int listen_fd_ {-1};
      std::thread accept_thread_;
    };
  }  // namespace

  std::unique_ptr<platf::deinit_t> start() {
    return std::make_unique<camera_receiver_deinit_t>();
  }
}  // namespace platf::camera
