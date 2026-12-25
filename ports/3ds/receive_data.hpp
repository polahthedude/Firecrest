#pragma once

namespace falcon::n3ds {
// The game's data in one file, sdmc:/3ds/falcon/data.romfs (pack_data.ps1), read where it lies as the device "data:". True once it is mounted.
bool mountData();
// Takes that file from the PC (send_data.ps1) over Wi-Fi. A broken transfer goes on where it stopped, at the next start too. False: given up (START).
bool receiveData();
}  // namespace falcon::n3ds
