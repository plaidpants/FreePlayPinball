// license:GPLv3+

#pragma once

#include "LoudnessLeveler.h"

#include <SDL3/SDL_audio.h>

namespace VPX
{

// Stream provided raw buffer audio to the given SDL audio device.
class AudioStreamPlayer
{
public:
   static std::unique_ptr<AudioStreamPlayer> Create(SDL_AudioDeviceID sdlDevice, int frequency, int channels, bool isFloat);
   explicit AudioStreamPlayer(SDL_AudioStream* stream, int sourceChannels);
   ~AudioStreamPlayer();

   void Enqueue(const uint8_t* buffer, int length);
   void FlushStream();
   int GetQueuedSize() const;
   void SetName(string name) { m_name = std::move(name); }
   void SetStreamVolume(const float volume);
   void SetMainVolume(const float volume);
   void SetUserGain(const float gain) { m_userGain = gain; } // Applied when enqueuing
   void SetLeveler(std::shared_ptr<LoudnessLeveler> leveler) { m_leveler = std::move(leveler); } // Shared by all the streams of a source

private:
   static void AudioStreamCallback(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount);
   void ApplyGain();

   SDL_AudioStream* const m_stream = nullptr;
   SDL_AudioSpec m_audioSpec;
   int m_sourceChannels = 2;
   float m_mainVolume = 1.f;
   float m_streamVolume = 1.f;
   std::shared_ptr<LoudnessLeveler> m_leveler;
   float m_userGain = 1.f;

   void LogState(int nSamples);
   int64_t m_logPosition = 0;
   int m_logCount = 0;
   float m_logPeak = 0.f;
   vector<float> m_levelBuffer;
   vector<float> m_stereoBuffer;
   vector<int16_t> m_levelBuffer16;
   float m_throttling = 1.f;
   uint64_t m_streamedTotal = 0;
   uint64_t m_startTimestamp = 0;
   string m_name;
   bool m_resync = false;
   bool m_hasPrevSpatial = false;
   float m_prevMonoL = 1.f, m_prevMonoR = 1.f;
   float m_prevGLL = 1.f, m_prevGLR = 0.f, m_prevGRL = 0.f, m_prevGRR = 1.f;
};

}
