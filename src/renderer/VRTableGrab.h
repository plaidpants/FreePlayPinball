// license:GPLv3+

#pragma once

#include <algorithm>
#include <cmath>

// Move, turn and scale the VR table with the controllers, as if it was held by hand.
//
// The table always follows the pose it had when it was grabbed (instead of adding small moves), so it stays under the hands, and snapping to the
// floor or to the real size can be left again. It only turns around the vertical axis: it is a piece of furniture, which must stay level.
class VRTableGrab final
{
public:
   struct Vec
   {
      float x = 0.f, y = 0.f, z = 0.f;
   };
   struct Hand
   {
      bool holding = false; // Grip pressed, and controller seen by the headset
      Vec position; // Tracking space, in meters (y is up)
      float orientation[4] = { 0.f, 0.f, 0.f, 1.f }; // Quaternion: x, y, z, w
   };
   struct Placement
   {
      float orientation = 0.f, yaw = 0.f, pitch = 0.f; // Degrees
      float x = 0.f, y = 0.f; // Table offset, see VRDevice::m_tablePos (cm)
      float height = 0.f; // Height of the lockbar above the origin of the tracking space (cm)
      float scale = 1.f;
   };
   struct Table
   {
      float pivot = 0.f; // Distance from the bottom of the playfield to the point the table yaw turns around, at real size (cm)
      float lockbarOffset = 0.f; // Distance from the lockbar border to the playfield (cm)
      float lockbarHeight = 0.f; // Height of the lockbar when the table stands on the floor, at real size (cm)
      bool fixedHeight = false; // Lockbar height does not depend on the scale
      bool hasFloor = false; // Height of the floor is known
      float floor = 0.f; // Height of the floor (cm)
      bool allowBelowFloor = false; // Allow lowering below the floor (e.g. seated play outside Holodecks)
   };
   static constexpr float MinScale = 0.2f, MaxScale = 2.f;

   void AddYawOffset(const float deltaYawDeg)
   {
      m_start.yaw = std::remainder(m_start.yaw + deltaYawDeg, 360.f);
   }

   void AddPitchOffset(const float deltaPitchDeg)
   {
      m_start.pitch = std::clamp(m_start.pitch + deltaPitchDeg, -15.f, 15.f);
   }

   // Returns true if the placement was changed
   bool Update(const Hand hands[2], const Table& table, Placement& placement)
   {
      const int mode = (hands[0].holding ? 1 : 0) + (hands[1].holding ? 2 : 0);
      if (mode != m_mode)
      {
         m_mode = mode;
         m_start = placement;
         m_startHands[0] = hands[0];
         m_startHands[1] = hands[1];
         m_turn = 0.f;
         return false;
      }
      if (mode == 0)
         return false;

      Vec from, to;
      float scale = m_start.scale;
      if (mode == 3)
      {
         from = Middle(m_startHands);
         to = Middle(hands);
         const Vec a = Axis(m_startHands), b = Axis(hands);
         const float la = std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z), lb = std::sqrt(b.x * b.x + b.y * b.y + b.z * b.z);
         if (la > 0.03f) // Hands touching each other: can't tell the size
            scale = std::clamp(m_start.scale * lb / la, MinScale, MaxScale);
         if (std::fabs(scale - 1.f) < 0.04f)
            scale = 1.f;
         // The direction is only known if hands are not above each other
         if (std::hypot(a.x, a.y) > 0.05f && std::hypot(b.x, b.y) > 0.05f)
            m_turn = std::atan2(a.x * b.y - a.y * b.x, a.x * b.x + a.y * b.y);
      }
      else
      {
         const int hand = mode - 1;
         from = ToTable(m_startHands[hand].position);
         to = ToTable(hands[hand].position);
         // Part of the rotation since the start which is around the vertical axis
         const float* const p = m_startHands[hand].orientation;
         const float* const q = hands[hand].orientation;
         const float y = -q[3] * p[1] + q[1] * p[3] - q[2] * p[0] + q[0] * p[2];
         const float w = q[3] * p[3] + q[0] * p[0] + q[1] * p[1] + q[2] * p[2];
         if (std::hypot(y, w) > 0.1f) // Unknown when turned upside down
            m_turn = 2.f * std::atan2(y, w);
      }

      const float ratio = scale / m_start.scale;
      const float ori = m_start.orientation * DegToRad;
      Vec pivot = Rotate({ -m_start.x, m_start.y + table.lockbarOffset + table.pivot * m_start.scale, 0.f }, ori);
      pivot = Rotate({ ratio * (pivot.x - from.x), ratio * (pivot.y - from.y), 0.f }, m_turn);
      const Vec local = Rotate({ to.x + pivot.x, to.y + pivot.y, 0.f }, -ori);
      placement.orientation = m_start.orientation;
      placement.yaw = std::remainder(m_start.yaw + m_turn / DegToRad, 360.f);
      placement.pitch = m_start.pitch;
      placement.x = -local.x;
      placement.y = local.y - table.lockbarOffset - table.pivot * scale;
      placement.scale = scale;
      placement.height = to.z + ratio * (m_start.height - from.z);
      // Snap to the floor; allow lowering below the floor when enabled (e.g. seated play outside Holodecks)
      const float standing = table.floor + (table.fixedHeight ? table.lockbarHeight : table.lockbarHeight * scale);
      if (table.hasFloor)
      {
         if (table.allowBelowFloor)
         {
            if (std::fabs(placement.height - standing) < 7.f)
               placement.height = standing;
            else if (placement.height < standing - 60.f)
               placement.height = standing - 60.f;
         }
         else if (placement.height < standing + 7.f)
         {
            placement.height = standing;
         }
      }
      return true;
   }

   bool IsHolding() const { return m_mode != 0; }

private:
   static constexpr float DegToRad = 3.14159265f / 180.f;

   // Tracking space (meters, y up) to the axis of the table offset (cm, z up)
   static Vec ToTable(const Vec& v) { return { v.x * 100.f, -v.z * 100.f, v.y * 100.f }; }
   static Vec Middle(const Hand hands[2]) { return ToTable({ 0.5f * (hands[0].position.x + hands[1].position.x), 0.5f * (hands[0].position.y + hands[1].position.y), 0.5f * (hands[0].position.z + hands[1].position.z) }); }
   static Vec Axis(const Hand hands[2])
   {
      const Vec& a = hands[0].position;
      const Vec& b = hands[1].position;
      return { b.x - a.x, a.z - b.z, b.y - a.y }; // Meters, z up
   }
   static Vec Rotate(const Vec& v, const float angle)
   {
      const float c = std::cos(angle), s = std::sin(angle);
      return { v.x * c - v.y * s, v.x * s + v.y * c, v.z };
   }

   int m_mode = 0;
   Placement m_start;
   Hand m_startHands[2];
   float m_turn = 0.f;
};
