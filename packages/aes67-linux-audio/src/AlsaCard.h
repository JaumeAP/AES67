//
// AlsaCard.h
// AES67 Linux audio
//
// The sound card, through ALSA. The only file besides main.cpp that needs
// Linux.
//
#pragma once

#include "AudioCard.h"

#include <memory>

namespace AES67::LinuxAudio {

std::unique_ptr<PlaybackCard> makeAlsaPlayback(const CardSettings& settings);
std::unique_ptr<CaptureCard> makeAlsaCapture(const CardSettings& settings);

}  // namespace AES67::LinuxAudio
