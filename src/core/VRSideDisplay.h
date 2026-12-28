// license:GPLv3+

#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

// Tables made before VR put their display beside the playfield, where the desktop view has some room: it would float in the air. The display is either a
// single part, or a panel with one part for each character over it.
namespace VRSideDisplay
{

struct Part
{
   // Input: center, size, and rotation around the X axis in degrees (-90: vertical)
   float x = 0.f, y = 0.f, z = 0.f;
   float width = 0.f, height = 0.f;
   float rotX = 0.f;
   bool isDisplay = false; // Known to be a display, otherwise a picture
   int id = 0;

   // In the plane of the part: down and front
   float Down() const { return y * std::cos(Rad()) + z * std::sin(Rad()); }
   float Front() const { return -y * std::sin(Rad()) + z * std::cos(Rad()); }
   float Rad() const { return rotX * static_cast<float>(3.14159265358979323846 / 180.); }
};

struct Target
{
   float x, y, z; // Center
   float width, height;
};

// Selects the parts of the display among the ones beside the playfield, and moves them to the target. The largest is the first one
inline std::vector<Part> Move(const std::vector<Part> &parts, const Target &target)
{
   std::vector<Part> best;
   float bestArea = 0.f;
   for (const Part &panel : parts)
   {
      const float aspect = panel.height > 0.f ? panel.width / panel.height : 0.f;
      const float area = panel.width * panel.height;
      if (aspect < 1.8f || aspect > 10.f || panel.width < 0.3f * target.width || area <= bestArea)
         continue;
      std::vector<Part> group { panel };
      for (const Part &part : parts)
         if (part.id != panel.id && std::abs(part.rotX - panel.rotX) < 5.f && std::abs(part.Front() - panel.Front()) < 60.f && part.width * part.height <= area //
            && std::abs(part.x - panel.x) + 0.5f * part.width < 0.55f * panel.width && std::abs(part.Down() - panel.Down()) + 0.5f * part.height < 0.6f * panel.height)
            group.push_back(part);
      if (!panel.isDisplay && group.size() < 11) // A picture, unless it has characters on it
         continue;
      best = std::move(group);
      bestArea = area;
   }
   if (best.empty())
      return best;
   const Part panel = best.front();
   const float scale = std::min(target.width / panel.width, target.height / panel.height);
   for (Part &part : best)
   {
      const float down = part.Down() - panel.Down(), front = part.Front() - panel.Front();
      part.x = target.x + scale * (part.x - panel.x);
      part.y = target.y + front;
      part.z = target.z - scale * down;
      part.width *= scale;
      part.height *= scale;
      part.rotX = -90.f;
   }
   return best;
}

}
