/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace media_capture {

struct CameraDeviceInfo {
	std::string id;
	std::string label;
};

std::vector<CameraDeviceInfo> EnumerateCameraDevices();

#define MEDIA_CAPTURE_HAS_CAMERA_MODES 1

struct CameraMode {
	std::uint32_t width;
	std::uint32_t height;
	std::uint32_t frames_per_second;
	std::string format;
	bool operator==(const CameraMode&) const = default;
};

// Native modes, with fractional frame rates rounded to the nearest FPS.
// An empty id selects the first camera. Unsupported backends return an empty list.
std::vector<CameraMode> EnumerateCameraModes(std::string_view device_id = {});

} // namespace media_capture
