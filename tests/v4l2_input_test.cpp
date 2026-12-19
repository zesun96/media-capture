/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "v4l2_input.h"

int main() {
	using namespace media_capture::detail;
	using ccap::PixelFormat;
	using ccap::PropertyName;
	ccap::Provider provider;
	ccap::DeviceInfo info;
	provider.set(PropertyName::PixelFormatOutput, PixelFormat::BGRA32);

	// ccap omits MJPEG from its list of convertible formats. Never accept it alone.
	if (ConfigureV4l2Input(provider, info) || HasV4l2Input(provider)) {
		return 1;
	}
	info.supportedPixelFormats = {PixelFormat::Unknown, PixelFormat::YUYV};
	if (!ConfigureV4l2Input(provider, info) || !HasV4l2Input(provider) ||
	    provider.get(PropertyName::PixelFormatInternal) != static_cast<double>(PixelFormat::YUYV) ||
	    provider.get(PropertyName::PixelFormatOutput) != static_cast<double>(PixelFormat::BGRA32)) {
		return 2;
	}
	// Model a driver falling back to a compressed format during start.
	provider.set(PropertyName::PixelFormatInternal, PixelFormat::Unknown);
	if (HasV4l2Input(provider)) {
		return 3;
	}
	info.supportedPixelFormats = {PixelFormat::NV12, PixelFormat::YUYV};
	if (!ConfigureV4l2Input(provider, info) ||
	    provider.get(PropertyName::PixelFormatInternal) != static_cast<double>(PixelFormat::NV12)) {
		return 4;
	}
	return 0;
}
