/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "media_capture/camera_capture.h"

#include "media_capture/camera_device.h"

#include "ccap.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "mjpeg.h"
#include "v4l2_input.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

namespace media_capture {
namespace {

std::int64_t SteadyTimestampMicros() {
	return std::chrono::duration_cast<std::chrono::microseconds>(
	           std::chrono::steady_clock::now().time_since_epoch())
	    .count();
}

bool IsCameraAvailable(std::string_view device_id) {
	const auto devices = EnumerateCameraDevices();
	return std::any_of(devices.begin(), devices.end(), [device_id](const auto& device) {
		return device.id == device_id || device.label == device_id;
	});
}

struct Provider {
	ccap::Provider raw;
	std::string id;
#if defined(__linux__) && !defined(__ANDROID__)
	std::unique_ptr<detail::Mjpeg> jpeg;
#endif
	void stop() {
#if defined(__linux__) && !defined(__ANDROID__)
		if (jpeg)
			return jpeg->Stop();
#endif
		raw.stop();
	}
	void close() {
#if defined(__linux__) && !defined(__ANDROID__)
		jpeg.reset();
#endif
		raw.setNewFrameCallback({});
		raw.close();
	}
	bool isStarted() const {
#if defined(__linux__) && !defined(__ANDROID__)
		if (jpeg)
			return jpeg->Running();
#endif
		return raw.isStarted();
	}
};

class CameraCaptureCcap final : public CameraCapture {
public:
	CameraCaptureCcap(CameraCaptureConfig config, CameraFrameCallback callback)
	    : config_(std::move(config)), callback_(std::move(callback)) {
		ready_ = Configure(provider_, config_.device_id, device_id_);
	}

	~CameraCaptureCcap() override {
		Stop();
		std::lock_guard<std::mutex> guard(mutex_);
		provider_.close();
	}

	bool Start() override {
		{
			std::lock_guard<std::mutex> guard(mutex_);
			if (!ready_) {
				return false;
			}
			if (running_requested_.load()) {
				return true;
			}
			next_frame_due_us_.store(0);
			last_frame_us_.store(SteadyTimestampMicros());
			if (!StartProvider(provider_, "failed to start camera capture")) {
				return false;
			}
			running_requested_.store(true);
			SetError({});
		}
		try {
			supervisor_ = std::thread([this] { Supervise(); });
		} catch (...) {
			running_requested_.store(false);
			std::lock_guard<std::mutex> guard(mutex_);
			provider_.stop();
			SetError("failed to start camera capture supervisor");
			return false;
		}
		return true;
	}

	void Stop() noexcept override {
		running_requested_.store(false);
		supervisor_condition_.notify_all();
		if (supervisor_.joinable()) {
			supervisor_.join();
		}
		try {
			std::lock_guard<std::mutex> guard(mutex_);
			provider_.stop();
		} catch (...) {
			SetError("failed to stop camera capture");
		}
	}

	bool IsRunning() const noexcept override {
		try {
			std::lock_guard<std::mutex> guard(mutex_);
			return provider_.isStarted();
		} catch (...) {
			return false;
		}
	}

	std::string DeviceId() const override {
		std::lock_guard<std::mutex> guard(mutex_);
		return device_id_;
	}

	bool SwitchDevice(std::string_view device_id) override {
		if (device_id.empty()) {
			return false;
		}
		std::lock_guard<std::mutex> guard(mutex_);
		if (device_id == device_id_) {
			return true;
		}
		Provider replacement;
		std::string resolved_id;
		if (!Configure(replacement, device_id, resolved_id)) {
			return false;
		}
		const bool should_run = running_requested_.load();
		next_frame_due_us_.store(0);
		last_frame_us_.store(SteadyTimestampMicros());
		if (should_run &&
		    !StartProvider(replacement, "failed to start replacement camera device")) {
			return false;
		}
		provider_.stop();
		provider_.close();
		provider_ = std::move(replacement);
		device_id_ = std::move(resolved_id);
		ready_ = true;
		SetError({});
		return true;
	}

	std::string LastError() const override {
		std::lock_guard<std::mutex> guard(error_mutex_);
		return last_error_;
	}

	bool Ready() const noexcept { return ready_; }

private:
	bool StartProvider(Provider& backend, const char* failure) {
		auto& provider = backend.raw;
#if defined(__linux__) && !defined(__ANDROID__)
		if (backend.jpeg) {
			if (backend.jpeg->Start([this](const auto& view) { Deliver(view); }))
				return true;
			backend.jpeg.reset();
			if (!ConfigureRaw(provider, backend.id, backend.id, false))
				return false;
		}
		// ccap starts its callback thread before start() returns. Keep frames out of
		// the preview and encoder until the driver has confirmed a raw format.
		negotiating_.store(true);
		const bool started = provider.start();
		if (started && !detail::HasV4l2Input(provider)) {
			provider.stop();
			negotiating_.store(false);
			SetError("camera did not negotiate a supported uncompressed V4L2 format");
			return false;
		}
		negotiating_.store(false);
#elif defined(_WIN32)
		bool started = provider.start();
		if (!started) {
			backend.close();
			started = ConfigureRaw(provider, backend.id, backend.id, true) && provider.start();
		}
#else
		const bool started = provider.start();
#endif
		if (!started) {
			SetError(failure);
		}
		return started;
	}

	bool Configure(Provider& backend, std::string_view requested_id, std::string& resolved_id) {
		if (config_.width == 0 || config_.height == 0 || config_.frames_per_second == 0 ||
		    config_.frames_per_second > 240 ||
		    config_.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
		    config_.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max())) {
			SetError("invalid camera capture dimensions or frame rate");
			return false;
		}
#if defined(__linux__) && !defined(__ANDROID__)
		if (!std::exchange(force_raw_, false)) {
			auto jpeg = std::make_unique<detail::Mjpeg>(requested_id);
			if (jpeg->Open(config_)) {
				backend.id = resolved_id = jpeg->Name();
				backend.jpeg = std::move(jpeg);
				return true;
			}
		}
#endif
		bool opened = ConfigureRaw(backend.raw, requested_id, resolved_id, false);
#ifdef _WIN32
		if (!opened) {
			backend.close();
			opened = ConfigureRaw(backend.raw, requested_id, resolved_id, true);
		}
#endif
		if (opened)
			backend.id = resolved_id;
		return opened;
	}

	bool ConfigureRaw(ccap::Provider& provider, std::string_view requested_id,
	                  std::string& resolved_id, bool yuyv) {
#ifdef _WIN32
		// DirectShow inserts its MJPEG decoder when RGB32 is requested from an MJPG pin.
		provider.set(ccap::PropertyName::PixelFormatInternal,
		             yuyv ? ccap::PixelFormat::YUYV : ccap::PixelFormat::BGRA32);
#endif
		provider.set(ccap::PropertyName::Width, config_.width);
		provider.set(ccap::PropertyName::Height, config_.height);
		provider.set(ccap::PropertyName::FrameRate, config_.frames_per_second);
		provider.set(ccap::PropertyName::PixelFormatOutput, ccap::PixelFormat::BGRA32);
		provider.set(ccap::PropertyName::FrameOrientation, ccap::FrameOrientation::TopToBottom);
		provider.setNewFrameCallback([this](const std::shared_ptr<ccap::VideoFrame>& frame) {
#if defined(__linux__) && !defined(__ANDROID__)
			if (negotiating_.load()) {
				return true;
			}
#endif
			if (frame == nullptr || frame->pixelFormat != ccap::PixelFormat::BGRA32 ||
			    frame->data[0] == nullptr) {
				SetError("camera backend returned an unsupported frame");
				return true;
			}
			Deliver({frame->data[0], frame->width, frame->height, frame->stride[0],
			         static_cast<std::int64_t>(frame->timestamp / 1000U), 0, false});
			return true;
		});
#if defined(__linux__) && !defined(__ANDROID__)
		std::string path;
		{
			detail::LinuxCamera camera(requested_id);
			if (camera.fd < 0) {
				SetError("failed to open V4L2 camera");
				return false;
			}
			path = camera.path;
		}
		requested_id = path;
#endif
		if (!provider.open(requested_id, false)) {
			SetError("failed to open camera device");
			return false;
		}
		const auto info = provider.getDeviceInfo();
#if defined(__linux__) && !defined(__ANDROID__)
		if (!info || !detail::ConfigureV4l2Input(provider, *info)) {
			SetError("camera has no supported uncompressed V4L2 format");
			return false;
		}
#endif
		resolved_id = info.has_value() ? info->deviceName : std::string(requested_id);
		return true;
	}

	void Deliver(const CameraFrameView& view) {
		last_frame_us_.store(SteadyTimestampMicros());
		if (!ShouldDeliverFrame())
			return;
		try {
			callback_(view);
			if (recovery_pending_.exchange(false))
				SetError({});
		} catch (...) {
			SetError("camera frame callback threw an exception");
		}
	}

	void Supervise() noexcept {
		constexpr auto check_interval = std::chrono::milliseconds(500);
		constexpr auto stall_timeout = std::chrono::seconds(3);
		while (running_requested_.load()) {
			std::unique_lock<std::mutex> wait_guard(supervisor_mutex_);
			supervisor_condition_.wait_for(wait_guard, check_interval,
			                               [this] { return !running_requested_.load(); });
			wait_guard.unlock();
			if (!running_requested_.load()) {
				break;
			}

			std::string device_id;
			bool backend_started = false;
			{
				std::lock_guard<std::mutex> guard(mutex_);
				device_id = device_id_;
				backend_started = ready_ && provider_.isStarted();
			}
			const auto elapsed_without_frame =
			    std::chrono::microseconds(SteadyTimestampMicros() - last_frame_us_.load());
			if (backend_started && elapsed_without_frame < stall_timeout) {
				continue;
			}

			bool available = false;
			try {
				available = IsCameraAvailable(device_id);
			} catch (...) {
				SetError("failed to enumerate camera devices during recovery");
				continue;
			}
			if (!available) {
				SetError("camera device is unavailable; waiting for it to return");
				continue;
			}

			SetError("camera capture stalled; restarting device");
			std::lock_guard<std::mutex> guard(mutex_);
			if (!running_requested_.load()) {
				break;
			}
#if defined(__linux__) && !defined(__ANDROID__)
			force_raw_ = provider_.jpeg != nullptr;
#endif
			provider_.stop();
			provider_.close();
			ready_ = false;
			Provider replacement;
			std::string resolved_id;
			if (!Configure(replacement, device_id, resolved_id)) {
				continue;
			}
			next_frame_due_us_.store(0);
			last_frame_us_.store(SteadyTimestampMicros());
			recovery_pending_.store(true);
			if (!StartProvider(replacement, "failed to restart camera device")) {
				recovery_pending_.store(false);
				continue;
			}
			provider_ = std::move(replacement);
			device_id_ = std::move(resolved_id);
			ready_ = true;
		}
	}

	bool ShouldDeliverFrame() noexcept {
		const auto now = SteadyTimestampMicros();
		const auto interval = static_cast<std::int64_t>(1000000U / config_.frames_per_second);
		const auto tolerance = interval / 10;
		auto due = next_frame_due_us_.load();
		for (;;) {
			if (due != 0 && now + tolerance < due) {
				return false;
			}
			const auto next_due =
			    due == 0 || now > due + interval ? now + interval : due + interval;
			if (next_frame_due_us_.compare_exchange_weak(due, next_due)) {
				return true;
			}
		}
	}

	void SetError(std::string error) const {
		std::lock_guard<std::mutex> guard(error_mutex_);
		last_error_ = std::move(error);
	}

	mutable std::mutex mutex_;
	mutable std::mutex error_mutex_;
	CameraCaptureConfig config_;
	CameraFrameCallback callback_;
	Provider provider_;
	std::string device_id_;
	mutable std::string last_error_;
	std::atomic<std::int64_t> next_frame_due_us_{0};
	std::atomic<std::int64_t> last_frame_us_{0};
	std::atomic_bool running_requested_{false};
	std::atomic_bool recovery_pending_{false};
#if defined(__linux__) && !defined(__ANDROID__)
	std::atomic_bool negotiating_{false};
#endif
	std::thread supervisor_;
	std::mutex supervisor_mutex_;
	std::condition_variable supervisor_condition_;
	bool ready_ = false;
	bool force_raw_ = false;
};

} // namespace

std::unique_ptr<CameraCapture> CreateCameraCapture(CameraCaptureConfig config,
                                                   CameraFrameCallback callback) {
	return CreateCameraCapture(std::move(config), std::move(callback), nullptr);
}

std::unique_ptr<CameraCapture>
CreateCameraCapture(CameraCaptureConfig config, CameraFrameCallback callback, std::string* error) {
	if (!callback) {
		if (error != nullptr) {
			*error = "camera frame callback is empty";
		}
		return nullptr;
	}
	auto capture = std::make_unique<CameraCaptureCcap>(std::move(config), std::move(callback));
	if (!capture->Ready()) {
		if (error != nullptr) {
			*error = capture->LastError();
		}
		return nullptr;
	}
	if (error != nullptr) {
		error->clear();
	}
	return capture;
}

} // namespace media_capture
