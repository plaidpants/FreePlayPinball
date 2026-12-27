// license:GPLv3+

#pragma once

#ifdef XR_USE_GRAPHICS_API_VULKAN

#include <algorithm>
#include <vector>

// Measure the height of the real floor under the table, by casting rays from the head to the room seen by the depth cameras (XR_META_environment_raycast).
// The floor of the tracking space is only an estimate of the headset, which can be several centimeters off and is adjusted while playing.
// Everything is done by the render thread.
class XRFloorProbe final
{
public:
   XRFloorProbe(XrInstance instance, XrSession session)
      : m_instance(instance)
      , m_session(session)
   {
      const auto get = [instance](const char* name, auto& function) { return XR_SUCCEEDED(xrGetInstanceProcAddr(instance, name, reinterpret_cast<PFN_xrVoidFunction*>(&function))) && function != nullptr; };
      m_failed = !(get("xrCreateEnvironmentRaycasterAsyncMETA", m_createAsync) && get("xrCreateEnvironmentRaycasterCompleteMETA", m_createComplete)
         && get("xrDestroyEnvironmentRaycasterMETA", m_destroy) && get("xrPerformEnvironmentRaycastMETA", m_raycast) && get("xrPollFutureEXT", m_pollFuture));
      if (m_failed)
         PLOGE << "Floor measure functions are not available";
   }

   ~XRFloorProbe()
   {
      if (m_raycaster != XR_NULL_HANDLE)
         m_destroy(m_raycaster);
   }

   // Start a new measure
   void Request()
   {
      m_requested = true;
      m_heights.clear();
      m_frames = 0;
   }

   // Returns true when the floor was measured. Positions are in meters, and headForward is a unit vector
   bool Update(const XrSpace space, const XrTime time, const Vertex3Ds& head, const Vertex3Ds& headForward, const Vertex3Ds& table, float& floorHeight)
   {
      if (!m_requested || m_failed || !IsReady())
         return false;
      m_frames++;
      if (m_frames > MaxFrames) // Not looking at the floor
      {
         m_requested = false;
         PLOGI << "Floor not measured, only " << m_heights.size() << " points were seen";
         return false;
      }
      for (int i = 0; i < 2; i++)
      {
         // Points spread on the floor, around the table then in the direction of the head
         m_sequence++;
         const float angle = 2.39996f * static_cast<float>(m_sequence % 1024), radius = 0.8f * sqrtf(static_cast<float>(m_sequence % 32 + 1) / 32.f);
         Vertex3Ds target = table;
         if (i == 1)
         {
            const float distance = headForward.y < -0.2f ? std::min(-head.y / headForward.y, 3.f) : 1.5f;
            target = { head.x + headForward.x * distance, 0.f, head.z + headForward.z * distance };
         }
         Vertex3Ds dir = Vertex3Ds { target.x + radius * cosf(angle), 0.f, target.z + radius * sinf(angle) } - head;
         const float length = dir.Length();
         if (length < 0.3f || -dir.y < 0.25f * length) // Not precise at grazing angles
            continue;
         dir *= 1.f / length;
         XrEnvironmentRaycastHitGetInfoMETA info { XR_TYPE_ENVIRONMENT_RAYCAST_HIT_GET_INFO_META };
         info.baseSpace = space;
         info.time = time;
         info.origin = { head.x, head.y, head.z };
         info.direction = { dir.x, dir.y, dir.z };
         XrEnvironmentRaycastHitMETA hit { XR_TYPE_ENVIRONMENT_RAYCAST_HIT_META };
         const XrResult result = m_raycast(m_raycaster, &info, &hit);
         if (XR_FAILED(result))
         {
            m_failed = true;
            PLOGE << "Failed to measure the floor, result: " << result;
            return false;
         }
         // Everything else than the floor is higher than the error of the headset
         if (hit.status == XR_ENVIRONMENT_RAYCAST_HIT_STATUS_HIT_META && fabsf(hit.pose.position.y) < 0.2f)
            m_heights.push_back(hit.pose.position.y);
      }
      if (m_heights.size() < WantedPoints)
         return false;
      std::sort(m_heights.begin(), m_heights.end());
      if (m_heights[m_heights.size() * 3 / 4] - m_heights[m_heights.size() / 4] > 0.04f)
      { // Not a flat floor, or depth cameras just started: look again
         m_heights.clear();
         return false;
      }
      m_requested = false;
      floorHeight = m_heights[m_heights.size() / 2];
      PLOGI << std::format("Floor measured at {:.1f} cm from the one of the headset ({} points, half of them from {:.1f} to {:.1f} cm)", 100.f * floorHeight, m_heights.size(), 100.f * m_heights[m_heights.size() / 4], 100.f * m_heights[m_heights.size() * 3 / 4]);
      return true;
   }

private:
   bool IsReady()
   {
      if (m_raycaster != XR_NULL_HANDLE)
         return true;
      if (m_future == XR_NULL_FUTURE_EXT)
      {
         constexpr XrEnvironmentRaycasterCreateInfoMETA createInfo { XR_TYPE_ENVIRONMENT_RAYCASTER_CREATE_INFO_META };
         const XrResult result = m_createAsync(m_session, &createInfo, &m_future);
         m_failed = XR_FAILED(result);
         if (m_failed)
            PLOGE << "Failed to start measuring the floor, result: " << result;
         return false;
      }
      XrFuturePollInfoEXT pollInfo { XR_TYPE_FUTURE_POLL_INFO_EXT };
      pollInfo.future = m_future;
      XrFuturePollResultEXT pollResult { XR_TYPE_FUTURE_POLL_RESULT_EXT };
      XrResult result = m_pollFuture(m_instance, &pollInfo, &pollResult);
      if (XR_SUCCEEDED(result) && pollResult.state != XR_FUTURE_STATE_READY_EXT)
         return false;
      XrEnvironmentRaycasterCreateCompletionMETA completion { XR_TYPE_ENVIRONMENT_RAYCASTER_CREATE_COMPLETION_META };
      if (XR_SUCCEEDED(result))
         result = m_createComplete(m_session, m_future, &completion);
      if (XR_SUCCEEDED(result))
         result = completion.futureResult;
      m_future = XR_NULL_FUTURE_EXT;
      m_failed = XR_FAILED(result);
      if (m_failed)
      {
         PLOGE << "Failed to setup the floor measure, result: " << result;
         return false;
      }
      m_raycaster = completion.environmentRaycaster;
      return true;
   }

   static constexpr int MaxFrames = 600;
   static constexpr size_t WantedPoints = 40;

   const XrInstance m_instance;
   const XrSession m_session;
   bool m_failed = false;
   bool m_requested = false;
   int m_frames = 0;
   uint32_t m_sequence = 0;
   std::vector<float> m_heights;
   XrFutureEXT m_future = XR_NULL_FUTURE_EXT;
   XrEnvironmentRaycasterMETA m_raycaster = XR_NULL_HANDLE;

   PFN_xrCreateEnvironmentRaycasterAsyncMETA m_createAsync = nullptr;
   PFN_xrCreateEnvironmentRaycasterCompleteMETA m_createComplete = nullptr;
   PFN_xrDestroyEnvironmentRaycasterMETA m_destroy = nullptr;
   PFN_xrPerformEnvironmentRaycastMETA m_raycast = nullptr;
   PFN_xrPollFutureEXT m_pollFuture = nullptr;
};

#endif
