/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "media_capture/camera_device.h"

#include "ccap.h"

#include <utility>
#if defined(__linux__) && !defined(__ANDROID__)
#include "linux_camera.h"
#include <algorithm>
#include <filesystem>
#endif

namespace media_capture {

std::vector<CameraDeviceInfo> EnumerateCameraDevices() {
	std::vector<CameraDeviceInfo> result;
#if defined(__linux__) && !defined(__ANDROID__)
	for (const auto& entry : std::filesystem::directory_iterator("/dev")) {
		if (!entry.path().filename().string().starts_with("video"))
			continue;
		detail::LinuxCamera camera(entry.path().string());
		if (camera.fd >= 0)
			result.push_back({camera.path, camera.name});
	}
	std::sort(result.begin(), result.end(),
	          [](const auto& a, const auto& b) { return a.id < b.id; });
#else
	ccap::Provider provider;
	for (auto& name : provider.findDeviceNames()) {
		result.push_back({name, std::move(name)});
	}
#endif
	return result;
}

} // namespace media_capture
