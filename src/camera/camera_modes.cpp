/**
 * Copyright (c) 2026 sunze
 * SPDX-License-Identifier: Apache-2.0
 */

#include "media_capture/camera_device.h"

#include <algorithm>
#include <tuple>

#ifdef _WIN32
#define NOMINMAX
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <windows.h>
#include <wrl/client.h>
#elif defined(__linux__) && !defined(__ANDROID__)
#include "linux_camera.h"
#endif

namespace media_capture {
namespace {
void AddMode(std::vector<CameraMode>& result, unsigned width, unsigned height, unsigned numerator,
             unsigned denominator, const char* format) {
	if (!width || !height || !denominator)
		return;
	const auto rate = (static_cast<std::uint64_t>(numerator) + denominator / 2) / denominator;
	if (rate && rate <= 240)
		result.push_back({width, height, static_cast<unsigned>(rate), format});
}

#ifdef _WIN32
using Microsoft::WRL::ComPtr;
struct Devices {
	HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	HRESULT mf = MFStartup(MF_VERSION);
	IMFActivate** items = nullptr;
	UINT32 count = 0;
	~Devices() {
		for (UINT32 i = 0; i < count; ++i)
			items[i]->Release();
		CoTaskMemFree(items);
		if (SUCCEEDED(mf))
			MFShutdown();
		if (SUCCEEDED(com))
			CoUninitialize();
	}
};

void ReadModes(IMFMediaSource* source, std::vector<CameraMode>& result) {
	ComPtr<IMFSourceReader> reader;
	if (FAILED(MFCreateSourceReaderFromMediaSource(source, nullptr, &reader)))
		return;
	for (DWORD index = 0;; ++index) {
		ComPtr<IMFMediaType> type;
		if (FAILED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, index, &type)))
			break;
		GUID subtype;
		UINT32 w, h, n, d;
		if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
		    FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) ||
		    FAILED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &n, &d)))
			continue;
		if (subtype == MFVideoFormat_MJPG)
			AddMode(result, w, h, n, d, "MJPG");
		if (subtype == MFVideoFormat_YUY2)
			AddMode(result, w, h, n, d, "YUYV");
		if (subtype == MFVideoFormat_NV12)
			AddMode(result, w, h, n, d, "NV12");
	}
}
#endif
} // namespace

std::vector<CameraMode> EnumerateCameraModes(std::string_view id) {
	std::vector<CameraMode> result;
#ifdef _WIN32
	Devices devices;
	ComPtr<IMFAttributes> attrs;
	if (FAILED(devices.mf) || FAILED(MFCreateAttributes(&attrs, 1)) ||
	    FAILED(attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
	                          MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) ||
	    FAILED(MFEnumDeviceSources(attrs.Get(), &devices.items, &devices.count)))
		return {};
	for (UINT32 i = 0; i < devices.count; ++i) {
		auto* device = devices.items[i];
		wchar_t name[512];
		char utf8[2048];
		if (FAILED(device->GetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, name, 512, nullptr)) ||
		    !WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr) ||
		    (!id.empty() && id != utf8))
			continue;
		ComPtr<IMFMediaSource> source;
		if (SUCCEEDED(device->ActivateObject(IID_PPV_ARGS(&source)))) {
			ReadModes(source.Get(), result);
			device->ShutdownObject();
		}
		break;
	}
#elif defined(__linux__) && !defined(__ANDROID__)
	detail::LinuxCamera camera(id);
	if (camera.fd < 0)
		return {};
	v4l2_fmtdesc fmt{};
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	for (; ioctl(camera.fd, VIDIOC_ENUM_FMT, &fmt) == 0; ++fmt.index) {
		const char* name = nullptr;
		switch (fmt.pixelformat) {
		case V4L2_PIX_FMT_MJPEG:
			name = "MJPG";
			break;
		case V4L2_PIX_FMT_YUYV:
			name = "YUYV";
			break;
		case V4L2_PIX_FMT_NV12:
			name = "NV12";
			break;
		default:
			continue;
		}
		v4l2_frmsizeenum size{};
		size.pixel_format = fmt.pixelformat;
		for (; ioctl(camera.fd, VIDIOC_ENUM_FRAMESIZES, &size) == 0; ++size.index) {
			if (size.type != V4L2_FRMSIZE_TYPE_DISCRETE)
				continue;
			v4l2_frmivalenum interval{};
			interval.pixel_format = fmt.pixelformat;
			interval.width = size.discrete.width;
			interval.height = size.discrete.height;
			for (; ioctl(camera.fd, VIDIOC_ENUM_FRAMEINTERVALS, &interval) == 0; ++interval.index) {
				auto time = interval.type == V4L2_FRMIVAL_TYPE_DISCRETE ? interval.discrete
				                                                        : interval.stepwise.min;
				AddMode(result, interval.width, interval.height, time.denominator, time.numerator,
				        name);
			}
		}
	}
#endif
	std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
		return std::tie(a.width, a.height, a.frames_per_second, a.format) <
		       std::tie(b.width, b.height, b.frames_per_second, b.format);
	});
	result.erase(std::unique(result.begin(), result.end()), result.end());
	return result;
}
} // namespace media_capture
