// license:GPLv3+

#pragma once

#include "math/matrix.h"

#include <memory>
#include <string>
#include <vector>

class BaseTexture;
class MeshBuffer;
class Renderer;

// Procedural 3-sub-room Virtual Arcade Holodeck environment (glow-in-the-dark neon carpet,
// dark walls with neon trim strips, and framed retro arcade posters).
// Designed with an L-shaped offset-doorway floorplan so Room 0 and Room 2 mostly occlude
// each other (max 4 pinball machines per sub-room, zero loading between rooms).
class ArcadeEnvironment final
{
public:
   static constexpr int NumSubRooms = 3;
   static constexpr int MaxMachinesPerSubRoom = 4;
   static constexpr float CeilingHeight = 2.95f; // Meters

   struct RoomBounds
   {
      float minX, maxX;
      float minZ, maxZ;
   };

   // Floorplan bounds (meters, tracking/world space)
   static RoomBounds GetSubRoomBounds(int subRoom);
   static int GetSubRoomAt(float x, float z);
   static bool IsSubRoomVisible(float viewerX, float viewerZ, int targetSubRoom);
   static bool IsWalkable(float x, float z, float margin = 0.35f);
   // Returns true if the horizontal segment (x0,z0)->(x1,z1) does not cross any solid arcade wall
   static bool HasLineOfSight(float x0, float z0, float x1, float z1);
   // Clamps/slides a target (x, z) position inside the walkable 3-room arcade floorplan
   static void ClampWalkable(float fromX, float fromZ, float& toX, float& toZ, float margin = 0.35f);

   // Renders the Virtual Arcade geometry (carpet, walls, ceiling, neon trim, posters) in tracking space
   void Render(Renderer* renderer, float floorHeightCm);
   void Release();
   std::vector<std::shared_ptr<BaseTexture>> GetTextures() const; // In use, null if not created yet

   // Optional teleport arc + landing ring + orientation arrow preview (in tracking/world space, meters)
   struct PlaySpot
   {
      float x = 0.f;
      float z = 0.f;
      float facingYawRad = 0.f;
   };
   void RenderTeleportArc(Renderer* renderer, const Vertex3Ds& origin, const Vertex3Ds& target, float facingYawRad, bool valid, float floorHeightCm, const std::vector<PlaySpot>& playSpots);

   // Bright floor selection ring around pointed/selected hologram + compact 3D controller models (hidden when playing)
   struct HandMarker
   {
      bool tracked = false;
      Vertex3Ds position { 0.f, 0.f, 0.f };
      float orientation[4] = { 0.f, 0.f, 0.f, 1.f };
   };
   // Hovering head-facing 3D instruction billboards over active / selected tables & controller buttons
   struct HoverBillboard
   {
      Vertex3Ds position { 0.f, 0.f, 0.f }; // World/tracking meters (center of card)
      float width = 0.88f;
      float height = 0.25f;
      std::string title;
      std::string line1;
      std::string line2;
      bool cyanBorder = false;
   };
   struct ControllerContext
   {
      bool isArcade = false;
      bool isHolodeck = false;
      bool hasActiveTable = false;
      bool nearActiveTable = false;
      bool pointingHologram = false;
      bool pointingActiveTable = false;
      bool isGripping = false;
   };
   void RenderSelectionAndControllers(Renderer* renderer, bool hasSelection, const Vertex3Ds& selCenter, float selRadius,
      bool moveMode, const HandMarker hands[2], bool showHands, float floorHeightCm,
      const ControllerContext& ctx, std::vector<HoverBillboard>* outControllerLabels = nullptr);
   void RenderHoverBillboards(Renderer* renderer, const Vertex3Ds& headPos, const std::vector<HoverBillboard>& billboards);

private:
   void EnsureResources(Renderer* renderer);
   void BuildTextures();
   void BuildMeshes(Renderer* renderer);

   std::shared_ptr<BaseTexture> m_carpetTex;
   std::shared_ptr<BaseTexture> m_wallTex;
   std::shared_ptr<BaseTexture> m_neonTex;
   std::shared_ptr<BaseTexture> m_posterAtlasTex;

   std::shared_ptr<MeshBuffer> m_floorMesh;
   std::shared_ptr<MeshBuffer> m_wallMesh;
   std::shared_ptr<MeshBuffer> m_neonMesh;
   std::shared_ptr<MeshBuffer> m_posterMesh;
   std::shared_ptr<MeshBuffer> m_teleportMesh;
   std::shared_ptr<MeshBuffer> m_pointerMesh;
   struct BillboardSlot
   {
      std::string key;
      std::shared_ptr<BaseTexture> tex;
      std::shared_ptr<MeshBuffer> mesh;
   };
   BillboardSlot m_billboardSlots[12];
   void* m_builtForDevice = nullptr;
};
