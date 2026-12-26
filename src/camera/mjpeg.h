/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "linux_camera.h"
#include "media_capture/camera_capture.h"

#include <atomic>
#include <chrono>
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>
#include <poll.h>
#include <sys/mman.h>
#include <thread>
#include <utility>
#include <vector>

namespace media_capture::detail {

struct JpegError {
	jpeg_error_mgr manager;
	std::jmp_buf failure;
};

// Keep the libjpeg error boundary free of C++ objects requiring unwinding.
inline bool DecodeJpeg(const unsigned char* data, unsigned length, unsigned width, unsigned height,
                       unsigned char* pixels) {
	JpegError error{};
	jpeg_decompress_struct decoder{};
	decoder.err = jpeg_std_error(&error.manager);
	error.manager.error_exit = [](j_common_ptr c) {
		std::longjmp(reinterpret_cast<JpegError*>(c->err)->failure, 1);
	};
	if (setjmp(error.failure)) {
		jpeg_destroy_decompress(&decoder);
		return false;
	}
	jpeg_create_decompress(&decoder);
	jpeg_mem_src(&decoder, data, length);
	if (jpeg_read_header(&decoder, TRUE) != JPEG_HEADER_OK || decoder.image_width != width ||
	    decoder.image_height != height) {
		jpeg_destroy_decompress(&decoder);
		return false;
	}
#ifdef JCS_ALPHA_EXTENSIONS
	decoder.out_color_space = JCS_EXT_BGRA;
#else
	decoder.out_color_space = JCS_RGB;
#endif
	jpeg_start_decompress(&decoder);
	while (decoder.output_scanline < height) {
		auto* row = pixels + static_cast<size_t>(decoder.output_scanline) * width * 4;
		jpeg_read_scanlines(&decoder, &row, 1);
#ifndef JCS_ALPHA_EXTENSIONS
		for (unsigned i = width; i-- > 0;) {
			auto r = row[i * 3], g = row[i * 3 + 1], b = row[i * 3 + 2];
			row[i * 4] = b;
			row[i * 4 + 1] = g;
			row[i * 4 + 2] = r;
			row[i * 4 + 3] = 255;
		}
#endif
	}
	jpeg_finish_decompress(&decoder);
	jpeg_destroy_decompress(&decoder);
	return true;
}

class Mjpeg {
public:
	explicit Mjpeg(std::string_view id) : camera_(id) {}
	~Mjpeg() {
		Stop();
		for (auto [data, length] : buffers_)
			munmap(data, length);
	}
	const std::string& Name() const { return camera_.path; }
	bool Open(const CameraCaptureConfig& config) {
		const int fd = camera_.fd;
		if (fd < 0 || config.width > 8192 || config.height > 8192)
			return false;
		v4l2_format format{};
		format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		auto& pix = format.fmt.pix;
		pix.width = config.width;
		pix.height = config.height;
		pix.pixelformat = V4L2_PIX_FMT_MJPEG;
		pix.field = V4L2_FIELD_ANY;
		if (ioctl(fd, VIDIOC_S_FMT, &format) || pix.pixelformat != V4L2_PIX_FMT_MJPEG ||
		    pix.width != config.width || pix.height != config.height)
			return false;
		width_ = pix.width;
		height_ = pix.height;
		v4l2_streamparm parameters{};
		parameters.type = format.type;
		parameters.parm.capture.timeperframe = {1, config.frames_per_second};
		ioctl(fd, VIDIOC_S_PARM, &parameters);
		v4l2_requestbuffers req{};
		req.type = format.type;
		req.memory = V4L2_MEMORY_MMAP;
		req.count = 4;
		if (ioctl(fd, VIDIOC_REQBUFS, &req) || !req.count)
			return false;
		buffers_.reserve(req.count);
		for (unsigned i = 0; i < req.count; ++i) {
			v4l2_buffer buf{};
			buf.type = req.type;
			buf.memory = req.memory;
			buf.index = i;
			if (ioctl(fd, VIDIOC_QUERYBUF, &buf))
				return false;
			auto* ptr =
			    mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, buf.m.offset);
			if (ptr == MAP_FAILED)
				return false;
			buffers_.push_back({static_cast<unsigned char*>(ptr), buf.length});
		}
		pixels_.resize(width_ * height_ * 4);
		return true;
	}
	bool Start(CameraFrameCallback callback) {
		for (unsigned i = 0; i < buffers_.size(); ++i) {
			v4l2_buffer buf{};
			buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
			buf.memory = V4L2_MEMORY_MMAP;
			buf.index = i;
			if (ioctl(camera_.fd, VIDIOC_QBUF, &buf))
				return false;
		}
		auto type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		if (ioctl(camera_.fd, VIDIOC_STREAMON, &type))
			return false;
		running_ = true;
		try {
			thread_ = std::thread([this, callback = std::move(callback)] {
				pollfd poll_fd{camera_.fd, POLLIN, 0};
				while (running_) {
					if (poll(&poll_fd, 1, 100) <= 0)
						continue;
					if (!(poll_fd.revents & POLLIN))
						break;
					v4l2_buffer buf{};
					buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
					buf.memory = V4L2_MEMORY_MMAP;
					if (ioctl(camera_.fd, VIDIOC_DQBUF, &buf) || buf.index >= buffers_.size())
						break;
					auto [data, size] = buffers_[buf.index];
					const bool valid =
					    !(buf.flags & V4L2_BUF_FLAG_ERROR) && buf.bytesused &&
					    buf.bytesused <= size &&
					    DecodeJpeg(data, buf.bytesused, width_, height_, pixels_.data());
					if (ioctl(camera_.fd, VIDIOC_QBUF, &buf))
						break;
					if (valid) {
						using namespace std::chrono;
						callback(
						    {pixels_.data(), width_, height_, width_ * 4,
						     duration_cast<microseconds>(steady_clock::now().time_since_epoch())
						         .count()});
					}
				}
				running_ = false;
			});
		} catch (...) {
			running_ = false;
			ioctl(camera_.fd, VIDIOC_STREAMOFF, &type);
			return false;
		}
		return true;
	}
	void Stop() {
		running_ = false;
		if (!thread_.joinable())
			return;
		thread_.join();
		auto type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		ioctl(camera_.fd, VIDIOC_STREAMOFF, &type);
	}
	bool Running() const { return running_; }

private:
	LinuxCamera camera_;
	unsigned width_ = 0, height_ = 0;
	std::vector<std::pair<unsigned char*, unsigned>> buffers_;
	std::vector<unsigned char> pixels_;
	std::atomic_bool running_{false};
	std::thread thread_;
};
} // namespace media_capture::detail
