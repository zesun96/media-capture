/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mjpeg.h"
#include "v4l2_input.h"
#include <cstdlib>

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
	unsigned char invalid[] = {0, 1, 2};
	unsigned char pixels[4]{};
	if (DecodeJpeg(invalid, sizeof(invalid), 1, 1, pixels))
		return 5;
	jpeg_compress_struct encoder{};
	jpeg_error_mgr error{};
	encoder.err = jpeg_std_error(&error);
	jpeg_create_compress(&encoder);
	unsigned char* data = nullptr;
	unsigned long length = 0;
	jpeg_mem_dest(&encoder, &data, &length);
	encoder.image_width = encoder.image_height = 1;
	encoder.input_components = 3;
	encoder.in_color_space = JCS_RGB;
	jpeg_set_defaults(&encoder);
	jpeg_start_compress(&encoder, TRUE);
	unsigned char red[] = {255, 0, 0};
	auto* row = red;
	jpeg_write_scanlines(&encoder, &row, 1);
	jpeg_finish_compress(&encoder);
	jpeg_destroy_compress(&encoder);
	const bool valid = !DecodeJpeg(data, length, 2, 1, pixels) &&
	                   DecodeJpeg(data, length, 1, 1, pixels) && pixels[0] < 5 && pixels[2] > 250 &&
	                   pixels[3] == 255;
	std::free(data);
	return valid ? 0 : 6;
}
