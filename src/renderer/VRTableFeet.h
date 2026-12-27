// license:GPLv3+

#pragma once

#include <algorithm>
#include <cmath>

// Find how far under the lockbar the feet of a table really are, from the vertices of its parts.
//
// The height of the lockbar which is saved in the table file can not be trusted to stand the table on the floor: it is the default value for most of the
// tables, while the legs have the length (and the position) chosen by the author.
class VRTableFeet final
{
public:
   // Position relatively to the middle of the machine (-0.5..0.5 inside of the playfield), and depth under the lockbar in cm, once the table is level
   void Add(const float x, const float y, const float depth)
   {
      if (std::fabs(x) > 0.75f || std::fabs(y) > 0.75f || depth > MaxHeight)
         return;
      float& corner = m_depth[(x < 0.f ? 0 : 1) + (y < 0.f ? 0 : 2)];
      corner = std::max(corner, depth);
   }

   float GetCorner(const int i) const { return m_depth[i]; }

   // Height of the lockbar when the table stands on its feet at real size, or 0 if it has no feet.
   // The second lowest corner is used: a table stands on more than one foot, so something alone under a corner is not a foot
   float GetStandingHeight() const
   {
      float sorted[4] = { m_depth[0], m_depth[1], m_depth[2], m_depth[3] };
      std::sort(sorted, sorted + 4, std::greater<float>());
      return sorted[1] >= MinHeight ? sorted[1] : 0.f;
   }

private:
   static constexpr float MinHeight = 60.f, MaxHeight = 140.f; // From the cabinet body only, to parts lying far under the floor
   float m_depth[4] = { 0.f, 0.f, 0.f, 0.f };
};
