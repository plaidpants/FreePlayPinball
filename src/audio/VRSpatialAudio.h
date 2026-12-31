// license:GPLv3+

#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>

namespace VPX
{

// Lock-free 3D spatialization state for VR pinball tables.
// Updated once per frame on the VR render thread; read concurrently on miniaudio / SDL audio threads.
class VRSpatialAudio final
{
public:
   struct Frame
   {
      bool active = false;
      float headPos[3] = { 0.f, 0.f, 0.f };
      float headRight[3] = { 1.f, 0.f, 0.f };
      float headFwd[3] = { 0.f, 0.f, -1.f };
      float pfCenter[3] = { 0.f, 0.f, 0.f };
      float pfHalfRight[3] = { 0.3f, 0.f, 0.f };
      float pfHalfFront[3] = { 0.f, 0.f, 0.55f };
      float bgLeft[3] = { -0.25f, 0.f, 0.f };
      float bgRight[3] = { 0.25f, 0.f, 0.f };
   };

   static void Update(const Frame& frame)
   {
      const uint32_t next = (s_index.load(std::memory_order_relaxed) + 1) % 3;
      Frames()[next] = frame;
      s_index.store(next, std::memory_order_release);
   }

   static void Disable()
   {
      Frame empty {};
      empty.active = false;
      Update(empty);
   }

   static bool ComputePlayfieldGains(const float pan, const float rearFrontFade, float& outLeft, float& outRight)
   {
      const Frame& f = Frames()[s_index.load(std::memory_order_acquire)];
      if (!f.active)
         return false;
      const float p = std::clamp(pan, -1.f, 1.f);
      const float rf = std::clamp(rearFrontFade, -1.f, 1.f);
      const float src[3] = {
         f.pfCenter[0] + f.pfHalfRight[0] * p + f.pfHalfFront[0] * rf,
         f.pfCenter[1] + f.pfHalfRight[1] * p + f.pfHalfFront[1] * rf,
         f.pfCenter[2] + f.pfHalfRight[2] * p + f.pfHalfFront[2] * rf
      };
      ComputePointGains(f, src, outLeft, outRight);
      return true;
   }

   static bool ComputeBackglassMatrix(float& gLL, float& gLR, float& gRL, float& gRR)
   {
      const Frame& f = Frames()[s_index.load(std::memory_order_acquire)];
      if (!f.active)
         return false;
      ComputePointGains(f, f.bgLeft, gLL, gLR);
      ComputePointGains(f, f.bgRight, gRL, gRR);
      return true;
   }

   static bool ComputeBackglassMonoGains(float& outLeft, float& outRight)
   {
      const Frame& f = Frames()[s_index.load(std::memory_order_acquire)];
      if (!f.active)
         return false;
      const float mid[3] = {
         0.5f * (f.bgLeft[0] + f.bgRight[0]),
         0.5f * (f.bgLeft[1] + f.bgRight[1]),
         0.5f * (f.bgLeft[2] + f.bgRight[2])
      };
      ComputePointGains(f, mid, outLeft, outRight);
      return true;
   }

   static bool ComputeBackglassMonoGain(float& outGain)
   {
      float l = 0.f, r = 0.f;
      if (!ComputeBackglassMonoGains(l, r))
         return false;
      outGain = 0.7071f * (l + r);
      return true;
   }

private:
   static Frame* Frames()
   {
      static Frame s_frames[3] {};
      return s_frames;
   }

   static void ComputePointGains(const Frame& f, const float src[3], float& outLeft, float& outRight)
   {
      const float dx = src[0] - f.headPos[0];
      const float dy = src[1] - f.headPos[1];
      const float dz = src[2] - f.headPos[2];
      const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
      // Full volume up to ~0.7m, natural inverse-distance rolloff across the arcade
      const float att = std::clamp(1.f / (1.f + std::max(0.f, dist - 0.70f) * 0.58f), 0.06f, 1.f);
      const float invDist = dist > 0.05f ? (1.f / dist) : 0.f;
      const float ux = dx * invDist, uy = dy * invDist, uz = dz * invDist;
      const float lat = std::clamp(ux * f.headRight[0] + uy * f.headRight[1] + uz * f.headRight[2], -1.f, 1.f) * 0.85f;
      const float fwd = std::clamp(ux * f.headFwd[0] + uy * f.headFwd[1] + uz * f.headFwd[2], -1.f, 1.f);
      const float rearFactor = 0.84f + 0.16f * fwd;
      // Equal-power stereo panning
      const float angle = (lat + 1.f) * 0.78539816f; // [0 .. pi/2]
      const float scale = att * rearFactor;
      outLeft = scale * cosf(angle);
      outRight = scale * sinf(angle);
   }

   static inline std::atomic<uint32_t> s_index { 0 };
};

}
