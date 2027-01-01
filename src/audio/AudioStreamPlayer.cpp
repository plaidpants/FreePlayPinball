// license:GPLv3+

#include "core/stdafx.h"
#include "AudioStreamPlayer.h"
#include "audio/VRSpatialAudio.h"
#include "utils/denormals.h"

namespace VPX
{

std::unique_ptr<AudioStreamPlayer> AudioStreamPlayer::Create(SDL_AudioDeviceID sdlDevice, int frequency, int channels, bool isFloat)
{
   SDL_AudioSpec streamSpec;
   streamSpec.freq = frequency;
   streamSpec.format = isFloat ? SDL_AUDIO_F32 : SDL_AUDIO_S16;
   // Open mono streams as stereo so VR 3D spatialization can pan mono PinMAME ROMs (like Tron, Diner, PinBot) left/right
   streamSpec.channels = (channels == 1) ? 2 : channels;
   SDL_AudioSpec deviceSpec;
   SDL_GetAudioDeviceFormat(sdlDevice, &deviceSpec, nullptr);
   SDL_AudioStream* stream = SDL_CreateAudioStream(&streamSpec, &deviceSpec);
   if (stream)
   {
      SDL_BindAudioStream(sdlDevice, stream);
      SDL_ResumeAudioStreamDevice(stream);
      return std::make_unique<AudioStreamPlayer>(stream, channels);
   }
   else
   {
      PLOGE << "Failed to create stream: " << SDL_GetError();
      return nullptr;
   }
}

AudioStreamPlayer::AudioStreamPlayer(SDL_AudioStream* stream, const int sourceChannels)
   : m_stream(stream)
   , m_sourceChannels(sourceChannels)
   #ifdef ENABLE_DX9
   , m_startTimestamp(msec())
   #else
   , m_startTimestamp(SDL_GetTicks())
   #endif
{
   assert(stream != nullptr);
   SDL_GetAudioStreamFormat(m_stream, &m_audioSpec, nullptr);
   SDL_SetAudioStreamGetCallback(m_stream, &AudioStreamCallback, this);
}

AudioStreamPlayer::~AudioStreamPlayer()
{
   SDL_DestroyAudioStream(m_stream);
}

void AudioStreamPlayer::Enqueue(const uint8_t* buffer, int length)
{
   // If we are really late and decided to resync, do it when pushing new data (limit silence time, handle situation where no more data are coming)
   if (m_resync)
   {
      SDL_ClearAudioStream(m_stream);
      #ifdef ENABLE_DX9
      m_startTimestamp = msec();
      #else
      m_startTimestamp = SDL_GetTicks();
      #endif
      m_streamedTotal = 0;
      m_resync = false;
      PLOGI << "Audio stream sync was lost and reseted";
   }
   // Just enqueue, syncing and compensation is done on a regular basis when data is requested for playing
   const bool isFloat = SDL_AUDIO_ISFLOAT(m_audioSpec.format);
   const int sampleBytes = isFloat ? static_cast<int>(sizeof(float)) : static_cast<int>(sizeof(int16_t));
   const int nSamples = length / sampleBytes;
   const bool upmixMono = (m_sourceChannels == 1 && m_audioSpec.channels == 2);
   float gLL = 1.f, gLR = 0.f, gRL = 0.f, gRR = 1.f, monoL = 0.7071f, monoR = 0.7071f;
   const bool spatialStereo = (!upmixMono && m_audioSpec.channels == 2) && VRSpatialAudio::ComputeBackglassMatrix(gLL, gLR, gRL, gRR);
   const bool spatialMono = upmixMono && VRSpatialAudio::ComputeBackglassMonoGains(monoL, monoR);
   if ((m_leveler || upmixMono || spatialStereo) && nSamples > 0)
   {
      m_levelBuffer.resize(nSamples);
      if (isFloat)
         memcpy(m_levelBuffer.data(), buffer, nSamples * sizeof(float));
      else
      {
         const int16_t* const samples = reinterpret_cast<const int16_t*>(buffer);
         for (int i = 0; i < nSamples; ++i)
            m_levelBuffer[i] = static_cast<float>(samples[i]) * (float)(1.0 / 32768.0);
      }
      if (m_leveler)
      {
         m_leveler->Process(m_levelBuffer.data(), nSamples / m_sourceChannels, m_sourceChannels, m_audioSpec.freq, m_userGain);
         LogState(nSamples);
      }
      const float* outFloat = m_levelBuffer.data();
      int outSamples = nSamples;
      if (upmixMono)
      {
         outSamples = nSamples * 2;
         m_stereoBuffer.resize(outSamples);
         const float targetL = spatialMono ? monoL : 1.f;
         const float targetR = spatialMono ? monoR : 1.f;
         const float startL = m_hasPrevSpatial ? m_prevMonoL : targetL;
         const float startR = m_hasPrevSpatial ? m_prevMonoR : targetR;
         const int ramp = min(nSamples, 128);
         const float invRamp = ramp > 0 ? (1.f / static_cast<float>(ramp)) : 1.f;
         for (int i = 0; i < nSamples; ++i)
         {
            const float t = (i < ramp) ? (static_cast<float>(i + 1) * invRamp) : 1.f;
            const float gL = startL + (targetL - startL) * t;
            const float gR = startR + (targetR - startR) * t;
            const float s = m_levelBuffer[i];
            m_stereoBuffer[i * 2] = s * gL;
            m_stereoBuffer[i * 2 + 1] = s * gR;
         }
         m_prevMonoL = targetL;
         m_prevMonoR = targetR;
         m_hasPrevSpatial = true;
         outFloat = m_stereoBuffer.data();
      }
      else if (spatialStereo)
      {
         const float sLL = m_hasPrevSpatial ? m_prevGLL : gLL;
         const float sLR = m_hasPrevSpatial ? m_prevGLR : gLR;
         const float sRL = m_hasPrevSpatial ? m_prevGRL : gRL;
         const float sRR = m_hasPrevSpatial ? m_prevGRR : gRR;
         const int nFrames = nSamples / 2;
         const int ramp = min(nFrames, 128);
         const float invRamp = ramp > 0 ? (1.f / static_cast<float>(ramp)) : 1.f;
         for (int f = 0; f < nFrames; ++f)
         {
            const float t = (f < ramp) ? (static_cast<float>(f + 1) * invRamp) : 1.f;
            const float cLL = sLL + (gLL - sLL) * t;
            const float cLR = sLR + (gLR - sLR) * t;
            const float cRL = sRL + (gRL - sRL) * t;
            const float cRR = sRR + (gRR - sRR) * t;
            const int i = f * 2;
            const float inL = m_levelBuffer[i], inR = m_levelBuffer[i + 1];
            m_levelBuffer[i] = cLL * inL + cRL * inR;
            m_levelBuffer[i + 1] = cLR * inL + cRR * inR;
         }
         m_prevGLL = gLL;
         m_prevGLR = gLR;
         m_prevGRL = gRL;
         m_prevGRR = gRR;
         m_hasPrevSpatial = true;
      }
      const int outBytes = outSamples * sampleBytes;
      if (isFloat)
         SDL_PutAudioStreamData(m_stream, outFloat, outBytes);
      else
      {
         m_levelBuffer16.resize(outSamples);
         for (int i = 0; i < outSamples; ++i)
            m_levelBuffer16[i] = static_cast<int16_t>(clamp(outFloat[i] * 32768.f, -32768.f, 32767.f));
         SDL_PutAudioStreamData(m_stream, m_levelBuffer16.data(), outBytes);
      }
      m_streamedTotal += outBytes;
   }
   else
   {
      SDL_PutAudioStreamData(m_stream, buffer, length);
      m_streamedTotal += length;
   }
}

// Regular summary, to find why a source is not heard
void AudioStreamPlayer::LogState(const int nSamples)
{
   for (int i = 0; i < nSamples; i++)
      m_logPeak = max(m_logPeak, fabsf(m_levelBuffer[i]));
   const int64_t bytesPerSecond = static_cast<int64_t>(m_audioSpec.freq) * SDL_AUDIO_FRAMESIZE(m_audioSpec);
   const int64_t interval = (m_logCount == 0 ? 2 : m_logCount < 7 ? 10 : 60) * bytesPerSecond;
   if (static_cast<int64_t>(m_streamedTotal) - m_logPosition < interval && static_cast<int64_t>(m_streamedTotal) >= m_logPosition)
      return;
   m_logPosition = static_cast<int64_t>(m_streamedTotal);
   m_logCount++;
   PLOGI << "Audio source " << m_name << ": " << m_streamedTotal / bytesPerSecond << "s received at " << m_audioSpec.freq << "Hz x" << m_audioSpec.channels << ", "
         << (SDL_GetAudioStreamQueued(m_stream) * 1000LL) / bytesPerSecond << "ms waiting, loudness " << m_leveler->GetLoudnessDb() << "dB, automatic gain " << m_leveler->GetGainDb() << "dB, user gain "
         << m_userGain << ", volume " << m_streamVolume << " x " << m_mainVolume << ", output peak " << m_logPeak;
   m_logPeak = 0.f;
}

void AudioStreamPlayer::FlushStream()
{
   SDL_FlushAudioStream(m_stream);
}

int AudioStreamPlayer::GetQueuedSize() const
{
   return SDL_GetAudioStreamQueued(m_stream);
}

void AudioStreamPlayer::SetStreamVolume(const float volume)
{
   if (m_streamVolume != volume)
   {
      m_streamVolume = volume;
      ApplyGain();
   }
}

void AudioStreamPlayer::SetMainVolume(const float volume)
{
   if (m_mainVolume != volume)
   {
      m_mainVolume = volume;
      ApplyGain();
   }
}

void AudioStreamPlayer::ApplyGain()
{
   SDL_SetAudioStreamGain(m_stream, m_streamVolume * m_mainVolume);
}

void AudioStreamPlayer::AudioStreamCallback(void *userdata, SDL_AudioStream *stream, int additional_amount, int total_amount)
{
   set_denormals_flush_to_zero_once(); // SDL resamples and mixes on this thread, which is created by SDL

   const auto me = static_cast<AudioStreamPlayer*>(userdata);
   const unsigned int nQueueSize = max(0, SDL_GetAudioStreamQueued(stream) - total_amount);
   const uint64_t nBytePerSec = me->m_audioSpec.freq * (uint64_t)SDL_AUDIO_FRAMESIZE(me->m_audioSpec);
   const uint64_t sourceTS = (1000 * me->m_streamedTotal) / nBytePerSec; // Total amount of music streamed (ms)
   const uint64_t playedTS = (1000 * (me->m_streamedTotal - nQueueSize)) / nBytePerSec; // Playing position (ms)
   #ifdef ENABLE_DX9
   const uint64_t nowTS = msec() - me->m_startTimestamp; // Where we should be in the music (ms)
   #else
   const uint64_t nowTS = SDL_GetTicks() - me->m_startTimestamp; // Where we should be in the music (ms)
   #endif
   float throttle = 1.f;
   //PLOGI << "Get stream data for " << me->m_name << " enqueued: " << ((float)SDL_GetAudioStreamQueued(stream) / SDL_AUDIO_FRAMESIZE(me->m_audioSpec)) << " samples enqueued";
   if (playedTS > nowTS)
   {
      // We have played ahead of the source: either the source is paused or it is having issues => just resync silently
      me->m_startTimestamp += playedTS - nowTS;
   }
   else if (nowTS > playedTS)
   {
      const uint64_t deltaTS = nowTS - playedTS;
      if (nQueueSize > nBytePerSec && deltaTS > 1000)
      {
         // We are really late, just resync on next stream update (don't change throttling to avoid adding some glitches to the already glitched stream)
         throttle = me->m_throttling;
         me->m_resync = true;
      }
      /* else if (nQueueSize > 200 * nBytePerSec && deltaTS > ((me->m_throttling == 1.f) ? 100 : 50))
      {
         // We are a bit late, try to catch up by slightly increasing the pitch
         throttle = 1.0f + static_cast<float>(min(deltaTS - 20, 500ull)) / 500.f;
      }*/
   }
   if (me->m_throttling != throttle)
   {
      me->m_throttling = throttle;
      SDL_SetAudioStreamFrequencyRatio(me->m_stream, throttle);
      PLOGI << "PlayedTS: " << playedTS << "ms / NowTS: " << nowTS << "ms / Delta: " << (nowTS - playedTS) << "ms / Buffer: " << (sourceTS - playedTS) << "ms / Frequency ratio : " << throttle;
   }
}

}
