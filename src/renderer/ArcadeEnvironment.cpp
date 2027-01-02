// license:GPLv3+

#include "core/stdafx.h"
#include "ArcadeEnvironment.h"

#if defined(ENABLE_XR) && defined(ENABLE_BGFX)

#include "renderer/IndexBuffer.h"
#include "renderer/MeshBuffer.h"
#include "renderer/RenderDevice.h"
#include "renderer/Renderer.h"
#include "renderer/Shader.h"
#include "renderer/VertexBuffer.h"
#include "renderer/Texture.h"

#include <cmath>
#include <cstring>

namespace
{

constexpr float VPUToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);

// L-shaped 3-sub-room floorplan (meters):
//   Room 0 (Main Hall):  X in [-3.5, +3.5], Z in [-3.8, +2.2]   (door East  at X=+3.5, Z in [-2.6, -0.8])
//   Room 1 (East Wing):  X in [+3.5, +9.5], Z in [-3.8, +2.2]   (door South at Z=+2.2, X in [+6.2, +8.0])
//   Room 2 (VIP Room):   X in [+3.5, +9.5], Z in [+2.2, +8.2]
constexpr ArcadeEnvironment::RoomBounds kRooms[ArcadeEnvironment::NumSubRooms] = {
   { -3.5f, 3.5f, -3.8f, 2.2f },
   {  3.5f, 9.5f, -3.8f, 2.2f },
   {  3.5f, 9.5f,  2.2f, 8.2f }
};

constexpr float kDoor01MinZ = -2.6f, kDoor01MaxZ = -0.8f; // On X = +3.5
constexpr float kDoor12MinX =  6.2f, kDoor12MaxX =  8.0f; // On Z = +2.2
constexpr float kDoorHeight =  2.45f;

inline uint32_t PackRGBA(const int r, const int g, const int b, const int a = 255)
{
   return (static_cast<uint32_t>(clamp(a, 0, 255)) << 24)
      | (static_cast<uint32_t>(clamp(b, 0, 255)) << 16)
      | (static_cast<uint32_t>(clamp(g, 0, 255)) << 8)
      | static_cast<uint32_t>(clamp(r, 0, 255));
}

inline void BlendPixel(vector<uint32_t>& px, const int w, const int h, const int x, const int y, const int r, const int g, const int b, const float alpha)
{
   const int wx = ((x % w) + w) % w;
   const int wy = ((y % h) + h) % h;
   const uint32_t dst = px[static_cast<size_t>(wy) * w + wx];
   const int dr = static_cast<int>(dst & 0xFF);
   const int dg = static_cast<int>((dst >> 8) & 0xFF);
   const int db = static_cast<int>((dst >> 16) & 0xFF);
   const float a = clamp(alpha, 0.f, 1.f);
   px[static_cast<size_t>(wy) * w + wx] = PackRGBA(
      static_cast<int>(dr * (1.f - a) + r * a),
      static_cast<int>(dg * (1.f - a) + g * a),
      static_cast<int>(db * (1.f - a) + b * a));
}

void DrawGlowDisc(vector<uint32_t>& px, const int w, const int h, const float cx, const float cy, const float radius, const int r, const int g, const int b, const float glowRadius)
{
   const int rad = static_cast<int>(ceilf(radius + glowRadius));
   for (int dy = -rad; dy <= rad; dy++)
      for (int dx = -rad; dx <= rad; dx++)
      {
         const float d = sqrtf(static_cast<float>(dx * dx + dy * dy));
         if (d <= radius)
            BlendPixel(px, w, h, static_cast<int>(cx) + dx, static_cast<int>(cy) + dy, r, g, b, 0.95f);
         else if (d <= radius + glowRadius)
         {
            const float t = 1.f - (d - radius) / glowRadius;
            BlendPixel(px, w, h, static_cast<int>(cx) + dx, static_cast<int>(cy) + dy, r, g, b, 0.45f * t * t);
         }
      }
}

void DrawGlowRing(vector<uint32_t>& px, const int w, const int h, const float cx, const float cy, const float radius, const float thickness, const int r, const int g, const int b)
{
   const int rad = static_cast<int>(ceilf(radius + thickness + 6.f));
   for (int dy = -rad; dy <= rad; dy++)
      for (int dx = -rad; dx <= rad; dx++)
      {
         const float d = fabsf(sqrtf(static_cast<float>(dx * dx + dy * dy)) - radius);
         if (d <= thickness)
            BlendPixel(px, w, h, static_cast<int>(cx) + dx, static_cast<int>(cy) + dy, r, g, b, 0.92f);
         else if (d <= thickness + 5.f)
         {
            const float t = 1.f - (d - thickness) / 5.f;
            BlendPixel(px, w, h, static_cast<int>(cx) + dx, static_cast<int>(cy) + dy, r, g, b, 0.4f * t * t);
         }
      }
}

void DrawGlowLine(vector<uint32_t>& px, const int w, const int h, const float x0, const float y0, const float x1, const float y1, const float thickness, const int r, const int g, const int b)
{
   const float dx = x1 - x0, dy = y1 - y0;
   const int steps = max(1, static_cast<int>(ceilf(sqrtf(dx * dx + dy * dy) * 1.5f)));
   for (int i = 0; i <= steps; i++)
   {
      const float t = static_cast<float>(i) / static_cast<float>(steps);
      DrawGlowDisc(px, w, h, x0 + dx * t, y0 + dy * t, thickness, r, g, b, thickness * 1.6f);
   }
}

struct MeshBuilder
{
   vector<Vertex3D_NoTex2> verts;
   vector<unsigned int> indices;

   void AddQuad(const Vertex3Ds& p0, const Vertex3Ds& p1, const Vertex3Ds& p2, const Vertex3Ds& p3,
      const Vertex3Ds& n, const float u0, const float v0, const float u1, const float v1)
   {
      const unsigned int base = static_cast<unsigned int>(verts.size());
      auto push = [&](const Vertex3Ds& p, const float u, const float v)
      {
         Vertex3D_NoTex2 vx {};
         vx.x = p.x; vx.y = p.y; vx.z = p.z;
         vx.nx = n.x; vx.ny = n.y; vx.nz = n.z;
         vx.tu = u; vx.tv = v;
         verts.push_back(vx);
      };
      push(p0, u0, v0);
      push(p1, u1, v0);
      push(p2, u1, v1);
      push(p3, u0, v1);
      indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
      indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
   }

   std::shared_ptr<MeshBuffer> Build(RenderDevice* const rd, const string& name) const
   {
      if (verts.empty() || indices.empty())
         return nullptr;
      auto vb = std::make_shared<VertexBuffer>(rd, static_cast<unsigned int>(verts.size()), reinterpret_cast<const float*>(verts.data()), false, VertexFormat::VF_POS_NORMAL_TEX);
      auto ib = std::make_shared<IndexBuffer>(rd, indices);
      return std::make_shared<MeshBuffer>(name, vb, ib, true);
   }
};

} // namespace

ArcadeEnvironment::RoomBounds ArcadeEnvironment::GetSubRoomBounds(const int subRoom)
{
   return kRooms[clamp(subRoom, 0, NumSubRooms - 1)];
}

int ArcadeEnvironment::GetSubRoomAt(const float x, const float z)
{
   if (x < 3.5f)
      return 0;
   if (z < 2.2f)
      return 1;
   return 2;
}

bool ArcadeEnvironment::IsSubRoomVisible(const float viewerX, const float viewerZ, const int targetSubRoom)
{
   const int viewerSubRoom = GetSubRoomAt(viewerX, viewerZ);
   if (viewerSubRoom == targetSubRoom)
      return true;
   if (viewerSubRoom == 1 || targetSubRoom == 1)
      return true;
   // Room 0 and Room 2 only see each other through both doorways: look for a line of sight, as a range of slopes dz/dx (always positive between these
   // rooms) which goes through the two sides of each doorway. The doorways are a bit enlarged, for the two eyes and to not pop when walking
   constexpr float halfWall = 0.12f, margin = 0.12f;
   float minSlope = 0.f, maxSlope = 1e6f;
   for (const float side : { -halfWall, halfWall })
   {
      // Doorway of Room 0, on a wall of constant x
      const float dx = 3.5f + side - viewerX;
      if (viewerSubRoom == 0 ? dx > 0.01f : dx < -0.01f) // Otherwise already passed
      {
         const float a = (kDoor01MinZ - margin - viewerZ) / dx, b = (kDoor01MaxZ + margin - viewerZ) / dx;
         minSlope = max(minSlope, min(a, b));
         maxSlope = min(maxSlope, max(a, b));
      }
      // Doorway of Room 2, on a wall of constant z
      const float dz = 2.2f + side - viewerZ;
      if (viewerSubRoom == 0 ? dz > 0.01f : dz < -0.01f)
      {
         const float direction = viewerSubRoom == 0 ? 1.f : -1.f; // Distances along x and z are positive in this direction
         const float a = direction * (kDoor12MinX - margin - viewerX), b = direction * (kDoor12MaxX + margin - viewerX);
         const float nearX = min(a, b), farX = max(a, b);
         if (farX <= 0.01f)
            return false;
         minSlope = max(minSlope, direction * dz / farX);
         if (nearX > 0.01f)
            maxSlope = min(maxSlope, direction * dz / nearX);
      }
   }
   return minSlope < maxSlope;
}

bool ArcadeEnvironment::IsWalkable(const float x, const float z, const float margin)
{
   // Inside any of the 3 rooms with wall margin
   for (int i = 0; i < NumSubRooms; i++)
   {
      const RoomBounds& r = kRooms[i];
      if (x >= r.minX + margin && x <= r.maxX - margin && z >= r.minZ + margin && z <= r.maxZ - margin)
         return true;
   }
   // Doorway 0 <-> 1 (across X = +3.5)
   if (x >= 3.5f - margin - 0.1f && x <= 3.5f + margin + 0.1f && z >= kDoor01MinZ + margin && z <= kDoor01MaxZ - margin)
      return true;
   // Doorway 1 <-> 2 (across Z = +2.2)
   if (z >= 2.2f - margin - 0.1f && z <= 2.2f + margin + 0.1f && x >= kDoor12MinX + margin && x <= kDoor12MaxX - margin)
      return true;
   return false;
}

bool ArcadeEnvironment::HasLineOfSight(const float x0, const float z0, const float x1, const float z1)
{
   const float dist = hypotf(x1 - x0, z1 - z0);
   if (dist < 0.05f)
      return true;
   const int steps = max(2, static_cast<int>(ceilf(dist / 0.15f)));
   for (int i = 1; i < steps; i++)
   {
      const float t = static_cast<float>(i) / static_cast<float>(steps);
      const float x = x0 + (x1 - x0) * t;
      const float z = z0 + (z1 - z0) * t;
      if (!IsWalkable(x, z, 0.08f))
         return false;
   }
   return true;
}

void ArcadeEnvironment::ClampWalkable(const float fromX, const float fromZ, float& toX, float& toZ, const float margin)
{
   if (IsWalkable(toX, toZ, margin))
      return;
   // Try sliding along X only, then Z only
   if (IsWalkable(toX, fromZ, margin))
   {
      toZ = fromZ;
      return;
   }
   if (IsWalkable(fromX, toZ, margin))
   {
      toX = fromX;
      return;
   }
   // If the player physically leaned into the wall margin, project onto the current room's walkable box
   // (while still allowing passage through doorways) so smooth motion slides freely instead of getting stuck
   const bool inDoor01 = (fromZ >= kDoor01MinZ + margin && fromZ <= kDoor01MaxZ - margin && fabsf(fromX - 3.5f) <= margin + 0.35f);
   const bool inDoor12 = (fromX >= kDoor12MinX + margin && fromX <= kDoor12MaxX - margin && fabsf(fromZ - 2.2f) <= margin + 0.35f);
   if (inDoor01)
   {
      toZ = clamp(toZ, kDoor01MinZ + margin, kDoor01MaxZ - margin);
      if (IsWalkable(toX, toZ, margin))
         return;
   }
   if (inDoor12)
   {
      toX = clamp(toX, kDoor12MinX + margin, kDoor12MaxX - margin);
      if (IsWalkable(toX, toZ, margin))
         return;
   }
   const RoomBounds& r = kRooms[GetSubRoomAt(fromX, fromZ)];
   const float clampedX = clamp(toX, r.minX + margin, r.maxX - margin);
   const float clampedZ = clamp(toZ, r.minZ + margin, r.maxZ - margin);
   // Don't snap the player violently sideways if they're leaning; only apply the slide along the free axis
   toX = (toX < r.minX + margin || toX > r.maxX - margin) ? ((clampedX - fromX) * (toX - fromX) > 0.f ? clampedX : fromX) : toX;
   toZ = (toZ < r.minZ + margin || toZ > r.maxZ - margin) ? ((clampedZ - fromZ) * (toZ - fromZ) > 0.f ? clampedZ : fromZ) : toZ;
}

void ArcadeEnvironment::Release()
{
   m_floorMesh = nullptr;
   m_wallMesh = nullptr;
   m_neonMesh = nullptr;
   m_posterMesh = nullptr;
   m_teleportMesh = nullptr;
   m_pointerMesh = nullptr;
   for (BillboardSlot& slot : m_billboardSlots)
   {
      slot.key.clear();
      slot.tex = nullptr;
      slot.mesh = nullptr;
   }
   m_builtForDevice = nullptr;
}

std::vector<std::shared_ptr<BaseTexture>> ArcadeEnvironment::GetTextures() const
{
   std::vector<std::shared_ptr<BaseTexture>> textures { m_carpetTex, m_wallTex, m_neonTex, m_posterAtlasTex };
   for (const BillboardSlot& slot : m_billboardSlots)
      textures.push_back(slot.tex);
   return textures;
}

void ArcadeEnvironment::BuildTextures()
{
   // 1. Glow-in-the-dark retro neon arcade carpet (512x512 seamless)
   if (!m_carpetTex)
   {
      constexpr int W = 512, H = 512;
      vector<uint32_t> px(static_cast<size_t>(W) * H);
      uint32_t rng = 0x5A17C0DEu;
      auto nextRand = [&]()
      {
         rng ^= rng << 13;
         rng ^= rng >> 17;
         rng ^= rng << 5;
         return static_cast<float>(rng & 0xFFFFu) / 65535.f;
      };
      // Deep midnight indigo-black carpet base with subtle textile weave
      for (int y = 0; y < H; y++)
      {
         for (int x = 0; x < W; x++)
         {
            const int grain = static_cast<int>((nextRand() - 0.5f) * 8.f);
            const int weave = ((x ^ y) & 2) ? 3 : 0;
            px[static_cast<size_t>(y) * W + x] = PackRGBA(12 + weave + grain, 9 + weave + grain, 26 + weave + grain);
         }
      }
      // Subtle dark purple/blue geometric grid dots
      for (int gy = 32; gy < H; gy += 64)
         for (int gx = 32; gx < W; gx += 64)
            DrawGlowDisc(px, W, H, static_cast<float>(gx), static_cast<float>(gy), 2.5f, 80, 40, 175, 5.f);

      // Neon rings (cyan, magenta, violet)
      DrawGlowRing(px, W, H, 110.f, 120.f, 26.f, 3.2f, 0, 235, 255);
      DrawGlowRing(px, W, H, 370.f, 340.f, 30.f, 3.2f, 255, 35, 185);
      DrawGlowRing(px, W, H, 260.f, 85.f, 18.f, 2.5f, 180, 75, 255);
      DrawGlowRing(px, W, H, 85.f, 410.f, 20.f, 2.5f, 255, 210, 30);

      // Retro neon squiggles / zigzags
      DrawGlowLine(px, W, H, 200.f, 210.f, 230.f, 180.f, 2.8f, 255, 40, 190);
      DrawGlowLine(px, W, H, 230.f, 180.f, 260.f, 215.f, 2.8f, 255, 40, 190);
      DrawGlowLine(px, W, H, 260.f, 215.f, 290.f, 185.f, 2.8f, 255, 40, 190);

      DrawGlowLine(px, W, H, 390.f, 110.f, 430.f, 130.f, 2.5f, 0, 240, 255);
      DrawGlowLine(px, W, H, 430.f, 130.f, 405.f, 165.f, 2.5f, 0, 240, 255);

      DrawGlowLine(px, W, H, 160.f, 355.f, 205.f, 335.f, 2.5f, 255, 215, 25);
      DrawGlowLine(px, W, H, 205.f, 335.f, 185.f, 385.f, 2.5f, 255, 215, 25);
      DrawGlowLine(px, W, H, 185.f, 385.f, 160.f, 355.f, 2.5f, 255, 215, 25);

      // Scattered neon arcade confetti & stars
      const int colors[4][3] = { { 0, 245, 255 }, { 255, 40, 195 }, { 255, 220, 35 }, { 145, 85, 255 } };
      for (int i = 0; i < 42; i++)
      {
         const float cx = nextRand() * W, cy = nextRand() * H;
         const int* c = colors[i % 4];
         DrawGlowDisc(px, W, H, cx, cy, 2.2f + nextRand() * 3.5f, c[0], c[1], c[2], 6.f);
      }

      BaseTexture::Update(m_carpetTex, W, H, BaseTexture::SRGBA, px.data());
      if (m_carpetTex)
         m_carpetTex->SetIsOpaque(true);
   }

   // 2. Solid matte black arcade walls & ceiling (no stripes)
   if (!m_wallTex)
   {
      constexpr int W = 16, H = 16;
      vector<uint32_t> px(static_cast<size_t>(W) * H, PackRGBA(6, 6, 8));
      BaseTexture::Update(m_wallTex, W, H, BaseTexture::SRGBA, px.data());
      if (m_wallTex)
         m_wallTex->SetIsOpaque(true);
   }

   // 3. Neon trim palette (64x16: top rows y<13 = 4 neon bands cyan/magenta/gold/green; bottom rows y>=13 = Quest controller hardware colors)
   if (!m_neonTex)
   {
      constexpr int W = 64, H = 16;
      vector<uint32_t> px(static_cast<size_t>(W) * H);
      const uint32_t neonCols[4] = {
         PackRGBA(0, 235, 255),   // Band 0 (u=0.125, v=0.25): Electric Cyan
         PackRGBA(255, 35, 190),  // Band 1 (u=0.375, v=0.25): Hot Magenta
         PackRGBA(255, 190, 25),  // Band 2 (u=0.625, v=0.25): Arcade Gold
         PackRGBA(60, 255, 140)   // Band 3 (u=0.875, v=0.25): Emerald Green
      };
      const uint32_t ctrlCols[4] = {
         PackRGBA(145, 150, 160), // Band 0 (u=0.125, v=0.92): Quest Touch Plus off-white shell
         PackRGBA(22, 25, 32),    // Band 1 (u=0.375, v=0.92): Dark charcoal faceplate & handle accent
         PackRGBA(55, 60, 72),    // Band 2 (u=0.625, v=0.92): Mid-slate thumbstick / trigger / grip
         PackRGBA(195, 202, 212)  // Band 3 (u=0.875, v=0.92): Light silver button cap
      };
      for (int y = 0; y < H; y++)
         for (int x = 0; x < W; x++)
            px[static_cast<size_t>(y) * W + x] = (y >= 13 ? ctrlCols : neonCols)[clamp(x / 16, 0, 3)];
      BaseTexture::Update(m_neonTex, W, H, BaseTexture::SRGBA, px.data());
      if (m_neonTex)
         m_neonTex->SetIsOpaque(true);
   }

   // 4. 2x2 Retro Neon Arcade Wall Poster Atlas (512x512, 4 posters of 256x256)
   if (!m_posterAtlasTex)
   {
      constexpr int W = 512, H = 512;
      vector<uint32_t> px(static_cast<size_t>(W) * H, PackRGBA(12, 10, 22));

      auto fillPoster = [&](const int qx, const int qy, auto&& fn)
      {
         const int x0 = qx * 256, y0 = qy * 256;
         for (int y = 0; y < 256; y++)
         {
            for (int x = 0; x < 256; x++)
            {
               // Dark wood/metal frame border
               if (x < 8 || x >= 248 || y < 8 || y >= 248)
               {
                  px[static_cast<size_t>(y0 + y) * W + (x0 + x)] = PackRGBA(28, 24, 40);
                  continue;
               }
               // Inner glowing frame line
               if (x == 9 || x == 246 || y == 9 || y == 246)
               {
                  px[static_cast<size_t>(y0 + y) * W + (x0 + x)] = (qx == 0 && qy == 0) ? PackRGBA(0, 240, 255)
                     : (qx == 1 && qy == 0) ? PackRGBA(255, 45, 190)
                     : (qx == 0 && qy == 1) ? PackRGBA(255, 195, 30)
                                            : PackRGBA(80, 255, 160);
                  continue;
               }
               px[static_cast<size_t>(y0 + y) * W + (x0 + x)] = fn(x, y);
            }
         }
      };

      // Poster 0 (0,0): Synthwave Sunset + Perspective Grid
      fillPoster(0, 0, [](const int x, const int y)
      {
         const float u = static_cast<float>(x) / 256.f;
         const float v = static_cast<float>(y) / 256.f;
         if (v < 0.58f)
         {
            // Sky gradient + striped neon sun
            const float dx = u - 0.5f, dy = v - 0.36f;
            const float d = sqrtf(dx * dx + dy * dy);
            if (d < 0.22f && !(v > 0.38f && (y % 9) < 3))
            {
               const float t = clamp((v - 0.14f) / 0.44f, 0.f, 1.f);
               return PackRGBA(255, static_cast<int>(220 * (1.f - t) + 35 * t), static_cast<int>(40 * (1.f - t) + 160 * t));
            }
            return PackRGBA(static_cast<int>(35 + 45 * v), static_cast<int>(10 + 18 * v), static_cast<int>(65 + 60 * v));
         }
         // Cyan perspective grid floor
         const float depth = (v - 0.56f) / 0.44f;
         const float gx = fabsf(fmodf((u - 0.5f) / max(depth, 0.08f) * 2.5f + 20.f, 1.f) - 0.5f);
         const float gy = fabsf(fmodf(1.f / max(depth, 0.08f) * 0.45f, 1.f) - 0.5f);
         if (gx > 0.45f || gy > 0.45f)
            return PackRGBA(0, 235, 255);
         return PackRGBA(16, 10, 34);
      });

      // Poster 1 (1,0): Neon Multiball Rings
      fillPoster(1, 0, [](const int x, const int y)
      {
         const float u = static_cast<float>(x) / 256.f - 0.5f;
         const float v = static_cast<float>(y) / 256.f - 0.5f;
         const float r = sqrtf(u * u + v * v);
         const float ring = fabsf(fmodf(r * 9.f, 1.f) - 0.5f);
         if (ring > 0.43f && r < 0.42f)
            return PackRGBA(255, 35, 195);
         // 3 glowing chrome pinballs
         const float b1 = hypotf(u + 0.14f, v + 0.08f);
         const float b2 = hypotf(u - 0.14f, v + 0.08f);
         const float b3 = hypotf(u, v - 0.15f);
         const float b = min(b1, min(b2, b3));
         if (b < 0.095f)
         {
            const float shade = clamp(1.f - b / 0.095f, 0.f, 1.f);
            return PackRGBA(static_cast<int>(130 + 125 * shade), static_cast<int>(210 + 45 * shade), 255);
         }
         return PackRGBA(15, 12, 36);
      });

      // Poster 2 (0,1): Cosmic Pinball / Saturn Planet
      fillPoster(0, 1, [](const int x, const int y)
      {
         const float u = static_cast<float>(x) / 256.f - 0.5f;
         const float v = static_cast<float>(y) / 256.f - 0.5f;
         // Tilted ring
         const float rx = u * 0.86f + v * 0.5f;
         const float ry = (-u * 0.5f + v * 0.86f) * 3.2f;
         const float rd = hypotf(rx, ry);
         if (rd > 0.24f && rd < 0.36f && (v > 0.f || hypotf(u, v) > 0.18f))
            return PackRGBA(255, 200, 40);
         const float d = hypotf(u, v);
         if (d < 0.18f)
         {
            const float stripe = sinf(v * 45.f) * 0.5f + 0.5f;
            return PackRGBA(static_cast<int>(160 + 85 * stripe), static_cast<int>(40 + 70 * stripe), static_cast<int>(210 - 60 * stripe));
         }
         const uint32_t h = static_cast<uint32_t>(x * 73856093 ^ y * 19349663);
         if ((h & 0x3FFu) == 0)
            return PackRGBA(240, 245, 255);
         return PackRGBA(10, 12, 28);
      });

      // Poster 3 (1,1): Laser Flippers Emblem
      fillPoster(1, 1, [](const int x, const int y)
      {
         const float u = static_cast<float>(x) / 256.f - 0.5f;
         const float v = static_cast<float>(y) / 256.f - 0.5f;
         // Diamond neon frame
         const float diamond = fabsf(u) + fabsf(v);
         if (fabsf(diamond - 0.36f) < 0.018f)
            return PackRGBA(70, 255, 165);
         // 3 pop bumpers at top
         const float p1 = hypotf(u, v + 0.16f);
         const float p2 = hypotf(u - 0.13f, v + 0.02f);
         const float p3 = hypotf(u + 0.13f, v + 0.02f);
         if (min(p1, min(p2, p3)) < 0.06f)
            return PackRGBA(255, 80, 160);
         // Twin glowing flippers at bottom
         const bool leftFlip = (u > -0.22f && u < -0.02f && fabsf(v - (0.14f + (u + 0.22f) * 0.45f)) < 0.024f);
         const bool rightFlip = (u > 0.02f && u < 0.22f && fabsf(v - (0.14f + (0.22f - u) * 0.45f)) < 0.024f);
         if (leftFlip || rightFlip)
            return PackRGBA(255, 220, 45);
         return PackRGBA(12, 20, 30);
      });

      BaseTexture::Update(m_posterAtlasTex, W, H, BaseTexture::SRGBA, px.data());
      if (m_posterAtlasTex)
         m_posterAtlasTex->SetIsOpaque(true);
   }
}

void ArcadeEnvironment::BuildMeshes(Renderer* const renderer)
{
   RenderDevice* const rd = renderer->m_renderDevice;
   MeshBuilder floorMb, wallMb, neonMb, posterMb;
   constexpr float H = CeilingHeight;

   // Helper to add a wall segment with UVs tiled every 2.0m
   auto addWall = [&](const float x0, const float z0, const float x1, const float z1, const float y0, const float y1, const Vertex3Ds& n)
   {
      const float len = hypotf(x1 - x0, z1 - z0);
      wallMb.AddQuad({ x0, y0, z0 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z0 }, n, 0.f, y0 / 2.f, len / 2.f, y1 / 2.f);
   };

   // Helper to add a glowing neon strip along a wall (band 0=cyan, 1=magenta, 2=gold)
   auto addNeonStrip = [&](const float x0, const float z0, const float x1, const float z1, const float y0, const float y1, const Vertex3Ds& n, const int band)
   {
      const float u = (static_cast<float>(band) + 0.5f) * 0.25f;
      const float eps = 0.008f;
      neonMb.AddQuad(
         { x0 + n.x * eps, y0, z0 + n.z * eps },
         { x1 + n.x * eps, y0, z1 + n.z * eps },
         { x1 + n.x * eps, y1, z1 + n.z * eps },
         { x0 + n.x * eps, y1, z0 + n.z * eps },
         n, u, 0.25f, u, 0.75f);
   };

   // Helper to mount a poster (1.0m wide x 1.35m tall, centered at y=1.65m) on a wall
   auto addPoster = [&](const float cx, const float cz, const float tx, const float tz, const Vertex3Ds& n, const int posterIdx)
   {
      const float hw = 0.52f, hh = 0.68f, cy = 1.65f, eps = 0.012f;
      const int qx = posterIdx & 1, qy = (posterIdx >> 1) & 1;
      const float u0 = qx * 0.5f, u1 = u0 + 0.5f, v0 = qy * 0.5f, v1 = v0 + 0.5f;
      posterMb.AddQuad(
         { cx - tx * hw + n.x * eps, cy - hh, cz - tz * hw + n.z * eps },
         { cx + tx * hw + n.x * eps, cy - hh, cz + tz * hw + n.z * eps },
         { cx + tx * hw + n.x * eps, cy + hh, cz + tz * hw + n.z * eps },
         { cx - tx * hw + n.x * eps, cy + hh, cz - tz * hw + n.z * eps },
         n, u0, v1, u1, v0);
   };

   // Floors & ceilings for all 3 sub-rooms
   for (int i = 0; i < NumSubRooms; i++)
   {
      const RoomBounds& r = kRooms[i];
      const float tile = 1.25f; // meters per carpet repeat
      floorMb.AddQuad(
         { r.minX, 0.f, r.minZ }, { r.maxX, 0.f, r.minZ }, { r.maxX, 0.f, r.maxZ }, { r.minX, 0.f, r.maxZ },
         { 0.f, 1.f, 0.f }, r.minX / tile, r.minZ / tile, r.maxX / tile, r.maxZ / tile);
      // Dark ceiling
      wallMb.AddQuad(
         { r.minX, H, r.maxZ }, { r.maxX, H, r.maxZ }, { r.maxX, H, r.minZ }, { r.minX, H, r.minZ },
         { 0.f, -1.f, 0.f }, 0.f, 0.f, (r.maxX - r.minX) / 2.f, (r.maxZ - r.minZ) / 2.f);
   }

   // ---- Room 0 Walls (X in [-3.5, 3.5], Z in [-3.8, 2.2], Cyan band 0) ----
   // North wall (Z = -3.8)
   addWall(-3.5f, -3.8f, 3.5f, -3.8f, 0.f, H, { 0.f, 0.f, 1.f });
   addNeonStrip(-3.5f, -3.8f, 3.5f, -3.8f, 0.06f, 0.11f, { 0.f, 0.f, 1.f }, 0);
   addNeonStrip(-3.5f, -3.8f, 3.5f, -3.8f, H - 0.12f, H - 0.07f, { 0.f, 0.f, 1.f }, 0);
   // South wall (Z = +2.2)
   addWall(3.5f, 2.2f, -3.5f, 2.2f, 0.f, H, { 0.f, 0.f, -1.f });
   addNeonStrip(3.5f, 2.2f, -3.5f, 2.2f, 0.06f, 0.11f, { 0.f, 0.f, -1.f }, 0);
   addNeonStrip(3.5f, 2.2f, -3.5f, 2.2f, H - 0.12f, H - 0.07f, { 0.f, 0.f, -1.f }, 0);
   // West wall (X = -3.5)
   addWall(-3.5f, 2.2f, -3.5f, -3.8f, 0.f, H, { 1.f, 0.f, 0.f });
   addNeonStrip(-3.5f, 2.2f, -3.5f, -3.8f, 0.06f, 0.11f, { 1.f, 0.f, 0.f }, 0);
   addNeonStrip(-3.5f, 2.2f, -3.5f, -3.8f, H - 0.12f, H - 0.07f, { 1.f, 0.f, 0.f }, 0);
   // Helper to add a solid 3D wall box (gives walls real architectural thickness, doorway jambs, and lintels)
   auto addWallBox = [&](const float x0, const float x1, const float z0, const float z1, const float y0, const float y1)
   {
      const float dx = x1 - x0, dz = z1 - z0;
      // Front (-Z) and Back (+Z) faces
      wallMb.AddQuad({ x0, y0, z0 }, { x1, y0, z0 }, { x1, y1, z0 }, { x0, y1, z0 }, { 0.f, 0.f, -1.f }, 0.f, y0 / 2.f, dx / 2.f, y1 / 2.f);
      wallMb.AddQuad({ x1, y0, z1 }, { x0, y0, z1 }, { x0, y1, z1 }, { x1, y1, z1 }, { 0.f, 0.f,  1.f }, 0.f, y0 / 2.f, dx / 2.f, y1 / 2.f);
      // West (-X) and East (+X) faces
      wallMb.AddQuad({ x0, y0, z1 }, { x0, y0, z0 }, { x0, y1, z0 }, { x0, y1, z1 }, { -1.f, 0.f, 0.f }, 0.f, y0 / 2.f, dz / 2.f, y1 / 2.f);
      wallMb.AddQuad({ x1, y0, z0 }, { x1, y0, z1 }, { x1, y1, z1 }, { x1, y1, z0 }, {  1.f, 0.f, 0.f }, 0.f, y0 / 2.f, dz / 2.f, y1 / 2.f);
      // Bottom underside (visible on doorway lintels!)
      if (y0 > 0.01f)
         wallMb.AddQuad({ x0, y0, z1 }, { x1, y0, z1 }, { x1, y0, z0 }, { x0, y0, z0 }, { 0.f, -1.f, 0.f }, 0.f, 0.f, dx / 2.f, dz / 2.f);
   };
   constexpr float kHalfT = 0.12f; // 24 cm thick interior partition walls

   // East partition wall between Room 0 and Room 1 (centered at X = +3.5, thickness 24 cm) with doorway Z in [-2.6, -0.8]
   addWallBox(3.5f - kHalfT, 3.5f + kHalfT, -3.8f, kDoor01MinZ, 0.f, H);
   addWallBox(3.5f - kHalfT, 3.5f + kHalfT, kDoor01MaxZ, 2.2f, 0.f, H);
   addWallBox(3.5f - kHalfT, 3.5f + kHalfT, kDoor01MinZ, kDoor01MaxZ, kDoorHeight, H);
   // Neon doorway arches on BOTH sides of the 24cm thick partition (Room 0 side + Room 1 side)
   addNeonStrip(3.5f - kHalfT, kDoor01MinZ, 3.5f - kHalfT, kDoor01MaxZ, kDoorHeight, kDoorHeight + 0.05f, { -1.f, 0.f, 0.f }, 1);
   addNeonStrip(3.5f - kHalfT, kDoor01MinZ - 0.05f, 3.5f - kHalfT, kDoor01MinZ, 0.f, kDoorHeight, { -1.f, 0.f, 0.f }, 1);
   addNeonStrip(3.5f - kHalfT, kDoor01MaxZ, 3.5f - kHalfT, kDoor01MaxZ + 0.05f, 0.f, kDoorHeight, { -1.f, 0.f, 0.f }, 1);
   addNeonStrip(3.5f + kHalfT, kDoor01MaxZ, 3.5f + kHalfT, kDoor01MinZ, kDoorHeight, kDoorHeight + 0.05f, { 1.f, 0.f, 0.f }, 0);
   addNeonStrip(3.5f + kHalfT, kDoor01MinZ, 3.5f + kHalfT, kDoor01MinZ - 0.05f, 0.f, kDoorHeight, { 1.f, 0.f, 0.f }, 0);
   addNeonStrip(3.5f + kHalfT, kDoor01MaxZ + 0.05f, 3.5f + kHalfT, kDoor01MaxZ, 0.f, kDoorHeight, { 1.f, 0.f, 0.f }, 0);
   // Floor & ceiling neon trim along both faces of partition
   addNeonStrip(3.5f - kHalfT, -3.8f, 3.5f - kHalfT, kDoor01MinZ, 0.06f, 0.11f, { -1.f, 0.f, 0.f }, 0);
   addNeonStrip(3.5f - kHalfT, kDoor01MaxZ, 3.5f - kHalfT, 2.2f, 0.06f, 0.11f, { -1.f, 0.f, 0.f }, 0);
   addNeonStrip(3.5f + kHalfT, kDoor01MinZ, 3.5f + kHalfT, -3.8f, 0.06f, 0.11f, { 1.f, 0.f, 0.f }, 1);
   addNeonStrip(3.5f + kHalfT, 2.2f, 3.5f + kHalfT, kDoor01MaxZ, 0.06f, 0.11f, { 1.f, 0.f, 0.f }, 1);

   // Room 0 posters
   addPoster(-1.6f, -3.8f, 1.f, 0.f, { 0.f, 0.f, 1.f }, 0);
   addPoster( 1.6f, -3.8f, 1.f, 0.f, { 0.f, 0.f, 1.f }, 1);
   addPoster(-3.5f, -0.8f, 0.f, -1.f, { 1.f, 0.f, 0.f }, 2);
   addPoster( 0.0f,  2.2f, -1.f, 0.f, { 0.f, 0.f, -1.f }, 3);

   // ---- Room 1 Walls (X in [3.5, 9.5], Z in [-3.8, 2.2], Magenta band 1) ----
   // North wall (Z = -3.8)
   addWall(3.5f, -3.8f, 9.5f, -3.8f, 0.f, H, { 0.f, 0.f, 1.f });
   addNeonStrip(3.5f, -3.8f, 9.5f, -3.8f, 0.06f, 0.11f, { 0.f, 0.f, 1.f }, 1);
   addNeonStrip(3.5f, -3.8f, 9.5f, -3.8f, H - 0.12f, H - 0.07f, { 0.f, 0.f, 1.f }, 1);
   // East wall (X = +9.5)
   addWall(9.5f, -3.8f, 9.5f, 2.2f, 0.f, H, { -1.f, 0.f, 0.f });
   addNeonStrip(9.5f, -3.8f, 9.5f, 2.2f, 0.06f, 0.11f, { -1.f, 0.f, 0.f }, 1);
   addNeonStrip(9.5f, -3.8f, 9.5f, 2.2f, H - 0.12f, H - 0.07f, { -1.f, 0.f, 0.f }, 1);
   // South partition wall between Room 1 and Room 2 (centered at Z = +2.2, thickness 24 cm) with doorway X in [6.2, 8.0]
   addWallBox(3.5f, kDoor12MinX, 2.2f - kHalfT, 2.2f + kHalfT, 0.f, H);
   addWallBox(kDoor12MaxX, 9.5f, 2.2f - kHalfT, 2.2f + kHalfT, 0.f, H);
   addWallBox(kDoor12MinX, kDoor12MaxX, 2.2f - kHalfT, 2.2f + kHalfT, kDoorHeight, H);
   // Neon doorway arches on BOTH sides of the 24cm thick partition (Room 1 side + Room 2 side)
   addNeonStrip(kDoor12MaxX, 2.2f - kHalfT, kDoor12MinX, 2.2f - kHalfT, kDoorHeight, kDoorHeight + 0.05f, { 0.f, 0.f, -1.f }, 2);
   addNeonStrip(kDoor12MinX, 2.2f - kHalfT, kDoor12MinX - 0.05f, 2.2f - kHalfT, 0.f, kDoorHeight, { 0.f, 0.f, -1.f }, 2);
   addNeonStrip(kDoor12MaxX + 0.05f, 2.2f - kHalfT, kDoor12MaxX, 2.2f - kHalfT, 0.f, kDoorHeight, { 0.f, 0.f, -1.f }, 2);
   addNeonStrip(kDoor12MinX, 2.2f + kHalfT, kDoor12MaxX, 2.2f + kHalfT, kDoorHeight, kDoorHeight + 0.05f, { 0.f, 0.f, 1.f }, 1);
   addNeonStrip(kDoor12MinX - 0.05f, 2.2f + kHalfT, kDoor12MinX, 2.2f + kHalfT, 0.f, kDoorHeight, { 0.f, 0.f, 1.f }, 1);
   addNeonStrip(kDoor12MaxX, 2.2f + kHalfT, kDoor12MaxX + 0.05f, 2.2f + kHalfT, 0.f, kDoorHeight, { 0.f, 0.f, 1.f }, 1);
   // Floor trim along both faces of partition
   addNeonStrip(kDoor12MinX, 2.2f - kHalfT, 3.5f, 2.2f - kHalfT, 0.06f, 0.11f, { 0.f, 0.f, -1.f }, 1);
   addNeonStrip(9.5f, 2.2f - kHalfT, kDoor12MaxX, 2.2f - kHalfT, 0.06f, 0.11f, { 0.f, 0.f, -1.f }, 1);
   addNeonStrip(3.5f, 2.2f + kHalfT, kDoor12MinX, 2.2f + kHalfT, 0.06f, 0.11f, { 0.f, 0.f, 1.f }, 2);
   addNeonStrip(kDoor12MaxX, 2.2f + kHalfT, 9.5f, 2.2f + kHalfT, 0.06f, 0.11f, { 0.f, 0.f, 1.f }, 2);

   // Room 1 posters
   addPoster(6.5f, -3.8f, 1.f, 0.f, { 0.f, 0.f, 1.f }, 2);
   addPoster(9.5f, -0.8f, 0.f, 1.f, { -1.f, 0.f, 0.f }, 0);

   // ---- Room 2 Walls (X in [3.5, 9.5], Z in [2.2, 8.2], Gold band 2) ----
   // East wall (X = +9.5)
   addWall(9.5f, 2.2f, 9.5f, 8.2f, 0.f, H, { -1.f, 0.f, 0.f });
   addNeonStrip(9.5f, 2.2f, 9.5f, 8.2f, 0.06f, 0.11f, { -1.f, 0.f, 0.f }, 2);
   addNeonStrip(9.5f, 2.2f, 9.5f, 8.2f, H - 0.12f, H - 0.07f, { -1.f, 0.f, 0.f }, 2);
   // South wall (Z = +8.2)
   addWall(9.5f, 8.2f, 3.5f, 8.2f, 0.f, H, { 0.f, 0.f, -1.f });
   addNeonStrip(9.5f, 8.2f, 3.5f, 8.2f, 0.06f, 0.11f, { 0.f, 0.f, -1.f }, 2);
   addNeonStrip(9.5f, 8.2f, 3.5f, 8.2f, H - 0.12f, H - 0.07f, { 0.f, 0.f, -1.f }, 2);
   // West wall (X = +3.5)
   addWall(3.5f, 8.2f, 3.5f, 2.2f, 0.f, H, { 1.f, 0.f, 0.f });
   addNeonStrip(3.5f, 8.2f, 3.5f, 2.2f, 0.06f, 0.11f, { 1.f, 0.f, 0.f }, 2);
   addNeonStrip(3.5f, 8.2f, 3.5f, 2.2f, H - 0.12f, H - 0.07f, { 1.f, 0.f, 0.f }, 2);

   // Room 2 posters
   addPoster(6.5f, 8.2f, -1.f, 0.f, { 0.f, 0.f, -1.f }, 3);
   addPoster(3.5f, 5.2f, 0.f, -1.f, { 1.f, 0.f, 0.f }, 1);

   m_floorMesh = floorMb.Build(rd, "Arcade.Floor"s);
   m_wallMesh = wallMb.Build(rd, "Arcade.Walls"s);
   m_neonMesh = neonMb.Build(rd, "Arcade.Neon"s);
   m_posterMesh = posterMb.Build(rd, "Arcade.Posters"s);
   m_builtForDevice = rd;
}

void ArcadeEnvironment::EnsureResources(Renderer* const renderer)
{
   BuildTextures();
   if (m_builtForDevice != renderer->m_renderDevice || !m_floorMesh)
      BuildMeshes(renderer);
}

void ArcadeEnvironment::Render(Renderer* const renderer, const float floorHeightCm)
{
   EnsureResources(renderer);
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;

   renderer->SetTrackingReference();
   const Matrix3D world = Matrix3D::MatrixScale(1.f / VPUToMeters)
      * Matrix3D::MatrixTranslate(0.f, 0.01f * floorHeightCm / VPUToMeters, 0.f);
   renderer->UpdateBasicShaderMatrix(world);

   rd->m_hologramLamps = nullptr;
   rd->m_hologramEnvironment = nullptr;
   rd->m_hologramRadiance = nullptr;
   rd->ResetRenderState();
   rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
   rd->SetRenderState(RenderState::ZENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_FALSE);

   shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
   static constexpr Vertex3Ds origin { 0.f, 0.f, 0.f };

   // 1. Glow-in-the-dark carpet
   if (m_floorMesh && m_carpetTex)
   {
      shader->SetVector(ShaderUniform::staticColor_Alpha, 0.72f, 0.72f, 0.80f, 1.f);
      shader->SetTexture(ShaderUniform::tex_base_color, m_carpetTex.get(), false, SamplerFilter::SF_ANISOTROPIC, SamplerAddressMode::SA_REPEAT, SamplerAddressMode::SA_REPEAT);
      rd->DrawMesh(shader, false, origin, -20000.f, m_floorMesh, RenderDevice::TRIANGLELIST, 0, m_floorMesh->m_ib->m_count);
   }
   // 2. Dark arcade walls & ceiling
   if (m_wallMesh && m_wallTex)
   {
      shader->SetVector(ShaderUniform::staticColor_Alpha, 0.65f, 0.65f, 0.72f, 1.f);
      shader->SetTexture(ShaderUniform::tex_base_color, m_wallTex.get(), false, SamplerFilter::SF_TRILINEAR, SamplerAddressMode::SA_REPEAT, SamplerAddressMode::SA_REPEAT);
      rd->DrawMesh(shader, false, origin, -19990.f, m_wallMesh, RenderDevice::TRIANGLELIST, 0, m_wallMesh->m_ib->m_count);
   }
   // 3. Glowing neon trim strips & doorway arches
   if (m_neonMesh && m_neonTex)
   {
      shader->SetVector(ShaderUniform::staticColor_Alpha, 1.8f, 1.8f, 1.8f, 1.f);
      shader->SetTexture(ShaderUniform::tex_base_color, m_neonTex.get(), false, SamplerFilter::SF_BILINEAR, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
      rd->DrawMesh(shader, false, origin, -19980.f, m_neonMesh, RenderDevice::TRIANGLELIST, 0, m_neonMesh->m_ib->m_count);
   }
   // 4. Framed retro arcade posters
   if (m_posterMesh && m_posterAtlasTex)
   {
      shader->SetVector(ShaderUniform::staticColor_Alpha, 1.15f, 1.15f, 1.15f, 1.f);
      shader->SetTexture(ShaderUniform::tex_base_color, m_posterAtlasTex.get(), false, SamplerFilter::SF_ANISOTROPIC, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
      rd->DrawMesh(shader, false, origin, -19970.f, m_posterMesh, RenderDevice::TRIANGLELIST, 0, m_posterMesh->m_ib->m_count);
   }
}

void ArcadeEnvironment::RenderTeleportArc(Renderer* const renderer, const Vertex3Ds& origin, const Vertex3Ds& target, const float facingYawRad, const bool valid, const float floorHeightCm,
   const std::vector<PlaySpot>& playSpots)
{
   EnsureResources(renderer);
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;

   MeshBuilder mb;
   const float floorY = 0.01f * floorHeightCm + 0.025f;
   const float bandU = valid ? 0.125f : 0.375f; // Cyan when valid, magenta when invalid
   const float arrowU = valid ? 0.625f : 0.375f; // Bright gold orientation arrow when valid

   // Render subtle Play Spot floor pads in front of each visible pinball table
   // (hide the pad currently targeted by the teleport ring so there aren't two overlapping arrows)
   for (const PlaySpot& spot : playSpots)
   {
      if (valid && hypotf(spot.x - target.x, spot.z - target.z) < 0.15f)
         continue;
      const float padY = floorY - 0.004f;
      constexpr int padSegs = 20;
      constexpr float pIn = 0.21f, pOut = 0.26f;
      for (int i = 0; i < padSegs; i++)
      {
         const float a0 = static_cast<float>(i) / padSegs * (2.f * 3.14159265f);
         const float a1 = static_cast<float>(i + 1) / padSegs * (2.f * 3.14159265f);
         const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
         mb.AddQuad(
            { spot.x + c0 * pIn, padY, spot.z + s0 * pIn },
            { spot.x + c0 * pOut, padY, spot.z + s0 * pOut },
            { spot.x + c1 * pOut, padY, spot.z + s1 * pOut },
            { spot.x + c1 * pIn, padY, spot.z + s1 * pIn },
            { 0.f, 1.f, 0.f }, 0.125f, 0.25f, 0.125f, 0.75f);
      }
      // Small forward chevron inside the pad pointing toward the table
      const float sfx = -sinf(spot.facingYawRad), sfz = -cosf(spot.facingYawRad);
      const float srx = -sfz, srz = sfx;
      mb.AddQuad(
         { spot.x + sfx * 0.02f - srx * 0.10f, padY + 0.002f, spot.z + sfz * 0.02f - srz * 0.10f },
         { spot.x + sfx * 0.02f + srx * 0.10f, padY + 0.002f, spot.z + sfz * 0.02f + srz * 0.10f },
         { spot.x + sfx * 0.18f, padY + 0.002f, spot.z + sfz * 0.18f },
         { spot.x + sfx * 0.18f, padY + 0.002f, spot.z + sfz * 0.18f },
         { 0.f, 1.f, 0.f }, 0.625f, 0.25f, 0.625f, 0.75f);
   }

   // Parabolic ribbon arc from controller origin to target point
   constexpr int segments = 16;
   constexpr float halfW = 0.016f;
   const float dx = target.x - origin.x, dz = target.z - origin.z;
   const float horiz = max(hypotf(dx, dz), 0.001f);
   const float px = -dz / horiz * halfW, pz = dx / horiz * halfW;
   const float peakY = max(origin.y, floorY) + min(0.85f, horiz * 0.25f);

   auto arcPt = [&](const float t) -> Vertex3Ds
   {
      const float x = origin.x + dx * t;
      const float z = origin.z + dz * t;
      const float y = (1.f - t) * (1.f - t) * origin.y + 2.f * (1.f - t) * t * peakY + t * t * floorY;
      return { x, y, z };
   };
   for (int i = 0; i < segments; i++)
   {
      const Vertex3Ds a = arcPt(static_cast<float>(i) / segments);
      const Vertex3Ds b = arcPt(static_cast<float>(i + 1) / segments);
      mb.AddQuad(
         { a.x - px, a.y, a.z - pz }, { a.x + px, a.y, a.z + pz },
         { b.x + px, b.y, b.z + pz }, { b.x - px, b.y, b.z - pz },
         { 0.f, 1.f, 0.f }, bandU, 0.25f, bandU, 0.75f);
   }
   // Landing ring on the floor
   constexpr int ringSegs = 24;
   constexpr float rIn = 0.24f, rOut = 0.31f;
   for (int i = 0; i < ringSegs; i++)
   {
      const float a0 = static_cast<float>(i) / ringSegs * (2.f * 3.14159265f);
      const float a1 = static_cast<float>(i + 1) / ringSegs * (2.f * 3.14159265f);
      const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
      mb.AddQuad(
         { target.x + c0 * rIn, floorY, target.z + s0 * rIn },
         { target.x + c0 * rOut, floorY, target.z + s0 * rOut },
         { target.x + c1 * rOut, floorY, target.z + s1 * rOut },
         { target.x + c1 * rIn, floorY, target.z + s1 * rIn },
         { 0.f, 1.f, 0.f }, bandU, 0.25f, bandU, 0.75f);
   }
   // Orientation arrow pointing in facing direction (-sin(facingYawRad), 0, -cos(facingYawRad))
   const float fx = -sinf(facingYawRad), fz = -cosf(facingYawRad);
   const float rx = -fz, rz = fx; // Right perpendicular
   const float arrowY = floorY + 0.008f;
   // Arrow shaft
   const float sBack = -0.14f, sFront = 0.20f, sHalfW = 0.045f;
   mb.AddQuad(
      { target.x + fx * sBack - rx * sHalfW, arrowY, target.z + fz * sBack - rz * sHalfW },
      { target.x + fx * sBack + rx * sHalfW, arrowY, target.z + fz * sBack + rz * sHalfW },
      { target.x + fx * sFront + rx * sHalfW, arrowY, target.z + fz * sFront + rz * sHalfW },
      { target.x + fx * sFront - rx * sHalfW, arrowY, target.z + fz * sFront - rz * sHalfW },
      { 0.f, 1.f, 0.f }, arrowU, 0.25f, arrowU, 0.75f);
   // Arrowhead (diamond/chevron tip pointing forward to 0.46m)
   const float hBase = 0.18f, hTip = 0.46f, hHalfW = 0.16f;
   mb.AddQuad(
      { target.x + fx * hBase - rx * hHalfW, arrowY, target.z + fz * hBase - rz * hHalfW },
      { target.x + fx * hBase + rx * hHalfW, arrowY, target.z + fz * hBase + rz * hHalfW },
      { target.x + fx * hTip, arrowY, target.z + fz * hTip },
      { target.x + fx * hTip, arrowY, target.z + fz * hTip },
      { 0.f, 1.f, 0.f }, arrowU, 0.25f, arrowU, 0.75f);

   m_teleportMesh = mb.Build(rd, "Arcade.TeleportArc"s);
   if (!m_teleportMesh || !m_neonTex)
      return;

   renderer->SetTrackingReference();
   renderer->UpdateBasicShaderMatrix(Matrix3D::MatrixScale(1.f / VPUToMeters));
   rd->m_hologramLamps = nullptr;
   rd->ResetRenderState();
   rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
   rd->SetRenderState(RenderState::ZENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_TRUE);
   shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
   shader->SetVector(ShaderUniform::staticColor_Alpha, 2.2f, 2.2f, 2.2f, 1.f);
   shader->SetTexture(ShaderUniform::tex_base_color, m_neonTex.get(), false, SamplerFilter::SF_BILINEAR, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
   static constexpr Vertex3Ds zero { 0.f, 0.f, 0.f };
   rd->DrawMesh(shader, false, zero, -5000.f, m_teleportMesh, RenderDevice::TRIANGLELIST, 0, m_teleportMesh->m_ib->m_count);
}

void ArcadeEnvironment::RenderSelectionAndControllers(Renderer* const renderer, const bool hasSelection, const Vertex3Ds& selCenter, const float selRadius,
   const bool moveMode, const HandMarker hands[2], const bool showHands, const float floorHeightCm,
   const ControllerContext& ctx, std::vector<HoverBillboard>* const outControllerLabels)
{
   if (!hasSelection && !showHands)
      return;
   BuildTextures();
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;
   if (!m_neonTex)
      return;

   MeshBuilder mb;
   if (hasSelection)
   {
      const float floorY = 0.01f * floorHeightCm + 0.02f;
      const float rIn = max(0.35f, selRadius);
      const float rOut = rIn + 0.07f;
      const float ringU = moveMode ? 0.125f : 0.625f; // Bright cyan in Move Mode, bright gold in normal selection
      constexpr int segs = 32;
      for (int i = 0; i < segs; i++)
      {
         const float a0 = static_cast<float>(i) / segs * (2.f * 3.14159265f);
         const float a1 = static_cast<float>(i + 1) / segs * (2.f * 3.14159265f);
         const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
         mb.AddQuad(
            { selCenter.x + c0 * rIn, floorY, selCenter.z + s0 * rIn },
            { selCenter.x + c0 * rOut, floorY, selCenter.z + s0 * rOut },
            { selCenter.x + c1 * rOut, floorY, selCenter.z + s1 * rOut },
            { selCenter.x + c1 * rIn, floorY, selCenter.z + s1 * rIn },
            { 0.f, 1.f, 0.f }, ringU, 0.25f, ringU, 0.75f);
      }
   }

   if (showHands)
   {
      // Procedural Quest Touch Plus 3D controllers with distinct buttons (Thumbstick, X/Y, A/B, Menu, Trigger, Grip)
      // plus leader lines & compact callout pills attached to the active buttons for the current mode.
      for (int h = 0; h < 2; h++)
      {
         if (!hands[h].tracked)
            continue;
         const bool isRight = (h == 1);
         const float side = isRight ? 1.f : -1.f; // +1 = outer right on right hand, -1 = outer left on left hand
         const Vertex3Ds& p = hands[h].position;
         const float* const q = hands[h].orientation;
         // Orthonormal basis from OpenXR grip/pose quaternion q
         const Vertex3Ds right { 1.f - 2.f * (q[1] * q[1] + q[2] * q[2]), 2.f * (q[0] * q[1] + q[3] * q[2]), 2.f * (q[0] * q[2] - q[3] * q[1]) };
         const Vertex3Ds rawUp { 2.f * (q[0] * q[1] - q[3] * q[2]), 1.f - 2.f * (q[0] * q[0] + q[2] * q[2]), 2.f * (q[1] * q[2] + q[3] * q[0]) };
         const Vertex3Ds rawFwd { -2.f * (q[0] * q[2] + q[3] * q[1]), -2.f * (q[1] * q[2] - q[3] * q[0]), 2.f * (q[0] * q[0] + q[1] * q[1]) - 1.f };

         // Meta Quest Touch Plus faceplate is pitched ~42 deg forward relative to OpenXR grip/pose axes
         constexpr float ca = 0.74314f, sa = 0.66913f; // cos(42 deg), sin(42 deg)
         const Vertex3Ds fwd { rawFwd.x * ca - rawUp.x * sa, rawFwd.y * ca - rawUp.y * sa, rawFwd.z * ca - rawUp.z * sa };
         const Vertex3Ds up  { rawFwd.x * sa + rawUp.x * ca, rawFwd.y * sa + rawUp.y * ca, rawFwd.z * sa + rawUp.z * ca };

         auto pt = [&](const float x, const float y, const float z) -> Vertex3Ds
         {
            // Offset slightly up/forward from palm grip origin so the faceplate aligns directly with the real Touch Plus faceplate
            const float ly = y + 0.022f;
            const float lz = z + 0.012f;
            return {
               p.x + right.x * x + up.x * ly + fwd.x * lz,
               p.y + right.y * x + up.y * ly + fwd.y * lz,
               p.z + right.z * x + up.z * ly + fwd.z * lz
            };
         };
         auto addBox = [&](const float x0, const float x1, const float y0, const float y1, const float z0, const float z1, const float u, const float v)
         {
            const Vertex3Ds c000 = pt(x0, y0, z0), c100 = pt(x1, y0, z0), c110 = pt(x1, y1, z0), c010 = pt(x0, y1, z0);
            const Vertex3Ds c001 = pt(x0, y0, z1), c101 = pt(x1, y0, z1), c111 = pt(x1, y1, z1), c011 = pt(x0, y1, z1);
            mb.AddQuad(c000, c100, c110, c010, { 0.f, 0.f, -1.f }, u, v, u, v);
            mb.AddQuad(c101, c001, c011, c111, { 0.f, 0.f,  1.f }, u, v, u, v);
            mb.AddQuad(c001, c000, c010, c011, { -1.f, 0.f, 0.f }, u, v, u, v);
            mb.AddQuad(c100, c101, c111, c110, {  1.f, 0.f, 0.f }, u, v, u, v);
            mb.AddQuad(c010, c110, c111, c011, { 0.f,  1.f, 0.f }, u, v, u, v);
            mb.AddQuad(c001, c101, c100, c000, { 0.f, -1.f, 0.f }, u, v, u, v);
         };
         // Vertical cylinder/disc helper in controller local space (along +up)
         auto addCylY = [&](const float cx, const float cz, const float y0, const float y1, const float rx, const float rz, const int segs, const float u, const float v)
         {
            const Vertex3Ds topC = pt(cx, y1, cz);
            const Vertex3Ds botC = pt(cx, y0, cz);
            for (int i = 0; i < segs; i++)
            {
               const float a0 = static_cast<float>(i) / segs * (2.f * 3.14159265f);
               const float a1 = static_cast<float>(i + 1) / segs * (2.f * 3.14159265f);
               const float x0 = cx + cosf(a0) * rx, z0 = cz + sinf(a0) * rz;
               const float x1 = cx + cosf(a1) * rx, z1 = cz + sinf(a1) * rz;
               const Vertex3Ds b0 = pt(x0, y0, z0), b1 = pt(x1, y0, z1);
               const Vertex3Ds t0 = pt(x0, y1, z0), t1 = pt(x1, y1, z1);
               mb.AddQuad(b0, b1, t1, t0, { cosf(a0), 0.f, sinf(a0) }, u, v, u, v);
               mb.AddQuad(topC, t0, t1, topC, { 0.f, 1.f, 0.f }, u, v, u, v);
               mb.AddQuad(botC, b1, b0, botC, { 0.f, -1.f, 0.f }, u, v, u, v);
            }
         };
         // Thin glowing 3D leader line from a button to its callout pill
         auto addLeader = [&](const Vertex3Ds& a, const Vertex3Ds& b, const float u)
         {
            constexpr float r = 0.0014f;
            const Vertex3Ds d { b.x - a.x, b.y - a.y, b.z - a.z };
            const float len = max(sqrtf(d.x * d.x + d.y * d.y + d.z * d.z), 0.001f);
            const Vertex3Ds n1 = (fabsf(d.y / len) < 0.9f)
               ? Vertex3Ds { -d.z / len * r, 0.f, d.x / len * r }
               : Vertex3Ds { r, 0.f, 0.f };
            const Vertex3Ds n2 { 0.f, r, 0.f };
            mb.AddQuad(
               { a.x - n1.x, a.y - n1.y, a.z - n1.z }, { a.x + n1.x, a.y + n1.y, a.z + n1.z },
               { b.x + n1.x, b.y + n1.y, b.z + n1.z }, { b.x - n1.x, b.y - n1.y, b.z - n1.z },
               { 0.f, 1.f, 0.f }, u, 0.25f, u, 0.25f);
            mb.AddQuad(
               { a.x - n2.x, a.y - n2.y, a.z - n2.z }, { a.x + n2.x, a.y + n2.y, a.z + n2.z },
               { b.x + n2.x, b.y + n2.y, b.z + n2.z }, { b.x - n2.x, b.y - n2.y, b.z - n2.z },
               { 1.f, 0.f, 0.f }, u, 0.25f, u, 0.25f);
         };

         // Hardware palette UVs (bottom row v=0.92) & neon highlight UVs (top row v=0.25)
         constexpr float uShell = 0.125f, uFace = 0.375f, uSlate = 0.625f, uCap = 0.875f, vHW = 0.92f;
         constexpr float uCyan = 0.125f, uGold = 0.625f, vNeon = 0.25f;

         // 1. Ergonomic off-white Quest 3/3S handle (tapered segments running down & back)
         addBox(-0.017f, 0.017f, -0.022f,  0.008f, -0.028f,  0.026f, uShell, vHW); // Upper neck
         addBox(-0.016f, 0.016f, -0.058f, -0.018f, -0.044f, -0.002f, uShell, vHW); // Mid grip
         addBox(-0.014f, 0.014f, -0.092f, -0.054f, -0.060f, -0.020f, uShell, vHW); // Lower grip

         // 2. Oval dark charcoal Touch Plus faceplate + off-white outer rim
         addCylY(0.f, 0.008f, 0.005f, 0.012f, 0.032f, 0.038f, 16, uShell, vHW);
         addCylY(0.f, 0.008f, 0.011f, 0.014f, 0.028f, 0.034f, 16, uFace, vHW);

         // 3. Index Trigger (front curved dark paddle)
         const bool canTriggerDeactivate = ctx.isHolodeck && ctx.pointingActiveTable;
         const bool trigHighlighted = isRight && !moveMode && (ctx.pointingHologram || canTriggerDeactivate);
         addBox(-0.008f, 0.008f, -0.030f, -0.006f, 0.026f, 0.044f, trigHighlighted ? uGold : uSlate, trigHighlighted ? vNeon : vHW);
         addBox(-0.007f, 0.007f, -0.036f, -0.022f, 0.036f, 0.050f, trigHighlighted ? uGold : uSlate, trigHighlighted ? vNeon : vHW);

         // 4. Inner Side Grip button (on the inner face of the handle: +X on Left hand, -X on Right hand)
         const float gripX0 = isRight ? -0.021f : 0.014f;
         const float gripX1 = isRight ? -0.014f : 0.021f;
         const bool gripHighlighted = moveMode;
         addBox(gripX0, gripX1, -0.048f, -0.022f, -0.024f, -0.004f,
            gripHighlighted ? uCyan : uSlate, gripHighlighted ? vNeon : vHW);

         // 5. Thumbstick (outer-front of faceplate: -X on Left, +X on Right)
         const float stickX = side * 0.010f;
         const float stickZ = 0.016f;
         const bool stickHighlighted = moveMode
            ? (ctx.isGripping && (isRight || ctx.isArcade))
            : ctx.isArcade;
         addCylY(stickX, stickZ, 0.013f, 0.022f, 0.0045f, 0.0045f, 10, uSlate, vHW); // Stem
         addCylY(stickX, stickZ, 0.021f, 0.025f, 0.0095f, 0.0095f, 12,
            stickHighlighted ? (moveMode && isRight ? uGold : uCyan) : uCap, stickHighlighted ? vNeon : vHW); // Cap rim
         addCylY(stickX, stickZ, 0.0245f, 0.0255f, 0.0068f, 0.0068f, 10, uFace, vHW); // Concave center

         // 6. Top face button (Y on Left, B on Right) & Bottom face button (X on Left, A on Right)
         const float btnTopX = -side * 0.011f, btnTopZ = 0.016f;
         const float btnBotX = -side * 0.008f, btnBotZ = -0.001f;
         const bool yHighlighted = !isRight; // Y toggles Move Mode
         const bool xHighlighted = !isRight && !moveMode && ctx.isHolodeck && ctx.hasActiveTable && ctx.nearActiveTable;
         addCylY(btnTopX, btnTopZ, 0.013f, 0.0185f, 0.0052f, 0.0052f, 10,
            yHighlighted ? (moveMode ? uCyan : uGold) : uCap, yHighlighted ? vNeon : vHW);
         addCylY(btnBotX, btnBotZ, 0.013f, 0.0185f, 0.0052f, 0.0052f, 10,
            xHighlighted ? uCyan : uCap, xHighlighted ? vNeon : vHW);

         // 7. Menu / Meta recessed button (outer-back of faceplate)
         addCylY(side * 0.011f, -0.009f, 0.013f, 0.016f, 0.0042f, 0.0042f, 8, uSlate, vHW);

         // 8. Attached button help callouts (leader line from actual button -> square-pixel pill label)
         if (outControllerLabels)
         {
            auto addCallout = [&](const Vertex3Ds& btnPos, const Vertex3Ds& labelOffset, const char* text, const bool cyan)
            {
               const Vertex3Ds labelPos { btnPos.x + labelOffset.x, btnPos.y + labelOffset.y, btnPos.z + labelOffset.z };
               addLeader(btnPos, labelPos, cyan ? uCyan : uGold);
               constexpr int kPillH = 96;
               constexpr int kPillFontScale = 8;
               const int textPxW = max(1, static_cast<int>(std::strlen(text))) * (6 * kPillFontScale) - kPillFontScale;
               const int pillTexW = max(192, ((textPxW + 56 + 7) / 8) * 8);
               HoverBillboard pill;
               pill.position = labelPos;
               pill.height = 0.020f;
               pill.width = pill.height * (static_cast<float>(pillTexW) / static_cast<float>(kPillH));
               pill.title = text;
               pill.cyanBorder = cyan;
               outControllerLabels->push_back(std::move(pill));
            };

            const Vertex3Ds stickPos = pt(stickX, 0.026f, stickZ);
            const Vertex3Ds btnTopPos = pt(btnTopX, 0.019f, btnTopZ);
            const Vertex3Ds btnBotPos = pt(btnBotX, 0.019f, btnBotZ);
            const Vertex3Ds trigPos = pt(0.f, -0.030f, 0.050f);
            const Vertex3Ds gripPos = pt(isRight ? -0.021f : 0.021f, -0.035f, -0.014f);

            if (!isRight) // Left controller
            {
               if (moveMode)
               {
                  addCallout(btnTopPos, { right.x * 0.045f + up.x * 0.068f, right.y * 0.045f + up.y * 0.068f, right.z * 0.045f + up.z * 0.068f }, "Y: DONE", true);
                  addCallout(gripPos,   { right.x * 0.072f - up.x * 0.025f, right.y * 0.072f - up.y * 0.025f, right.z * 0.072f - up.z * 0.025f }, "GRIP: MOVE/SCALE", true);
                  if (ctx.isArcade && ctx.isGripping)
                     addCallout(stickPos, { -right.x * 0.075f + up.x * 0.048f, -right.y * 0.075f + up.y * 0.048f, -right.z * 0.075f + up.z * 0.048f }, "STICK: CARRY", true);
               }
               else
               {
                  addCallout(btnTopPos, { right.x * 0.045f + up.x * 0.068f, right.y * 0.045f + up.y * 0.068f, right.z * 0.045f + up.z * 0.068f }, "Y: MOVE", false);
                  if (ctx.isHolodeck && ctx.hasActiveTable && ctx.nearActiveTable)
                     addCallout(btnBotPos, { right.x * 0.072f + up.x * 0.010f, right.y * 0.072f + up.y * 0.010f, right.z * 0.072f + up.z * 0.010f }, "X: PLAY", true);
                  if (ctx.isArcade)
                     addCallout(stickPos, { -right.x * 0.075f + up.x * 0.048f, -right.y * 0.075f + up.y * 0.048f, -right.z * 0.075f + up.z * 0.048f }, "STICK: WALK", true);
               }
            }
            else // Right controller
            {
               if (moveMode)
               {
                  addCallout(gripPos,  { -right.x * 0.075f - up.x * 0.025f, -right.y * 0.075f - up.y * 0.025f, -right.z * 0.075f - up.z * 0.025f }, "GRIP: MOVE/SCALE", true);
                  if (ctx.isGripping)
                     addCallout(stickPos, { right.x * 0.078f + up.x * 0.052f, right.y * 0.078f + up.y * 0.052f, right.z * 0.078f + up.z * 0.052f },
                        ctx.isArcade ? "STICK: TURN/TILT" : "STICK: ROTATE/TILT", false);
               }
               else
               {
                  if (ctx.pointingHologram)
                     addCallout(trigPos, { fwd.x * 0.048f + up.x * 0.032f, fwd.y * 0.048f + up.y * 0.032f, fwd.z * 0.048f + up.z * 0.032f }, "TRIGGER: ACTIVATE", false);
                  else if (canTriggerDeactivate)
                     addCallout(trigPos, { fwd.x * 0.048f + up.x * 0.032f, fwd.y * 0.048f + up.y * 0.032f, fwd.z * 0.048f + up.z * 0.032f }, "TRIGGER: DEACTIVATE", false);
                  if (ctx.isArcade)
                     addCallout(stickPos, { right.x * 0.078f + up.x * 0.052f, right.y * 0.078f + up.y * 0.052f, right.z * 0.078f + up.z * 0.052f }, "STICK: TELEPORT", true);
               }
            }
         }
      }
   }

   if (mb.indices.empty())
      return;
   m_pointerMesh = mb.Build(rd, "Arcade.Pointer"s);
   if (!m_pointerMesh)
      return;

   renderer->SetTrackingReference();
   renderer->UpdateBasicShaderMatrix(Matrix3D::MatrixScale(1.f / VPUToMeters));
   rd->m_hologramLamps = nullptr;
   rd->ResetRenderState();
   rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
   rd->SetRenderState(RenderState::ZENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_TRUE);
   shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
   shader->SetVector(ShaderUniform::staticColor_Alpha, 1.35f, 1.35f, 1.35f, 1.f);
   shader->SetTexture(ShaderUniform::tex_base_color, m_neonTex.get(), false, SamplerFilter::SF_BILINEAR, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
   static constexpr Vertex3Ds zero { 0.f, 0.f, 0.f };
   rd->DrawMesh(shader, false, zero, -5000.f, m_pointerMesh, RenderDevice::TRIANGLELIST, 0, m_pointerMesh->m_ib->m_count);
}

namespace
{
// Compact 5x7 uppercase/digit/symbol bitmap font (7 rows, MSB bit 4 = leftmost pixel)
const uint8_t* GetGlyph5x7(char c)
{
   if (c >= 'a' && c <= 'z')
      c = static_cast<char>(c - 'a' + 'A');
   static constexpr uint8_t kSpace[7]  = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
   static constexpr uint8_t kColon[7]  = { 0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00 };
   static constexpr uint8_t kDash[7]   = { 0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00 };
   static constexpr uint8_t kPipe[7]   = { 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 };
   static constexpr uint8_t kSlash[7]  = { 0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10 };
   static constexpr uint8_t kDot[7]    = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C };
   static constexpr uint8_t kComma[7]  = { 0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08 };
   static constexpr uint8_t kLParen[7] = { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 };
   static constexpr uint8_t kRParen[7] = { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 };
   static constexpr uint8_t kPlus[7]   = { 0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00 };
   static constexpr uint8_t kApos[7]   = { 0x04, 0x04, 0x08, 0x00, 0x00, 0x00, 0x00 };
   static constexpr uint8_t kExcl[7]   = { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 };
   static constexpr uint8_t kDigits[10][7] = {
      { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, // 0
      { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, // 1
      { 0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F }, // 2
      { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E }, // 3
      { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, // 4
      { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, // 5
      { 0x0E, 0x10, 0x1E, 0x11, 0x11, 0x11, 0x0E }, // 6
      { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, // 7
      { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, // 8
      { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, // 9
   };
   static constexpr uint8_t kLetters[26][7] = {
      { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, // A
      { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E }, // B
      { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E }, // C
      { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C }, // D
      { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F }, // E
      { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 }, // F
      { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F }, // G
      { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 }, // H
      { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E }, // I
      { 0x07, 0x02, 0x02, 0x02, 0x12, 0x12, 0x0C }, // J
      { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 }, // K
      { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F }, // L
      { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 }, // M
      { 0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11 }, // N
      { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, // O
      { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 }, // P
      { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D }, // Q
      { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 }, // R
      { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E }, // S
      { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 }, // T
      { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E }, // U
      { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 }, // V
      { 0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11 }, // W
      { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 }, // X
      { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 }, // Y
      { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F }, // Z
   };
   if (c >= 'A' && c <= 'Z') return kLetters[c - 'A'];
   if (c >= '0' && c <= '9') return kDigits[c - '0'];
   switch (c)
   {
   case ':': return kColon;
   case '-': return kDash;
   case '|': return kPipe;
   case '/': return kSlash;
   case '.': return kDot;
   case ',': return kComma;
   case '(': return kLParen;
   case ')': return kRParen;
   case '+': return kPlus;
   case '\'': return kApos;
   case '!': return kExcl;
   default: return kSpace;
   }
}

void DrawCenteredText(std::vector<uint32_t>& px, const int W, const int H, const std::string& text, const int yTop, const int scale, const uint32_t color)
{
   if (text.empty())
      return;
   const int charW = 5 * scale;
   const int adv = 6 * scale;
   const int totalW = static_cast<int>(text.size()) * adv - scale;
   int x0 = (W - totalW) / 2;
   const uint32_t shadow = PackRGBA(0, 0, 0, 220);
   for (const char ch : text)
   {
      const uint8_t* const rows = GetGlyph5x7(ch);
      for (int r = 0; r < 7; r++)
      {
         for (int c = 0; c < 5; c++)
         {
            if ((rows[r] & (1u << (4 - c))) == 0)
               continue;
            for (int sy = 0; sy < scale; sy++)
            {
               const int py = yTop + r * scale + sy;
               for (int sx = 0; sx < scale; sx++)
               {
                  const int pxPos = x0 + c * scale + sx;
                  if (pxPos + 2 >= 0 && pxPos + 2 < W && py + 2 >= 0 && py + 2 < H)
                     px[(py + 2) * W + (pxPos + 2)] = shadow;
                  if (pxPos >= 0 && pxPos < W && py >= 0 && py < H)
                     px[py * W + pxPos] = color;
               }
            }
         }
      }
      x0 += adv;
      (void)charW;
   }
}
} // namespace

void ArcadeEnvironment::RenderHoverBillboards(Renderer* const renderer, const Vertex3Ds& headPos, const std::vector<HoverBillboard>& billboards)
{
   if (billboards.empty())
      return;
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;

   const size_t count = min(billboards.size(), std::size(m_billboardSlots));

   renderer->SetTrackingReference();
   renderer->UpdateBasicShaderMatrix(Matrix3D::MatrixScale(1.f / VPUToMeters));
   rd->m_hologramLamps = nullptr;
   rd->ResetRenderState();
   rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
   rd->SetRenderState(RenderState::ZENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::ZWRITEENABLE, RenderState::RS_FALSE);
   rd->SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_TRUE);
   rd->SetRenderState(RenderState::SRCBLEND, RenderState::SRC_ALPHA);
   rd->SetRenderState(RenderState::DESTBLEND, RenderState::INVSRC_ALPHA);
   shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
   shader->SetVector(ShaderUniform::staticColor_Alpha, 1.0f, 1.0f, 1.0f, 1.f);

   for (size_t i = 0; i < count; i++)
   {
      const HoverBillboard& bb = billboards[i];
      BillboardSlot& slot = m_billboardSlots[i];
      const bool isPill = bb.line1.empty() && bb.line2.empty();
      constexpr int kPillH = 96;
      constexpr int kPillFontScale = 8;
      const int W = isPill
         ? max(192, ((max(1, static_cast<int>(bb.title.size())) * (6 * kPillFontScale) - kPillFontScale + 56 + 7) / 8) * 8)
         : 768;
      const int H = isPill ? kPillH : 192;
      const std::string key = bb.title + "|" + bb.line1 + "|" + bb.line2 + "|" + (bb.cyanBorder ? "C" : "G") + (isPill ? "P" : "B");
      if (slot.key != key || !slot.tex || slot.tex->width() != W || slot.tex->height() != H)
      {
         slot.key = key;
         std::vector<uint32_t> px(W * H, PackRGBA(0, 0, 0, 0));
         const uint32_t bg = PackRGBA(10, 12, 24, 224);
         const uint32_t border = bb.cyanBorder ? PackRGBA(40, 235, 255, 255) : PackRGBA(255, 205, 55, 255);
         const uint32_t titleCol = bb.cyanBorder ? PackRGBA(80, 245, 255, 255) : PackRGBA(255, 215, 70, 255);
         const uint32_t divider = bb.cyanBorder ? PackRGBA(30, 140, 170, 200) : PackRGBA(170, 130, 35, 200);
         const uint32_t line1Col = PackRGBA(248, 250, 255, 255);
         const uint32_t line2Col = PackRGBA(190, 215, 235, 255);
         const int cornerR = isPill ? 16 : 20;
         const int borderW = isPill ? 4 : 5;
         for (int y = 0; y < H; y++)
         {
            for (int x = 0; x < W; x++)
            {
               const int cx = (x < cornerR) ? (cornerR - x) : (x >= W - cornerR ? (x - (W - cornerR - 1)) : 0);
               const int cy = (y < cornerR) ? (cornerR - y) : (y >= H - cornerR ? (y - (H - cornerR - 1)) : 0);
               const float dist = (cx > 0 && cy > 0) ? hypotf(static_cast<float>(cx), static_cast<float>(cy)) : 0.f;
               if (dist > static_cast<float>(cornerR))
                  continue;
               const bool onEdge = (x < borderW || x >= W - borderW || y < borderW || y >= H - borderW || dist > static_cast<float>(cornerR - borderW));
               px[y * W + x] = onEdge ? border : bg;
            }
         }
         if (!isPill)
         {
            // Subtle divider under title
            for (int y = 66; y < 69; y++)
               for (int x = 36; x < W - 36; x++)
                  px[y * W + x] = divider;
         }

         // Fit text scale automatically if a line is long
         auto fitScale = [W](const std::string& s, const int maxScale)
         {
            if (s.empty()) return maxScale;
            const int maxChars = static_cast<int>(s.size());
            const int avail = W - 48;
            int sc = maxScale;
            while (sc > 2 && maxChars * 6 * sc > avail)
               sc--;
            return sc;
         };
         if (isPill)
         {
            const int y0 = max(8, (H - 7 * kPillFontScale) / 2);
            DrawCenteredText(px, W, H, bb.title, y0, kPillFontScale, titleCol);
         }
         else
         {
            DrawCenteredText(px, W, H, bb.title, 22, fitScale(bb.title, 4), titleCol);
            DrawCenteredText(px, W, H, bb.line1, bb.line2.empty() ? 108 : 88, fitScale(bb.line1, 3), line1Col);
            if (!bb.line2.empty())
               DrawCenteredText(px, W, H, bb.line2, 134, fitScale(bb.line2, 3), line2Col);
         }

         BaseTexture::Update(slot.tex, W, H, BaseTexture::SRGBA, px.data());
         if (slot.tex)
            slot.tex->SetIsOpaque(false);
      }
      if (!slot.tex)
         continue;

      const float halfH = 0.5f * bb.height;
      // Preserve exact square texels by matching quad aspect to texture aspect
      const float halfW = halfH * (static_cast<float>(W) / static_cast<float>(H));
      Vertex3Ds tl, tr, br, bl, norm;
      if (isPill)
      {
         // Full spherical billboard so controller button callouts face the user even when looking down at hands
         Vertex3Ds f { headPos.x - bb.position.x, headPos.y - bb.position.y, headPos.z - bb.position.z };
         const float flen = max(sqrtf(f.x * f.x + f.y * f.y + f.z * f.z), 0.001f);
         f.x /= flen; f.y /= flen; f.z /= flen;
         Vertex3Ds r { f.z, 0.f, -f.x };
         const float rlen = hypotf(r.x, r.z);
         if (rlen > 0.001f) { r.x /= rlen; r.z /= rlen; } else { r = { 1.f, 0.f, 0.f }; }
         // u = cross(f, r) so +u points upward in world space
         const Vertex3Ds u { f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x };
         tl = { bb.position.x - r.x * halfW + u.x * halfH, bb.position.y - r.y * halfW + u.y * halfH, bb.position.z - r.z * halfW + u.z * halfH };
         tr = { bb.position.x + r.x * halfW + u.x * halfH, bb.position.y + r.y * halfW + u.y * halfH, bb.position.z + r.z * halfW + u.z * halfH };
         br = { bb.position.x + r.x * halfW - u.x * halfH, bb.position.y + r.y * halfW - u.y * halfH, bb.position.z + r.z * halfW - u.z * halfH };
         bl = { bb.position.x - r.x * halfW - u.x * halfH, bb.position.y - r.y * halfW - u.y * halfH, bb.position.z - r.z * halfW - u.z * halfH };
         norm = f;
      }
      else
      {
         // Upright cylindrical billboard facing the headset in XZ
         float fx = headPos.x - bb.position.x;
         float fz = headPos.z - bb.position.z;
         const float flen = max(hypotf(fx, fz), 0.001f);
         fx /= flen;
         fz /= flen;
         const float rx = fz, rz = -fx;
         tl = { bb.position.x - rx * halfW, bb.position.y + halfH, bb.position.z - rz * halfW };
         tr = { bb.position.x + rx * halfW, bb.position.y + halfH, bb.position.z + rz * halfW };
         br = { bb.position.x + rx * halfW, bb.position.y - halfH, bb.position.z + rz * halfW };
         bl = { bb.position.x - rx * halfW, bb.position.y - halfH, bb.position.z - rz * halfW };
         norm = { fx, 0.f, fz };
      }

      MeshBuilder mb;
      mb.AddQuad(tl, tr, br, bl, norm, 0.f, 0.f, 1.f, 1.f);
      slot.mesh = mb.Build(rd, "Arcade.Billboard"s);
      if (!slot.mesh)
         continue;

      shader->SetTexture(ShaderUniform::tex_base_color, slot.tex.get(), false, SamplerFilter::SF_BILINEAR, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
      rd->DrawMesh(shader, true, bb.position, -2000.f, slot.mesh, RenderDevice::TRIANGLELIST, 0, slot.mesh->m_ib->m_count);
   }
}

#endif
