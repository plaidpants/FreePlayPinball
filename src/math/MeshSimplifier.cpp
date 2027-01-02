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
   // shifts vertices/diagonals and causes severe Z-fighting. Detect any group sharing world-space triangles
   // with an unlit overlay in another group (or a small unsimplified overlay) and keep its triangles bit-identical.
   std::unordered_map<uint64_t, int> unlitTriGroup;
   for (const Part& part : parts)
   {
      if (!part.unlit)
         continue;
      const size_t triCount = part.indexCount / 3;
      for (size_t t = 0; t < triCount; t++)
      {
         const uint64_t h = HashWorldTriangle(part, part.indices[t * 3], part.indices[t * 3 + 1], part.indices[t * 3 + 2]);
         const auto [it, inserted] = unlitTriGroup.emplace(h, part.group);
         if (!inserted && it->second != part.group)
            it->second = -2; // Shared by multiple unlit groups
      }
   }
   if (!unlitTriGroup.empty())
   {
      std::vector<bool> lockGroup(nGroups, false);
      for (const Part& part : parts)
      {
         if (part.group < 0 || lockGroup[part.group])
            continue;
         const size_t triCount = part.indexCount / 3;
         for (size_t t = 0; t < triCount; t++)
         {
            const uint64_t h = HashWorldTriangle(part, part.indices[t * 3], part.indices[t * 3 + 1], part.indices[t * 3 + 2]);
            const auto it = unlitTriGroup.find(h);
            if (it != unlitTriGroup.end() && it->second != part.group)
            {
               lockGroup[part.group] = true;
               if (it->second >= 0)
                  lockGroup[it->second] = true;
               break;
            }
         }
      }
      for (Part& part : parts)
         if (part.group >= 0 && lockGroup[part.group])
            part.keepTriangles = true;
   }

   return nGroups;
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
      weights[i] = 2.5f * maxError / extent;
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
