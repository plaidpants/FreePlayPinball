// license:GPLv3+

#pragma once

#include <cstdint>
#include <vector>

// Reduces the number of triangles of a set of meshes, without visible change: tables often use meshes with tens of thousands of triangles for
// parts which cover a few hundred pixels, which is the main limit of standalone headsets. This only relates to rendering, collisions still use the full mesh.
//
// Tables usually stack several copies of a part (for example with the lights on over the same with the lights off, fading between them). These must stay
// exactly at the same place, otherwise they would partly hide each other, so all the parts with the same triangles are processed together.
class MeshSimplifier final
{
public:
   struct Vertex // Same layout as Vertex3D_NoTex2
   {
      float x, y, z;
      float nx, ny, nz;
      float u, v;
   };

   struct Part
   {
      // Input
      const Vertex* vertices = nullptr;
      size_t vertexCount = 0;
      const unsigned int* indices = nullptr;
      size_t indexCount = 0;
      float world[4][3] {}; // Position of the part: 3 axis and translation. Must be the same for parts which are at the same place
      bool unlit = false; // The normals are not used: lightmaps, which are added to the picture
      bool keepOrder = true; // Triangles of transparent parts are blended in order, so it should not be changed
      bool keepTriangles = false; // Keep bit-identical triangle positions (only allow lossless vertex welding), e.g. for coplanar VLM subset lightmaps
      bool skipSimplify = false; // Too small to be worth it, only simplified along with the parts it lies on

      // What its normals are used for. The usual tools export baked parts with separate vertices for each triangle only because of their normals, so that no vertex
      // is shared by triangles and nothing can be simplified, while their lighting is in their image: normals do not matter, or hardly
      enum class Normals : unsigned char
      {
         Keep,
         Smooth, // If the part is baked, which means having lightmaps: merge the normals of smooth areas, keeping sharp edges
         Ignore // If the part is baked: merge all of them. Otherwise, like the previous one
      } normals = Normals::Keep;

      // Output, empty if there is no point in simplifying the part
      std::vector<Vertex> newVertices;
      std::vector<unsigned int> newIndices;
      int group = -1; // Parts with the same triangles have the same group
      int family = -1; // Parts of different groups, lying on each other (sharing some of their triangles), which must be simplified together by SimplifyFamily. Otherwise -1
   };

   // Find the parts with the same triangles. Returns the number of groups
   static int FindGroups(std::vector<Part>& parts);

   // Simplify the parts of a group, with a maximum error given in world units. Can be called in parallel for different groups
   static void SimplifyGroup(const std::vector<Part*>& group, const float maxError);

   // Same for the parts of a family: a part and the lightmaps covering pieces of it. The result of each lightmap is made of triangles of the simplified part,
   // with exactly the same positions (otherwise they would flicker). The limits of the lightmaps are kept.
   static void SimplifyFamily(std::vector<Part*> family, const float maxError);

private:
   static bool Simplify(const std::vector<Part*>& group, const float maxError, const bool ignoreUnlitNormals);

public:

   // For collisions: merges the vertices at the same position (meshes exported with flat shading have 3 for each triangle, each one being a collision
   // object as well as each edge), then simplifies the parts whose triangles are tiny compared to a ball. 'positions' are in world units, 3 for each vertex.
   static void PrepareCollision(std::vector<float>& positions, std::vector<unsigned int>& indices);
};
