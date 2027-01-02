// license:GPLv3+

#include "core/stdafx.h"
#include "MeshSimplifier.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <unordered_map>

#include "meshoptimizer/meshoptimizer.h"

namespace
{

using Position = std::array<float, 3>;

struct Vertex3
{
   float x, y, z;
};

Position GetPosition(const MeshSimplifier::Part& part, const unsigned int index)
{
   const MeshSimplifier::Vertex& v = part.vertices[index];
   return { v.x, v.y, v.z };
}

// Order of the triangles which only depends on their positions, not on how the mesh was exported. Each one is given by its first corner,
// the triangle starting from its lowest position
std::vector<unsigned int> GetCanonicalOrder(const MeshSimplifier::Part& part)
{
   const size_t count = part.indexCount / 3;
   std::vector<std::array<Position, 3>> keys(count);
   std::vector<unsigned int> order(count);
   for (size_t t = 0; t < count; t++)
   {
      const std::array<Position, 3> p { GetPosition(part, part.indices[t * 3]), GetPosition(part, part.indices[t * 3 + 1]), GetPosition(part, part.indices[t * 3 + 2]) };
      const unsigned int first = p[0] <= p[1] ? (p[0] <= p[2] ? 0 : 2) : (p[1] <= p[2] ? 1 : 2);
      keys[t] = { p[first], p[(first + 1) % 3], p[(first + 2) % 3] };
      order[t] = static_cast<unsigned int>(t * 3) + first;
   }
   std::ranges::stable_sort(order, [&](const unsigned int a, const unsigned int b) { return keys[a / 3] < keys[b / 3]; });
   return order;
}

unsigned int Corner(const unsigned int first, const unsigned int i) { return first / 3 * 3 + (first % 3 + i) % 3; }

bool HasSameTriangles(const MeshSimplifier::Part& a, const std::vector<unsigned int>& orderA, const MeshSimplifier::Part& b, const std::vector<unsigned int>& orderB)
{
   if (a.indexCount != b.indexCount || memcmp(a.world, b.world, sizeof(a.world)) != 0)
      return false;
   for (size_t t = 0; t < orderA.size(); t++)
      for (unsigned int i = 0; i < 3; i++)
         if (GetPosition(a, a.indices[Corner(orderA[t], i)]) != GetPosition(b, b.indices[Corner(orderB[t], i)]))
            return false;
   return true;
}

uint64_t HashWorldTriangle(const MeshSimplifier::Part& part, const unsigned int i0, const unsigned int i1, const unsigned int i2)
{
   auto toWorldBits = [&](const unsigned int idx) -> std::array<uint32_t, 3>
   {
      const MeshSimplifier::Vertex& v = part.vertices[idx];
      std::array<uint32_t, 3> out;
      for (int axis = 0; axis < 3; axis++)
      {
         const float w = v.x * part.world[0][axis] + v.y * part.world[1][axis] + v.z * part.world[2][axis] + part.world[3][axis];
         uint32_t bits;
         std::memcpy(&bits, &w, sizeof(bits));
         if (bits == 0x80000000u)
            bits = 0u; // -0 is the same as 0. Done on the bits, as the sign of zeros is ignored by the compiler (fast math)
         out[axis] = bits;
      }
      return out;
   };
   std::array<std::array<uint32_t, 3>, 3> verts { toWorldBits(i0), toWorldBits(i1), toWorldBits(i2) };
   if (verts[1] < verts[0]) std::swap(verts[0], verts[1]);
   if (verts[2] < verts[1]) std::swap(verts[1], verts[2]);
   if (verts[1] < verts[0]) std::swap(verts[0], verts[1]);
   uint64_t h = 14695981039346656037ULL;
   for (const auto& v : verts)
      for (const uint32_t b : v)
      {
         h ^= b;
         h *= 1099511628211ULL;
      }
   return h;
}

}

int MeshSimplifier::FindGroups(std::vector<Part>& parts)
{
   int nGroups = 0;
   std::unordered_multimap<uint64_t, size_t> bySize;
   std::unordered_map<size_t, std::vector<unsigned int>> orders;
   const auto getOrder = [&](const size_t i) -> const std::vector<unsigned int>&
   {
      const auto it = orders.find(i);
      return it != orders.end() ? it->second : orders.emplace(i, GetCanonicalOrder(parts[i])).first->second;
   };
   for (size_t i = 0; i < parts.size(); i++)
   {
      Part& part = parts[i];
      part.group = -1;
      if (part.skipSimplify)
         continue;
      const auto [begin, end] = bySize.equal_range(part.indexCount);
      for (auto it = begin; it != end && part.group < 0; ++it)
      {
         const Part& other = parts[it->second];
         if (memcmp(part.world, other.world, sizeof(part.world)) == 0 && HasSameTriangles(other, getOrder(it->second), part, getOrder(i)))
            part.group = other.group;
      }
      if (part.group < 0)
      {
         part.group = nGroups++;
         bySize.emplace(part.indexCount, i); // Only the first part of each group is compared
      }
   }

   // VLM tables place additive lightmap meshes (subsets of triangles) coplanar with a larger base mesh.
   // Because their triangle counts differ, they land in separate groups; decimating either side independently
   // shifts vertices/diagonals and causes severe Z-fighting. So find the parts which share world-space triangles with an unlit overlay:
   // these are families, simplified together (or kept bit-identical if they can not be).
   std::vector<int> parent(parts.size());
   std::iota(parent.begin(), parent.end(), 0);
   const auto find = [&parent](int i)
   {
      while (parent[i] != i)
         i = parent[i] = parent[parent[i]];
      return i;
   };
   std::vector<bool> locked(parts.size(), false);
   std::unordered_map<uint64_t, int> unlitTriangles; // First unlit part having this triangle
   const auto join = [&](const int a, const int b)
   {
      if (memcmp(parts[a].world, parts[b].world, sizeof(parts[a].world)) != 0)
         locked[a] = locked[b] = true; // Same place in the end, but not the same coordinates
      parent[find(a)] = find(b);
   };
   for (int pass = 0; pass < 2; pass++)
      for (int i = 0; i < static_cast<int>(parts.size()); i++)
      {
         const Part& part = parts[i];
         if (part.unlit != (pass == 0))
            continue;
         int previous = -1;
         for (size_t c = 0; c + 2 < part.indexCount; c += 3)
         {
            const uint64_t h = HashWorldTriangle(part, part.indices[c], part.indices[c + 1], part.indices[c + 2]);
            int other = -1;
            if (part.unlit)
            {
               const auto [it, inserted] = unlitTriangles.emplace(h, i);
               other = inserted ? -1 : it->second;
            }
            else if (const auto it = unlitTriangles.find(h); it != unlitTriangles.end())
               other = it->second;
            if (other >= 0 && other != i && other != previous)
            {
               join(i, other);
               previous = other;
            }
         }
      }
   std::vector<int> firstOfGroup(nGroups, -1);
   for (int i = 0; i < static_cast<int>(parts.size()); i++)
      if (const int group = parts[i].group; group >= 0)
      {
         if (firstOfGroup[group] < 0)
            firstOfGroup[group] = i;
         else
            parent[find(i)] = find(firstOfGroup[group]);
      }
   std::vector<bool> lockedFamily(parts.size(), false), severalGroups(parts.size(), false), worth(parts.size(), false);
   for (int i = 0; i < static_cast<int>(parts.size()); i++)
   {
      const int root = find(i);
      if (locked[i])
         lockedFamily[root] = true;
      if (parts[i].group < 0 || parts[i].group != parts[root].group)
         severalGroups[root] = severalGroups[root] || i != root;
      if (!parts[i].skipSimplify)
         worth[root] = true;
   }
   for (int i = 0; i < static_cast<int>(parts.size()); i++)
   {
      Part& part = parts[i];
      const int root = find(i);
      part.family = -1;
      if (!worth[root])
         continue;
      if (lockedFamily[root])
         part.keepTriangles = severalGroups[root];
      else if (severalGroups[root])
         part.family = root;
   }
   // A lone part whose normals do not matter
   for (int i = 0; i < static_cast<int>(parts.size()); i++)
      if (parts[i].family < 0 && !parts[i].keepTriangles && parts[i].group >= 0 && parts[i].normals == Part::Normals::Ignore && !parts[i].unlit)
      {
         const int group = parts[i].group;
         for (Part& part : parts)
            if (part.group == group)
               part.family = find(i);
      }

   return nGroups;
}

namespace
{

// Gives an index to each different 64 bit key, in the order of their first use
class KeyIndexer
{
public:
   explicit KeyIndexer(const size_t count)
   {
      size_t size = 64;
      while (size < count * 2)
         size *= 2;
      m_mask = size - 1;
      m_slots.resize(size, { 0, 0xFFFFFFFFu });
   }

   // Returns the value of the key, which is set to 'next' if it is new
   uint32_t& Get(const uint64_t key, const uint32_t next)
   {
      size_t i = static_cast<size_t>(key ^ (key >> 32)) & m_mask;
      while (m_slots[i].value != 0xFFFFFFFFu && m_slots[i].key != key)
         i = (i + 1) & m_mask;
      if (m_slots[i].value == 0xFFFFFFFFu)
         m_slots[i] = { key, next };
      return m_slots[i].value;
   }

private:
   struct Slot
   {
      uint64_t key;
      uint32_t value;
   };
   std::vector<Slot> m_slots;
   size_t m_mask;
};

uint64_t Mix(uint64_t h, const uint64_t v)
{
   h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
   h ^= h >> 30;
   h *= 0xBF58476D1CE4E5B9ULL;
   h ^= h >> 27;
   h *= 0x94D049BB133111EBULL;
   return h ^ (h >> 31);
}

uint32_t Bits(const float v)
{
   uint32_t bits;
   std::memcpy(&bits, &v, sizeof(bits));
   return bits == 0x80000000u ? 0u : bits; // -0 is the same as 0 (on the bits, as the sign of zeros is ignored by the compiler)
}

}

void MeshSimplifier::SimplifyFamily(std::vector<Part*> family, const float maxError)
{
   constexpr uint32_t none = 0xFFFFFFFFu;
   // The order of the triangles is the one of the biggest transparent part (see keepOrder), and textures are mostly checked for the biggest parts
   std::ranges::stable_sort(family, [](const Part* const a, const Part* const b) { return a->keepOrder != b->keepOrder ? a->keepOrder : a->indexCount > b->indexCount; });
   size_t totalCorners = 0;
   const bool hasLightmaps = std::ranges::any_of(family, [](const Part* const part) { return part->unlit; });
   for (const Part* const part : family)
      totalCorners += part->indexCount / 3 * 3;
   if (totalCorners == 0)
      return;

   // All the different triangles of the family. Each one is at the same place in all the parts having it
   std::vector<std::array<uint32_t, 3>> cornerBits; // Position
   std::vector<uint32_t> nextSame, lastPart; // For each triangle: next one with the same positions, last part using it
   std::vector<std::vector<uint32_t>> partCorners(family.size()); // For each corner of a part, the one of the family
   {
      KeyIndexer triangles(totalCorners / 3);
      for (size_t p = 0; p < family.size(); p++)
      {
         const Part& part = *family[p];
         partCorners[p].resize(part.indexCount / 3 * 3);
         for (size_t c = 0; c < partCorners[p].size(); c += 3)
         {
            std::array<std::array<uint32_t, 3>, 3> corner;
            for (int i = 0; i < 3; i++)
            {
               const Vertex& v = part.vertices[part.indices[c + i]];
               corner[i] = { Bits(v.x), Bits(v.y), Bits(v.z) };
            }
            const unsigned int first = corner[0] <= corner[1] ? (corner[0] <= corner[2] ? 0 : 2) : (corner[1] <= corner[2] ? 1 : 2);
            uint64_t key = 0;
            for (unsigned int i = 0; i < 3; i++)
               for (const uint32_t b : corner[(first + i) % 3])
                  key = Mix(key, b);
            const uint32_t newTriangle = static_cast<uint32_t>(nextSame.size());
            uint32_t triangle = triangles.Get(key, newTriangle);
            uint32_t last = none;
            while (triangle != newTriangle && triangle != none && lastPart[triangle] == p) // Drawn twice by this part: these are different triangles
            {
               last = triangle;
               triangle = nextSame[triangle];
            }
            if (triangle == none || triangle == newTriangle)
            {
               triangle = newTriangle;
               if (last != none)
                  nextSame[last] = triangle;
               nextSame.push_back(none);
               lastPart.push_back(none);
               for (unsigned int i = 0; i < 3; i++)
                  cornerBits.push_back(corner[(first + i) % 3]);
            }
            lastPart[triangle] = static_cast<uint32_t>(p);
            for (unsigned int i = 0; i < 3; i++)
               partCorners[p][c + (first + i) % 3] = triangle * 3 + i;
         }
      }
   }
   const size_t cornerCount = cornerBits.size();

   // Vertices of the family: corners at the same position, belonging to the same parts, with the same data for each of them. So the limit of a lightmap is a seam
   // like the ones of textures: its vertices can only be moved along it, and each resulting triangle still belongs to the same parts
   std::vector<uint32_t> vertexOf(cornerCount);
   uint32_t nextId = 0;
   {
      KeyIndexer keys(cornerCount);
      for (size_t c = 0; c < cornerCount; c++)
      {
         vertexOf[c] = keys.Get(Mix(Mix(Mix(1, cornerBits[c][0]), cornerBits[c][1]), cornerBits[c][2]), nextId);
         if (vertexOf[c] == nextId)
            nextId++;
      }
   }
   const std::vector<uint32_t> positionOf = vertexOf;
   const uint32_t positionCount = nextId;
   std::vector<std::vector<uint32_t>> normalOf(family.size()); // For each corner of a part, its merged normal
   std::vector<std::vector<Vertex3>> mergedNormals(family.size());
   std::vector<bool> shaded(family.size(), false); // Its normals have a visible effect
   for (size_t p = 0; p < family.size(); p++)
   {
      const Part& part = *family[p];
      const std::vector<uint32_t>& corners = partCorners[p];
      const Part::Normals mode = part.unlit ? Part::Normals::Ignore
         : hasLightmaps || part.normals == Part::Normals::Keep ? part.normals
                                                              : Part::Normals::Smooth; // Without lightmaps, it may not be baked: its lighting could be enabled later by the script
      shaded[p] = mode != Part::Normals::Ignore;
      if (mode != Part::Normals::Keep)
      {
         normalOf[p].resize(corners.size());
         std::vector<uint32_t> firstAt(positionCount, none), nextAt; // Merged normals at each position
         std::vector<Vertex3>& normals = mergedNormals[p];
         std::vector<Vertex3> axes; // First normal of each
         for (size_t c = 0; c < corners.size(); c++)
         {
            const Vertex& v = part.vertices[part.indices[c]];
            const float length = std::sqrt(v.nx * v.nx + v.ny * v.ny + v.nz * v.nz);
            const float scale = length > 1e-6f && length < 1e6f ? 1.f / length : 0.f;
            const Vertex3 n { v.nx * scale, v.ny * scale, v.nz * scale };
            uint32_t index = firstAt[positionOf[corners[c]]];
            while (index != none && mode == Part::Normals::Smooth && axes[index].x * n.x + axes[index].y * n.y + axes[index].z * n.z < 0.7f) // Around 45 degrees
               index = nextAt[index];
            if (index == none)
            {
               index = static_cast<uint32_t>(normals.size());
               nextAt.push_back(firstAt[positionOf[corners[c]]]);
               firstAt[positionOf[corners[c]]] = index;
               normals.push_back({ 0.f, 0.f, 0.f });
               axes.push_back(n);
            }
            normals[index].x += n.x;
            normals[index].y += n.y;
            normals[index].z += n.z;
            normalOf[p][c] = index;
         }
         for (size_t i = 0; i < normals.size(); i++)
         {
            Vertex3& n = normals[i];
            const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            n = length > 0.01f ? Vertex3 { n.x / length, n.y / length, n.z / length } : axes[i];
         }
      }
      KeyIndexer keys(corners.size());
      const uint32_t firstId = nextId;
      for (size_t c = 0; c < corners.size(); c++)
      {
         const Vertex& v = part.vertices[part.indices[c]];
         uint64_t key = Mix(Mix(Mix(2, vertexOf[corners[c]]), Bits(v.u)), Bits(v.v));
         if (mode == Part::Normals::Keep)
            key = Mix(Mix(Mix(key, Bits(v.nx)), Bits(v.ny)), Bits(v.nz));
         else if (!part.unlit)
            key = Mix(key, normalOf[p][c]);
         vertexOf[corners[c]] = keys.Get(key, nextId);
         if (vertexOf[corners[c]] == nextId)
            nextId++;
      }
      if (nextId < firstId) // Overflow, can't happen with real tables
         return;
   }
   std::vector<unsigned int> indices(cornerCount);
   size_t vertexCount = 0;
   {
      std::vector<uint32_t> compact(nextId, none);
      for (size_t c = 0; c < cornerCount; c++)
      {
         uint32_t& index = compact[vertexOf[c]];
         if (index == none)
            index = static_cast<uint32_t>(vertexCount++);
         indices[c] = index;
      }
   }

   // Errors are evaluated in world units, as parts may be scaled (even with a different scale for each axis)
   const Part& main = *family[0];
   std::vector<Vertex3> localPositions(vertexCount);
   std::vector<float> positions(vertexCount * 3);
   for (size_t c = 0; c < cornerCount; c++)
      std::memcpy(&localPositions[indices[c]], cornerBits[c].data(), sizeof(Vertex3));
   for (size_t v = 0; v < vertexCount; v++)
      for (int i = 0; i < 3; i++)
         positions[v * 3 + i] = localPositions[v].x * main.world[0][i] + localPositions[v].y * main.world[1][i] + localPositions[v].z * main.world[2][i] + main.world[3][i];
   const float extent = meshopt_simplifyScale(positions.data(), vertexCount, 3 * sizeof(float));
   if (!(extent > 0.f) || !std::isfinite(extent))
      return;

   // Same weights as in Simplify. Normals of lit parts only, and the textures of the biggest parts
   constexpr size_t maxUVs = 4;
   const size_t nUVs = std::min(family.size(), maxUVs);
   const size_t nAttributes = 3 + 2 * nUVs;
   std::vector<float> attributes(vertexCount * nAttributes, 0.f);
   std::vector<float> weights(nAttributes, 0.f);
   for (size_t p = 0; p < family.size(); p++)
   {
      const Part& part = *family[p];
      if (!shaded[p])
         continue;
      for (int i = 0; i < 3; i++)
         weights[i] = 2.5f * std::sqrt(maxError * std::min(maxError, 0.4f)) / extent;
      for (size_t c = 0; c < partCorners[p].size(); c++)
      {
         const Vertex& v = part.vertices[part.indices[c]];
         const Vertex3 n = normalOf[p].empty() ? Vertex3 { v.nx, v.ny, v.nz } : mergedNormals[p][normalOf[p][c]];
         const float length = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
         const float scale = length > 1e-6f && length < 1e6f ? 1.f / length : 0.f;
         float* const a = &attributes[indices[partCorners[p][c]] * nAttributes];
         a[0] = n.x * scale;
         a[1] = n.y * scale;
         a[2] = n.z * scale;
      }
   }
   for (size_t p = 0; p < nUVs; p++)
   {
      const Part& part = *family[p];
      double area = 0., uvArea = 0.;
      for (size_t c = 0; c < partCorners[p].size(); c += 3)
      {
         const float *pos[3], *uv[3];
         for (int i = 0; i < 3; i++)
         {
            const Vertex& v = part.vertices[part.indices[c + i]];
            const size_t vertex = indices[partCorners[p][c + i]];
            float* const a = &attributes[vertex * nAttributes + 3 + 2 * p];
            a[0] = std::isfinite(v.u) ? v.u : 0.f;
            a[1] = std::isfinite(v.v) ? v.v : 0.f;
            uv[i] = a;
            pos[i] = &positions[vertex * 3];
         }
         const float e1[3] = { pos[1][0] - pos[0][0], pos[1][1] - pos[0][1], pos[1][2] - pos[0][2] }, e2[3] = { pos[2][0] - pos[0][0], pos[2][1] - pos[0][1], pos[2][2] - pos[0][2] };
         const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
         area += std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
         uvArea += std::abs((uv[1][0] - uv[0][0]) * (uv[2][1] - uv[0][1]) - (uv[1][1] - uv[0][1]) * (uv[2][0] - uv[0][0]));
      }
      const float worldPerUV = uvArea > 1e-9 ? static_cast<float>(std::sqrt(area / uvArea)) : 0.f;
      weights[3 + p * 2] = weights[4 + p * 2] = std::isfinite(worldPerUV) ? 0.5f * worldPerUV / extent : 0.f;
   }

   std::vector<unsigned int> simplified(cornerCount);
   const size_t count = meshopt_simplifyWithAttributes(simplified.data(), indices.data(), cornerCount, positions.data(), vertexCount, 3 * sizeof(float), attributes.data(), nAttributes * sizeof(float),
      weights.data(), nAttributes, nullptr, 0, maxError, meshopt_SimplifyErrorAbsolute, nullptr);
   if (count == 0)
      return;
   simplified.resize(count);

   size_t before = 0, after = 0;
   std::vector<uint32_t> cornerOf(vertexCount); // For the current part, one of its corners using each vertex
   std::vector<Vertex> vertices(vertexCount);
   for (size_t p = 0; p < family.size(); p++)
   {
      Part& part = *family[p];
      std::ranges::fill(cornerOf, none);
      for (size_t c = 0; c < partCorners[p].size(); c++)
         cornerOf[indices[partCorners[p][c]]] = static_cast<uint32_t>(c);
      part.newIndices.clear();
      for (size_t c = 0; c < count; c += 3)
         if (cornerOf[simplified[c]] != none && cornerOf[simplified[c + 1]] != none && cornerOf[simplified[c + 2]] != none)
            part.newIndices.insert(part.newIndices.end(), { simplified[c], simplified[c + 1], simplified[c + 2] });
      if (part.newIndices.empty()) // Everything was smaller than the error. Keep one triangle, as an empty result means that the part is not simplified
      {
         const unsigned int v = indices[partCorners[p][0]];
         part.newIndices = { v, v, v };
      }
      if (!part.keepOrder)
      {
         const std::vector<unsigned int> ordered = part.newIndices;
         meshopt_optimizeVertexCache(part.newIndices.data(), ordered.data(), ordered.size(), vertexCount);
      }
      for (size_t v = 0; v < vertexCount; v++)
         if (const uint32_t c = cornerOf[v]; c != none)
         {
            vertices[v] = part.vertices[part.indices[c]];
            vertices[v].x = localPositions[v].x;
            vertices[v].y = localPositions[v].y;
            vertices[v].z = localPositions[v].z;
            if (!normalOf[p].empty())
            {
               const Vertex3& n = mergedNormals[p][normalOf[p][c]];
               vertices[v].nx = n.x;
               vertices[v].ny = n.y;
               vertices[v].nz = n.z;
            }
         }
      part.newVertices.resize(vertexCount);
      part.newVertices.resize(meshopt_optimizeVertexFetch(part.newVertices.data(), part.newIndices.data(), part.newIndices.size(), vertices.data(), vertexCount, sizeof(Vertex)));
      part.newVertices.shrink_to_fit();
      before += part.vertexCount + part.indexCount;
      after += part.newVertices.size() + part.newIndices.size();
   }
   if (after > before * 9 / 10) // Not worth it
      for (Part* const part : family)
      {
         part->newVertices.clear();
         part->newIndices.clear();
      }
}

void MeshSimplifier::SimplifyGroup(const std::vector<Part*>& group, const float maxError)
{
   if (Simplify(group, maxError, false))
      return;
   // The lightmaps made by the usual tools have 3 vertices for each triangle, only because of their normals, which are not used: nothing can be simplified,
   // and each vertex is processed around 5 times. Merge them, hardly moving anything since these parts lie on others which are already simplified.
   if (std::ranges::any_of(group, [](const Part* const part) { return part->unlit; }))
      Simplify(group, 0.2f * maxError, true);
}

bool MeshSimplifier::Simplify(const std::vector<Part*>& group, const float maxError, const bool ignoreUnlitNormals)
{
   if (group.empty())
      return true;
   const bool keepTriangles = std::ranges::any_of(group, [](const Part* const part) { return part->keepTriangles; });
   const Part& main = *group[0];
   const size_t cornerCount = main.indexCount / 3 * 3;
   if (cornerCount == 0)
      return true;

   // Match the corners of the triangles of all parts to the ones of the first part, keeping the order of the later
   std::vector<std::vector<Vertex>> corners(group.size());
   for (size_t c = 0; c < cornerCount; c++)
      corners[0].push_back(main.vertices[main.indices[c]]);
   if (group.size() > 1)
   {
      const std::vector<unsigned int> mainOrder = GetCanonicalOrder(main);
      for (size_t p = 1; p < group.size(); p++)
      {
         corners[p].resize(cornerCount);
         const std::vector<unsigned int> order = GetCanonicalOrder(*group[p]);
         for (size_t t = 0; t < mainOrder.size(); t++)
            for (unsigned int i = 0; i < 3; i++)
               corners[p][Corner(mainOrder[t], i)] = group[p]->vertices[group[p]->indices[Corner(order[t], i)]];
      }
   }

   if (ignoreUnlitNormals)
      for (size_t p = 0; p < group.size(); p++)
         if (group[p]->unlit)
            for (Vertex& vertex : corners[p])
            {
               vertex.nx = vertex.ny = 0.f;
               vertex.nz = 1.f;
            }

   // Merge the vertices which are the same for all parts
   std::vector<meshopt_Stream> streams;
   for (const std::vector<Vertex>& c : corners)
      streams.push_back({ c.data(), sizeof(Vertex), sizeof(Vertex) });
   std::vector<unsigned int> indices(cornerCount);
   const size_t vertexCount = meshopt_generateVertexRemapMulti(indices.data(), nullptr, cornerCount, cornerCount, streams.data(), streams.size());
   for (std::vector<Vertex>& c : corners)
      meshopt_remapVertexBuffer(c.data(), c.data(), cornerCount, sizeof(Vertex), indices.data());

   // Errors are evaluated in world units, as parts may be scaled (even with a different scale for each axis)
   std::vector<float> positions(vertexCount * 3);
   for (size_t v = 0; v < vertexCount; v++)
      for (int i = 0; i < 3; i++)
         positions[v * 3 + i] = corners[0][v].x * main.world[0][i] + corners[0][v].y * main.world[1][i] + corners[0][v].z * main.world[2][i] + main.world[3][i];
   const float extent = meshopt_simplifyScale(positions.data(), vertexCount, 3 * sizeof(float));
   if (!(extent > 0.f) || !std::isfinite(extent))
      return true;

   // Keep the shading: a change of the normal by 0.1 (6 degrees) has the same weight as moving the surface by a quarter of the allowed error,
   // and textures may slide by twice the allowed error
   constexpr size_t maxUVs = 3;
   const size_t nUVs = std::min(corners.size(), maxUVs);
   const size_t nAttributes = 3 + 2 * nUVs;
   std::vector<float> attributes(vertexCount * nAttributes);
   std::vector<float> weights(nAttributes);
   for (int i = 0; i < 3; i++)
      weights[i] = 2.5f * std::sqrt(maxError * std::min(maxError, 0.4f)) / extent;
   for (size_t v = 0; v < vertexCount; v++)
   {
      float* const a = attributes.data() + v * nAttributes;
      const Vertex& vertex = corners[0][v];
      const float length = std::sqrt(vertex.nx * vertex.nx + vertex.ny * vertex.ny + vertex.nz * vertex.nz);
      const float scale = length > 0.f && std::isfinite(length) ? 1.f / length : 0.f;
      a[0] = vertex.nx * scale;
      a[1] = vertex.ny * scale;
      a[2] = vertex.nz * scale;
      for (size_t uv = 0; uv < nUVs; uv++)
      {
         a[3 + uv * 2] = std::isfinite(corners[uv][v].u) ? corners[uv][v].u : 0.f;
         a[4 + uv * 2] = std::isfinite(corners[uv][v].v) ? corners[uv][v].v : 0.f;
      }
   }
   for (size_t uv = 0; uv < nUVs; uv++)
   {
      double area = 0., uvArea = 0.;
      for (size_t c = 0; c < cornerCount; c += 3)
      {
         const float* const p0 = &positions[indices[c] * 3];
         const float* const p1 = &positions[indices[c + 1] * 3];
         const float* const p2 = &positions[indices[c + 2] * 3];
         const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] }, e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
         const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
         area += std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
         const float* const t0 = &attributes[indices[c] * nAttributes + 3 + uv * 2];
         const float* const t1 = &attributes[indices[c + 1] * nAttributes + 3 + uv * 2];
         const float* const t2 = &attributes[indices[c + 2] * nAttributes + 3 + uv * 2];
         uvArea += std::abs((t1[0] - t0[0]) * (t2[1] - t0[1]) - (t1[1] - t0[1]) * (t2[0] - t0[0]));
      }
      const float worldPerUV = uvArea > 1e-9 ? static_cast<float>(std::sqrt(area / uvArea)) : 0.f;
      weights[3 + uv * 2] = weights[4 + uv * 2] = std::isfinite(worldPerUV) ? 0.5f * worldPerUV / extent : 0.f;
   }

   std::vector<unsigned int> simplified;
   size_t count = 0;
   if (keepTriangles)
   {
      if (!ignoreUnlitNormals || vertexCount > main.vertexCount * 7 / 10)
         return false;
      simplified = indices;
      count = cornerCount;
   }
   else
   {
      simplified.resize(cornerCount);
      count = meshopt_simplifyWithAttributes(simplified.data(), indices.data(), cornerCount, positions.data(), vertexCount, 3 * sizeof(float), attributes.data(),
         nAttributes * sizeof(float), weights.data(), nAttributes, nullptr, 0, maxError, meshopt_SimplifyErrorAbsolute, nullptr);
      if (count == 0)
         return true;
      if (count > cornerCount * 9 / 10)
      {
         // Not worth moving anything, but the merged vertices may be
         if (!ignoreUnlitNormals || vertexCount > main.vertexCount * 7 / 10)
            return false;
         simplified = indices;
         count = cornerCount;
      }
      simplified.resize(count);
   }

   for (size_t p = 0; p < group.size(); p++)
   {
      Part& part = *group[p];
      part.newIndices = simplified;
      if (!part.keepOrder)
         meshopt_optimizeVertexCache(part.newIndices.data(), simplified.data(), count, vertexCount);
      part.newVertices.resize(vertexCount);
      part.newVertices.resize(meshopt_optimizeVertexFetch(part.newVertices.data(), part.newIndices.data(), count, corners[p].data(), vertexCount, sizeof(Vertex)));
   }
   return true;
}

void MeshSimplifier::PrepareCollision(std::vector<float>& positions, std::vector<unsigned int>& indices)
{
   indices.resize(indices.size() / 3 * 3);
   if (indices.empty())
      return;
   constexpr size_t stride = 3 * sizeof(float);
   const auto compact = [&]()
   {
      std::vector<unsigned int> remap(positions.size() / 3);
      const size_t count = meshopt_generateVertexRemap(remap.data(), indices.data(), indices.size(), positions.data(), remap.size(), stride); // Also removes unused vertices
      meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
      std::vector<float> merged(count * 3);
      meshopt_remapVertexBuffer(merged.data(), positions.data(), remap.size(), stride, remap.data());
      positions = std::move(merged);
   };
   compact();

   constexpr size_t minTriangles = 1500;
   constexpr double smallEdge = 8.; // 4 mm, a ball being 27 mm wide
   constexpr float maxError = 0.15f; // 0.08 mm
   if (indices.size() < minTriangles * 3)
      return;
   double sum = 0.;
   for (size_t i = 0; i < indices.size(); i++)
   {
      const float *const a = &positions[indices[i] * 3], *const b = &positions[indices[i % 3 == 2 ? i - 2 : i + 1] * 3];
      sum += std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
   }
   if (!(sum < smallEdge * static_cast<double>(indices.size())))
      return;
   std::vector<unsigned int> simplified(indices.size());
   const size_t count = meshopt_simplify(simplified.data(), indices.data(), indices.size(), positions.data(), positions.size() / 3, stride, 0, maxError, meshopt_SimplifyErrorAbsolute, nullptr);
   if (count == 0)
      return;
   simplified.resize(count);
   indices = std::move(simplified);
   compact();
}
