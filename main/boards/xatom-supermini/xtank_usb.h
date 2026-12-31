#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace xtank {
void StartUsb();
void VoiceChannel(bool open);
void VoiceActivity(bool speaking);
void Transcript(std::string_view text);
std::string Jog(std::string_view direction, int64_t received_us, bool in_dialog = true);
void LidPressed(bool down);
bool Stop();
std::string GetStatus();
std::string GetDiagnostics();
}  // namespace xtank
