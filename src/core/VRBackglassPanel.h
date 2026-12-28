// license:GPLv3+

#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

// Finds the rectangle that a part shows to the player, to draw a backglass on it (x to the right, y toward the player, z up)
namespace VRBackglassPanel
{

struct Panel
{
   float x = 0.f, y = 0.f, z = 0.f; // Center
   float width = 0.f, height = 0.f;
   float rotX = -90.f; // Rotation of a flasher, in degrees: -90 is vertical, 0 lies flat
};

template <class Vec, class Index> bool Find(const std::vector<Vec> &vertices, const std::vector<Index> &indices, Panel &panel)
{
   // Orientation: sum of the faces which are rather turned toward the player than up or sideways. The winding of the faces is not reliable (mirrored parts),
   // so they are all taken as facing the player: the front and the back of a glass are parallel anyway.
   float ny = 0.f, nz = 0.f;
   std::vector<Index> front;
   for (size_t i = 0; i + 2 < indices.size(); i += 3)
   {
      const Vec &a = vertices[indices[i]], &b = vertices[indices[i + 1]], &c = vertices[indices[i + 2]];
      const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
      float x = uy * vz - uz * vy, y = uz * vx - ux * vz, z = ux * vy - uy * vx;
      if (std::abs(y) <= std::abs(x) || std::abs(y) <= std::abs(z))
         continue;
      const float sign = y < 0.f ? -1.f : 1.f;
      ny += sign * y;
      nz += sign * z;
      for (size_t j = 0; j < 3; j++)
         front.push_back(indices[i + j]);
   }
   const float length = std::sqrt(ny * ny + nz * nz);
   if (length < 1e-3f)
      return false;
   ny /= length;
   nz /= length;
   // Up direction in the plane, and distance of the plane: the one of the side seen by the player
   const float upY = -nz, upZ = ny;
   float dist = -FLT_MAX;
   for (const Index i : front)
      dist = std::max(dist, vertices[i].y * ny + vertices[i].z * nz);
   float minX = FLT_MAX, maxX = -FLT_MAX, minUp = FLT_MAX, maxUp = -FLT_MAX;
   for (const Index i : front)
   {
      const float up = vertices[i].y * upY + vertices[i].z * upZ;
      minX = std::min(minX, vertices[i].x);
      maxX = std::max(maxX, vertices[i].x);
      minUp = std::min(minUp, up);
      maxUp = std::max(maxUp, up);
   }
   panel.width = maxX - minX;
   panel.height = maxUp - minUp;
   if (panel.width < 1.f || panel.height < 1.f)
      return false;
   const float up = 0.5f * (minUp + maxUp);
   panel.x = 0.5f * (minX + maxX);
   panel.y = dist * ny + up * upY;
   panel.z = dist * nz + up * upZ;
   panel.rotX = -std::atan2(ny, nz) * static_cast<float>(180. / 3.14159265358979323846);
   return true;
}

}
