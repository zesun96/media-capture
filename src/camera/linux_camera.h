#pragma once

#include <fcntl.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <string>
#include <string_view>

namespace media_capture::detail {
struct LinuxCamera {
	int fd = -1;
	std::string name, path;
	explicit LinuxCamera(std::string_view id) {
		for (int index = 0; index < 256; ++index) {
			if (id.starts_with("/dev/video")) {
				if (index || id.size() <= 10 || id.find_first_not_of("0123456789", 10) != id.npos)
					break;
				path = id;
			} else
				path = "/dev/video" + std::to_string(index);
			int handle = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
			if (handle < 0)
				continue;
			v4l2_capability caps{};
			if (ioctl(handle, VIDIOC_QUERYCAP, &caps) == 0) {
				auto flags =
				    caps.capabilities & V4L2_CAP_DEVICE_CAPS ? caps.device_caps : caps.capabilities;
				const char* label = reinterpret_cast<const char*>(caps.card);
				if ((flags & V4L2_CAP_VIDEO_CAPTURE) && (id.empty() || id == path || id == label)) {
					name = label;
					fd = handle;
					break;
				}
			}
			close(handle);
		}
	}
	~LinuxCamera() {
		if (fd >= 0)
			close(fd);
	}
	LinuxCamera(const LinuxCamera&) = delete;
	LinuxCamera& operator=(const LinuxCamera&) = delete;
};
} // namespace media_capture::detail
