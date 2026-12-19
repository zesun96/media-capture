/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "ccap.h"

namespace media_capture::detail {

inline bool ConfigureV4l2Input(ccap::Provider& provider, const ccap::DeviceInfo& info) {
	// BGRA output alone leaves the device in its current mode. The ccap V4L2 backend
	// maps MJPEG to Unknown and cannot decode it. Keep the driver's raw format order.
	for (const auto format : info.supportedPixelFormats) {
		if (format != ccap::PixelFormat::Unknown &&
		    provider.set(ccap::PropertyName::PixelFormatInternal, format)) {
			return true;
		}
	}
	return false;
}

inline bool HasV4l2Input(ccap::Provider& provider) {
	return provider.get(ccap::PropertyName::PixelFormatInternal) >
	       static_cast<double>(ccap::PixelFormat::Unknown);
}

} // namespace media_capture::detail
