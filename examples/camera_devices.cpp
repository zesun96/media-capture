#include "media_capture/camera_device.h"

#include <iostream>

int main() {
	for (const auto& device : media_capture::EnumerateCameraDevices()) {
		std::cout << device.id << " " << device.label << '\n';
		for (const auto& mode : media_capture::EnumerateCameraModes(device.id)) {
			std::cout << "  " << mode.width << 'x' << mode.height << " @ "
			          << mode.frames_per_second << " " << mode.format << '\n';
		}
	}
	return 0;
}
