/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "media_capture/screen_capture.h"

#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <libportal/portal.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>

namespace media_capture {
namespace {

struct Response {
	GAsyncResult* result = nullptr;
	static void Ready(GObject*, GAsyncResult* value, gpointer data) {
		static_cast<Response*>(data)->result = G_ASYNC_RESULT(g_object_ref(value));
	}
	GAsyncResult* Wait(GMainContext* context) {
		while (!result)
			g_main_context_iteration(context, TRUE);
		return result;
	}
	~Response() {
		if (result)
			g_object_unref(result);
	}
};

class PortalCapture final : public ScreenCapture {
public:
	PortalCapture(ScreenCaptureConfig config, ScreenFrameCallback callback)
	    : config_(std::move(config)), callback_(std::move(callback)) {}
	~PortalCapture() override { Stop(); }

	bool Start() override {
		if (running_)
			return true;
		Stop();
		SetError({});
		cancel_ = g_cancellable_new();
		running_ = true;
		try {
			worker_ = std::thread([this] {
				auto* context = g_main_context_new();
				g_main_context_push_thread_default(context);
				Run(context);
				g_main_context_pop_thread_default(context);
				g_main_context_unref(context);
				running_ = false;
			});
		} catch (...) {
			running_ = false;
			SetError("Could not start the desktop portal worker");
			return false;
		}
		return true;
	}
	void Stop() noexcept override {
		if (cancel_)
			g_cancellable_cancel(cancel_);
		if (worker_.joinable())
			worker_.join();
		g_clear_object(&cancel_);
	}
	bool IsRunning() const noexcept override { return running_; }
	std::string SourceId() const override { return config_.source_id; }
	std::string LastError() const override {
		std::lock_guard lock(mutex_);
		return error_;
	}

private:
	void SetError(std::string message) {
		std::lock_guard lock(mutex_);
		error_ = std::move(message);
	}
	void Run(GMainContext* context) {
		g_autoptr(GError) error = nullptr;
		if (!gst_init_check(nullptr, nullptr, &error))
			return SetError(error->message);
		g_autoptr(XdpPortal) portal = xdp_portal_new();
		if (!portal)
			return SetError("Desktop portal unavailable");
		Response created;
		xdp_portal_create_screencast_session(
		    portal, static_cast<XdpOutputType>(XDP_OUTPUT_MONITOR | XDP_OUTPUT_WINDOW),
		    XDP_SCREENCAST_FLAG_NONE,
		    config_.include_cursor ? XDP_CURSOR_MODE_EMBEDDED : XDP_CURSOR_MODE_HIDDEN,
		    XDP_PERSIST_MODE_NONE, nullptr, cancel_, Response::Ready, &created);
		g_autoptr(XdpSession) session =
		    xdp_portal_create_screencast_session_finish(portal, created.Wait(context), &error);
		if (!session)
			return SetError(error ? error->message : "Portal request failed");
		Response started;
		xdp_session_start(session, nullptr, cancel_, Response::Ready, &started);
		if (!xdp_session_start_finish(session, started.Wait(context), &error)) {
			SetError(error ? error->message : "Desktop selection cancelled");
		} else {
			Stream(context, session);
		}
		xdp_session_close(session);
	}

	void Stream(GMainContext* context, XdpSession* session) {
		auto* streams = xdp_session_get_streams(session);
		if (!streams || !g_variant_n_children(streams))
			return SetError("No source selected");
		guint32 node;
		g_variant_get_child(streams, 0, "(ua{sv})", &node, nullptr);
		int fd = xdp_session_open_pipewire_remote(session);
		if (fd < 0)
			return SetError("Cannot open the portal PipeWire connection");
		g_autoptr(GError) error = nullptr;
		g_autoptr(GstElement) pipeline = gst_parse_launch(
		    "pipewiresrc name=desktop do-timestamp=true ! videoconvert ! video/x-raw,format=BGRA "
		    "! appsink name=frames max-buffers=1 drop=true sync=false",
		    &error);
		if (error || !pipeline) {
			close(fd);
			return SetError(error ? error->message : "PipeWire pipeline unavailable");
		}
		g_autoptr(GstElement) source = gst_bin_get_by_name(GST_BIN(pipeline), "desktop");
		g_autoptr(GstElement) sink = gst_bin_get_by_name(GST_BIN(pipeline), "frames");
		g_object_set(source, "fd", fd, "path", std::to_string(node).c_str(), nullptr);
		g_autoptr(GstBus) bus = gst_element_get_bus(pipeline);
		if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
			SetError("Cannot start PipeWire capture");
		} else {
			using namespace std::chrono;
			auto due = steady_clock::time_point{};
			while (!g_cancellable_is_cancelled(cancel_)) {
				while (g_main_context_iteration(context, FALSE)) {
				}
				g_autoptr(GstMessage) event = gst_bus_pop_filtered(
				    bus, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
				if (event || xdp_session_get_session_state(session) == XDP_SESSION_CLOSED) {
					SetError("Desktop sharing ended");
					break;
				}
				g_autoptr(GstSample) sample =
				    gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 100 * GST_MSECOND);
				const auto now = steady_clock::now();
				if (!sample || now < due)
					continue;
				due = now + microseconds(1000000 / config_.frames_per_second);
				if (!Deliver(sample, duration_cast<microseconds>(now.time_since_epoch()).count()))
					break;
			}
		}
		gst_element_set_state(pipeline, GST_STATE_NULL);
		close(fd);
	}

	bool Deliver(GstSample* sample, std::int64_t timestamp) {
		GstVideoInfo info{};
		GstVideoFrame frame{};
		if (!gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) ||
		    !gst_video_frame_map(&frame, &info, gst_sample_get_buffer(sample), GST_MAP_READ)) {
			SetError("Cannot map desktop pixels");
			return false;
		}
		const auto stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
		bool ok = info.width > 0 && info.height > 0 && stride >= 4LL * info.width;
		if (ok) {
			try {
				callback_({static_cast<const std::uint8_t*>(GST_VIDEO_FRAME_PLANE_DATA(&frame, 0)),
				           static_cast<unsigned>(info.width), static_cast<unsigned>(info.height),
				           static_cast<unsigned>(stride), timestamp});
			} catch (...) {
				ok = false;
			}
		}
		gst_video_frame_unmap(&frame);
		if (!ok)
			SetError("Invalid desktop frame or callback failure");
		return ok;
	}

	ScreenCaptureConfig config_;
	ScreenFrameCallback callback_;
	std::atomic_bool running_{false};
	GCancellable* cancel_ = nullptr;
	std::thread worker_;
	mutable std::mutex mutex_;
	std::string error_;
};
} // namespace

std::unique_ptr<ScreenCapture> CreatePortalCapture(ScreenCaptureConfig config,
                                                   ScreenFrameCallback callback) {
	return std::make_unique<PortalCapture>(std::move(config), std::move(callback));
}
} // namespace media_capture
