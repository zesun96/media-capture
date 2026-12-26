#include "media_capture/camera_capture.h"
#include "media_capture/camera_device.h"

#include <algorithm>
#include <cassert>
#include <string>
#include <utility>

int main() {
	const auto devices = media_capture::EnumerateCameraDevices();
	assert(std::all_of(devices.begin(), devices.end(), [](const auto& device) {
		return !device.id.empty() && !device.label.empty();
	}));
	if (!media_capture::EnumerateCameraModes("media-capture-device-that-does-not-exist").empty())
		return 1;
	for (const auto& device : devices) {
		const auto modes = media_capture::EnumerateCameraModes(device.id);
		for (const auto& mode : modes) {
			if (!mode.width || !mode.height || !mode.frames_per_second || mode.format.empty() ||
			    std::count(modes.begin(), modes.end(), mode) != 1)
				return 2;
		}
	}
	media_capture::CameraCaptureConfig config;
	config.device_id = "media-capture-device-that-does-not-exist";
	assert(media_capture::CreateCameraCapture(std::move(config), [](const auto&) {}) == nullptr);
	std::string error;
	config.device_id = "media-capture-device-that-does-not-exist";
	assert(media_capture::CreateCameraCapture(
	           std::move(config), [](const auto&) {}, &error) == nullptr);
	assert(!error.empty());
	assert(media_capture::CreateCameraCapture({}, {}) == nullptr);
	return 0;
}
