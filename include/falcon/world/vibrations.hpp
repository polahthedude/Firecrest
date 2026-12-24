#pragma once

#include <string_view>

namespace falcon {

// The vibration (VibrationSystem.VIBRATION_FREQUENCY_FOR_EVENT) that goes with a sound: nearly every game event a sculk sensor or a warden
// hears is made where the game also plays a sound, so the sound tells which it is. `frequency` 0: nothing to hear.
struct SoundVibration {
    int frequency = 0;
    bool quietSneaking = false;  // #ignore_vibrations_sneaking: a sneaking player makes none
    bool ofPlayer = true;        // false: a mob's own (its step, its hurt, its death), whoever struck it
};
[[nodiscard]] SoundVibration vibrationOfSound(std::string_view event, float pitch);

}  // namespace falcon
