// license:GPLv3+

#include "core/stdafx.h"
#include "HologramRoom.h"

std::atomic<bool> HologramRoom::s_shown = false; // Also read by builds without VR

#if defined(ENABLE_XR) && defined(ENABLE_BGFX)

#include "core/VPApp.h"
#include "math/MeshUtils.h"
#include "parts/bumper.h"
#include "parts/flasher.h"
#include "parts/flipper.h"
#include "parts/gate.h"
#include "parts/hittarget.h"
#include "parts/kicker.h"
#include "parts/light.h"
#include "parts/primitive.h"
#include "parts/ramp.h"
#include "parts/rubber.h"
#include "parts/spinner.h"
#include "parts/surface.h"
#include "parts/trigger.h"
#include "renderer/AstcCompressor.h"
#include "renderer/IndexBuffer.h"
#include "renderer/MeshBuffer.h"
#include "renderer/RenderDevice.h"
#include "renderer/Renderer.h"
#include "renderer/VertexBuffer.h"
#include "renderer/VRDevice.h"
#include "ui/live/LiveUI.h"
#include "utils/color.h"
#include "utils/objloader.h"

#ifdef __LIBVPINBALL__
#include "lib/src/VPinballLib.h"
#endif

#include <fstream>
#include <numeric>
#include <unordered_set>

vector<HologramRoom::Instance> HologramRoom::s_instances;
std::mutex HologramRoom::s_mutex;
std::atomic<size_t> HologramRoom::s_drawnTriangles = 0;
bool HologramRoom::s_hasPendingTablePlacement = false;
VRTableGrab::Placement HologramRoom::s_pendingTablePlacement {};
std::optional<PersistentRoom::Manifest> HologramRoom::s_activeRoom;
vector<PersistentRoom::MachineEntry> HologramRoom::s_unreadable;
float HologramRoom::s_placementFloor = 0.f;
string HologramRoom::s_pendingRoomLoadId;
std::atomic<bool> HologramRoom::s_roomDirty = false;
std::atomic<bool> HologramRoom::s_skipSaveOnShutdown = false;
std::atomic<int> HologramRoom::s_pendingActivateIndex = -1;
std::atomic<bool> HologramRoom::s_holdingAny = false;
std::atomic<float> HologramRoom::s_pendingHeldYawDeg = 0.f;
std::atomic<float> HologramRoom::s_pendingHeldPitchDeg = 0.f;
std::atomic<bool> HologramRoom::s_showHelpBillboards = true;
int HologramRoom::s_selectedIndex = -1;
string HologramRoom::s_pointedName;
bool HologramRoom::s_pointerActive = false;
bool HologramRoom::s_pointerHit = false;
Vertex3Ds HologramRoom::s_pointerOrigin { 0.f, 0.f, 0.f };
Vertex3Ds HologramRoom::s_pointerEnd { 0.f, 0.f, 0.f };
ArcadeEnvironment HologramRoom::s_arcadeEnv;
std::shared_ptr<BaseTexture> HologramRoom::s_holodeckEnvTex;
std::shared_ptr<BaseTexture> HologramRoom::s_holodeckRadianceTex;
float HologramRoom::s_holodeckEnvIrradiance = 0.22f;

namespace
{

constexpr float MaxBrightness = 16.f; // Of lamps
constexpr float VPUToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);

std::atomic<bool> s_activeTablePointed = false;
std::atomic<bool> s_pendingDeactivate = false;

// Clamp hologram XZ bounds to realistic pinball cabinet dimensions so stray VR-room/prop vertices
// on VR mod tables cannot create invisible obstacles or push Play Spot teleport targets far out front.
void GetCabinetFootprintXZ(const Hologram& h, float& minX, float& maxX, float& minZ, float& maxZ)
{
   minX = clamp(h.m_min[0], -0.45f, -0.25f);
   maxX = clamp(h.m_max[0],  0.25f,  0.45f);
   minZ = clamp(h.m_min[2], -0.78f, -0.45f);
   maxZ = clamp(h.m_max[2],  0.45f,  0.72f);
}

std::filesystem::path GetFolder() { return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences) / "holograms"; }

// Position in the room of a copy, from meters to the tracking space in VP units
Matrix3D GetPlacementMatrix(const VRTableGrab::Placement& placement, const Hologram& hologram)
{
   const float yaw = ANGTORAD(placement.yaw), c = cosf(yaw), s = sinf(yaw);
   Matrix3D rotation = Matrix3D::MatrixIdentity(); // Around the vertical axis, counterclockwise when seen from above
   rotation._11 = c;
   rotation._13 = -s;
   rotation._31 = s;
   rotation._33 = c;
   const float baseY = hologram.m_min[1] > 0.05f ? -hologram.m_min[1] : 0.f;
   const Matrix3D pitchMat = (fabsf(placement.pitch) > 1e-3f) ? Matrix3D::MatrixRotateX(ANGTORAD(placement.pitch)) : Matrix3D::MatrixIdentity();
   return Matrix3D::MatrixTranslate(0.f, baseY, 0.f) * pitchMat * Matrix3D::MatrixScale(placement.scale / VPUToMeters) * rotation
      * Matrix3D::MatrixTranslate(-0.01f * placement.x / VPUToMeters, 0.01f * placement.height / VPUToMeters, -0.01f * placement.y / VPUToMeters);
}

std::array<float, 12> ToArray(const Matrix3D& m)
{
   std::array<float, 12> result;
   for (int i = 0; i < 4; i++)
      for (int j = 0; j < 3; j++)
         result[i * 3 + j] = m.m[i][j];
   return result;
}

uint8_t ToSRGB(const float value)
{
   const float v = value > 0.f ? min(value, 1.f) : 0.f;
   return static_cast<uint8_t>((v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.f / 2.4f) - 0.055f) * 255.f + 0.5f);
}

float FromSRGB(const uint8_t value)
{
   const float v = static_cast<float>(value) / 255.f;
   return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

bool Decode(const BaseTexture& bitmap, std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
{
   width = bitmap.width();
   height = bitmap.height();
   range = 1.f;
   const size_t count = static_cast<size_t>(width) * height;
   const size_t channels = bitmap.HasAlpha() ? 4 : 3;
   if (bitmap.datac() == nullptr)
      return false;
   pixels.resize(count * 4);
   uint8_t* to = pixels.data();
   switch (bitmap.m_format)
   {
   case BaseTexture::BW:
      for (const uint8_t* from = static_cast<const uint8_t*>(bitmap.datac()); to < pixels.data() + pixels.size(); to += 4, from++)
      {
         to[0] = to[1] = to[2] = *from;
         to[3] = 255;
      }
      return true;

   case BaseTexture::RGB:
   case BaseTexture::RGBA:
   case BaseTexture::SRGB:
   case BaseTexture::SRGBA:
      for (const uint8_t* from = static_cast<const uint8_t*>(bitmap.datac()); to < pixels.data() + pixels.size(); to += 4, from += channels)
      {
         to[0] = from[0];
         to[1] = from[1];
         to[2] = from[2];
         to[3] = channels == 4 ? from[3] : 255;
      }
      return true;

   case BaseTexture::RGB_FP16:
   case BaseTexture::RGBA_FP16:
   case BaseTexture::RGB_FP32:
   case BaseTexture::RGBA_FP32:
   {
      const bool isHalf = bitmap.m_format == BaseTexture::RGB_FP16 || bitmap.m_format == BaseTexture::RGBA_FP16;
      const auto get = [&](const size_t i) { return isHalf ? half2float(static_cast<const uint16_t*>(bitmap.datac())[i]) : static_cast<const float*>(bitmap.datac())[i]; };
      float peak = 0.f;
      for (size_t i = 0; i < count; i++)
         for (size_t c = 0; c < 3; c++)
            if (const float v = get(i * channels + c); std::isfinite(v))
               peak = max(peak, v);
      range = clamp(peak, 0.05f, 16.f);
      std::array<uint8_t, 4096> encode;
      for (size_t i = 0; i < encode.size(); i++)
      {
         const float v = static_cast<float>(i) / static_cast<float>(encode.size() - 1);
         encode[i] = static_cast<uint8_t>((v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.f / 2.4f) - 0.055f) * 255.f + 0.5f);
      }
      const float scale = static_cast<float>(encode.size() - 1) / range;
      for (size_t i = 0; i < count; i++, to += 4)
      {
         for (size_t c = 0; c < 3; c++)
         {
            const float v = get(i * channels + c) * scale;
            to[c] = encode[v > 0.f ? min(static_cast<size_t>(min(v, 65535.f)), encode.size() - 1) : 0];
         }
         const float alpha = channels == 4 ? get(i * channels + 3) : 1.f;
         to[3] = static_cast<uint8_t>((alpha > 0.f ? min(alpha, 1.f) : 0.f) * 255.f + 0.5f);
      }
      return true;
   }
   default: return false;
   }
}

}


///////////////////////////////////////////////////////////////////////////////
//
// Copies in the room

HologramRoom::HologramRoom(Player* const player)
   : m_player(player)
{
}

HologramRoom::~HologramRoom()
{
   m_cancel = true;
   if (m_builder.joinable())
      m_builder.join(); // It reads the shapes and the images of the table
   if (!m_keepGpuResources)
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         instance.model->Release();
      s_instances.clear();
      s_arcadeEnv.Release();
      s_activeRoom.reset();
      s_unreadable.clear();
      s_selectedIndex = -1;
      s_shown = false;
   }
}

vector<uint64_t> HologramRoom::GetKeptTextures()
{
   const std::lock_guard lock(s_mutex);
   vector<uint64_t> hashes;
   const auto add = [&hashes](const std::shared_ptr<BaseTexture>& texture)
   {
      if (texture)
         hashes.push_back(texture->GetLiveHash());
   };
   for (const Instance& instance : s_instances)
   {
      add(instance.model->atlas);
      add(instance.model->display);
   }
   add(s_holodeckEnvTex);
   add(s_holodeckRadianceTex);
   for (const std::shared_ptr<BaseTexture>& texture : s_arcadeEnv.GetTextures())
      add(texture);
   return hashes;
}

void HologramRoom::ReleaseKept()
{
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
      instance.model->Release();
   s_instances.clear();
   s_arcadeEnv.Release();
   s_activeRoom.reset();
   s_unreadable.clear();
   s_pendingRoomLoadId.clear();
   s_hasPendingTablePlacement = false;
   s_roomDirty = false;
   s_skipSaveOnShutdown = false;
   s_selectedIndex = -1;
   s_shown = false;
}

void HologramRoom::CancelTableSwitch()
{
   const std::lock_guard lock(s_mutex);
   for (Instance& instance : s_instances)
      instance.switchingOut = false;
   s_hasPendingTablePlacement = false;
}

void HologramRoom::SyncFloor(const float floorHeight)
{
   if (const float delta = floorHeight - s_placementFloor; delta != 0.f)
      for (Instance& instance : s_instances)
         instance.placement.height += delta;
   s_placementFloor = floorHeight;
}

bool HologramRoom::IsSupported() { return g_isMobile && g_pplayer && g_pplayer->m_vrDevice && g_pplayer->m_renderer->m_renderDevice->m_basicShader->HasHologramPrograms(); }

vector<HologramRoom::Recording> HologramRoom::GetRecordings()
{
   vector<Recording> recordings;
   std::error_code ec;
   for (const auto& entry : std::filesystem::directory_iterator(GetFolder(), ec))
      if (entry.path().extension() == ".hologram")
         if (string name = Hologram::LoadName(entry.path()); !name.empty())
            recordings.push_back({ entry.path(), std::move(name) });
   std::ranges::sort(recordings, [](const Recording& a, const Recording& b) { return lowerCase(a.name) < lowerCase(b.name); });
   return recordings;
}

bool HologramRoom::HasOldRecordings()
{
   std::error_code ec;
   for (const auto& entry : std::filesystem::directory_iterator(GetFolder(), ec))
      if (entry.path().extension() == ".hologram" && Hologram::LoadName(entry.path()).empty())
         return true;
   return false;
}

vector<HologramRoom::TableEntry> HologramRoom::GetAllTables()
{
   vector<TableEntry> tables;
   std::error_code ec;
   const std::filesystem::path holoDir = GetFolder();
   const std::filesystem::path root = g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Tables);
   if (root.empty() || !std::filesystem::exists(root, ec))
      return tables;

   for (const auto& entry : std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec))
   {
      if (!entry.is_regular_file(ec))
         continue;
      if (lowerCase(entry.path().extension().string()) != ".vpx")
         continue;
      std::filesystem::path holo = holoDir / entry.path().stem();
      holo += ".hologram";
      tables.push_back({ entry.path(), entry.path().stem().string(), std::filesystem::exists(holo, ec) });
   }
   std::ranges::sort(tables, [](const TableEntry& a, const TableEntry& b) { return lowerCase(a.name) < lowerCase(b.name); });
   return tables;
}

namespace
{
VRTableGrab::Placement FindNonOverlappingPlacement(const Player* const player, const bool isArcade, const int targetSubRoom,
   const vector<std::pair<float, float>>& occupiedXZ, const float floorHeight)
{
   auto minDistToOccupied = [&](const float x, const float z) -> float
   {
      float best = 1e6f;
      for (const auto& [ox, oz] : occupiedXZ)
         best = min(best, hypotf(x - ox, z - oz));
      return best;
   };

   struct Candidate { float x, z, yaw; };
   vector<Candidate> candidates;

   if (isArcade)
   {
      const ArcadeEnvironment::RoomBounds b = ArcadeEnvironment::GetSubRoomBounds(targetSubRoom);
      const float cx = 0.5f * (b.minX + b.maxX);
      const float northZ = b.minZ + 1.35f;
      const float southZ = b.maxZ - 1.35f;
      const float marginX = 0.80f;
      const float stepX = 1.15f;

      auto addRow = [&](const float z, const float yaw)
      {
         for (int k = 0; k <= 8; k++)
         {
            const float dx = (k == 0) ? 0.f : stepX * static_cast<float>((k + 1) / 2) * (k % 2 == 1 ? 1.f : -1.f);
            const float x = cx + dx;
            if (x >= b.minX + marginX && x <= b.maxX - marginX)
               candidates.push_back({ x, z, yaw });
         }
      };
      addRow(northZ, 0.f);
      addRow(southZ, 180.f);
      // Fallback interior grid if wall rows are full
      for (float z = northZ + 1.35f; z <= southZ - 1.25f; z += 1.35f)
         addRow(z, 0.f);
   }
   else
   {
      float centerX_m = 0.f, centerZ_m = -1.6f;
      float rightX = 1.f, rightZ = 0.f;
      if (player && !player->IsRoomMode() && player->m_ptable && player->m_vrDevice)
      {
         const PinTable* const table = player->m_ptable;
         const Matrix3D toTracking = player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
         const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
         const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
         const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
         const float length = max(sqrtf(right.x * right.x + right.z * right.z), 0.001f);
         centerX_m = center.x * VPUToMeters;
         centerZ_m = center.z * VPUToMeters;
         rightX = right.x / length;
         rightZ = right.z / length;
      }
      const float yaw = RADTOANG(atan2f(-rightZ, rightX));
      for (int k = 0; k <= 8; k++)
      {
         const float offset = (k == 0) ? 0.f : 1.05f * static_cast<float>((k + 1) / 2) * (k % 2 == 1 ? 1.f : -1.f);
         candidates.push_back({ centerX_m + rightX * offset, centerZ_m + rightZ * offset, yaw });
      }
   }

   Candidate bestCand = candidates.empty() ? Candidate { 0.f, -1.6f, 0.f } : candidates.front();
   float bestMinDist = -1.f;
   for (const Candidate& c : candidates)
   {
      if (isArcade && !ArcadeEnvironment::IsWalkable(c.x, c.z, 0.45f))
         continue;
      const float d = minDistToOccupied(c.x, c.z);
      if (d >= 1.05f)
      {
         bestCand = c;
         bestMinDist = d;
         break;
      }
      if (d > bestMinDist)
      {
         bestCand = c;
         bestMinDist = d;
      }
   }

   VRTableGrab::Placement p {};
   p.x = -100.f * bestCand.x;
   p.y = -100.f * bestCand.z;
   p.yaw = bestCand.yaw;
   p.pitch = 0.f;
   p.height = floorHeight;
   p.scale = 1.f;
   return p;
}
}

bool HologramRoom::OpenTable(const std::filesystem::path& tablePath)
{
#ifndef __LIBVPINBALL__
   return false;
#else
   std::error_code ec;
   if (!m_player || tablePath.empty() || !std::filesystem::exists(tablePath, ec))
      return false;

   const bool fromRoomMode = m_player->IsRoomMode();
   const string wantedStem = lowerCase(tablePath.stem().string());

   // Already active?
   if (!fromRoomMode && m_player->m_ptable && !m_player->m_ptable->m_filename.empty()
      && lowerCase(m_player->m_ptable->m_filename.stem().string()) == wantedStem)
   {
      Notify("This table is already active"s, 2500);
      return false;
   }

   // If this table is already in the Holodeck as a hologram, switch to it in place instead of duplicating it
   int existingIndex = -1;
   bool hasActiveRoom = false;
   bool isArcade = false;
   bool isMr = true;
   int maxMachines = 8;
   int totalMachines = 0;
   vector<std::pair<float, float>> occupiedXZ;
   {
      const std::lock_guard lock(s_mutex);
      for (size_t i = 0; i < s_instances.size(); i++)
      {
         const Instance& inst = s_instances[i];
         if (inst.switchingOut)
            continue;
         occupiedXZ.emplace_back(-0.01f * inst.placement.x, -0.01f * inst.placement.y);
         if (inst.model && lowerCase(inst.model->path.stem().string()) == wantedStem)
            existingIndex = static_cast<int>(i);
      }
      hasActiveRoom = s_activeRoom.has_value();
      if (hasActiveRoom)
      {
         maxMachines = s_activeRoom->maxMachines;
         isArcade = s_activeRoom->IsVirtualArcade();
         isMr = s_activeRoom->IsMixedReality();
      }
      totalMachines = static_cast<int>(s_instances.size()) + (fromRoomMode ? 0 : 1);
   }
   if (existingIndex >= 0)
      return SwitchTo(static_cast<size_t>(existingIndex));

   // Prevent silently dropping the active table if the Holodeck is already full
   if (hasActiveRoom && totalMachines >= maxMachines)
   {
      Notify(std::format("Holodeck is full ({}/{} max in {}) — remove a machine first",
         totalMachines, maxMachines, isMr ? "Mixed Reality" : "Virtual Arcade"), 4500);
      return false;
   }

   const VRDevice* const vr = m_player->m_vrDevice;
   const float floorHeight = vr ? vr->GetRoomFloorHeight() : 0.f;

   // Preserve the currently active table as a hologram in its current spot (if it has a recording)
   if (!fromRoomMode && m_player->m_ptable && vr)
   {
      const PinTable* const table = m_player->m_ptable;
      const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
      occupiedXZ.emplace_back(center.x * VPUToMeters, center.z * VPUToMeters);

      const std::filesystem::path currentTablePath = table->m_filename;
      if (!currentTablePath.empty())
      {
         std::filesystem::path outHoloPath = GetFolder() / currentTablePath.stem();
         outHoloPath += ".hologram";
         if (std::filesystem::exists(outHoloPath, ec))
         {
            const string outStem = lowerCase(currentTablePath.stem().string());
            bool alreadyInInstances = false;
            {
               const std::lock_guard lock(s_mutex);
               for (const Instance& inst : s_instances)
                  if (!inst.switchingOut && inst.model && lowerCase(inst.model->path.stem().string()) == outStem)
                     alreadyInInstances = true;
            }
            if (!alreadyInInstances)
            {
               if (std::shared_ptr<Hologram> hologram = Hologram::Load(outHoloPath); hologram)
               {
                  auto outModel = std::make_shared<Model>();
                  outModel->hologram = std::move(hologram);
                  outModel->path = outHoloPath;
                  outModel->tablePath = currentTablePath;
                  outModel->tablePathChecked = true;

                  VRTableGrab::Placement curPlacement {};
                  curPlacement.x = -100.f * center.x * VPUToMeters;
                  curPlacement.y = -100.f * center.z * VPUToMeters;
                  curPlacement.yaw = RADTOANG(atan2f(-right.z, right.x));
                  curPlacement.pitch = vr->GetTablePitch();
                  curPlacement.height = floorHeight + vr->GetSceneOffset().z;
                  curPlacement.scale = vr->GetTableScale();

                  const std::lock_guard lock(s_mutex);
                  SyncFloor(floorHeight);
                  Instance& outInst = s_instances.emplace_back();
                  outInst.model = std::move(outModel);
                  outInst.placement = curPlacement;
                  outInst.subRoom = isArcade
                     ? ArcadeEnvironment::GetSubRoomAt(-0.01f * curPlacement.x, -0.01f * curPlacement.y)
                     : 0;
               }
            }
         }
      }
   }

   // Place the newly opened table in the viewer's current sub-room at a non-overlapping spot
   if (hasActiveRoom && vr)
   {
      const Vertex3Ds head = vr->GetWorldHeadPosition();
      const int targetSubRoom = isArcade ? ArcadeEnvironment::GetSubRoomAt(head.x, head.z) : 0;
      VRTableGrab::Placement newPlacement = FindNonOverlappingPlacement(m_player, isArcade, targetSubRoom, occupiedXZ, 0.f);
      const std::lock_guard lock(s_mutex);
      s_pendingTablePlacement = newPlacement;
      s_hasPendingTablePlacement = true;
   }

   SaveActiveRoomIfNeeded();
   s_skipSaveOnShutdown = true;
   PLOGI << "Opening table from Holodeck menu: " << tablePath.string();
   VPinballLib::VPinballLib::Instance().RequestTableSwitch(tablePath);
   m_player->SetCloseState(Player::CS_SWITCH_TABLE);
   return true;
#endif
}

size_t HologramRoom::GetCount()
{
   const std::lock_guard lock(s_mutex);
   return s_instances.size();
}

int HologramRoom::GetSubRoomMachineCount(const int subRoom) const
{
   int count = 0;
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         if (!instance.switchingOut && instance.subRoom == subRoom)
            count++;
   }
   if (m_player && !m_player->IsRoomMode() && m_player->m_ptable && m_player->m_vrDevice)
   {
      const PinTable* const table = m_player->m_ptable;
      const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      if (ArcadeEnvironment::GetSubRoomAt(center.x * VPUToMeters, center.z * VPUToMeters) == subRoom)
         count++;
   }
   return count;
}

bool HologramRoom::Add(const std::filesystem::path& path)
{
   // Enforce total Holodeck machine limit (24 in Virtual Arcade, 8 in Mixed Reality — no per-sub-room cap)
   int maxMachines = 8;
   int softWarningCount = 8;
   bool isMr = true;
   bool isArcade = false;
   int targetSubRoom = 0;
   Vertex3Ds playerHead { 0.f, 0.f, 0.f };
   if (m_player && m_player->m_vrDevice)
      playerHead = m_player->m_vrDevice->GetWorldHeadPosition();
   const string wantedStem = lowerCase(path.stem().string());
   if (m_player && !m_player->IsRoomMode() && m_player->m_ptable && !m_player->m_ptable->m_filename.empty()
      && lowerCase(m_player->m_ptable->m_filename.stem().string()) == wantedStem)
   {
      Notify("This machine is already active in this Holodeck"s, 2500);
      return false;
   }
   vector<std::pair<float, float>> occupiedXZ;
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
      {
         if (!instance.switchingOut)
            occupiedXZ.emplace_back(-0.01f * instance.placement.x, -0.01f * instance.placement.y);
         if (!instance.switchingOut && instance.model && lowerCase(instance.model->path.stem().string()) == wantedStem)
         {
            const string name = instance.model->hologram ? instance.model->hologram->m_name : path.stem().string();
            Notify(std::format("{} is already in this Holodeck", name), 2500);
            return false;
         }
      }
      if (s_activeRoom.has_value())
      {
         maxMachines = s_activeRoom->maxMachines;
         softWarningCount = s_activeRoom->softWarningCount;
         isMr = s_activeRoom->IsMixedReality();
         isArcade = s_activeRoom->IsVirtualArcade();
      }
      const int totalMachines = static_cast<int>(s_instances.size()) + (m_player && !m_player->IsRoomMode() ? 1 : 0);
      if (totalMachines >= maxMachines)
      {
         Notify(std::format("Holodeck limit reached ({} machines max in {})", maxMachines, isMr ? "Mixed Reality" : "Virtual Arcade"), 3500);
         return false;
      }
   }
   if (isArcade)
      targetSubRoom = ArcadeEnvironment::GetSubRoomAt(playerHead.x, playerHead.z);

   if (m_player && !m_player->IsRoomMode() && m_player->m_ptable && m_player->m_vrDevice)
   {
      const PinTable* const table = m_player->m_ptable;
      const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      occupiedXZ.emplace_back(center.x * VPUToMeters, center.z * VPUToMeters);
   }

   std::shared_ptr<Model> model;
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         if (instance.model->path == path)
            model = instance.model;
   }
   if (model == nullptr)
   {
      std::shared_ptr<Hologram> hologram = Hologram::Load(path);
      if (hologram == nullptr)
      {
         PLOGE << "Failed to load hologram " << path.string();
         return false;
      }
      model = std::make_shared<Model>();
      model->hologram = std::move(hologram);
      model->path = path;
   }

   const bool isRoomMode = m_player && m_player->IsRoomMode();
   const float floorHeight = m_player && m_player->m_vrDevice ? m_player->m_vrDevice->GetRoomFloorHeight() : 0.f;
   const VRTableGrab::Placement placement = FindNonOverlappingPlacement(m_player, isArcade, targetSubRoom, occupiedXZ, floorHeight);

   int totalAfter = 0;
   {
      const std::lock_guard lock(s_mutex);
      SyncFloor(floorHeight);
      Instance& instance = s_instances.emplace_back();
      instance.model = std::move(model);
      instance.subRoom = targetSubRoom;
      instance.placement = placement;
      s_selectedIndex = static_cast<int>(s_instances.size()) - 1;
      totalAfter = static_cast<int>(s_instances.size()) + (!isRoomMode ? 1 : 0);
      PLOGI << std::format("Hologram of '{}' added to subRoom {}, {} in the holodeck", instance.model->hologram->m_name, targetSubRoom, s_instances.size());
   }
   s_roomDirty = true;
   SaveActiveRoomIfNeeded();
   if (totalAfter > softWarningCount)
      Notify(std::format("Added ({}/{}) — {} performance may drop above {} machines", totalAfter, maxMachines, isMr ? "Mixed Reality" : "Holodeck", softWarningCount), 4000);
   return true;
}

bool HologramRoom::RemoveAt(const size_t instanceIndex)
{
   string removedName;
   {
      const std::lock_guard lock(s_mutex);
      if (instanceIndex >= s_instances.size())
         return false;
      const std::shared_ptr<Model> model = s_instances[instanceIndex].model;
      if (model && model->hologram)
         removedName = model->hologram->m_name;
      s_instances.erase(s_instances.begin() + static_cast<ptrdiff_t>(instanceIndex));
      if (model && std::ranges::none_of(s_instances, [&model](const Instance& instance) { return instance.model == model; }))
         model->Release();
      if (s_selectedIndex == static_cast<int>(instanceIndex))
         s_selectedIndex = -1;
      else if (s_selectedIndex > static_cast<int>(instanceIndex))
         s_selectedIndex--;
   }
   s_roomDirty = true;
   SaveActiveRoomIfNeeded();
   if (!removedName.empty())
      Notify(std::format("Removed {}", removedName), 2000);
   return true;
}

void HologramRoom::RemoveLast()
{
   size_t count = 0;
   {
      const std::lock_guard lock(s_mutex);
      count = s_instances.size();
   }
   if (count > 0)
      RemoveAt(count - 1);
}

void HologramRoom::RemoveAll()
{
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         instance.model->Release();
      s_instances.clear();
      s_unreadable.clear();
      s_selectedIndex = -1;
   }
   s_roomDirty = true;
   SaveActiveRoomIfNeeded();
}

void HologramRoom::RequestPendingRoomLoad(const string& roomId)
{
   const std::lock_guard lock(s_mutex);
   s_pendingRoomLoadId = roomId;
}

void HologramRoom::ApplyPendingRoomLoad()
{
   string roomId;
   {
      const std::lock_guard lock(s_mutex);
      roomId = std::move(s_pendingRoomLoadId);
      s_pendingRoomLoadId.clear();
   }
   if (!roomId.empty())
      LoadPersistentRoom(roomId);
}

bool HologramRoom::LoadPersistentRoom(const string& roomId)
{
   PersistentRoom::EnsureDefaultRooms();
   std::optional<PersistentRoom::Manifest> manifest = PersistentRoom::LoadRoom(roomId);
   if (!manifest.has_value())
   {
      PLOGW << "Persistent room '" << roomId << "' not found";
      return false;
   }

   const float floorHeight = m_player && m_player->m_vrDevice ? m_player->m_vrDevice->GetRoomFloorHeight() : 0.f;
   const std::filesystem::path hologramsDir = GetFolder();
   std::unordered_map<string, std::shared_ptr<Model>> loadedModels;
   vector<Instance> newInstances;
   vector<PersistentRoom::MachineEntry> unreadable;
   const string activeStem = m_player && !m_player->IsRoomMode() && m_player->m_ptable
      ? lowerCase(m_player->m_ptable->m_filename.stem().string())
      : string();

   std::unordered_set<string> seenStems;
   if (!activeStem.empty())
      seenStems.insert(activeStem);

   for (const PersistentRoom::MachineEntry& entry : manifest->machines)
   {
      const std::filesystem::path fullPath = hologramsDir / entry.hologramFile;
      const string entryStem = lowerCase(fullPath.stem().string());
      if (!seenStems.insert(entryStem).second)
         continue; // Already standing as active table or duplicate entry in manifest

      std::shared_ptr<Model> model;
      if (auto it = loadedModels.find(entry.hologramFile); it != loadedModels.end())
      {
         model = it->second;
      }
      else
      {
         std::shared_ptr<Hologram> hologram = Hologram::Load(fullPath);
         if (!hologram)
         {
            PLOGW << "Skipping missing/unreadable hologram in room '" << manifest->name << "': " << fullPath.string();
            unreadable.push_back(entry);
            continue;
         }
         model = std::make_shared<Model>();
         model->hologram = std::move(hologram);
         model->path = fullPath;
         if (!entry.tablePath.empty())
         {
            std::error_code ec;
            if (std::filesystem::exists(entry.tablePath, ec))
            {
               model->tablePath = entry.tablePath;
               model->tablePathChecked = true;
            }
         }
         loadedModels.emplace(entry.hologramFile, model);
      }

      Instance inst;
      inst.model = std::move(model);
      inst.placement = entry.placement;
      inst.placement.height = floorHeight + entry.placement.height;
      inst.subRoom = manifest->IsVirtualArcade()
         ? ArcadeEnvironment::GetSubRoomAt(-0.01f * inst.placement.x, -0.01f * inst.placement.y)
         : 0;
      newInstances.push_back(std::move(inst));
   }

   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& old : s_instances)
         old.model->Release();
      s_instances = std::move(newInstances);
      s_unreadable = std::move(unreadable);
      s_placementFloor = floorHeight;
      s_activeRoom = *manifest;
      s_selectedIndex = -1;
      s_roomDirty = false;
   }

   // Set VR passthrough according to room type (MR = passthrough on, Arcade = fully shut down passthrough to reclaim Quest CPU/GPU 4/4!),
   // reset locomotion to Room 0 entrance, and hide any per-table embedded VR room so the Holodeck is shown instead
   if (m_player)
   {
      const bool isMr = manifest->IsMixedReality();
      m_player->m_vrHideRoom = true;
      if (m_player->m_renderer)
         m_player->m_renderer->m_vrApplyColorKey = isMr;
      if (m_player->m_vrDevice)
      {
         m_player->m_vrDevice->SetPassthroughEnabled(isMr);
         const bool wantOcclusion = isMr && m_player->m_ptable && m_player->m_ptable->m_settings.GetPlayerVR_RealOcclusion();
         m_player->m_vrDevice->SetRealOcclusionEnabled(wantOcclusion);
         m_player->m_vrDevice->ResetLocomotion();
      }
   }

   PLOGI << std::format("Loaded persistent room '{}' ({}, type={}): {} hologram(s)",
      manifest->name, manifest->id, manifest->IsMixedReality() ? "mr" : "arcade", HologramRoom::GetCount());
   if (m_player && m_player->m_liveUI)
   {
      const size_t count = HologramRoom::GetCount();
      if (count == 0)
         Notify(std::format("{} — Open Menu > Holodeck & Holograms to add machines", manifest->name), 5000);
      else
         Notify(std::format("{} — {} machine(s). Point & pull Trigger to activate", manifest->name, count), 4000);
   }
   return true;
}

bool HologramRoom::SwitchHolodeck(const string& roomId)
{
   if (roomId.empty())
      return false;

   // Save the current Holodeck before leaving it so any active machine stays in its own Holodeck
   SaveActiveRoomIfNeeded();

   if (m_player && !m_player->IsRoomMode())
   {
#ifndef __LIBVPINBALL__
      return LoadPersistentRoom(roomId);
#else
      // Cleanly deactivate the active machine (saving PinMAME high scores) and enter the target Holodeck in Room-Only mode
      // so the previous Holodeck's active machine does not bleed into the target Holodeck.
      PLOGI << "Switching Holodeck to '" << roomId << "': cleanly deactivating active machine first";
      RequestPendingRoomLoad(roomId);
      s_skipSaveOnShutdown = true;
      VPinballLib::VPinballLib::Instance().RequestDeactivateToRoom();
      m_player->SetCloseState(Player::CS_SWITCH_TABLE);
      return true;
#endif
   }

   return LoadPersistentRoom(roomId);
}

bool HologramRoom::SaveActiveRoom()
{
   PersistentRoom::Manifest manifest;
   const float floorHeight = m_player && m_player->m_vrDevice ? m_player->m_vrDevice->GetRoomFloorHeight() : 0.f;
   {
      const std::lock_guard lock(s_mutex);
      if (!s_activeRoom.has_value())
      {
         // Standalone table sessions (launched from the table list, not a Holodeck) are temporary
         // and must never overwrite the saved Mixed Reality or Virtual Arcade Holodecks.
         s_roomDirty = false;
         return false;
      }
      SyncFloor(floorHeight);
      manifest = *s_activeRoom;
      manifest.machines.clear();
      std::unordered_set<string> savedFiles;
      for (const Instance& instance : s_instances)
      {
         if (!instance.model || instance.model->path.empty())
            continue;
         const string holoFile = instance.model->path.filename().string();
         if (!savedFiles.insert(lowerCase(holoFile)).second)
            continue;
         PersistentRoom::MachineEntry entry;
         entry.hologramFile = holoFile;
         entry.tablePath = instance.model->tablePath.string();
         entry.subRoom = instance.subRoom;
         entry.placement = instance.placement;
         entry.placement.height = instance.placement.height - floorHeight;
         manifest.machines.push_back(std::move(entry));
      }
   }

   // Also save the currently active live table (if not in Room mode and its hologram exists)
   if (m_player && !m_player->IsRoomMode() && m_player->m_ptable && m_player->m_vrDevice && !m_player->m_ptable->m_filename.empty())
   {
      const PinTable* const table = m_player->m_ptable;
      std::filesystem::path activeHolo = GetFolder() / table->m_filename.stem();
      activeHolo += ".hologram";
      std::error_code ec;
      if (std::filesystem::exists(activeHolo, ec))
      {
         const string activeFile = activeHolo.filename().string();
         const string activeFileLower = lowerCase(activeFile);
         const bool alreadySaved = std::ranges::any_of(manifest.machines, [&](const PersistentRoom::MachineEntry& e) { return lowerCase(e.hologramFile) == activeFileLower; });
         if (!alreadySaved)
         {
            const VRDevice* const vr = m_player->m_vrDevice;
            const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
            const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
            const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
            const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
            // Use actual table vertical offset so lifted/miniature tables keep their elevation even when LockFeetToGround is enabled
            const float tableZ = vr->GetSceneOffset().z;

            PersistentRoom::MachineEntry entry;
            entry.hologramFile = activeFile;
            entry.tablePath = table->m_filename.string();
            entry.subRoom = manifest.IsVirtualArcade() ? ArcadeEnvironment::GetSubRoomAt(center.x * VPUToMeters, center.z * VPUToMeters) : 0;
            entry.placement.x = -100.f * center.x * VPUToMeters;
            entry.placement.y = -100.f * center.z * VPUToMeters;
            entry.placement.yaw = RADTOANG(atan2f(-right.z, right.x));
            entry.placement.pitch = vr->GetTablePitch();
            entry.placement.height = tableZ;
            entry.placement.scale = vr->GetTableScale();
            manifest.machines.push_back(std::move(entry));
         }
      }
   }

   // Machines which could not be read are not lost: their file may come back, or be recorded again
   {
      const std::lock_guard lock(s_mutex);
      std::erase_if(s_unreadable, [&manifest](const PersistentRoom::MachineEntry& entry)
         { return std::ranges::any_of(manifest.machines, [&entry](const PersistentRoom::MachineEntry& e) { return lowerCase(e.hologramFile) == lowerCase(entry.hologramFile); }); });
      manifest.machines.insert(manifest.machines.end(), s_unreadable.begin(), s_unreadable.end());
   }

   const bool ok = PersistentRoom::SaveRoom(manifest);
   if (ok)
   {
      const std::lock_guard lock(s_mutex);
      s_activeRoom = manifest;
      s_roomDirty = false;
   }
   return ok;
}

void HologramRoom::SaveActiveRoomIfNeeded()
{
   if (s_skipSaveOnShutdown.exchange(false))
      return;
   bool hasRoom = false;
   {
      const std::lock_guard lock(s_mutex);
      hasRoom = s_activeRoom.has_value();
   }
   if (hasRoom || s_roomDirty.load())
      SaveActiveRoom();
}

void HologramRoom::MarkRoomDirty()
{
   s_roomDirty = true;
}

std::optional<PersistentRoom::Manifest> HologramRoom::GetActiveRoom()
{
   const std::lock_guard lock(s_mutex);
   return s_activeRoom;
}

std::filesystem::path HologramRoom::FindTablePath(const std::filesystem::path& hologramPath, const std::filesystem::path& currentTablePath)
{
   std::error_code ec;
   std::filesystem::path sidecar = hologramPath;
   sidecar.replace_extension(".table");
   if (std::ifstream in(sidecar); in)
   {
      string line;
      if (std::getline(in, line))
      {
         while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
         if (!line.empty() && std::filesystem::exists(line, ec))
            return line;
      }
   }

   const string targetStem = lowerCase(hologramPath.stem().string());
   if (targetStem.empty())
      return {};

   auto scanRoot = [&](const std::filesystem::path& root) -> std::filesystem::path
   {
      if (root.empty() || !std::filesystem::exists(root, ec))
         return {};
      for (const auto& entry : std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec))
      {
         if (!entry.is_regular_file(ec))
            continue;
         if (lowerCase(entry.path().extension().string()) == ".vpx" && lowerCase(entry.path().stem().string()) == targetStem)
            return entry.path();
      }
      return {};
   };

   if (std::filesystem::path found = scanRoot(g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Tables)); !found.empty())
      return found;
   if (!currentTablePath.empty())
      if (std::filesystem::path found = scanRoot(currentTablePath.parent_path().parent_path()); !found.empty())
         return found;
   return {};
}

vector<HologramRoom::SwitchTarget> HologramRoom::GetSwitchTargets() const
{
   vector<SwitchTarget> targets;
   const std::filesystem::path currentPath = m_player && m_player->m_ptable ? m_player->m_ptable->m_filename : std::filesystem::path();
   const string currentStem = lowerCase(currentPath.stem().string());

   // Snapshot models under lock so filesystem scans do not block the render thread
   struct Entry
   {
      size_t index;
      int subRoom;
      std::shared_ptr<Model> model;
   };
   vector<Entry> entries;
   {
      const std::lock_guard lock(s_mutex);
      entries.reserve(s_instances.size());
      for (size_t i = 0; i < s_instances.size(); i++)
         entries.push_back({ i, s_instances[i].subRoom, s_instances[i].model });
   }

   for (const Entry& entry : entries)
   {
      if (!entry.model || !entry.model->hologram)
         continue;
      if (!entry.model->tablePathChecked)
      {
         entry.model->tablePath = FindTablePath(entry.model->path, currentPath);
         entry.model->tablePathChecked = true;
      }
      SwitchTarget target;
      target.instanceIndex = entry.index;
      target.name = entry.model->hologram->m_name;
      target.tablePath = entry.model->tablePath;
      target.isCurrentTable = !currentStem.empty() && lowerCase(entry.model->path.stem().string()) == currentStem;
      target.subRoom = entry.subRoom;
      targets.push_back(std::move(target));
   }
   return targets;
}

std::optional<HologramRoom::SwitchTarget> HologramRoom::GetSelectedTarget() const
{
   int sel = -1;
   {
      const std::lock_guard lock(s_mutex);
      sel = s_selectedIndex;
   }
   if (sel < 0)
      return std::nullopt;
   for (const SwitchTarget& target : GetSwitchTargets())
      if (target.instanceIndex == static_cast<size_t>(sel))
         return target;
   return std::nullopt;
}

bool HologramRoom::SwitchTo(const size_t instanceIndex)
{
#ifndef __LIBVPINBALL__
   return false;
#else
   if (!m_player || !m_player->m_ptable || !m_player->m_vrDevice)
      return false;

   const bool fromRoomMode = m_player->IsRoomMode();
   const PinTable* const table = m_player->m_ptable;
   const std::filesystem::path currentTablePath = fromRoomMode ? std::filesystem::path() : table->m_filename;
   std::filesystem::path outgoingHologramPath;
   if (!fromRoomMode && !currentTablePath.empty())
   {
      outgoingHologramPath = GetFolder() / currentTablePath.stem();
      outgoingHologramPath += ".hologram";
   }

   std::shared_ptr<Model> targetModel;
   std::shared_ptr<Model> outgoingModel;
   VRTableGrab::Placement targetPlacement {};
   const VRDevice* const vr = m_player->m_vrDevice;
   const float oldFloor = vr->GetRoomFloorHeight();
   {
      const std::lock_guard lock(s_mutex);
      SyncFloor(oldFloor);
      if (instanceIndex >= s_instances.size())
         return false;
      targetModel = s_instances[instanceIndex].model;
      targetPlacement = s_instances[instanceIndex].placement;
      if (!outgoingHologramPath.empty())
      {
         for (const Instance& instance : s_instances)
            if (instance.model && instance.model->path == outgoingHologramPath)
               outgoingModel = instance.model;
      }
   }

   if (!targetModel)
      return false;
   if (!targetModel->tablePathChecked)
   {
      targetModel->tablePath = FindTablePath(targetModel->path, currentTablePath);
      targetModel->tablePathChecked = true;
   }
   std::error_code ec;
   if (targetModel->tablePath.empty() || !std::filesystem::exists(targetModel->tablePath, ec))
   {
      Notify("The table file for this hologram was not found"s, 3000);
      PLOGW << "SwitchTo failed: table file not found for hologram " << targetModel->path.string();
      return false;
   }

   // Load the outgoing table's hologram (if recorded and not in Room mode) outside the lock
   if (!fromRoomMode && !outgoingModel && !outgoingHologramPath.empty() && std::filesystem::exists(outgoingHologramPath, ec))
   {
      if (std::shared_ptr<Hologram> hologram = Hologram::Load(outgoingHologramPath); hologram)
      {
         outgoingModel = std::make_shared<Model>();
         outgoingModel->hologram = std::move(hologram);
         outgoingModel->path = outgoingHologramPath;
         outgoingModel->tablePath = currentTablePath;
         outgoingModel->tablePathChecked = true;
      }
   }

   VRTableGrab::Placement currentPlacement {};
   if (!fromRoomMode)
   {
      // Compute the current active table's pose in hologram coordinates (same floor rule as StartRecording)
      const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
      const float tableZ = vr->GetSceneOffset().z;
      currentPlacement.x = -100.f * center.x * VPUToMeters;
      currentPlacement.y = -100.f * center.z * VPUToMeters;
      currentPlacement.yaw = RADTOANG(atan2f(-right.z, right.x));
      currentPlacement.pitch = vr->GetTablePitch();
      currentPlacement.height = oldFloor + tableZ;
      currentPlacement.scale = vr->GetTableScale();
   }

   // Store target height relative to the floor so PlaceAtHologram is independent of floor re-probing
   VRTableGrab::Placement pendingPlacement = targetPlacement;
   pendingPlacement.height -= oldFloor;

   const float outMinY = outgoingModel && outgoingModel->hologram ? outgoingModel->hologram->m_min[1] : 0.f;
   const float tgtMinY = targetModel->hologram ? targetModel->hologram->m_min[1] : 0.f;

   {
      const std::lock_guard lock(s_mutex);
      if (instanceIndex >= s_instances.size() || s_instances[instanceIndex].model != targetModel)
         return false;
      // Keep the target hologram visible during table load; OnTableLoaded() removes it once the live table is ready
      s_instances[instanceIndex].switchingOut = true;
      if (!fromRoomMode && outgoingModel)
      {
         Instance& outgoingInstance = s_instances.emplace_back();
         outgoingInstance.model = std::move(outgoingModel);
         outgoingInstance.placement = currentPlacement;
         outgoingInstance.subRoom = (s_activeRoom.has_value() && s_activeRoom->IsVirtualArcade())
            ? ArcadeEnvironment::GetSubRoomAt(-0.01f * currentPlacement.x, -0.01f * currentPlacement.y)
            : 0;
      }
      s_pendingTablePlacement = pendingPlacement;
      s_hasPendingTablePlacement = true;
   }

   s_roomDirty = true;
   PLOGI << std::format("{} '{}' ({}) | out=({:.1f},{:.1f},h={:.1f},yaw={:.1f},s={:.2f},minY={:.2f}) tgt=({:.1f},{:.1f},h={:.1f},yaw={:.1f},s={:.2f},minY={:.2f}) floor={:.1f}",
      fromRoomMode ? "Activating" : "Switching to",
      targetModel->hologram ? targetModel->hologram->m_name : targetModel->path.stem().string(), targetModel->tablePath.string(),
      currentPlacement.x, currentPlacement.y, currentPlacement.height, currentPlacement.yaw, currentPlacement.scale, outMinY,
      targetPlacement.x, targetPlacement.y, targetPlacement.height, targetPlacement.yaw, targetPlacement.scale, tgtMinY,
      oldFloor);
   VPinballLib::VPinballLib::Instance().RequestTableSwitch(targetModel->tablePath);
   m_player->SetCloseState(Player::CS_SWITCH_TABLE);
   return true;
#endif
}

bool HologramRoom::DeactivateActiveTable()
{
#ifndef __LIBVPINBALL__
   return false;
#else
   if (!m_player || !m_player->m_ptable || !m_player->m_vrDevice || m_player->IsRoomMode())
      return false;

   const PinTable* const table = m_player->m_ptable;
   const std::filesystem::path currentTablePath = table->m_filename;
   std::filesystem::path outgoingHologramPath = GetFolder() / currentTablePath.stem();
   outgoingHologramPath += ".hologram";

   std::shared_ptr<Model> outgoingModel;
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         if (instance.model && instance.model->path == outgoingHologramPath)
            outgoingModel = instance.model;
   }

   std::error_code ec;
   if (!outgoingModel && std::filesystem::exists(outgoingHologramPath, ec))
   {
      if (std::shared_ptr<Hologram> hologram = Hologram::Load(outgoingHologramPath); hologram)
      {
         outgoingModel = std::make_shared<Model>();
         outgoingModel->hologram = std::move(hologram);
         outgoingModel->path = outgoingHologramPath;
         outgoingModel->tablePath = currentTablePath;
         outgoingModel->tablePathChecked = true;
      }
   }

   if (outgoingModel)
   {
      const VRDevice* const vr = m_player->m_vrDevice;
      const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
      const float oldFloor = vr->GetRoomFloorHeight();
      const float tableZ = vr->GetSceneOffset().z;

      VRTableGrab::Placement currentPlacement {};
      currentPlacement.x = -100.f * center.x * VPUToMeters;
      currentPlacement.y = -100.f * center.z * VPUToMeters;
      currentPlacement.yaw = RADTOANG(atan2f(-right.z, right.x));
      currentPlacement.pitch = vr->GetTablePitch();
      currentPlacement.height = oldFloor + tableZ;
      currentPlacement.scale = vr->GetTableScale();

      const std::lock_guard lock(s_mutex);
      SyncFloor(oldFloor);
      Instance& outgoingInstance = s_instances.emplace_back();
      outgoingInstance.model = std::move(outgoingModel);
      outgoingInstance.placement = currentPlacement;
      outgoingInstance.subRoom = (s_activeRoom.has_value() && s_activeRoom->IsVirtualArcade())
         ? ArcadeEnvironment::GetSubRoomAt(-0.01f * currentPlacement.x, -0.01f * currentPlacement.y)
         : 0;
   }

   s_roomDirty = true;
   PLOGI << "Deactivating active table '" << table->m_title << "' cleanly (saving high scores) and returning to Room mode";
   VPinballLib::VPinballLib::Instance().RequestDeactivateToRoom();
   m_player->SetCloseState(Player::CS_SWITCH_TABLE);
   return true;
#endif
}

void HologramRoom::OnTableLoaded()
{
   const std::lock_guard lock(s_mutex);
   for (auto it = s_instances.begin(); it != s_instances.end();)
   {
      if (!it->switchingOut)
      {
         ++it;
         continue;
      }
      const std::shared_ptr<Model> model = it->model;
      it = s_instances.erase(it);
      if (std::ranges::none_of(s_instances, [&model](const Instance& instance) { return instance.model == model; }))
         model->Release();
   }
}

void HologramRoom::PlaceAllOnFloor(const float floorHeight)
{
   const std::lock_guard lock(s_mutex);
   for (Instance& instance : s_instances)
      instance.placement.height = floorHeight;
   s_placementFloor = floorHeight;
   s_roomDirty = true;
}

bool HologramRoom::ConsumePendingTablePlacement(VRTableGrab::Placement& placement)
{
   const std::lock_guard lock(s_mutex);
   if (!s_hasPendingTablePlacement)
      return false;
   placement = s_pendingTablePlacement;
   s_hasPendingTablePlacement = false;
   return true;
}

void HologramRoom::Model::Release()
{
   mesh = nullptr;
   displayMesh = nullptr;
   if (g_pplayer && g_pplayer->m_renderer)
      for (const std::shared_ptr<BaseTexture>& texture : { atlas, display })
         if (texture)
            g_pplayer->m_renderer->m_renderDevice->m_texMan.UnloadTexture(texture.get());
   atlas = nullptr;
   display = nullptr;
   displayFrame = -1;
}

bool HologramRoom::Model::Setup(Renderer* const renderer)
{
   if (mesh)
      return true;
   static_assert(sizeof(Hologram::Vertex) == sizeof(Vertex3D_NoTex2));
   RenderDevice* const rd = renderer->m_renderDevice;

   atlas = BaseTexture::Create(Hologram::AtlasSize, Hologram::AtlasSize, BaseTexture::SRGBA);
   if (atlas == nullptr)
      return false;
   atlas->SetName("Hologram");
   atlas->SetIsOpaque(false);
   #if defined(ENABLE_ASTC_TEXTURES)
   if (hologram->m_compressed && AstcCompressor::IsSupported())
   {
      atlas->m_astc = hologram->m_compressed;
      atlas->ReleaseData();
   }
   else
   #endif
   if (hologram->m_pixels.size() == static_cast<size_t>(Hologram::AtlasSize) * Hologram::AtlasSize * 4)
      memcpy(atlas->data(), hologram->m_pixels.data(), hologram->m_pixels.size());
   else
   {
      atlas = nullptr;
      return false;
   }

   const auto createMesh = [rd](const string& name, const Hologram::Vertex* const vertices, const size_t vertexCount, const vector<unsigned int>& indices)
   {
      auto vertexBuffer = std::make_shared<VertexBuffer>(rd, static_cast<unsigned int>(vertexCount), reinterpret_cast<const float*>(vertices));
      auto indexBuffer = std::make_shared<IndexBuffer>(rd, indices);
      return std::make_shared<MeshBuffer>(name, vertexBuffer, indexBuffer, true);
   };
   if (const Hologram::Display& source = hologram->m_display; source.IsValid())
   {
      Hologram::Vertex corners[4];
      constexpr float uv[4][2] = { { 0.f, 0.f }, { 0.f, 1.f }, { 1.f, 1.f }, { 1.f, 0.f } };
      for (int i = 0; i < 4; i++)
         corners[i] = { source.corners[i * 3], source.corners[i * 3 + 1], source.corners[i * 3 + 2], 0.f, 1.3f, 1.f, uv[i][0], uv[i][1] };
      displayMesh = createMesh("Hologram.Display"s, corners, 4, { 0, 1, 2, 0, 2, 3 });
   }
   mesh = createMesh("Hologram"s, hologram->m_vertices.data(), hologram->m_vertices.size(), hologram->m_indices);
   return true;
}

void HologramRoom::Model::UpdateDisplay(const size_t sample)
{
   const Hologram::Display& source = hologram->m_display;
   const int frame = source.samples[sample % source.samples.size()];
   if (frame == displayFrame && display)
      return;
   displayFrame = frame;
   // Dots of 4 x 4 pixels, or the plain image for screens which are not made of large dots
   const unsigned int dot = source.width <= 256 ? 4 : 1;
   const unsigned int width = source.width * dot, height = source.height * dot;
   vector<uint32_t> pixels(static_cast<size_t>(width) * height);
   const uint8_t* from = source.GetFrame(sample);
   constexpr unsigned int mask[4] = { 70, 255, 255, 70 };
   unsigned int tint[3];
   const float peak = max(max(source.tint[0], source.tint[1]), max(source.tint[2], 0.001f));
   for (int i = 0; i < 3; i++)
      tint[i] = static_cast<unsigned int>(powf(clamp(source.tint[i] / peak, 0.f, 1.f), 1.f / 2.2f) * 255.f + 0.5f);
   for (unsigned int y = 0; y < source.height; y++)
      for (unsigned int x = 0; x < source.width; x++, from += source.channels)
      {
         const unsigned int color[3] = { source.channels == 3 ? from[0] : from[0] * tint[0] / 255u, source.channels == 3 ? from[1] : from[0] * tint[1] / 255u, source.channels == 3 ? from[2] : from[0] * tint[2] / 255u };
         for (unsigned int dy = 0; dy < dot; dy++)
            for (unsigned int dx = 0; dx < dot; dx++)
            {
               const unsigned int light = dot == 1 ? 255 : mask[dx] * mask[dy] / 255;
               pixels[static_cast<size_t>(y * dot + dy) * width + x * dot + dx] = 0xFF000000u | (color[2] * light / 255) << 16 | (color[1] * light / 255) << 8 | (color[0] * light / 255);
            }
      }
   BaseTexture::Update(display, width, height, BaseTexture::SRGBA, pixels.data());
   if (display)
      display->SetIsOpaque(true);
}

void HologramRoom::Render(Renderer* const renderer, const bool isLoading)
{
   const std::lock_guard lock(s_mutex);
   SyncFloor(m_player->m_vrDevice->GetRoomFloorHeight());
   const bool isArcade = s_activeRoom.has_value() && s_activeRoom->IsVirtualArcade();
   m_player->m_vrDevice->SetSceneRange((s_instances.empty() && !isArcade) ? 0.f : 18.f);
   s_shown = !s_instances.empty() || isArcade;
   s_drawnTriangles = 0;
   if (!IsSupported() || (s_instances.empty() && !isArcade))
      return;
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;
   const double time = static_cast<double>(usec()) * 1e-6;

   renderer->SetTrackingReference();

   const float floorHeight = m_player->m_vrDevice->GetRoomFloorHeight();
   const bool inPlayZone = !m_player->IsRoomMode() && m_player->m_vrDevice->IsInPlayZone();
   Vertex3Ds viewer { 0.f, 0.f, 0.f };
   const auto isSubRoomVisible = [&viewer](const int subRoom) { return ArcadeEnvironment::IsSubRoomVisible(viewer.x, viewer.z, subRoom); };
   bool teleportActive = false;
   if (isArcade)
   {
      s_arcadeEnv.Render(renderer, floorHeight);
      viewer = m_player->m_vrDevice->GetWorldHeadPosition();
      Vertex3Ds tpOrigin, tpTarget;
      float tpFacingYaw = 0.f;
      bool tpValid = false;
      if (!inPlayZone && m_player->m_vrDevice->GetTeleportArc(tpOrigin, tpTarget, tpFacingYaw, tpValid))
      {
         teleportActive = true;
         std::vector<ArcadeEnvironment::PlaySpot> playSpots;
         auto addSpot = [&](const float plX, const float plY, const float yawDeg, const float scale, const float maxZ)
         {
            const float sc = max(scale, 0.1f);
            const float yaw = ANGTORAD(yawDeg), c = cosf(yaw), s = sinf(yaw);
            const float distFront = maxZ * sc + 0.30f;
            const float sx = s * distFront - 0.01f * plX;
            const float sz = c * distFront - 0.01f * plY;
            if (ArcadeEnvironment::IsWalkable(sx, sz))
               playSpots.push_back({ sx, sz, yaw });
         };
         for (const Instance& inst : s_instances)
         {
            if (inst.switchingOut || !inst.model || !inst.model->hologram)
               continue;
            if (!isSubRoomVisible(inst.subRoom))
               continue;
            float bMinX, bMaxX, bMinZ, bMaxZ;
            GetCabinetFootprintXZ(*inst.model->hologram, bMinX, bMaxX, bMinZ, bMaxZ);
            addSpot(inst.placement.x, inst.placement.y, inst.placement.yaw, inst.placement.scale, bMaxZ);
         }
         if (!m_player->IsRoomMode() && m_player->m_ptable)
         {
            const PinTable* const tbl = m_player->m_ptable;
            const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
            const float centerX = 0.5f * (tbl->m_left + tbl->m_right), centerY = 0.5f * (tbl->m_top + tbl->m_bottom);
            const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
            const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
            const float plX = -100.f * center.x * VPUToMeters;
            const float plY = -100.f * center.z * VPUToMeters;
            const float yawDeg = RADTOANG(atan2f(-right.z, right.x));
            const float scale = m_player->m_vrDevice->GetTableScale();
            const int activeSubRoom = ArcadeEnvironment::GetSubRoomAt(-0.01f * plX, -0.01f * plY);
            if (isSubRoomVisible(activeSubRoom))
            {
               const float halfL = clamp(0.5f * (tbl->m_bottom - tbl->m_top) * VPUToMeters + 0.08f, 0.45f, 0.72f);
               addSpot(plX, plY, yawDeg, scale, halfL);
            }
         }
         s_arcadeEnv.RenderTeleportArc(renderer, tpOrigin, tpTarget, tpFacingYaw, tpValid, floorHeight, playSpots);
      }
   }

   // Render gold floor selection halo + compact 3D controller models ONLY when not playing
   // (and suppress selection ring while actively aiming the teleport arc so only one visual is active)
   if (!inPlayZone)
   {
      const bool moveMode = m_player->m_vrDevice->IsViewAdjustMode();
      bool hasSelection = false;
      Vertex3Ds selCenter { 0.f, 0.f, 0.f };
      float selRadius = 0.55f;
      const Instance* visibleSelInst = nullptr;
      if (!teleportActive)
      {
         const Instance* selInst = nullptr;
         for (const Instance& inst : s_instances)
            if (inst.pointed && !inst.switchingOut)
            {
               selInst = &inst;
               break;
            }
         if (!selInst && s_selectedIndex >= 0 && static_cast<size_t>(s_selectedIndex) < s_instances.size() && !s_instances[s_selectedIndex].switchingOut)
            selInst = &s_instances[s_selectedIndex];
         if (selInst && (!isArcade || isSubRoomVisible(selInst->subRoom)))
         {
            visibleSelInst = selInst;
            hasSelection = true;
            selCenter = { -0.01f * selInst->placement.x, 0.f, -0.01f * selInst->placement.y };
            selRadius = max(0.35f, 0.62f * selInst->placement.scale);
         }
         else if ((moveMode || s_activeRoom.has_value()) && !isLoading && s_activeTablePointed.load() && !m_player->IsRoomMode() && m_player->m_ptable)
         {
            // Highlight the pointed active table in Move Mode (cyan) and Holodeck Browse Mode (gold, Trigger to deactivate)
            const PinTable* const tbl = m_player->m_ptable;
            const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
            const float centerX = 0.5f * (tbl->m_left + tbl->m_right), centerY = 0.5f * (tbl->m_top + tbl->m_bottom);
            const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
            const float wx = center.x * VPUToMeters;
            const float wz = center.z * VPUToMeters;
            const int activeSubRoom = ArcadeEnvironment::GetSubRoomAt(wx, wz);
            if (!isArcade || isSubRoomVisible(activeSubRoom))
            {
               hasSelection = true;
               selCenter = { wx, 0.f, wz };
               selRadius = max(0.35f, 0.62f * m_player->m_vrDevice->GetTableScale());
            }
         }
      }
      VRDevice::ControllerPose leftPose, rightPose;
      m_player->m_vrDevice->GetControllerPoses(leftPose, rightPose);
      ArcadeEnvironment::HandMarker handMarkers[2];
      handMarkers[0].tracked = leftPose.tracked;
      handMarkers[0].position = leftPose.position;
      handMarkers[0].orientation[0] = leftPose.orientation.x; handMarkers[0].orientation[1] = leftPose.orientation.y;
      handMarkers[0].orientation[2] = leftPose.orientation.z; handMarkers[0].orientation[3] = leftPose.orientation.w;
      handMarkers[1].tracked = rightPose.tracked;
      handMarkers[1].position = rightPose.position;
      handMarkers[1].orientation[0] = rightPose.orientation.x; handMarkers[1].orientation[1] = rightPose.orientation.y;
      handMarkers[1].orientation[2] = rightPose.orientation.z; handMarkers[1].orientation[3] = rightPose.orientation.w;
      std::vector<ArcadeEnvironment::HoverBillboard> billboards;
      const bool showHelp = !isLoading && s_showHelpBillboards.load();
      const bool hasActiveTbl = !m_player->IsRoomMode() && m_player->m_ptable != nullptr;
      ArcadeEnvironment::ControllerContext ctrlCtx;
      ctrlCtx.isArcade = isArcade;
      ctrlCtx.isHolodeck = s_activeRoom.has_value();
      ctrlCtx.hasActiveTable = hasActiveTbl;
      ctrlCtx.nearActiveTable = hasActiveTbl && m_player->m_vrDevice->IsNearActiveTable();
      ctrlCtx.pointingHologram = (visibleSelInst != nullptr);
      ctrlCtx.pointingActiveTable = (!visibleSelInst && hasActiveTbl && s_activeTablePointed.load());
      ctrlCtx.isGripping = moveMode && (s_holdingAny.load() || m_player->m_vrDevice->IsHoldingTable());
      s_arcadeEnv.RenderSelectionAndControllers(renderer, hasSelection, selCenter, selRadius, moveMode, handMarkers, true, floorHeight,
         ctrlCtx, showHelp ? &billboards : nullptr);

      // Hovering head-facing 3D instruction billboards over active machine, over selected hologram, & attached to controller buttons
      if (showHelp)
      {
         const float floorY = 0.01f * floorHeight;
         const Vertex3Ds headPos = m_player->m_vrDevice->GetWorldHeadPosition();
         const bool showActiveCard = !m_player->IsRoomMode() && m_player->m_ptable
            && (!moveMode || (s_activeTablePointed.load() && !visibleSelInst));
         if (showActiveCard)
         {
            const PinTable* const tbl = m_player->m_ptable;
            const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
            const float centerX = 0.5f * (tbl->m_left + tbl->m_right), centerY = 0.5f * (tbl->m_top + tbl->m_bottom);
            const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
            const float wx = center.x * VPUToMeters;
            const float wz = center.z * VPUToMeters;
            const int activeSubRoom = ArcadeEnvironment::GetSubRoomAt(wx, wz);
            if (!isArcade || isSubRoomVisible(activeSubRoom))
            {
               const float sc = max(m_player->m_vrDevice->GetTableScale(), 0.20f);
               const bool nearTable = m_player->m_vrDevice->IsNearActiveTable();
               // Top card hovers linearly above the actual playfield + scaled backbox top (clamped below 2.95m ceiling)
               const float topY = center.y * VPUToMeters + 0.96f * sc;
               const float margin = clamp(0.18f * sc, 0.06f, 0.22f);
               ArcadeEnvironment::HoverBillboard bb;
               bb.position = { wx, clamp(topY + margin, floorY + 0.28f, floorY + 2.52f), wz };
               bb.width = clamp(0.88f * sc, 0.36f, 0.96f);
               bb.height = bb.width * 0.25f;
               bb.cyanBorder = true;
               if (moveMode)
               {
                  bb.title = "ACTIVE TABLE - MOVE MODE";
                  bb.line1 = "GRIP: MOVE    BOTH GRIPS: SCALE";
                  bb.line2 = isArcade ? "HOLD GRIP + STICKS: CARRY / TILT    Y: DONE" : "HOLD GRIP + R-STICK: ROTATE / TILT    Y: DONE";
               }
               else
               {
                  bb.title = "ACTIVE TABLE";
                  if (s_activeRoom.has_value())
                     bb.line1 = nearTable ? "PRESS X: PLAY    TRIGGER: DEACTIVATE" : "MOVE CLOSER FOR X    TRIGGER: DEACTIVATE";
                  else
                     bb.line1 = nearTable ? "PRESS X: ENTER PLAY MODE" : "MOVE CLOSER TO PRESS X FOR PLAY MODE";
                  bb.line2 = isArcade ? "PRESS Y: MOVE TABLE    STICKS: WALK / TELEPORT" : "PRESS Y: MOVE TABLE";
               }
               billboards.push_back(std::move(bb));
            }
         }
         if (visibleSelInst && visibleSelInst->model && visibleSelInst->model->hologram)
         {
            const Hologram& holo = *visibleSelInst->model->hologram;
            const float sc = max(visibleSelInst->placement.scale, 0.20f);
            std::string shortName = holo.m_name;
            if (const size_t paren = shortName.find('('); paren != std::string::npos && paren > 2)
               shortName = shortName.substr(0, paren);
            while (!shortName.empty() && shortName.back() == ' ')
               shortName.pop_back();
            if (shortName.size() > 26)
               shortName = shortName.substr(0, 26);

            ArcadeEnvironment::HoverBillboard bb;
            const float baseY = holo.m_min[1] > 0.05f ? -holo.m_min[1] : 0.f;
            const float topY = 0.01f * visibleSelInst->placement.height + (holo.m_max[1] + baseY) * sc;
            const float margin = clamp(0.18f * sc, 0.06f, 0.22f);
            bb.position = { selCenter.x, clamp(topY + margin, floorY + 0.28f, floorY + 2.52f), selCenter.z };
            bb.width = clamp(0.88f * sc, 0.36f, 0.96f);
            bb.height = bb.width * 0.25f;
            bb.cyanBorder = moveMode;
            if (moveMode)
            {
               bb.title = shortName + " - MOVE";
               bb.line1 = "GRIP: MOVE    BOTH GRIPS: SCALE";
               bb.line2 = isArcade ? "HOLD GRIP + STICKS: CARRY / TILT    Y: DONE" : "HOLD GRIP + R-STICK: ROTATE / TILT    Y: DONE";
            }
            else
            {
               bb.title = shortName;
               bb.line1 = "RIGHT TRIGGER: ACTIVATE TABLE";
               bb.line2 = "PRESS Y: REPOSITION TABLE";
            }
            billboards.push_back(std::move(bb));
         }
         if (!billboards.empty())
            s_arcadeEnv.RenderHoverBillboards(renderer, headPos, billboards);
      }
   }
   else if (s_activeRoom.has_value() && !isLoading && s_showHelpBillboards.load() && !m_player->IsRoomMode() && m_player->m_ptable)
   {
      // Side card beside the active table explaining Play Mode controls (only shown once in Play Mode)
      const PinTable* const tbl = m_player->m_ptable;
      const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (tbl->m_left + tbl->m_right), centerY = 0.5f * (tbl->m_top + tbl->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      const Vertex3Ds rightVec = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
      const float wx = center.x * VPUToMeters;
      const float wz = center.z * VPUToMeters;
      const float sc = max(m_player->m_vrDevice->GetTableScale(), 0.25f);
      const float floorY = 0.01f * floorHeight;
      const float rlen = max(hypotf(rightVec.x, rightVec.z), 0.001f);
      const float rx = rightVec.x / rlen, rz = rightVec.z / rlen;
      const float sideOffset = max(0.72f, 0.90f * sc);

      std::vector<ArcadeEnvironment::HoverBillboard> billboards;
      ArcadeEnvironment::HoverBillboard sideBB;
      sideBB.position = { wx + rx * sideOffset, clamp(center.y * VPUToMeters + 0.45f * sc, floorY + 0.40f, floorY + 1.65f), wz + rz * sideOffset };
      sideBB.width = 0.88f;
      sideBB.height = 0.22f;
      sideBB.cyanBorder = true;
      sideBB.title = "PLAY MODE - PRESS X TO EXIT";
      sideBB.line1 = "TRIGGERS: FLIPPERS    GRIPS: MAGNA / LUT";
      sideBB.line2 = "L-STICK: NUDGE    R-STICK: PLUNGER    A: START  B: COIN";
      billboards.push_back(std::move(sideBB));
      s_arcadeEnv.RenderHoverBillboards(renderer, m_player->m_vrDevice->GetWorldHeadPosition(), billboards);
   }

   if (s_instances.empty())
   {
      rd->ResetRenderState();
      renderer->SetSpaceReference(PartGroupData::SpaceReference::SR_PLAYFIELD, true);
      return;
   }

   struct Visible
   {
      Instance* instance;
      float distance; // Meters, at real size
      float angle; // From the direction the head is looking to, in degrees
   };
   vector<Visible> visible;
   for (Instance& instance : s_instances)
   {
      if (isArcade && !isSubRoomVisible(instance.subRoom))
         continue;
      if (!instance.model->Setup(renderer))
         continue;
      // Skip the ones which are out of view
      const Hologram& hologram = *instance.model->hologram;
      renderer->UpdateBasicShaderMatrix(GetPlacementMatrix(instance.placement, hologram));
      bool isVisible = false;
      for (int eye = 0; eye < rd->m_nEyes; eye++)
      {
         const Matrix3D& mvp = renderer->GetMVP().GetModelViewProj(eye);
         unsigned int outside = 0x1F;
         for (int i = 0; i < 8; i++)
         {
            const float x = (i & 1) ? hologram.m_min[0] : hologram.m_max[0], y = (i & 2) ? hologram.m_min[1] : hologram.m_max[1], z = (i & 4) ? hologram.m_min[2] : hologram.m_max[2];
            const float xp = mvp._11 * x + mvp._21 * y + mvp._31 * z + mvp._41;
            const float yp = mvp._12 * x + mvp._22 * y + mvp._32 * z + mvp._42;
            const float wp = mvp._14 * x + mvp._24 * y + mvp._34 * z + mvp._44;
            outside &= (xp < -wp ? 0x01 : 0) | (xp > wp ? 0x02 : 0) | (yp < -wp ? 0x04 : 0) | (yp > wp ? 0x08 : 0) | (wp <= 0.f ? 0x10 : 0);
         }
         isVisible |= outside == 0;
      }
      if (!isVisible)
      {
         instance.detail = Hologram::Far; // So that nothing changes in front of the player: the best one is used again as soon as it is looked at
         continue;
      }
      // From the place where it is the most detailed: the middle of the playfield
      const Vertex3Ds center = renderer->GetMVP().GetModelView(0).MultiplyVectorNoPerspective({ 0.f, 1.f, 0.f });
      const float physicalDistance = sqrtf(center.x * center.x + center.y * center.y + center.z * center.z) * VPUToMeters;
      // Miniature tables inspected up close should stay high detail instead of dropping LOD due to dividing by a small scale.
      // Use physical distance when close (< 1.2m), smoothly blending to a mild scale factor only at longer distances.
      const float scaleFactor = std::lerp(1.f, max(instance.placement.scale, 0.65f), clamp((physicalDistance - 1.2f) / 1.5f, 0.f, 1.f));
      const float distance = physicalDistance / scaleFactor;
      visible.push_back({ &instance, distance, RADTOANG(atan2f(sqrtf(center.x * center.x + center.y * center.y), -center.z)) });
   }

   // Level of detail: keep Near/Medium detail across the sub-room so thin cabinet fronts (like coin doors) stay solid
   std::ranges::sort(visible, [](const Visible& a, const Visible& b) { return a.distance < b.distance; });
   size_t nearCount = 0, budget = 950000;
   for (const Visible& item : visible)
   {
      Hologram::Detail& detail = item.instance->detail;
      const Hologram& hologram = *item.instance->model->hologram;
      // Margins avoid going back and forth between two levels
      const float nearDistance = detail == Hologram::Near ? 4.2f : 3.6f, mediumDistance = detail == Hologram::Far ? 8.5f : 9.2f, nearAngle = detail == Hologram::Near ? 55.f : 48.f;
      const auto fits = [&](const Hologram::Detail wanted) { return hologram.GetTriangleCount(wanted) <= budget; };
      if (item.distance < nearDistance && item.angle < nearAngle && nearCount < 3 && fits(Hologram::Near))
      {
         detail = Hologram::Near;
         nearCount++;
      }
      else
         detail = item.distance < mediumDistance && fits(Hologram::Medium) ? Hologram::Medium : Hologram::Far;
      const size_t count = hologram.GetTriangleCount(detail);
      budget -= min(budget, count);
      s_drawnTriangles += count;
   }

   std::ranges::reverse(visible); // Transparent parts are drawn from the furthest
   // Standardized Holodeck lighting so holograms look identical regardless of which table is active or loading
   if (!s_holodeckEnvTex)
   {
      s_holodeckEnvTex = std::shared_ptr<BaseTexture>(BaseTexture::CreateFromFile(g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Assets, "EnvMap.webp")));
      if (s_holodeckEnvTex)
      {
         const unsigned int envH = min(s_holodeckEnvTex->height(), 256u) / 8;
         s_holodeckRadianceTex = renderer->EnvmapPrecalc(s_holodeckEnvTex, envH * 2, envH);
         if (s_holodeckRadianceTex)
         {
            const unsigned int w = s_holodeckRadianceTex->width();
            double sum = 0.;
            for (unsigned int x = 0; x < w; x++)
            {
               float rgb[3] = { 1.f, 1.f, 1.f };
               for (unsigned int c = 0; c < 3; c++)
                  switch (s_holodeckRadianceTex->m_format)
                  {
                  case BaseTexture::RGB_FP32: rgb[c] = static_cast<const float*>(s_holodeckRadianceTex->datac())[x * 3 + c]; break;
                  case BaseTexture::RGB_FP16: rgb[c] = half2float(static_cast<const unsigned short*>(s_holodeckRadianceTex->datac())[x * 3 + c]); break;
                  case BaseTexture::SRGB: rgb[c] = InvsRGB(static_cast<float>(static_cast<const uint8_t*>(s_holodeckRadianceTex->datac())[x * 3 + c]) * static_cast<float>(1. / 255.)); break;
                  default: break;
                  }
               sum += 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
            }
            s_holodeckEnvIrradiance = static_cast<float>(sum / max(w, 1u));
         }
      }
   }
   const std::shared_ptr<Sampler> environment = s_holodeckEnvTex ? rd->m_texMan.LoadTexture(s_holodeckEnvTex.get(), false) : renderer->GetEnvironment();
   const std::shared_ptr<Sampler> radiance = s_holodeckRadianceTex ? rd->m_texMan.LoadTexture(s_holodeckRadianceTex.get(), false) : renderer->GetEnvironmentRadiance();
   const float surfaceLight = isArcade ? 0.42f : 0.52f;
   const float envScale = isArcade ? 1.25f : 1.60f;
   const float otherLight = max(0.f, surfaceLight - envScale * s_holodeckEnvIrradiance); // Lamps above the table
   int rank = 0;
   for (const Visible& item : visible)
   {
      const Instance& instance = *item.instance;
      Model& model = *instance.model;
      const Hologram& hologram = *model.hologram;
      renderer->UpdateBasicShaderMatrix(GetPlacementMatrix(instance.placement, hologram));
      auto lamps = std::make_shared<vector<vec4>>(Shader::HologramUniformCount + Shader::HologramUniform2Count + Shader::HologramMaterialUniformCount);
      vector<vec4> values(Hologram::MaxLamps);
      hologram.GetLamps(time, instance.grab.IsHolding() ? 1.7f : instance.pointed ? 1.35f : 1.f, surfaceLight, reinterpret_cast<float*>(values.data()));
      constexpr size_t firstLamps = Shader::HologramUniformCount - 1; // Followed by what is needed to draw
      std::copy_n(values.begin(), firstLamps, lamps->begin());
      std::copy(values.begin() + firstLamps, values.end(), lamps->begin() + Shader::HologramUniformCount);
      (*lamps)[firstLamps] = vec4(hologram.m_pull[instance.detail] * instance.placement.scale / VPUToMeters, 0.f, 0.f, 0.f);
      (*lamps)[Shader::HologramUniformCount + Shader::HologramUniform2Count + Hologram::MaxMaterials * 2] = vec4(0.f, otherLight, envScale, static_cast<float>(environment->GetHeight()));
      static_assert(Hologram::MaxLamps + 1 == Shader::HologramUniformCount + Shader::HologramUniform2Count && Shader::HologramUniformCount <= 255 && Shader::HologramUniform2Count <= 255 && Shader::HologramMaterialUniformCount <= 255);
      static_assert(Hologram::MaxMaterials * 2 + 1 == Shader::HologramMaterialUniformCount && sizeof(Hologram::Material) == 2 * sizeof(vec4));
      if (!hologram.m_materials.empty())
         memcpy(static_cast<void*>(lamps->data() + Shader::HologramUniformCount + Shader::HologramUniform2Count), hologram.m_materials.data(), hologram.m_materials.size() * sizeof(Hologram::Material));
      rd->m_hologramLamps = lamps;
      shader->SetVector(ShaderUniform::staticColor_Alpha, 1.f, 1.f, 1.f, 1.f);
      shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
      shader->SetTexture(ShaderUniform::tex_base_color, model.atlas.get(), false, SamplerFilter::SF_ANISOTROPIC, SamplerAddressMode::SA_CLAMP,
         SamplerAddressMode::SA_CLAMP);
      static constexpr Vertex3Ds pos { 0.f, 0.f, 0.f };
      uint32_t start = 0;
      for (int detail = 0; detail < instance.detail; detail++)
         for (const Hologram::Run& run : hologram.m_runs[detail])
            start += run.count;
      int call = 0;
      for (const Hologram::Run& run : hologram.m_runs[instance.detail])
      {
         const int pass = static_cast<int>(run.pass);
         const uint32_t count = run.count;
         if (count == 0)
            continue;
         const bool isTransparent = pass >= Hologram::Alpha;
         rd->m_hologramPass = pass;
         rd->m_hologramEnvironment = Hologram::HasMaterial(pass) ? environment : nullptr;
         rd->m_hologramRadiance = Hologram::HasMaterial(pass) ? radiance : nullptr;
         rd->ResetRenderState();
         rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE); // Machines are often modeled with single sided panels
         if (!isTransparent)
            rd->SetRenderState(RenderState::ZFUNC, RenderState::Z_LESS);
         if (isTransparent)
         {
            rd->SetRenderState(RenderState::ZWRITEENABLE, pass == Hologram::Alpha ? RenderState::RS_TRUE : RenderState::RS_FALSE);
            rd->SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_TRUE);
            rd->SetRenderState(RenderState::SRCBLEND, pass == Hologram::Glow ? RenderState::SRC_ALPHA : RenderState::ONE);
            rd->SetRenderState(RenderState::DESTBLEND, pass == Hologram::Glow ? RenderState::INVSRC_COLOR : RenderState::INVSRC_ALPHA);
            rd->SetRenderState(RenderState::BLENDOP, pass == Hologram::Glow ? RenderState::BLENDOP_REVSUBTRACT : RenderState::BLENDOP_ADD);
         }
         // The highest depth is drawn first: before the transparent parts of the table
         rd->DrawMesh(shader, isTransparent, pos, isTransparent ? 50000.f - static_cast<float>(rank * 64 + call) : -10000.f - static_cast<float>(pass), model.mesh, RenderDevice::TRIANGLELIST, start, count);
         start += count;
         call++;
      }
      if (model.displayMesh)
      {
         model.UpdateDisplay(static_cast<size_t>(time * Hologram::SampleRate));
         if (model.display)
         {
            rd->m_hologramPass = Hologram::Opaque;
            rd->m_hologramEnvironment = nullptr;
            rd->m_hologramRadiance = nullptr;
            rd->ResetRenderState();
            rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
            shader->SetTexture(ShaderUniform::tex_base_color, model.display.get(), false, SamplerFilter::SF_ANISOTROPIC, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
            rd->DrawMesh(shader, false, pos, -10010.f, model.displayMesh, RenderDevice::TRIANGLELIST, 0, 6);
         }
      }
      rank++;
   }
   rd->m_hologramLamps = nullptr;
   rd->m_hologramEnvironment = nullptr;
   rd->m_hologramRadiance = nullptr; // Must not outlive the renderer
   rd->ResetRenderState();
   renderer->SetSpaceReference(PartGroupData::SpaceReference::SR_PLAYFIELD, true);
}

bool HologramRoom::IsInsideAnyMachine(const float x, const float z, const ActiveTableBox* const activeTable, const float sideMargin, const float frontMargin)
{
   auto checkBox = [&](const float plX, const float plY, const float yawDeg, const float scale, const float bMinX, const float bMaxX, const float bMinZ, const float bMaxZ) -> bool
   {
      const float sc = max(scale, 0.1f);
      const float yaw = ANGTORAD(yawDeg), c = cosf(yaw), s = sinf(yaw);
      const float dx = x + 0.01f * plX, dz = z + 0.01f * plY;
      const float lx = (c * dx - s * dz) / sc;
      const float lz = (s * dx + c * dz) / sc;
      const float ms = sideMargin / sc;
      const float mf = frontMargin / sc;
      return lx >= bMinX - ms && lx <= bMaxX + ms && lz >= bMinZ - ms && lz <= bMaxZ + mf;
   };
   if (activeTable && activeTable->valid
      && checkBox(activeTable->x, activeTable->y, activeTable->yaw, activeTable->scale, activeTable->minX, activeTable->maxX, activeTable->minZ, activeTable->maxZ))
      return true;
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
   {
      if (instance.switchingOut || !instance.model || !instance.model->hologram)
         continue;
      const VRTableGrab::Placement& pl = instance.placement;
      float bMinX, bMaxX, bMinZ, bMaxZ;
      GetCabinetFootprintXZ(*instance.model->hologram, bMinX, bMaxX, bMinZ, bMaxZ);
      if (checkBox(pl.x, pl.y, pl.yaw, pl.scale, bMinX, bMaxX, bMinZ, bMaxZ))
         return true;
   }
   return false;
}

void HologramRoom::ResolveMachineCollision(const float fromX, const float fromZ, float& toX, float& toZ, const ActiveTableBox* const activeTable, const float sideMargin, const float frontMargin)
{
   auto resolveBox = [&](const float plX, const float plY, const float yawDeg, const float scale, const float bMinX, const float bMaxX, const float bMinZ, const float bMaxZ)
   {
      const float sc = max(scale, 0.1f);
      const float yaw = ANGTORAD(yawDeg), c = cosf(yaw), s = sinf(yaw);
      const float ms = sideMargin / sc;
      const float mf = frontMargin / sc;
      const float minX = bMinX - ms, maxX = bMaxX + ms;
      const float minZ = bMinZ - ms, maxZ = bMaxZ + mf;

      // Transform target into machine's local XZ
      const float dx = toX + 0.01f * plX, dz = toZ + 0.01f * plY;
      float lx = (c * dx - s * dz) / sc;
      float lz = (s * dx + c * dz) / sc;
      if (lx <= minX || lx >= maxX || lz <= minZ || lz >= maxZ)
         return;

      // Push out along the shallowest penetration axis so player smoothly slides around the cabinet
      const float penLeft = lx - minX;
      const float penRight = maxX - lx;
      const float penBack = lz - minZ;
      const float penFront = maxZ - lz;
      const float minPen = min(min(penLeft, penRight), min(penBack, penFront));
      if (minPen == penLeft)
         lx = minX;
      else if (minPen == penRight)
         lx = maxX;
      else if (minPen == penBack)
         lz = minZ;
      else
         lz = maxZ;

      // Transform back to world XZ
      toX = (c * lx + s * lz) * sc - 0.01f * plX;
      toZ = (-s * lx + c * lz) * sc - 0.01f * plY;
   };
   if (activeTable && activeTable->valid)
      resolveBox(activeTable->x, activeTable->y, activeTable->yaw, activeTable->scale, activeTable->minX, activeTable->maxX, activeTable->minZ, activeTable->maxZ);
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
   {
      if (instance.switchingOut || !instance.model || !instance.model->hologram)
         continue;
      const VRTableGrab::Placement& pl = instance.placement;
      float bMinX, bMaxX, bMinZ, bMaxZ;
      GetCabinetFootprintXZ(*instance.model->hologram, bMinX, bMaxX, bMinZ, bMaxZ);
      resolveBox(pl.x, pl.y, pl.yaw, pl.scale, bMinX, bMaxX, bMinZ, bMaxZ);
   }
}

bool HologramRoom::FindTeleportSnapSpot(const float aimX, const float aimZ, const ActiveTableBox* const activeTable, float& outX, float& outZ, float& outFacingYawRad, const float snapRadius)
{
   float bestScore = snapRadius;
   bool found = false;
   auto testMachine = [&](const float plX, const float plY, const float yawDeg, const float scale, const float bMinX, const float bMaxX, const float bMinZ, const float bMaxZ)
   {
      const float sc = max(scale, 0.1f);
      const float yaw = ANGTORAD(yawDeg), c = cosf(yaw), s = sinf(yaw);
      const float distFront = bMaxZ * sc + 0.30f; // Ideal playing distance right in front of the lockdown bar
      const float spotX = s * distFront - 0.01f * plX;
      const float spotZ = c * distFront - 0.01f * plY;
      if (!ArcadeEnvironment::IsWalkable(spotX, spotZ))
         return;

      // Distance from teleport aim point to this Play Spot
      float score = hypotf(aimX - spotX, aimZ - spotZ);
      // Also snap cleanly if the user points directly at the machine's cabinet footprint
      const float dx = aimX + 0.01f * plX, dz = aimZ + 0.01f * plY;
      const float lx = (c * dx - s * dz) / sc;
      const float lz = (s * dx + c * dz) / sc;
      if (lx >= bMinX - 0.15f && lx <= bMaxX + 0.15f && lz >= bMinZ - 0.15f && lz <= bMaxZ + 0.25f)
         score = min(score, 0.35f);

      if (score < bestScore)
      {
         bestScore = score;
         outX = spotX;
         outZ = spotZ;
         outFacingYawRad = yaw;
         found = true;
      }
   };
   if (activeTable && activeTable->valid)
      testMachine(activeTable->x, activeTable->y, activeTable->yaw, activeTable->scale, activeTable->minX, activeTable->maxX, activeTable->minZ, activeTable->maxZ);
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
   {
      if (instance.switchingOut || !instance.model || !instance.model->hologram)
         continue;
      const VRTableGrab::Placement& pl = instance.placement;
      float bMinX, bMaxX, bMinZ, bMaxZ;
      GetCabinetFootprintXZ(*instance.model->hologram, bMinX, bMaxX, bMinZ, bMaxZ);
      testMachine(pl.x, pl.y, pl.yaw, pl.scale, bMinX, bMaxX, bMinZ, bMaxZ);
   }
   return found;
}

void HologramRoom::AddHeldYawOffset(const float deltaYawDeg)
{
   float cur = s_pendingHeldYawDeg.load(std::memory_order_relaxed);
   while (!s_pendingHeldYawDeg.compare_exchange_weak(cur, cur + deltaYawDeg, std::memory_order_relaxed)) {}
}

void HologramRoom::AddHeldPitchOffset(const float deltaPitchDeg)
{
   float cur = s_pendingHeldPitchDeg.load(std::memory_order_relaxed);
   while (!s_pendingHeldPitchDeg.compare_exchange_weak(cur, cur + deltaPitchDeg, std::memory_order_relaxed)) {}
}

void HologramRoom::UpdateGrab(const bool grabEnabled, const bool allowPointActivate, const bool hasActiveTable, VRTableGrab::Hand hands[2], const VRTableGrab::Hand aimHands[2], const bool triggerHeld[2],
   const Matrix3D& playfieldToTracking, const float tableWidth, const float tableTop, const float tableBottom, const bool hasFloor, const float floor, bool& pointingAtActiveTable)
{
   static Instance* held[2] = {}; // For each hand. Only compared, as the list may change
   static bool wasHolding[2] = {};
   static bool wasTriggerHeld[2] = {};
   static bool anyMovedDuringGrab = false;

   pointingAtActiveTable = false;
   const std::unique_lock lock(s_mutex);
   for (Instance& instance : s_instances)
      instance.pointed = false;
   s_pointedName.clear();
   s_pointerActive = false;
   s_pointerHit = false;

   if (s_instances.empty() && !hasActiveTable)
   {
      s_holdingAny = false;
      return;
   }
   if (!grabEnabled && !allowPointActivate)
   {
      s_holdingAny = false;
      held[0] = held[1] = nullptr;
      wasHolding[0] = hands[0].holding;
      wasHolding[1] = hands[1].holding;
      wasTriggerHeld[0] = triggerHeld[0];
      wasTriggerHeld[1] = triggerHeld[1];
      if (anyMovedDuringGrab)
      {
         anyMovedDuringGrab = false;
         s_roomDirty = true;
      }
      const VRTableGrab::Hand released[2];
      for (Instance& instance : s_instances)
         instance.grab.Update(released, {}, instance.placement);
      return;
   }

   // Only the horizontal direction is used: it does not depend on how the controller is held, and tables stand on the floor.
   // 'toLocal' gives the position in the axis of an object from the one of the room, and the size of its unit in meters
   const auto getDistance = [](const float x, const float z, const float dx, const float dz, const float minX, const float maxX, const float minZ, const float maxZ)
   {
      float enter = 0.f, leave = 6.f; // Meters
      for (const auto& [p, d, low, high] : { std::array { x, dx, minX, maxX }, std::array { z, dz, minZ, maxZ } })
      {
         if (fabsf(d) < 1e-5f)
         {
            if (p < low || p > high)
               return FLT_MAX;
            continue;
         }
         const float a = (low - p) / d, b = (high - p) / d;
         enter = max(enter, min(a, b));
         leave = min(leave, max(a, b));
      }
      return enter <= leave ? enter : FLT_MAX;
   };
   const Matrix3D toPlayfield = hasActiveTable ? Matrix3D::MatrixInverse(playfieldToTracking) : Matrix3D::MatrixIdentity();
   // Single-controller selection: always use the right controller (falling back to left only if right is not tracked)
   const int selectHand = aimHands[1].holding ? 1 : 0;
   constexpr float maxActivateDist = 2.3f; // Must be near enough to play to select/activate in Browse/Walk mode
   const float maxSelectDist = grabEnabled ? 6.0f : maxActivateDist;
   // Raycast once from the selection controller (Right controller, falling back to Left if Right is not tracked)
   Instance* selectedPointed = nullptr;
   int selectedPointedIndex = -1;
   bool hitActiveTable = false;
   {
      const VRTableGrab::Hand& aim = aimHands[selectHand];
      const float* const q = aim.orientation;
      const float fx = -2.f * (q[0] * q[2] + q[3] * q[1]);
      const float fz = 2.f * (q[0] * q[0] + q[1] * q[1]) - 1.f;
      float dx = fx, dz = fz;
      const float length = sqrtf(dx * dx + dz * dz);
      const VRTableGrab::Vec& p = aim.position;
      if (aim.holding && length > 0.15f && (p.x != 0.f || p.y != 0.f || p.z != 0.f)) // Tracked aim pose
      {
         dx /= length;
         dz /= length;
         float best = maxSelectDist;
         if (hasActiveTable)
         {
            // The real table, its position being the one of its playfield
            const Vertex3Ds from = toPlayfield.MultiplyVectorNoPerspective({ p.x / VPUToMeters, playfieldToTracking._42, p.z / VPUToMeters });
            const Vertex3Ds to = toPlayfield.MultiplyVectorNoPerspective({ (p.x + dx) / VPUToMeters, playfieldToTracking._42, (p.z + dz) / VPUToMeters });
            const float activeDist = getDistance(from.x, from.y, to.x - from.x, to.y - from.y, -60.f, tableWidth + 60.f, tableTop - 200.f, tableBottom + 100.f);
            if (activeDist < best)
            {
               best = activeDist;
               hitActiveTable = true;
            }
         }
         for (size_t i = 0; i < s_instances.size(); i++)
         {
            Instance& instance = s_instances[i];
            if (instance.switchingOut)
               continue;
            const VRTableGrab::Placement& placement = instance.placement;
            const Hologram& hologram = *instance.model->hologram;
            float bMinX, bMaxX, bMinZ, bMaxZ;
            GetCabinetFootprintXZ(hologram, bMinX, bMaxX, bMinZ, bMaxZ);
            const float yaw = ANGTORAD(placement.yaw), c = cosf(yaw) / placement.scale, s = sinf(yaw) / placement.scale;
            const float x = p.x + 0.01f * placement.x, z = p.z + 0.01f * placement.y;
            const float distance = getDistance(c * x - s * z, s * x + c * z, c * dx - s * dz, s * dx + c * dz,
               bMinX - 0.12f, bMaxX + 0.12f, bMinZ - 0.12f, bMaxZ + 0.12f);
            if (distance < best)
            {
               best = distance;
               selectedPointed = &instance;
               selectedPointedIndex = static_cast<int>(i);
               hitActiveTable = false;
            }
         }
      }
   }

   pointingAtActiveTable = hitActiveTable;
   if (grabEnabled)
   {
      // Release any hand that let go of Grip first
      for (int hand = 0; hand < 2; hand++)
         if (!hands[hand].holding)
            held[hand] = nullptr;

      // Either Left or Right Grip can initiate grabbing the pointed machine, and the other Grip joins for 2-hand move/scale
      for (int hand = 0; hand < 2; hand++)
      {
         if (hands[hand].holding && !wasHolding[hand])
         {
            const int other = 1 - hand;
            if (hands[other].holding && wasHolding[other])
               held[hand] = held[other]; // Join whatever the other hand is already gripping (hologram or active table)
            else
               held[hand] = selectedPointed;
         }
      }
   }
   else
   {
      held[0] = nullptr;
      held[1] = nullptr;
   }

   // Keep the active table highlighted while pointing at it (or while actively gripping it with either hand in Move Mode)
   const bool grippingActive = grabEnabled && hasActiveTable && s_activeTablePointed.load()
      && ((hands[0].holding && held[0] == nullptr) || (hands[1].holding && held[1] == nullptr));
   s_activeTablePointed = hitActiveTable || grippingActive;

   const bool anyGripping = grabEnabled && (hands[0].holding || hands[1].holding);
   if (!anyGripping)
   {
      if (selectedPointed)
      {
         selectedPointed->pointed = true;
         if (selectedPointedIndex >= 0)
            s_selectedIndex = selectedPointedIndex;
         if (allowPointActivate && selectedPointed->model && selectedPointed->model->hologram)
         {
            if (s_pointedName.empty())
               s_pointedName = selectedPointed->model->hologram->m_name + " — Pull Trigger to activate"s;
            if (triggerHeld[selectHand] && !wasTriggerHeld[selectHand] && selectedPointedIndex >= 0)
               s_pendingActivateIndex = selectedPointedIndex;
         }
      }
      else
      {
         if (hitActiveTable && allowPointActivate && s_activeRoom.has_value())
         {
            if (s_pointedName.empty())
               s_pointedName = "Active Table — Pull Trigger to deactivate"s;
            if (triggerHeld[selectHand] && !wasTriggerHeld[selectHand])
               s_pendingDeactivate = true;
         }
         if (!g_pplayer || !g_pplayer->m_liveUI || !g_pplayer->m_liveUI->IsInGameUIOpened())
         {
            // Pointing away from any hologram (and menu not open): clear selection so no yellow floor ring lingers
            s_selectedIndex = -1;
         }
      }
   }

   for (int hand = 0; hand < 2; hand++)
   {
      wasHolding[hand] = hands[hand].holding;
      wasTriggerHeld[hand] = triggerHeld[hand];
   }

   bool holdingAny = false;
   const float extraYawDeg = s_pendingHeldYawDeg.exchange(0.f);
   const float extraPitchDeg = s_pendingHeldPitchDeg.exchange(0.f);
   if (grabEnabled)
   {
      const bool isArcade = s_activeRoom.has_value() && s_activeRoom->IsVirtualArcade();
      for (Instance& instance : s_instances)
      {
         VRTableGrab::Hand own[2] = { hands[0], hands[1] };
         for (int hand = 0; hand < 2; hand++)
            own[hand].holding = hands[hand].holding && held[hand] == &instance;
         if (instance.grab.IsHolding())
         {
            if (fabsf(extraYawDeg) > 1e-4f)
            {
               instance.grab.AddYawOffset(extraYawDeg);
               anyMovedDuringGrab = true;
            }
            if (fabsf(extraPitchDeg) > 1e-4f)
            {
               instance.grab.AddPitchOffset(extraPitchDeg);
               anyMovedDuringGrab = true;
            }
         }
         VRTableGrab::Table geometry;
         geometry.hasFloor = hasFloor;
         geometry.floor = floor;
         if (instance.grab.Update(own, geometry, instance.placement))
         {
            anyMovedDuringGrab = true;
            if (isArcade)
               instance.subRoom = ArcadeEnvironment::GetSubRoomAt(-0.01f * instance.placement.x, -0.01f * instance.placement.y);
         }
         holdingAny |= instance.grab.IsHolding();
      }
      for (int hand = 0; hand < 2; hand++)
         if (held[hand] != nullptr)
            hands[hand].holding = false; // Not for the table
   }
   else
   {
      const VRTableGrab::Hand released[2];
      for (Instance& instance : s_instances)
         instance.grab.Update(released, {}, instance.placement);
   }
   s_holdingAny = holdingAny;
   if (!holdingAny && anyMovedDuringGrab)
   {
      anyMovedDuringGrab = false;
      s_roomDirty = true;
   }
}


///////////////////////////////////////////////////////////////////////////////
//
// Recording

void HologramRoom::Notify(const string& message, const int lengthMs)
{
   if (m_player->m_liveUI)
      m_notification = m_player->m_liveUI->PushNotification(message, lengthMs, m_notification);
}

void HologramRoom::Record()
{
   if (IsBusy())
      return;
   m_state = State::Waiting;
   m_start = usec();
}

void HologramRoom::StartRecording()
{
   PinTable* const table = m_player->m_ptable;
   Renderer* const renderer = m_player->m_renderer.get();
   m_player->InvalidateVRRoomParts();
   m_parts.clear();
   m_spots.clear();
   m_imageIndices.clear();
   m_imagePairs.clear();
   m_colorChanges = m_imageChanges = m_transmitted = m_covers = m_loggedLights = 0;
   m_transmitters.clear();
   m_lightFields.clear();
   m_source = std::make_unique<HologramSource>();
   m_source->name = std::ranges::all_of(table->m_title, [](const char c) { return c == ' '; }) ? table->m_filename.stem().string() : table->m_title;
   m_captured = 0;
   m_sampleCount = 0;
   m_displayFrameId = ~0u;
   m_displayPart = m_segmentPart = nullptr;
   m_segmentStates.clear();
   m_segmentFrames.clear();
   m_surfaceLight = renderer->GetSurfaceLight();
   m_environmentLight = min(m_surfaceLight, renderer->GetEnvironmentScale() * renderer->GetEnvironmentIrradiance());
   for (IEditable* const part : table->GetParts())
   {
      if (part->m_desktopBackdrop || m_player->IsVRRoomPart(part) || (part->GetPartGroup() != nullptr && (part->GetPartGroup()->GetPlayerModeVisibilityMask() & renderer->GetPlayerModeVisibilityMask()) == 0)
         || (part->GetPartGroup() != nullptr && part->GetPartGroup()->GetReferenceSpace() == PartGroupData::SpaceReference::SR_ROOM))
         continue;
      const string name = lowerCase(part->GetName());
      RecordedPart recorded { part, PartKind::Shape };
      switch (part->GetItemType())
      {
      case eItemPrimitive:
      {
         const Primitive* const primitive = static_cast<Primitive*>(part);
         recorded.kind = PartKind::Primitive;
         recorded.lightmap = table->GetLight(primitive->m_d.m_szLightmap);
         recorded.additive = primitive->m_d.m_addBlend;
         break;
      }
      case eItemFlasher:
      {
         Flasher* const flasher = static_cast<Flasher*>(part);
         if (flasher->m_d.m_renderMode == FlasherData::DMD)
         {
            if (flasher->m_d.m_isVisible && m_displayPart == nullptr)
               m_displayPart = flasher;
            continue;
         }
         if (flasher->m_d.m_renderMode == FlasherData::EXT_RENDER && flasher->m_d.m_renderStyle == VPXWindowId::VPXWINDOW_Backglass)
            recorded.kind = PartKind::Backglass;
         else if (flasher->m_d.m_renderMode == FlasherData::EXT_RENDER && flasher->m_d.m_renderStyle == VPXWindowId::VPXWINDOW_ScoreView)
         {
            if (flasher->m_d.m_isVisible && m_segmentPart == nullptr)
               m_segmentPart = flasher;
            continue;
         }
         else if (flasher->m_d.m_renderMode == FlasherData::FLASHER && name.find("shadow") == string::npos)
         {
            recorded.kind = PartKind::Flasher;
            recorded.lightmap = table->GetLight(flasher->m_d.m_szLightmap);
            recorded.additive = flasher->m_d.m_addBlend != FlasherData::AB_NONE;
         }
         else
            continue;
         break;
      }
      case eItemLight:
         recorded.kind = PartKind::Light;
         recorded.additive = true;
         if (const Light* const light = static_cast<Light*>(part); light->m_d.m_BulbLight && light->m_d.m_transmissionScale > 0.f)
            m_transmitters.push_back({ m_parts.size(), light });
         break;
      case eItemSurface:
      case eItemRamp:
      case eItemRubber:
      case eItemFlipper:
      case eItemBumper:
      case eItemGate:
      case eItemHitTarget:
      case eItemKicker:
      case eItemSpinner:
      case eItemTrigger: break;
      default: continue;
      }
      m_parts.push_back(std::move(recorded));
   }

   // Space of the copy: standing on the floor under the center of the playfield, at real size, the player being towards +z
   const VRDevice* const vr = m_player->m_vrDevice;
   const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
   const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
   const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
   const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
   const float length = max(sqrtf(right.x * right.x + right.z * right.z), 0.001f), c = right.x / length, s = -right.z / length;
   Matrix3D unturn = Matrix3D::MatrixIdentity();
   unturn._11 = c;
   unturn._13 = s;
   unturn._31 = -s;
   unturn._33 = c;
   const float floor = 0.01f / VPUToMeters * (vr->GetRoomFloorHeight() + (vr->IsLockFeetToGround() && vr->IsFloorKnown() ? 0.f : vr->GetSceneOffset().z));
   m_toHologram = Matrix3D::MatrixTranslate(-center.x, -floor, -center.z) * unturn * Matrix3D::MatrixScale(VPUToMeters / vr->GetTableScale());

   m_state = State::Recording;
   m_start = usec();
   m_lastStatus = 0;
   PLOGI << "Recording a hologram of '" << m_source->name << "', " << m_parts.size() << " parts" << (m_displayPart ? ", display '" + m_displayPart->GetName() + '\'' : ", no display"s);
}

float HologramRoom::GetUnlitLevel(const Primitive* const primitive) const
{
   const float unlit = clamp(primitive->m_d.m_disableLightingTop, 0.f, 5000.f);
   return 2.f * unlit + max(0.f, 1.f - unlit) * (m_surfaceLight - m_environmentLight) + m_environmentLight;
}

float HologramRoom::GetLevel(const RecordedPart& recorded) const
{
   const auto withLightmap = [&recorded](const float alpha)
   {
      if (recorded.lightmap == nullptr)
         return alpha;
      const LightData& light = recorded.lightmap->m_d;
      return light.m_intensity != 0.f && light.m_intensity_scale != 0.f ? alpha * recorded.lightmap->m_currentIntensity / (light.m_intensity * light.m_intensity_scale) : 0.f;
   };
   switch (recorded.kind)
   {
   case PartKind::Primitive:
   {
      const Primitive* const primitive = static_cast<Primitive*>(recorded.part);
      if (!primitive->m_d.m_visible || (primitive->m_lockedByLS && !primitive->m_inPlayState))
         return 0.f;
      if (recorded.additive)
      {
         const float alpha = max(0.f, withLightmap(primitive->m_d.m_alpha) * 0.01f);
         return alpha * alpha; // The color is already multiplied by the opacity, see Primitive::Render
      }
      return GetUnlitLevel(primitive); // The opacity is recorded apart
   }
   case PartKind::Flasher:
   {
      const Flasher* const flasher = static_cast<Flasher*>(recorded.part);
      if (!flasher->m_d.m_isVisible || (flasher->m_lockedByLS && !flasher->m_inPlayState))
         return 0.f;
      const float level = max(0.f, withLightmap(static_cast<float>(flasher->m_d.m_alpha)) * 0.01f * flasher->m_d.m_intensity_scale);
      return recorded.additive ? min(level, 1000.f) : min(level, 1.f);
   }
   case PartKind::Light:
   {
      const Light* const light = static_cast<Light*>(recorded.part);
      if (!light->m_d.m_visible)
         return 0.f;
      return clamp(light->m_currentIntensity, 0.f, 100000.f); // Tables use very high values, together with a fast falloff
   }
   default: return 1.f;
   }
}

void HologramRoom::SampleDisplay()
{
   Hologram::Display& display = m_source->display;
   if (m_displayPart == nullptr && m_segmentPart == nullptr)
      return;
   PinballPlugin::ResURIResolver::DisplayState dmd { nullptr };
   if (m_displayPart != nullptr && !m_displayPart->m_d.m_imageSrcLink.empty())
      dmd = m_player->m_resURIResolver.GetDisplayState(m_displayPart->m_d.m_imageSrcLink);
   if (dmd.state.frame == nullptr)
      dmd = m_player->m_resURIResolver.GetDisplayState("ctrl://default/display?dmd_only=1"s);
   if (dmd.state.frame == nullptr && m_segmentPart != nullptr && display.channels != 3 && (display.width == 0 || !m_segmentStates.empty()) && SampleSegments())
      return;
   const unsigned int width = dmd.source ? dmd.source->width : 0, height = dmd.source ? dmd.source->height : 0;
   const unsigned int channels = dmd.source && dmd.source->frameFormat == CTLPI_DISPLAY_FORMAT_LUM32F ? 1 : 3;
   if (dmd.state.frame != nullptr && display.samples.empty() && width > 0 && height > 0 && width <= 1024 && height <= 512)
   {
      display.width = width;
      display.height = height;
      display.channels = channels;
      display.samples.assign(m_sampleCount, 0);
   }
   if (display.width == 0)
      return;
   const bool usable = dmd.state.frame != nullptr && display.width == width && display.height == height && display.channels == channels;
   const size_t frameSize = static_cast<size_t>(display.width) * display.height * display.channels;
   constexpr size_t maxSize = 24 * 1024 * 1024;
   if (display.frames.empty() || (usable && dmd.state.frameId != m_displayFrameId && display.frames.size() + frameSize <= maxSize))
   {
      const size_t offset = display.frames.size();
      display.frames.resize(offset + frameSize, 0);
      uint8_t* const to = display.frames.data() + offset;
      if (usable)
      {
         m_displayFrameId = dmd.state.frameId;
         if (channels == 1)
            for (size_t i = 0; i < frameSize; i++)
               to[i] = static_cast<uint8_t>(powf(clamp(static_cast<const float*>(dmd.state.frame)[i], 0.f, 1.f), 1.f / 2.2f) * 255.f + 0.5f);
         else if (dmd.source->frameFormat == CTLPI_DISPLAY_FORMAT_SRGB888)
            memcpy(to, dmd.state.frame, frameSize);
         else
            for (size_t i = 0; i < frameSize / 3; i++)
            {
               const uint16_t v = static_cast<const uint16_t*>(dmd.state.frame)[i];
               to[i * 3 + 0] = static_cast<uint8_t>((v >> 11) * 255 / 31);
               to[i * 3 + 1] = static_cast<uint8_t>(((v >> 5) & 63) * 255 / 63);
               to[i * 3 + 2] = static_cast<uint8_t>((v & 31) * 255 / 31);
            }
      }
   }
   display.samples.push_back(static_cast<uint16_t>(display.frames.size() / frameSize - 1));
}

// Shapes made for the shader: 4 tiles, each channel being the distance to the border of a segment
const vector<uint8_t>& HologramRoom::GetSegmentShapes(const int type, const int hint)
{
   vector<uint8_t>& shapes = m_segmentShapes[{ type, hint }];
   if (!shapes.empty())
      return shapes;
   shapes.assign(16 * 96 * 128, 0);
   const bool isGottlieb = hint == VPXSegDisplayHint::Gottlieb;
   const char* file = "16seg.png";
   switch (type) // Same as Renderer::SetupSegmentRenderer
   {
   case CTLPI_SEG_LAYOUT_7: file = isGottlieb ? "7seg-gts.png" : "7seg-williams.png"; break;
   case CTLPI_SEG_LAYOUT_7C:
   case CTLPI_SEG_LAYOUT_7D: file = "7seg-c-williams.png"; break;
   case CTLPI_SEG_LAYOUT_9: file = "9seg-gts.png"; break;
   case CTLPI_SEG_LAYOUT_9C: file = "9seg-c-gts.png"; break;
   case CTLPI_SEG_LAYOUT_14: file = "14seg-williams.png"; break;
   case CTLPI_SEG_LAYOUT_14D: file = "14seg-d-williams.png"; break;
   case CTLPI_SEG_LAYOUT_14DC: file = isGottlieb ? "14seg-dc-gts.png" : "14seg-dc-williams.png"; break;
   default: break;
   }
   const std::shared_ptr<const BaseTexture> bitmap = BaseTexture::CreateFromFile(g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Assets, file));
   std::vector<uint8_t> pixels;
   unsigned int width = 0, height = 0;
   float range = 1.f;
   if (bitmap == nullptr || !Decode(*bitmap, pixels, width, height, range) || width != 384 || height != 128)
   {
      PLOGE << "Hologram: can't use the shapes of segments " << file << ' ' << width << 'x' << height;
      return shapes;
   }
   for (size_t segment = 0; segment < 16; segment++)
      for (size_t y = 0; y < 128; y++)
         for (size_t x = 0; x < 96; x++)
            shapes[(segment * 128 + y) * 96 + x] = pixels[(y * 384 + segment / 4 * 96 + x) * 4 + segment % 4];
   return shapes;
}

// Machines with segment displays: draws the same layout as the standard display in a small image
bool HologramRoom::SampleSegments()
{
   struct Digit
   {
      float x, y, w, h; // From 0 to 1, y being up
      int type, hint, style;
      std::array<float, 3> tint;
      std::array<float, 16> levels;
   };
   vector<Digit> digits;
   const FlasherData& data = m_segmentPart->m_d;
   const DragPointCurve& curve = m_segmentPart->m_curve;
   const float width = curve.GetMaxBound().x - curve.GetMinBound().x, height = curve.GetMaxBound().y - curve.GetMinBound().y;
   if (!(width > 0.f) || !(height > 0.f) || !data.m_isVisible)
      return false;
   VPXRenderContext2D context { VPXWindowId::VPXWINDOW_ScoreView, width, height, 0, width, height,
      [](VPXRenderContext2D*, VPXTexture, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float,
         const float) { },
      [](VPXRenderContext2D*, VPXDisplayRenderStyle, VPXTexture, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, VPXTexture,
         const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float) { },
      [](VPXRenderContext2D* ctx, VPXSegDisplayRenderStyle style, VPXSegDisplayHint hint, VPXTexture, const float, const float, const float, const float, const float, const float, const float, const float, const float,
         const float, const float, SegElementType type, const float* state, const float tintR, const float tintG, const float tintB, const float brightness, const float, const float, const float, const float, const float,
         const float x, const float y, const float w, const float h)
      {
         Digit digit { x / ctx->srcWidth, y / ctx->srcHeight, w / ctx->srcWidth, h / ctx->srcHeight, static_cast<int>(type), static_cast<int>(hint), static_cast<int>(style), { tintR, tintG, tintB }, {} };
         for (int i = 0; i < 16; i++)
            digit.levels[i] = clamp(state[i] * brightness, 0.f, 1.f);
         static_cast<vector<Digit>*>(ctx->rendererData)->push_back(digit);
      },
      &digits };
   for (const AncillaryRendererDef& renderer : m_player->m_ancillaryWndRenderers[VPXWindowId::VPXWINDOW_ScoreView])
      if (digits.clear(); renderer.Render(&context, renderer.context))
         break;
   if (digits.empty())
      return false;

   Hologram::Display& display = m_source->display;
   constexpr unsigned int displayWidth = 512;
   if (display.width == 0)
   {
      display.width = displayWidth;
      display.height = clamp(static_cast<unsigned int>(static_cast<float>(displayWidth) * height / width + 0.5f), 16u, 256u);
      display.channels = 1;
      display.samples.assign(m_sampleCount, 0);
      const vec3 color = m_player->m_renderer->GetSegmentColor(clamp(digits[0].style, 0, 7));
      m_segmentColor = vec3(color.x * digits[0].tint[0], color.y * digits[0].tint[1], color.z * digits[0].tint[2]);
      PLOGI << "Hologram: recording " << digits.size() << " digits";
   }
   // The same texts are often shown several times
   m_segmentStates.clear();
   uint64_t hash = 14695981039346656037ull;
   for (const Digit& digit : digits)
      for (const float level : digit.levels)
      {
         m_segmentStates.push_back(level);
         hash = (hash ^ static_cast<uint64_t>(level * 15.f + 0.5f)) * 1099511628211ull;
      }
   const size_t frameSize = static_cast<size_t>(display.width) * display.height;
   if (const auto it = m_segmentFrames.find(hash); it != m_segmentFrames.end())
   {
      display.samples.push_back(it->second);
      return true;
   }
   constexpr size_t maxSize = 24 * 1024 * 1024;
   if (!display.frames.empty() && display.frames.size() + frameSize > maxSize)
   {
      display.samples.push_back(display.samples.back());
      return true;
   }
   const size_t offset = display.frames.size();
   display.frames.resize(offset + frameSize, 0);
   uint8_t* const to = display.frames.data() + offset;
   const float fw = static_cast<float>(display.width), fh = static_cast<float>(display.height);
   for (const Digit& digit : digits)
   {
      const vector<uint8_t>& shapes = GetSegmentShapes(digit.type, digit.hint);
      const float left = digit.x * fw, top = (1.f - digit.y - digit.h) * fh, w = digit.w * fw, h = digit.h * fh;
      if (!(w > 1.f) || !(h > 1.f))
         continue;
      const float softness = clamp(8.f * 96.f / w / 3.f, 10.f, 60.f); // Of the border, about one pixel
      for (int y = max(0, static_cast<int>(top)); y < min(static_cast<int>(display.height), static_cast<int>(ceilf(top + h))); y++)
         for (int x = max(0, static_cast<int>(left)); x < min(static_cast<int>(display.width), static_cast<int>(ceilf(left + w))); x++)
         {
            const float u = (static_cast<float>(x) + 0.5f - left) / w, v = (static_cast<float>(y) + 0.5f - top) / h;
            if (!(u >= 0.f && u < 1.f && v >= 0.f && v < 1.f))
               continue;
            const size_t pixel = static_cast<size_t>(v * 128.f) * 96 + static_cast<size_t>(u * 96.f);
            float light = 0.f;
            for (size_t segment = 0; segment < 16; segment++)
               if (const uint8_t shape = shapes[segment * 128 * 96 + pixel]; shape > 64)
                  light = max(light, max(digit.levels[segment], 0.02f) * clamp((static_cast<float>(shape) - 127.5f) / softness + 0.5f, 0.f, 1.f));
            uint8_t& target = to[static_cast<size_t>(y) * display.width + static_cast<size_t>(x)];
            target = max(target, static_cast<uint8_t>(powf(light, 1.f / 2.2f) * 255.f + 0.5f));
         }
   }
   display.samples.push_back(m_segmentFrames[hash] = static_cast<uint16_t>(offset / frameSize));
   return true;
}

void HologramRoom::Sample()
{
   for (RecordedPart& recorded : m_parts)
      if (recorded.kind == PartKind::Shape && recorded.part->GetItemType() == eItemSurface)
         recorded.levels.push_back(static_cast<Surface*>(recorded.part)->IsDropped() ? 0.f : 1.f); // Tables also hide walls this way
      else if (recorded.kind == PartKind::Shape && (recorded.part->GetItemType() == eItemRamp || recorded.part->GetItemType() == eItemRubber))
      {
         // The ones which change color are often lit tubes
         const bool isRamp = recorded.part->GetItemType() == eItemRamp;
         const Ramp* const ramp = isRamp ? static_cast<Ramp*>(recorded.part) : nullptr;
         const Rubber* const rubber = isRamp ? nullptr : static_cast<Rubber*>(recorded.part);
         recorded.levels.push_back((isRamp ? ramp->m_d.m_visible : rubber->m_d.m_visible) ? 1.f : 0.f);
         const COLORREF color = m_player->m_ptable->GetMaterial(isRamp ? ramp->m_d.m_szMaterial : rubber->m_d.m_szMaterial)->m_cBase;
         if (recorded.colors.empty() || recorded.colors.back().color != color)
            recorded.colors.push_back({ m_sampleCount, color, 0 });
         if (const string& image = isRamp ? ramp->m_d.m_szImage : rubber->m_d.m_szImage; recorded.images.empty() || recorded.images.back().second != image)
            recorded.images.emplace_back(m_sampleCount, image);
      }
      else if (recorded.kind == PartKind::Primitive || recorded.kind == PartKind::Flasher || recorded.kind == PartKind::Light)
      {
         recorded.levels.push_back(GetLevel(recorded));
         // Tables also change colors and images
         COLORREF color, color2 = 0;
         const string* image = nullptr;
         if (recorded.kind == PartKind::Primitive)
         {
            const PrimitiveData& data = static_cast<Primitive*>(recorded.part)->m_d;
            color = recorded.additive ? data.m_color : m_player->m_ptable->GetMaterial(data.m_szMaterial)->m_cBase;
            if (!recorded.additive)
            {
               color2 = data.m_color;
               float alpha = data.m_alpha * 0.01f;
               if (recorded.lightmap)
               {
                  const LightData& light = recorded.lightmap->m_d;
                  alpha = light.m_intensity != 0.f && light.m_intensity_scale != 0.f ? alpha * recorded.lightmap->m_currentIntensity / (light.m_intensity * light.m_intensity_scale) : 0.f;
               }
               recorded.alphas.push_back(clamp(alpha, 0.f, 1.f));
            }
            image = &data.m_szImage;
         }
         else if (recorded.kind == PartKind::Flasher)
         {
            const FlasherData& data = static_cast<Flasher*>(recorded.part)->m_d;
            color = data.m_color;
            image = &data.m_szImageA;
         }
         else
         {
            const LightData& data = static_cast<Light*>(recorded.part)->m_d;
            color = data.m_color;
            color2 = data.m_color2;
         }
         if (recorded.colors.empty() || recorded.colors.back().color != color || recorded.colors.back().color2 != color2)
            recorded.colors.push_back({ m_sampleCount, color, color2 });
         if (image && (recorded.images.empty() || recorded.images.back().second != *image))
            recorded.images.emplace_back(m_sampleCount, *image);
      }
   SampleDisplay();
   m_sampleCount++;
}

void HologramRoom::Update()
{
   // Handle point-and-trigger activation/deactivation requested from the render thread
   if (const int pendingActivate = s_pendingActivateIndex.exchange(-1); pendingActivate >= 0)
   {
      if (m_state == State::Idle && (!m_player->m_liveUI || !m_player->m_liveUI->IsOpened()))
         SwitchTo(static_cast<size_t>(pendingActivate));
   }
   else if (s_pendingDeactivate.exchange(false))
   {
      if (m_state == State::Idle && (!m_player->m_liveUI || !m_player->m_liveUI->IsOpened()))
         DeactivateActiveTable();
   }

   // Auto-save persistent room when dirty, throttled to avoid disk spam during continuous drags
   if (s_roomDirty.load() && m_state == State::Idle)
   {
      static uint32_t s_lastAutoSaveMs = 0;
      const uint32_t nowMs = msec();
      if (nowMs - s_lastAutoSaveMs >= 1500)
      {
         s_lastAutoSaveMs = nowMs;
         bool hasActiveRoom = false;
         {
            const std::lock_guard lock(s_mutex);
            hasActiveRoom = s_activeRoom.has_value();
         }
         if (hasActiveRoom)
            SaveActiveRoom();
         else
            s_roomDirty = false;
      }
   }

   // Show a subtle top-of-FOV hint when pointing at a hologram only if floating help billboards are turned off
   if (!s_showHelpBillboards.load() && m_state == State::Idle && m_player && m_player->m_liveUI && !m_player->m_liveUI->IsOpened())
   {
      string pointed;
      {
         const std::lock_guard lock(s_mutex);
         pointed = s_pointedName;
      }
      if (pointed != m_lastPointedHint)
      {
         m_lastPointedHint = pointed;
         if (!pointed.empty())
            m_pointHintNotification = m_player->m_liveUI->PushNotification(pointed, 1800, m_pointHintNotification);
      }
   }

   constexpr uint64_t samplePeriod = static_cast<uint64_t>(1000000.f / Hologram::SampleRate);
   constexpr size_t sampleCount = static_cast<size_t>(RecordingLength * Hologram::SampleRate);
   const uint32_t now = msec();
   const bool showStatus = m_state != State::Idle && now - m_lastStatus > 500;
   if (showStatus)
      m_lastStatus = now;
   switch (m_state)
   {
   case State::Idle: break;

   case State::Waiting:
      // Let the lamps go back to normal after the pause
      if (!m_player->IsPlaying())
         m_start = usec();
      else if (usec() - m_start > 1000000)
         StartRecording();
      break;

   case State::Recording:
      if (!m_player->IsPlaying()) // Paused: go on afterwards
      {
         m_start = usec() - m_sampleCount * samplePeriod;
         break;
      }
      if (usec() - m_start >= m_sampleCount * samplePeriod)
         Sample();
      if (showStatus)
         Notify(std::format("Recording a hologram: {} of {} seconds", static_cast<int>(static_cast<float>(m_sampleCount) / Hologram::SampleRate), static_cast<int>(RecordingLength)), 1500);
      if (m_sampleCount >= sampleCount)
         m_state = State::Capturing;
      break;

   case State::Capturing:
      if (showStatus)
         Notify("Making the hologram..."s, 1500);
      if (Capture())
         Build();
      break;

   case State::Building:
      if (showStatus)
         Notify(m_progress < 1.f ? std::format("Making the hologram: {} %. You can go on playing", static_cast<int>(100.f * m_progress)) : "Making the hologram: compressing its images, nearly done"s, 1500);
      if (m_built)
      {
         m_builder.join();
         m_source = nullptr;
         m_cover = Cover();
         m_state = State::Idle;
         bool inHolodeck = false;
         if (m_success)
         {
            // Copies which are already in the room keep the previous recording: it is replaced the next time one is added
            const std::lock_guard lock(s_mutex);
            inHolodeck = s_activeRoom.has_value();
            for (const Instance& instance : s_instances)
               if (instance.model->path == m_builtPath)
                  instance.model->path.clear();
         }
         if (m_success && inHolodeck)
         {
            SaveActiveRoom();
            Notify("Hologram saved — this table is now saved in your Holodeck"s, 5000);
         }
         else
         {
            Notify(m_success ? "Hologram ready: add it with Holograms in the menu"s : "The hologram could not be made"s, 6000);
         }
      }
      break;
   }
}

int HologramRoom::GetImage(Texture* const texture, const ImageUse use, Texture* const normalMap)
{
   if (texture == nullptr)
      return -1;
   const auto [it, isNew] = m_imageIndices.try_emplace({ texture, use, normalMap }, static_cast<int>(m_source->images.size()));
   if (!isNew)
      return it->second;
   m_source->images.push_back({ [texture, use, normalMap](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
      {
         const std::shared_ptr<const BaseTexture> bitmap = BaseTexture::CreateFromData(texture->GetFileRaw(), texture->GetFileSize());
         if (bitmap == nullptr || !Decode(*bitmap, pixels, width, height, range))
            return false;
         if (use == ImageUse::Transmission)
         {
            // Square root of the color, multiplied by the opacity (which is applied once more when drawing), see fs_basic
            std::array<float, 256> root;
            for (int i = 0; i < 256; i++)
               root[i] = sqrtf(min(FromSRGB(static_cast<uint8_t>(i)) * range, 1.f));
            std::array<uint8_t, 4096> encoded;
            for (int i = 0; i < 4096; i++)
               encoded[i] = ToSRGB(static_cast<float>(i) / 4095.f);
            for (size_t i = 0; i < pixels.size(); i += 4)
               for (size_t c = 0; c < 3; c++)
                  pixels[i + c] = encoded[static_cast<size_t>(root[pixels[i + c]] * static_cast<float>(pixels[i + 3]) * (4095.f / 255.f) + 0.5f)];
            range = 1.f;
         }
         else if (use == ImageUse::Embossed)
         {
            std::vector<uint8_t> normals;
            unsigned int normalWidth = 0, normalHeight = 0;
            float normalRange = 1.f;
            const std::shared_ptr<const BaseTexture> map = BaseTexture::CreateFromData(normalMap->GetFileRaw(), normalMap->GetFileSize());
            if (map != nullptr && Decode(*map, normals, normalWidth, normalHeight, normalRange) && normalWidth > 0 && normalHeight > 0)
               for (size_t y = 0; y < height; y++)
                  for (size_t x = 0; x < width; x++)
                  {
                     // Slopes get less light. Their direction is not known here
                     const uint8_t* const n = &normals[(y * normalHeight / height * normalWidth + x * normalWidth / width) * 4];
                     const float up = clamp(static_cast<float>(n[2]) * (2.f / 255.f) - 1.f, 0.f, 1.f), light = 0.35f + 0.65f * up * up;
                     uint8_t* const to = &pixels[(y * width + x) * 4];
                     for (int c = 0; c < 3; c++)
                        to[c] = static_cast<uint8_t>(static_cast<float>(to[c]) * powf(light, 1.f / 2.2f));
                  }
         }
         return true;
      } });
   return it->second;
}

// Flashers with 2 images, see fs_flasher
int HologramRoom::GetImage(Texture* const imageA, Texture* const imageB, const int filter, const float amount)
{
   const auto [it, isNew] = m_imagePairs.try_emplace({ imageA, imageB, filter, amount }, static_cast<int>(m_source->images.size()));
   if (!isNew)
      return it->second;
   m_source->images.push_back({ [imageA, imageB, filter, amount](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
      {
         const std::shared_ptr<const BaseTexture> a = BaseTexture::CreateFromData(imageA->GetFileRaw(), imageA->GetFileSize()), b = BaseTexture::CreateFromData(imageB->GetFileRaw(), imageB->GetFileSize());
         std::vector<uint8_t> other;
         unsigned int otherWidth = 0, otherHeight = 0;
         float otherRange = 1.f;
         if (a == nullptr || !Decode(*a, pixels, width, height, range))
            return false;
         if (b == nullptr || !Decode(*b, other, otherWidth, otherHeight, otherRange) || otherWidth == 0 || otherHeight == 0)
            return true;
         vector<float> result(pixels.size());
         float peak = 0.05f;
         for (size_t y = 0; y < height; y++)
            for (size_t x = 0; x < width; x++)
               for (size_t c = 0; c < 4; c++)
               {
                  const size_t i = (y * width + x) * 4 + c;
                  const uint8_t from = other[(y * otherHeight / height * otherWidth + x * otherWidth / width) * 4 + c];
                  const float p = c == 3 ? static_cast<float>(pixels[i]) / 255.f : FromSRGB(pixels[i]) * range, q = c == 3 ? static_cast<float>(from) / 255.f : FromSRGB(from) * otherRange;
                  float value = p;
                  switch (filter)
                  {
                  case Filter_Additive: value = p + q * amount; break;
                  case Filter_Multiply: value = p * q * amount; break;
                  case Filter_Overlay: value = p < 0.5f ? 2.f * p * q : max(1.f - 2.f * (1.f - p) * (1.f - q), 0.f); break;
                  case Filter_Screen: value = max(1.f - (1.f - p) * (1.f - q), 0.f); break;
                  default: value = 1.f; break; // The images are not used
                  }
                  result[i] = value;
                  if (c < 3)
                     peak = max(peak, value);
               }
         range = peak;
         for (size_t i = 0; i < pixels.size(); i++)
            pixels[i] = i % 4 == 3 ? static_cast<uint8_t>(min(result[i], 1.f) * 255.f + 0.5f) : ToSRGB(result[i] / range);
         return true;
      } });
   return it->second;
}

// Picture shown in the backglass, which may be made by a plugin from many images: they are kept, then put together while building
namespace
{
struct BackglassLayer
{
   std::shared_ptr<const BaseTexture> texture;
   float color[4]; // Tint and opacity
   float source[4], target[4]; // Areas, from 0 to 1
};
}

int HologramRoom::CaptureBackglass(const float width, const float height, float& light)
{
   std::shared_ptr<const BaseTexture> picture;
   auto layers = std::make_shared<vector<BackglassLayer>>();
   for (const AncillaryRendererDef& renderer : m_player->m_ancillaryWndRenderers[VPXWindowId::VPXWINDOW_Backglass])
   {
      if (renderer.context == m_player)
      {
         picture = m_player->GetVRBackglassPicture();
         if (picture)
            break;
         continue;
      }
      layers->clear();
      VPXRenderContext2D context { VPXWindowId::VPXWINDOW_Backglass, width, height, 0, width, height,
         [](VPXRenderContext2D* ctx, VPXTexture texture, const float tintR, const float tintG, const float tintB, const float alpha, const float texX, const float texY, const float texW, const float texH, const float,
            const float, const float rotation, const float srcX, const float srcY, const float srcW, const float srcH)
         {
            const std::shared_ptr<const BaseTexture> bitmap = texture ? g_pplayer->m_pluginAPI.GetTexture(texture) : nullptr;
            if (bitmap == nullptr || alpha <= 0.f || rotation != 0.f || bitmap->width() == 0 || bitmap->height() == 0 || !(ctx->srcWidth > 0.f) || !(ctx->srcHeight > 0.f))
               return;
            const float w = static_cast<float>(bitmap->width()), h = static_cast<float>(bitmap->height());
            static_cast<vector<BackglassLayer>*>(ctx->rendererData)->push_back({ bitmap, { tintR, tintG, tintB, min(alpha, 1.f) }, { texX / w, texY / h, texW / w, texH / h },
               { srcX / ctx->srcWidth, srcY / ctx->srcHeight, srcW / ctx->srcWidth, srcH / ctx->srcHeight } });
         },
         [](VPXRenderContext2D*, VPXDisplayRenderStyle, VPXTexture, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, VPXTexture,
            const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float) { },
         [](VPXRenderContext2D*, VPXSegDisplayRenderStyle, VPXSegDisplayHint, VPXTexture, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float,
            const float, SegElementType, const float*, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float, const float) { },
         layers.get() };
      if (renderer.Render(&context, renderer.context))
         break;
   }
   if (picture == nullptr && layers->empty())
      picture = m_player->GetVRBackglassPicture();
   PLOGI << "Hologram: backglass made of " << (picture ? "a picture"s : std::to_string(layers->size()) + " images");
   const int index = static_cast<int>(m_source->images.size());
   if (picture)
   {
      light = 1.8f; // See BACKGLASS_LIGHT
      m_source->images.push_back({ [picture](std::vector<uint8_t>& pixels, unsigned int& w, unsigned int& h, float& range) { return Decode(*picture, pixels, w, h, range); } });
      return index;
   }
   if (layers->empty())
      return -1;
   light = 1.f;
   m_source->images.push_back({ [layers, aspect = height / width](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
      {
         width = 1024;
         height = clamp(static_cast<unsigned int>(1024.f * aspect), 64u, 1536u);
         range = 1.f;
         vector<float> result(static_cast<size_t>(width) * height * 3, 0.f);
         std::array<float, 256> linear;
         for (int i = 0; i < 256; i++)
            linear[i] = FromSRGB(static_cast<uint8_t>(i));
         for (const BackglassLayer& layer : *layers)
         {
            std::vector<uint8_t> from;
            unsigned int w = 0, h = 0;
            float layerRange = 1.f;
            if (!Decode(*layer.texture, from, w, h, layerRange) || w == 0 || h == 0)
               continue;
            const float fw = static_cast<float>(width), fh = static_cast<float>(height);
            const int x0 = max(0, static_cast<int>(clamp(layer.target[0], -1.f, 2.f) * fw)), x1 = min(static_cast<int>(width), static_cast<int>(ceilf(clamp(layer.target[0] + layer.target[2], -1.f, 2.f) * fw)));
            const int y0 = max(0, static_cast<int>(clamp(layer.target[1], -1.f, 2.f) * fh)), y1 = min(static_cast<int>(height), static_cast<int>(ceilf(clamp(layer.target[1] + layer.target[3], -1.f, 2.f) * fh)));
            for (int y = y0; y < y1; y++)
               for (int x = x0; x < x1; x++)
               {
                  float sum[4] = {};
                  for (int sample = 0; sample < 4; sample++)
                  {
                     const float u = ((static_cast<float>(x) + (sample & 1 ? 0.75f : 0.25f)) / fw - layer.target[0]) / layer.target[2], v = ((static_cast<float>(y) + (sample & 2 ? 0.75f : 0.25f)) / fh - layer.target[1]) / layer.target[3];
                     if (!(u >= 0.f && u < 1.f && v >= 0.f && v < 1.f))
                        continue;
                     // As Renderer::DrawImage
                     const float tu = layer.source[0] + u * layer.source[2], tv = 1.f - (layer.source[1] + (1.f - v) * layer.source[3]);
                     const uint8_t* const p = &from[(static_cast<size_t>(clamp(tv, 0.f, 0.99999f) * static_cast<float>(h)) * w + static_cast<size_t>(clamp(tu, 0.f, 0.99999f) * static_cast<float>(w))) * 4];
                     const float alpha = 0.25f * layer.color[3] * static_cast<float>(p[3]) / 255.f;
                     for (int c = 0; c < 3; c++)
                        sum[c] += linear[p[c]] * layerRange * layer.color[c] * alpha;
                     sum[3] += alpha;
                  }
                  float* const to = &result[(static_cast<size_t>(y) * width + static_cast<size_t>(x)) * 3];
                  for (int c = 0; c < 3; c++)
                     to[c] = to[c] * (1.f - sum[3]) + sum[c];
               }
         }
         pixels.assign(static_cast<size_t>(width) * height * 4, 255);
         for (size_t i = 0; i < static_cast<size_t>(width) * height; i++)
            for (size_t c = 0; c < 3; c++)
               pixels[i * 4 + c] = ToSRGB(result[i * 3 + c]);
         return true;
      } });
   return index;
}

bool HologramRoom::Capture()
{
   const uint64_t start = usec();
   if (m_captured == 0)
   {
      m_litLightmaps.clear();
      for (const RecordedPart& recorded : m_parts)
         if (recorded.kind == PartKind::Primitive && recorded.additive && !recorded.levels.empty() && *std::ranges::max_element(recorded.levels) > 0.0001f)
            if (const string name = lowerCase(recorded.part->GetName()); name.starts_with("lm_"))
               m_litLightmaps.push_back(name);
   }
   while (m_captured < m_parts.size())
   {
      CapturePart(m_parts[m_captured++]);
      if (usec() - start > 2000) // Do not make the headset wait
         return false;
   }
   if (!m_segmentStates.empty())
      m_displayPart = m_segmentPart;
   if (m_displayPart && m_source->display.width > 0)
   {
      const FlasherData& data = m_displayPart->m_d;
      const vec3 dotColor = m_segmentStates.empty() ? vec3(convertColor(data.m_color)) : vec3(1.f, 1.f, 1.f);
      const int profile = clamp(data.m_renderStyle, 0, 6);
      const vec3 dmdTint = m_player->m_renderer->IsLegacyDMDRenderer(profile) ? vec3(1.f, 1.f, 1.f) : m_player->m_renderer->GetDMDDotColor(profile);
      const vec3 tint = m_segmentStates.empty() ? dmdTint : m_segmentColor;
      m_source->display.tint = { dotColor.x * tint.x, dotColor.y * tint.y, dotColor.z * tint.z };
      const DragPointCurve& curve = m_displayPart->m_curve;
      const Vertex2D center = curve.GetCenter();
      const Matrix3D matrix = Matrix3D::MatrixTranslate(-center.x, -center.y, 0.f) * Matrix3D::MatrixRotateZ(ANGTORAD(data.m_rotZ)) * Matrix3D::MatrixRotateY(ANGTORAD(data.m_rotY))
         * Matrix3D::MatrixRotateX(ANGTORAD(data.m_rotX)) * Matrix3D::MatrixTranslate(center.x, center.y, data.m_height)
         * m_player->m_vrDevice->GetSpaceToTracking(m_displayPart->GetPartGroup() ? m_displayPart->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD) * m_toHologram;
      const float left = curve.GetMinBound().x, right = curve.GetMaxBound().x, top = curve.GetMinBound().y, bottom = curve.GetMaxBound().y;
      const Vertex3Ds corners[4] = { { left, top, 0.f }, { left, bottom, 0.f }, { right, bottom, 0.f }, { right, top, 0.f } };
      for (int i = 0; i < 4; i++)
      {
         const Vertex3Ds p = matrix.MultiplyVectorNoPerspective(corners[i]);
         m_source->display.corners[i * 3] = p.x;
         m_source->display.corners[i * 3 + 1] = p.y;
         m_source->display.corners[i * 3 + 2] = p.z;
      }
   }
   else
      m_source->display = Hologram::Display();
   m_parts.clear();
   return true;
}

// How a part is drawn, from its material and its image
static void SetLook(HologramSource::Part& target, const Material* const material, const Texture* const image, const bool hasDepth = true, const bool isFaded = false)
{
   const vec3 color = convertColor(material->m_cBase);
   target.color[0] = color.x;
   target.color[1] = color.y;
   target.color[2] = color.z;
   target.shade = 0.5f;
   const bool hasAlpha = image != nullptr && !image->IsOpaque();
   const bool isTransparent = material->m_bOpacityActive && (hasAlpha || isFaded || material->m_fOpacity < 0.999f);
   if (isTransparent)
      target.pass = hasDepth ? Hologram::Alpha : Hologram::Blend;
   else if (hasAlpha && image->m_alphaTestValue >= 0.f)
      target.pass = Hologram::Cutout;
   else
      target.pass = target.ambient ? Hologram::Lit : Hologram::Opaque;
   if (Hologram::HasMaterial(target.pass))
   {
      const bool isMetal = material->m_type == Material::MaterialType::METAL;
      const vec3 glossy = convertColor(material->m_cGlossy), coat = convertColor(material->m_cClearcoat);
      const float scale = isMetal ? 0.f : 0.08f;
      target.material = { glossy.x * scale, glossy.y * scale, glossy.z * scale, 0.99f * clamp(material->m_fRoughness, 0.f, 1.f), coat.x * 0.08f, coat.y * 0.08f, coat.z * 0.08f,
         0.99f * clamp(material->m_fEdge, 0.f, 1.f) + (target.ambient ? (isMetal ? 1.f : 0.f) : 2.f) };
      target.shade = 0.f; // Done by the shader
      target.ambient = false; // Same
   }
}

// Adds the part, or one for each of its images when it is changed while recording
void HologramRoom::AddParts(HologramSource::Part&& target, const RecordedPart& recorded)
{
   if (recorded.colors.size() > 1 && target.colors.empty())
   {
      target.colors.reserve(m_sampleCount * 3);
      size_t change = 0;
      for (size_t sample = 0; sample < m_sampleCount; sample++)
      {
         while (change + 1 < recorded.colors.size() && recorded.colors[change + 1].sample <= sample)
            change++;
         vec3 color = convertColor(recorded.colors[change].color);
         if (recorded.kind == PartKind::Light)
         {
            const vec3 inner = convertColor(recorded.colors[change].color2);
            color = vec3(0.5f * (color.x + inner.x), 0.5f * (color.y + inner.y), 0.5f * (color.z + inner.z));
         }
         else if (recorded.kind == PartKind::Primitive && !recorded.additive)
         {
            const vec3 tint = convertColor(recorded.colors[change].color2);
            color = vec3(color.x * tint.x, color.y * tint.y, color.z * tint.z);
         }
         target.colors.insert(target.colors.end(), { color.x, color.y, color.z });
      }
      target.color[0] = target.color[1] = target.color[2] = 1.f;
      m_colorChanges++;
   }
   vector<string> names;
   for (const auto& [sample, name] : recorded.images)
      if (std::ranges::find(names, name) == names.end())
         names.push_back(name);
   if (names.size() < 2 || names.size() > 6 || target.levels.size() != m_sampleCount)
   {
      m_source->parts.push_back(std::move(target));
      return;
   }
   m_imageChanges++;
   for (const string& name : names)
   {
      HologramSource::Part copy = target;
      copy.image = GetImage(m_player->m_ptable->GetImage(name));
      size_t change = 0;
      for (size_t sample = 0; sample < m_sampleCount; sample++)
      {
         while (change + 1 < recorded.images.size() && recorded.images[change + 1].first <= sample)
            change++;
         if (recorded.images[change].second != name)
            copy.levels[sample] = 0.f;
      }
      m_source->parts.push_back(std::move(copy));
   }
}

void HologramRoom::CapturePart(RecordedPart& recorded)
{
   IEditable* const part = recorded.part;
   PinTable* const table = m_player->m_ptable;
   const PartGroupData::SpaceReference space = part->GetPartGroup() ? part->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD;
   const Matrix3D toHologram = m_player->m_vrDevice->GetSpaceToTracking(space) * m_toHologram;
   float average = recorded.levels.empty() ? 1.f : std::accumulate(recorded.levels.begin(), recorded.levels.end(), 0.f) / static_cast<float>(recorded.levels.size());

   switch (recorded.kind)
   {
   case PartKind::Shape: CaptureShape(recorded); break;

   case PartKind::Primitive:
   {
      Primitive* const primitive = static_cast<Primitive*>(part);
      Mesh& mesh = primitive->m_mesh;
      if (mesh.NumVertices() == 0 || mesh.NumIndices() == 0 || (primitive->m_vrBackglassPlaceholder && m_player->m_ancillarySceneContent[VPXWindowId::VPXWINDOW_Backglass])) // Shown when there is no live backglass
         return;
      const Matrix3D matrix = primitive->RecalculateMatrices();
      if (space == PartGroupData::SpaceReference::SR_PLAYFIELD)
      {
         // Under the playfield
         mesh.UpdateBounds();
         Vertex3Ds low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
         for (int i = 0; i < 8; i++)
         {
            const Vertex3Ds corner = matrix.MultiplyVectorNoPerspective(
               { (i & 1) ? mesh.m_minAABound.x : mesh.m_maxAABound.x, (i & 2) ? mesh.m_minAABound.y : mesh.m_maxAABound.y, (i & 4) ? mesh.m_minAABound.z : mesh.m_maxAABound.z });
            low = Vertex3Ds(min(low.x, corner.x), min(low.y, corner.y), min(low.z, corner.z));
            high = Vertex3Ds(max(high.x, corner.x), max(high.y, corner.y), max(high.z, corner.z));
         }
         if (high.z < -80.f && low.x > table->m_left && high.x < table->m_right && low.y > table->m_top && high.y < table->m_bottom)
            return;
      }
      HologramSource::Part target;
      target.name = primitive->GetName();
      Texture* const image = table->GetImage(primitive->m_d.m_szImage);
      target.levels = std::move(recorded.levels);
      if (recorded.additive)
      {
         const vec3 color = convertColor(primitive->m_d.m_color);
         target.color[0] = color.x;
         target.color[1] = color.y;
         target.color[2] = color.z;
         target.additive = true;
         target.pass = Hologram::Blend;
      }
      else
      {
         const Material* const material = table->GetMaterial(primitive->m_d.m_szMaterial);
         const auto logHidden = [&](const char* const reason, const bool isKept)
         {
            mesh.UpdateBounds();
            if ((mesh.m_maxAABound - mesh.m_minAABound).Length() > 100.f)
               PLOGI << std::format("Hologram part '{}' is {} while recording, {} (visible now: {}, opacity {:.3f}, material '{}' opacity {:.3f} {})", primitive->GetName(), reason, isKept ? "but kept as its lights are" : "skipped", primitive->m_d.m_visible, primitive->m_d.m_alpha,
                  material->m_name, material->m_fOpacity, material->m_bOpacityActive ? "active" : "not active");
         };
         if (!material->m_bOpacityActive)
            std::ranges::fill(recorded.alphas, 1.f); // The player then ignores the opacity of the part
         if (const bool isHidden = average <= 0.f; isHidden || std::ranges::all_of(recorded.alphas, [](const float alpha) { return alpha <= 0.001f; }))
         {
            // Baked parts (BM_part) are drawn with their baked lights (LM_light_part), which are only a glow without them: keep the part if its lights were seen
            const string name = lowerCase(primitive->GetName());
            const bool hasLights = name.starts_with("bm_") && std::ranges::any_of(m_litLightmaps, [suffix = name.substr(2)](const string& lightmap) { return lightmap.ends_with(suffix); });
            logHidden(isHidden ? "not visible" : "transparent", hasLights);
            if (!hasLights)
               return;
            average = GetUnlitLevel(primitive);
            std::ranges::fill(target.levels, average);
            std::ranges::fill(recorded.alphas, 1.f);
         }
         // Only lit by the room: keep how much it is, and not how bright the room was
         const float peak = *std::ranges::max_element(target.levels), room = max(m_surfaceLight, 0.0001f);
         // Parts which are a bit lit by themselves too, as they still have reflections and shadows. But not the ones which are used as lamps
         const float unlit = clamp(primitive->m_d.m_disableLightingTop, 0.f, 1.f), reference = max(2.f * unlit + (1.f - unlit) * (room - m_environmentLight) + m_environmentLight, 0.0001f);
         target.ambient = primitive->m_d.m_disableLightingTop <= 1.f && peak <= 1.4f * reference;
         if (target.ambient)
            for (float& level : target.levels)
               level /= reference;
         float low = FLT_MAX, high = 0.f, opacity = 0.f, lowOpacity = 1.f;
         int nVisible = 0;
         for (size_t i = 0; i < target.levels.size(); i++)
            if (target.levels[i] > 0.f)
            {
               low = min(low, target.levels[i]);
               high = max(high, target.levels[i]);
               opacity += recorded.alphas[i];
               lowOpacity = min(lowOpacity, recorded.alphas[i]);
               nVisible++;
            }
         if (nVisible == 0)
            return;
         opacity /= static_cast<float>(nVisible);
         if (opacity <= 0.001f)
            return;
         SetLook(target, material, image, primitive->m_d.m_useDepthMask, lowOpacity < 0.99f);
         if (target.ambient && unlit > 0.f) // This kind of part has no material, so it can't be partly lit by the room: mostly baked parts, which do not depend on it
         {
            target.ambient = false;
            for (float& level : target.levels)
               level *= reference;
            low *= reference;
            high *= reference;
         }
         if (Hologram::HasMaterial(target.pass) && target.material[7] < 2.f)
            target.material[3] += floorf(63.f * unlit + 0.5f);
         const vec3 tint = convertColor(primitive->m_d.m_color);
         target.color[0] *= tint.x;
         target.color[1] *= tint.y;
         target.color[2] *= tint.z;
         if (target.pass == Hologram::Alpha || target.pass == Hologram::Blend)
         {
            if (opacity <= 0.f)
               return;
            if (lowOpacity > 0.8f * opacity || high > 1.1f * low)
               target.opacity = opacity * material->m_fOpacity; // The levels are the brightness
            else
            {
               target.light = high;
               for (size_t i = 0; i < target.levels.size(); i++)
                  target.levels[i] = target.levels[i] > 0.f ? recorded.alphas[i] * material->m_fOpacity : 0.f;
            }
         }
         target.shade *= clamp(1.f - primitive->m_d.m_disableLightingTop, 0.f, 1.f);
      }
      target.order = primitive->m_d.m_depthBias - primitive->m_d.m_vPosition.z;
      if (primitive->IsPlayfield())
         target.detail = 1.8f;
      Texture* const normalMap = table->GetImage(primitive->m_d.m_szNormalMap);
      target.image = normalMap && !primitive->m_d.m_objectSpaceNormalMap && Hologram::HasMaterial(target.pass) && target.material[7] < 2.f ? GetImage(image, ImageUse::Embossed, normalMap) : GetImage(image);
      static_assert(sizeof(Vertex3D_NoTex2) == 8 * sizeof(float));
      target.vertices = reinterpret_cast<const float*>(mesh.m_vertices.data()); // Not modified while the table is opened
      target.vertexCount = mesh.NumVertices();
      target.indices = mesh.m_indices.data();
      target.indexCount = mesh.NumIndices();
      target.world = ToArray(matrix * toHologram);
      if (!recorded.additive)
      {
         mesh.UpdateBounds();
         const Vertex3Ds size = mesh.m_maxAABound - mesh.m_minAABound;
         const float sx = hypotf(hypotf(matrix._11, matrix._12), matrix._13) * size.x, sy = hypotf(hypotf(matrix._21, matrix._22), matrix._23) * size.y, sz = hypotf(hypotf(matrix._31, matrix._32), matrix._33) * size.z;
         if (sx * sx + sy * sy + sz * sz > 200.f * 200.f)
         {
            const Material* const material = table->GetMaterial(primitive->m_d.m_szMaterial);
            PLOGI << std::format("Hologram part '{}': pass {}, {}{}, unlit {:.2f}, material '{}' color {:06x} glossy {:06x} coat {:06x} rough {:.2f} edge {:.2f} opacity {:.2f}, image '{}', normal map '{}'{}", target.name,
               static_cast<int>(target.pass), material->m_type == Material::MaterialType::METAL ? "metal" : "not metal", primitive->m_d.m_staticRendering ? " static" : "", primitive->m_d.m_disableLightingTop,
               material->m_name, static_cast<unsigned int>(material->m_cBase), static_cast<unsigned int>(material->m_cGlossy), static_cast<unsigned int>(material->m_cClearcoat), material->m_fRoughness, material->m_fEdge,
               material->m_bOpacityActive ? material->m_fOpacity : 1.f, primitive->m_d.m_szImage, primitive->m_d.m_szNormalMap, primitive->m_d.m_objectSpaceNormalMap ? " (object)" : "");
         }
         if ((target.pass == Hologram::Alpha || target.pass == Hologram::Blend) && !primitive->m_d.m_staticRendering && space == PartGroupData::SpaceReference::SR_PLAYFIELD)
            AddTransmittedLights(target, matrix, image, primitive->m_d.m_disableLightingBelow);
      }
      AddParts(std::move(target), recorded);
      break;
   }

   case PartKind::Flasher:
   case PartKind::Backglass:
   {
      const Flasher* const flasher = static_cast<Flasher*>(part);
      const FlasherData& data = flasher->m_d;
      const DragPointCurve& curve = flasher->m_curve;
      const Vertex2D low = curve.GetMinBound(), high = curve.GetMaxBound(), center = curve.GetCenter();
      if (!(high.x > low.x) || !(high.y > low.y))
         return;
      HologramSource::Part target;
      target.name = flasher->GetName();
      vector<RenderVertex> outline;
      if (recorded.kind == PartKind::Backglass)
      {
         target.image = data.m_isVisible ? CaptureBackglass(high.x - low.x, high.y - low.y, target.light) : -1;
         if (target.image < 0)
            return;
         target.detail = 1.5f;
         outline.resize(4);
         outline[0].set(Vertex3Ds(low.x, low.y, 0.f));
         outline[1].set(Vertex3Ds(low.x, high.y, 0.f));
         outline[2].set(Vertex3Ds(high.x, high.y, 0.f));
         outline[3].set(Vertex3Ds(high.x, low.y, 0.f));
      }
      else
      {
         curve.GetRgVertex(outline);
         if (outline.size() < 3)
            return;
         const vec3 color = convertColor(data.m_color);
         target.color[0] = color.x;
         target.color[1] = color.y;
         target.color[2] = color.z;
         target.additive = recorded.additive;
         target.pass = data.m_addBlend == FlasherData::AB_ADD ? Hologram::Glow : Hologram::Blend;
         target.modulate = data.m_modulate_vs_add;
         target.order = data.m_depthBias - data.m_height;
         target.levels = std::move(recorded.levels);
         Texture* const imageA = table->GetImage(data.m_szImageA);
         Texture* const imageB = table->GetImage(data.m_szImageB);
         target.image = imageA && imageB ? GetImage(imageA, imageB, data.m_filter, static_cast<float>(data.m_filterAmount) / 100.f) : GetImage(imageA ? imageA : imageB);
      }
      vector<unsigned int> polygon(outline.size());
      std::iota(polygon.begin(), polygon.end(), 0u);
      vector<WORD> triangles;
      PolygonToTriangles(outline, polygon, triangles, true);
      const bool wrap = recorded.kind == PartKind::Backglass || data.m_imagealignment == ImageModeWrap;
      for (const RenderVertex& v : outline)
      {
         const float tu = wrap ? (v.x - low.x) / (high.x - low.x) : v.x / (table->m_right - table->m_left);
         const float tv = wrap ? (v.y - low.y) / (high.y - low.y) : v.y / (table->m_bottom - table->m_top);
         target.ownVertices.insert(target.ownVertices.end(), { v.x, v.y, 0.f, 0.f, 0.f, 1.f, tu, tv });
      }
      target.ownIndices.assign(triangles.begin(), triangles.end());
      const Matrix3D matrix = Matrix3D::MatrixTranslate(-center.x, -center.y, 0.f) * Matrix3D::MatrixRotateZ(ANGTORAD(data.m_rotZ)) * Matrix3D::MatrixRotateY(ANGTORAD(data.m_rotY))
         * Matrix3D::MatrixRotateX(ANGTORAD(data.m_rotX)) * Matrix3D::MatrixTranslate(center.x, center.y, data.m_height);
      target.world = ToArray(matrix * toHologram);
      AddParts(std::move(target), recorded);
      break;
   }

   case PartKind::Light:
   {
      const Light* const light = static_cast<Light*>(part);
      if (average <= 0.f)
         return;
      vector<RenderVertex> outline;
      light->m_curve.GetRgVertex(outline);
      if (outline.size() < 3)
         return;
      const LightData& data = light->m_d;
      const bool isWhite = recorded.colors.size() > 1; // The color is then given for each sample
      const vec3 inner = isWhite ? vec3(1.f, 1.f, 1.f) : convertColor(data.m_color2), outer = isWhite ? vec3(1.f, 1.f, 1.f) : convertColor(data.m_color);
      const float height = min(fabsf(light->GetCurrentHeight() - light->m_surfaceHeight) / max(data.m_falloff, 0.1f), 1.f); // The bulb may be under or over the area it lights
      const float falloff = max(data.m_falloff, 0.1f), power = max(data.m_falloff_power, 0.01f);
      // Same as the shaders of lights: the color goes from the one of the center to the one of the border
      const auto getColor = [inner, outer, power, height](const float flatDistance)
      {
         const float distance = hypotf(flatDistance, height);
         const float level = powf(max(0.f, 1.f - distance), power), blend = sqrtf(min(distance, 1.f));
         return vec3((inner.x + (outer.x - inner.x) * blend) * level, (inner.y + (outer.y - inner.y) * blend) * level, (inner.z + (outer.z - inner.z) * blend) * level);
      };
      if (m_loggedLights++ < 150)
         PLOGI << std::format("Hologram light '{}': {}, level {:.1f} to {:.1f}, falloff {:.0f} power {:.2f}, modulate {:.2f}, transmission {:.2f}, height {:.0f}, bulb {:.0f}, color {:06x} {:06x}, image '{}'{}", light->GetName(), data.m_BulbLight ? "bulb" : "classic",
            *std::ranges::min_element(recorded.levels), *std::ranges::max_element(recorded.levels), data.m_falloff, data.m_falloff_power, data.m_modulate_vs_add, data.m_transmissionScale, light->m_surfaceHeight, light->GetCurrentHeight(),
            static_cast<unsigned int>(data.m_color), static_cast<unsigned int>(data.m_color2), data.m_szImage, isWhite ? ", changing color" : "");
      HologramSource::Part target;
      target.name = light->GetName();
      target.additive = true;
      target.levels = recorded.levels; // Kept for the transparent parts
      float u0, v0, uSize, vSize; // Area covered by the image
      Texture* const cover = data.m_BulbLight ? nullptr : m_player->m_ptable->GetImage(data.m_szImage);
      if (cover == nullptr)
      {
         // Everything which is lit is in the image, even when the shape is larger than the falloff
         float radius = 0.f;
         for (const RenderVertex& v : outline)
            radius = max(radius, max(fabsf(v.x - data.m_vCenter.x), fabsf(v.y - data.m_vCenter.y)));
         const int sizeStep = max(0, static_cast<int>(ceilf(log2f(max(radius / falloff, 1.f)) * 2.f - 0.001f)));
         const float ratio = exp2f(0.5f * static_cast<float>(sizeStep));
         u0 = data.m_vCenter.x - ratio * falloff;
         v0 = data.m_vCenter.y - ratio * falloff;
         uSize = vSize = 2.f * ratio * falloff;
         // What is brighter than white is cut: bright lamps with a fast falloff would only be a dot with 8 bits per color
         const float peakLevel = max(*std::ranges::max_element(target.levels), 0.0001f);
         // Lights which mostly amplify what is under them stay useful above it, as it may be dark
         const float maxBrightness = MaxBrightness / clamp(1.f - data.m_modulate_vs_add, 0.02f, 1.f);
         const int brightnessStep = max(0, static_cast<int>(floorf(log2f(peakLevel / maxBrightness) * 4.f)));
         const float gain = exp2f(0.25f * static_cast<float>(brightnessStep));
         if (data.m_BulbLight)
         {
            target.pass = Hologram::Glow;
            target.modulate = data.m_modulate_vs_add;
         }
         else
         {
            target.pass = Hologram::Blend;
         }
         target.light = 1.f / gain;
         // The same spot is used by all the lights of this color
         const std::array<int, 7> key { isWhite ? 0 : static_cast<int>(data.m_color), isWhite ? 0 : static_cast<int>(data.m_color2), static_cast<int>(power * 100.f), isWhite ? 1 : 0, static_cast<int>(height * 50.f), sizeStep, brightnessStep };
         const auto it = m_spots.find(key);
         if (it != m_spots.end())
            target.image = it->second;
         else
         {
            target.image = m_spots[key] = static_cast<int>(m_source->images.size());
            m_source->images.push_back({ [getColor, ratio, gain](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
               {
                  width = height = ratio > 2.f ? 128 : 64;
                  const float middle = 0.5f * static_cast<float>(width - 1);
                  range = 1.f;
                  pixels.assign(static_cast<size_t>(width) * height * 4, 255);
                  for (unsigned int y = 0; y < height; y++)
                     for (unsigned int x = 0; x < width; x++)
                     {
                        const vec3 plain = getColor(hypotf(static_cast<float>(x) - middle, static_cast<float>(y) - middle) / (middle - 0.5f) * ratio);
                        const float light = max(plain.x, max(plain.y, plain.z)) * gain, scale = light > 1.f ? gain / light : gain;
                        const vec3 color(plain.x * scale, plain.y * scale, plain.z * scale);
                        uint8_t* const to = &pixels[(static_cast<size_t>(y) * width + x) * 4];
                        to[0] = ToSRGB(color.x);
                        to[1] = ToSRGB(color.y);
                        to[2] = ToSRGB(color.z);
                     }
                  return true;
               }, ratio > 2.f ? 128u : 64u });
         }
      }
      else
      {
         // The light goes through the image of the insert: what is seen when it is lit is made here, as it is not simply added to what is under (see fs_classic_light.sc)
         target.pass = Hologram::Blend;
         Vertex2D low(FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX);
         for (const RenderVertex& v : outline)
         {
            low = Vertex2D(min(low.x, v.x), min(low.y, v.y));
            high = Vertex2D(max(high.x, v.x), max(high.y, v.y));
         }
         u0 = low.x;
         v0 = low.y;
         uSize = max(high.x - low.x, 0.1f);
         vSize = max(high.y - low.y, 0.1f);
         const float peak = max(*std::ranges::max_element(target.levels), 0.0001f);
         for (float& level : target.levels)
            level /= peak;
         const float tableWidth = m_player->m_ptable->m_right - m_player->m_ptable->m_left, tableHeight = m_player->m_ptable->m_bottom - m_player->m_ptable->m_top;
         target.image = static_cast<int>(m_source->images.size());
         m_source->images.push_back({ [this, cover, getColor, u0, v0, uSize, vSize, tableWidth, tableHeight, peak, falloff, center = data.m_vCenter, surfaceLight = m_surfaceLight](
                                         std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
            {
               // Most of the time, all the lights use the image of the playfield
               if (m_cover.texture != cover)
               {
                  m_cover = Cover();
                  const std::shared_ptr<const BaseTexture> bitmap = BaseTexture::CreateFromData(cover->GetFileRaw(), cover->GetFileSize());
                  if (bitmap == nullptr || !Decode(*bitmap, m_cover.pixels, m_cover.width, m_cover.height, m_cover.range))
                     return false;
                  m_cover.texture = cover;
               }
               width = clamp(static_cast<unsigned int>(uSize / tableWidth * static_cast<float>(m_cover.width)), 8u, 256u);
               height = clamp(static_cast<unsigned int>(vSize / tableHeight * static_cast<float>(m_cover.height)), 8u, 256u);
               vector<float> result(static_cast<size_t>(width) * height * 3);
               range = 0.05f;
               for (unsigned int y = 0; y < height; y++)
                  for (unsigned int x = 0; x < width; x++)
                  {
                     const float px = u0 + (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * uSize, py = v0 + (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * vSize;
                     const unsigned int cx = static_cast<unsigned int>(clamp(px / tableWidth, 0.f, 0.9999f) * static_cast<float>(m_cover.width));
                     const unsigned int cy = static_cast<unsigned int>(clamp(py / tableHeight, 0.f, 0.9999f) * static_cast<float>(m_cover.height));
                     const uint8_t* const from = &m_cover.pixels[(static_cast<size_t>(cy) * m_cover.width + cx) * 4];
                     const vec3 color = getColor(hypotf(px - center.x, py - center.y) / falloff);
                     const float light[3] = { color.x * peak, color.y * peak, color.z * peak };
                     for (int c = 0; c < 3; c++)
                     {
                        const float p = min(FromSRGB(from[c]) * m_cover.range, 1.f);
                        const float lit = p * surfaceLight + light[c];
                        const float overlay = p < 0.5f ? 2.f * p * lit : 1.f - 2.f * (1.f - p) * (1.f - lit);
                        const float value = clamp(1.f - (1.f - p) * (1.f - overlay), 0.f, 16.f);
                        result[(static_cast<size_t>(y) * width + x) * 3 + c] = value;
                        range = max(range, value);
                     }
                  }
               pixels.assign(static_cast<size_t>(width) * height * 4, 255);
               for (size_t i = 0; i < static_cast<size_t>(width) * height; i++)
                  for (int c = 0; c < 3; c++)
                     pixels[i * 4 + c] = ToSRGB(result[i * 3 + c] / range);
               return true;
            }, 256 });
      }
      vector<unsigned int> polygon(outline.size());
      std::iota(polygon.begin(), polygon.end(), 0u);
      vector<WORD> triangles;
      PolygonToTriangles(outline, polygon, triangles, true);
      for (const RenderVertex& v : outline)
         target.ownVertices.insert(target.ownVertices.end(), { v.x, v.y, light->m_surfaceHeight + 0.5f, 0.f, 0.f, 1.f, clamp((v.x - u0) / uSize, 0.f, 1.f), clamp((v.y - v0) / vSize, 0.f, 1.f) });
      target.ownIndices.assign(triangles.begin(), triangles.end());
      target.world = ToArray(toHologram);
      target.order = data.m_depthBias - light->m_surfaceHeight;
      AddParts(std::move(target), recorded);
      break;
   }
   }
}

// Light received by what is over the bulb lights, before going through it. The engine draws the shape of each light in a small buffer which is then blurred, whatever
// their height is (see Renderer::DrawBulbLightBuffer). It is done here on a map of the table, once for all the lights which always change together
void HologramRoom::BuildLightFields()
{
   m_lightFields.clear();
   const PinTable* const table = m_player->m_ptable;
   constexpr float margin = 160.f;
   const float left = table->m_left - margin, top = table->m_top - margin;
   const int width = static_cast<int>((table->m_right - table->m_left + 2.f * margin) / LightField::CellSize) + 1, height = static_cast<int>((table->m_bottom - table->m_top + 2.f * margin) / LightField::CellSize) + 1;
   if (width < 4 || height < 4 || width > 4096 || height > 4096)
      return;
   for (const Transmitter& transmitter : m_transmitters)
   {
      const RecordedPart& recorded = m_parts[transmitter.part];
      const LightData& data = transmitter.light->m_d;
      const float peak = recorded.levels.empty() ? 0.f : *std::ranges::max_element(recorded.levels);
      if (peak <= 0.001f)
         continue;
      vector<RenderVertex> outline;
      transmitter.light->m_curve.GetRgVertex(outline);
      if (outline.size() < 3)
         continue;
      const bool isChanging = recorded.colors.size() > 1;
      const auto it = std::ranges::find_if(m_lightFields,
         [&](const LightField& field)
         {
            const RecordedPart& other = m_parts[field.part];
            const LightData& otherData = static_cast<const Light*>(other.part)->m_d;
            if ((other.colors.size() > 1) != isChanging || other.levels.size() != recorded.levels.size())
               return false;
            if (isChanging ? !std::ranges::equal(other.colors, recorded.colors, [](const auto& p, const auto& q) { return p.sample == q.sample && p.color == q.color && p.color2 == q.color2; })
                           : otherData.m_color != data.m_color || otherData.m_color2 != data.m_color2)
               return false;
            for (size_t i = 0; i < recorded.levels.size(); i++)
               if (fabsf(recorded.levels[i] / peak - other.levels[i] / field.peak) > 0.04f)
                  return false;
            return true;
         });
      LightField& field = it != m_lightFields.end() ? *it : m_lightFields.emplace_back(transmitter.part, peak, width, height, left, top, vector<float>(static_cast<size_t>(width) * height, 0.f));
      // Fill the shape, with what is covered of each cell
      const float falloff = max(data.m_falloff, 0.1f), power = max(data.m_falloff_power, 0.01f), depth = transmitter.light->GetCurrentHeight() - transmitter.light->m_surfaceHeight;
      constexpr int rows = 4; // Per cell
      float low = FLT_MAX, high = -FLT_MAX;
      for (const RenderVertex& v : outline)
      {
         low = min(low, v.y);
         high = max(high, v.y);
      }
      low = max(low, data.m_vCenter.y - falloff);
      high = min(high, data.m_vCenter.y + falloff);
      vector<float> crossings;
      for (int row = max(0, static_cast<int>((low - top) / LightField::CellSize * rows)); row < min(height * rows, static_cast<int>((high - top) / LightField::CellSize * rows) + 1); row++)
      {
         const float y = top + (static_cast<float>(row) + 0.5f) * LightField::CellSize / rows;
         crossings.clear();
         for (size_t i = 0; i < outline.size(); i++)
         {
            const RenderVertex &p = outline[i], &q = outline[(i + 1) % outline.size()];
            if ((p.y <= y) != (q.y <= y))
               crossings.push_back(p.x + (y - p.y) / (q.y - p.y) * (q.x - p.x));
         }
         std::ranges::sort(crossings);
         for (size_t i = 0; i + 1 < crossings.size(); i += 2)
         {
            const float from = clamp((crossings[i] - left) / LightField::CellSize, 0.f, static_cast<float>(width)), to = clamp((crossings[i + 1] - left) / LightField::CellSize, 0.f, static_cast<float>(width));
            for (int x = static_cast<int>(from); x < width && static_cast<float>(x) < to; x++)
            {
               const float covered = min(to, static_cast<float>(x + 1)) - max(from, static_cast<float>(x));
               const float dx = left + (static_cast<float>(x) + 0.5f) * LightField::CellSize - data.m_vCenter.x, dy = y - data.m_vCenter.y;
               const float distance = sqrtf(dx * dx + dy * dy + depth * depth) / falloff;
               if (distance >= 1.f)
                  continue;
               field.minX = min(field.minX, x);
               field.maxX = max(field.maxX, x);
               field.minY = min(field.minY, row / rows);
               field.maxY = max(field.maxY, row / rows);
               field.cells[static_cast<size_t>(row / rows) * width + x] += covered / rows * peak * data.m_transmissionScale * powf(1.f - distance, power);
            }
         }
      }
   }
   // Same blur as the one of the engine, at the distance of a player: about 2 cm
   constexpr int radius = 11;
   std::array<float, radius + 1> kernel;
   float sum = 0.f;
   for (int i = 0; i <= radius; i++)
   {
      kernel[i] = expf(-0.5f * static_cast<float>(i * i) / (4.f * 4.f));
      sum += i == 0 ? kernel[i] : 2.f * kernel[i];
   }
   for (float& weight : kernel)
      weight /= sum;
   std::erase_if(m_lightFields, [](const LightField& field) { return field.maxX < 0; });
   vector<float> blurred(static_cast<size_t>(width) * height);
   for (LightField& field : m_lightFields)
   {
      field.minX = max(0, field.minX - radius);
      field.minY = max(0, field.minY - radius);
      field.maxX = min(width - 1, field.maxX + radius);
      field.maxY = min(height - 1, field.maxY + radius);
      for (const bool horizontal : { true, false })
      {
         std::ranges::fill(blurred, 0.f);
         for (int y = field.minY; y <= field.maxY; y++)
            for (int x = field.minX; x <= field.maxX; x++)
            {
               float value = 0.f;
               for (int i = -radius; i <= radius; i++)
                  if (const int sx = horizontal ? x + i : x, sy = horizontal ? y : y + i; sx >= 0 && sx < width && sy >= 0 && sy < height)
                     value += kernel[abs(i)] * field.cells[static_cast<size_t>(sy) * width + sx];
               blurred[static_cast<size_t>(y) * width + x] = value;
            }
         std::swap(blurred, field.cells);
      }
   }
   if (m_lightFields.empty())
      m_transmitters.clear();
   PLOGI << "Hologram: " << m_transmitters.size() << " lights seen through other parts, " << m_lightFields.size() << " of them being different";
}

// Inserts, plastics and ramps are also lit from below (see tex_base_transmission in fs_basic): the light is only seen through them, with their color.
// They are drawn again for each group of lights, whose brightness is in the vertices
void HologramRoom::AddTransmittedLights(const HologramSource::Part& cover, const Matrix3D& toPlayfield, Texture* const image, const float below)
{
   const float* const vertices = cover.vertices ? cover.vertices : cover.ownVertices.data();
   const size_t vertexCount = cover.vertices ? cover.vertexCount : cover.ownVertices.size() / 8;
   const unsigned int* const indices = cover.vertices ? cover.indices : cover.ownIndices.data();
   const size_t indexCount = (cover.vertices ? cover.indexCount : cover.ownIndices.size()) / 3 * 3;
   const float opacity = cover.opacity > 0.f ? min(cover.opacity, 1.f) : 1.f, transmission = (1.f - clamp(below, 0.f, 1.f)) * opacity * opacity;
   if (m_transmitters.empty() || transmission < 0.005f || vertexCount == 0 || indexCount == 0 || m_transmitted >= 1000)
      return;
   if (m_lightFields.empty())
      BuildLightFields();
   vector<Vertex3Ds> positions(vertexCount);
   Vertex3Ds low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
   for (size_t i = 0; i < vertexCount; i++)
   {
      const Vertex3Ds v = toPlayfield.MultiplyVectorNoPerspective({ vertices[i * 8], vertices[i * 8 + 1], vertices[i * 8 + 2] });
      positions[i] = v;
      low = Vertex3Ds(min(low.x, v.x), min(low.y, v.y), min(low.z, v.z));
      high = Vertex3Ds(max(high.x, v.x), max(high.y, v.y), max(high.z, v.z));
   }
   if (low.z > 400.f) // Backbox
      return;
   const bool isSmall = high.x - low.x < 320.f && high.y - low.y < 320.f;
   vector<std::pair<float, size_t>> lights;
   vector<vector<float>> weights(m_lightFields.size());
   for (size_t f = 0; f < m_lightFields.size(); f++)
   {
      const LightField& field = m_lightFields[f];
      if (high.x < field.left + static_cast<float>(field.minX) * LightField::CellSize || low.x > field.left + static_cast<float>(field.maxX + 1) * LightField::CellSize
         || high.y < field.top + static_cast<float>(field.minY) * LightField::CellSize || low.y > field.top + static_cast<float>(field.maxY + 1) * LightField::CellSize)
         continue;
      weights[f].resize(vertexCount);
      float peak = 0.f;
      for (size_t i = 0; i < vertexCount; i++)
      {
         weights[f][i] = m_lightFields[f].Get(positions[i].x, positions[i].y);
         peak = max(peak, weights[f][i]);
      }
      if (peak * transmission > 0.01f)
         lights.emplace_back(peak, f);
   }
   if (lights.empty())
      return;
   m_covers++;
   std::ranges::stable_sort(lights, [](const auto& a, const auto& b) { return a.first > b.first; });
   const vec3 base(sqrtf(max(cover.color[0], 0.f)), sqrtf(max(cover.color[1], 0.f)), sqrtf(max(cover.color[2], 0.f)));
   const int imageIndex = GetImage(image, ImageUse::Transmission);
   const size_t count = min(lights.size(), static_cast<size_t>(isSmall ? 6 : 24));
   for (size_t l = 0; l < count && lights[l].first > 0.03f * lights[0].first; l++)
   {
      const LightField& field = m_lightFields[lights[l].second];
      const vector<float>& received = weights[lights[l].second];
      const RecordedPart& recorded = m_parts[field.part];
      const LightData& data = static_cast<const Light*>(recorded.part)->m_d;
      const float brightest = min(lights[l].first, MaxBrightness / transmission); // What is brighter than white is cut
      HologramSource::Part target;
      target.name = cover.name;
      target.image = imageIndex;
      target.pass = Hologram::Blend;
      target.additive = true;
      target.world = cover.world;
      target.order = cover.order - 0.01f; // Just after the part
      target.levels = recorded.levels;
      vector<unsigned int> remap(vertexCount, ~0u);
      for (size_t t = 0; t < indexCount; t += 3)
      {
         const unsigned int* const triangle = indices + t;
         if (triangle[0] >= vertexCount || triangle[1] >= vertexCount || triangle[2] >= vertexCount
            || max(received[triangle[0]], max(received[triangle[1]], received[triangle[2]])) * transmission < 0.004f)
            continue;
         // Only the faces which are seen from above
         float up = 0.f;
         for (int i = 0; i < 3; i++)
         {
            const float* const n = vertices + static_cast<size_t>(triangle[i]) * 8 + 3;
            up += n[0] * toPlayfield._13 + n[1] * toPlayfield._23 + n[2] * toPlayfield._33;
         }
         if (isSmall && up < 0.f)
            continue;
         for (int i = 0; i < 3; i++)
         {
            const unsigned int index = triangle[i];
            if (remap[index] == ~0u)
            {
               remap[index] = static_cast<unsigned int>(target.weights.size());
               target.ownVertices.insert(target.ownVertices.end(), vertices + static_cast<size_t>(index) * 8, vertices + static_cast<size_t>(index) * 8 + 8);
               target.weights.push_back(min(1.f, received[index] / brightest));
            }
            target.ownIndices.push_back(remap[index]);
         }
      }
      if (target.ownIndices.empty())
         continue;
      const vec3 inner = convertColor(data.m_color2), outer = convertColor(data.m_color);
      const vec3 color(base.x * (0.4f * inner.x + 0.6f * outer.x), base.y * (0.4f * inner.y + 0.6f * outer.y), base.z * (0.4f * inner.z + 0.6f * outer.z));
      const float peak = max(color.x, max(color.y, color.z));
      const bool isChanging = recorded.colors.size() > 1; // Then given for each sample
      if (peak <= 0.f && !isChanging)
         continue;
      target.light = brightest / field.peak * transmission * (isChanging ? 1.f : peak);
      if (!isChanging)
      {
         target.color[0] = color.x / peak;
         target.color[1] = color.y / peak;
         target.color[2] = color.z / peak;
      }
      AddParts(std::move(target), recorded);
      if (isChanging)
      {
         vector<float>& colors = m_source->parts.back().colors;
         for (size_t i = 0; i + 2 < colors.size(); i += 3)
         {
            colors[i] *= base.x;
            colors[i + 1] *= base.y;
            colors[i + 2] *= base.z;
         }
      }
      m_transmitted++;
   }
}

void HologramRoom::CaptureShape(RecordedPart& recorded)
{
   IEditable* const part = recorded.part;
   PinTable* const table = m_player->m_ptable;
   // Their geometry only exists in the graphics memory: use the one made to export the table
   bool visible = true;
   string image, sideImage;
   switch (part->GetItemType())
   {
   case eItemSurface:
      if (static_cast<Surface*>(part)->m_d.m_topBottomVisible)
         image = static_cast<Surface*>(part)->m_d.m_szImage;
      sideImage = static_cast<Surface*>(part)->m_d.m_szSideImage;
      break;
   case eItemRamp:
      visible = static_cast<Ramp*>(part)->m_d.m_visible;
      image = static_cast<Ramp*>(part)->m_d.m_szImage;
      break;
   case eItemRubber:
      visible = static_cast<Rubber*>(part)->m_d.m_visible;
      image = static_cast<Rubber*>(part)->m_d.m_szImage;
      break;
   case eItemFlipper:
      visible = static_cast<Flipper*>(part)->m_d.m_visible;
      image = static_cast<Flipper*>(part)->m_d.m_szImage;
      break;
   case eItemHitTarget:
      visible = static_cast<HitTarget*>(part)->m_d.m_visible;
      image = static_cast<HitTarget*>(part)->m_d.m_szImage;
      break;
   case eItemSpinner:
      visible = static_cast<Spinner*>(part)->m_d.m_visible;
      image = static_cast<Spinner*>(part)->m_d.m_szImage;
      break;
   case eItemGate: visible = static_cast<Gate*>(part)->m_d.m_visible; break;
   case eItemTrigger: visible = static_cast<Trigger*>(part)->m_d.m_visible; break;
   default: break;
   }
   if (!recorded.levels.empty())
      visible = *std::ranges::max_element(recorded.levels) > 0.f;
   if (!visible)
      return;
   vector<ObjLoader::CapturedMesh> meshes;
   {
      // Also the ones which are hidden now
      bool* const isShown = part->GetItemType() == eItemRamp ? &static_cast<Ramp*>(part)->m_d.m_visible : part->GetItemType() == eItemRubber ? &static_cast<Rubber*>(part)->m_d.m_visible : nullptr;
      const bool wasShown = isShown == nullptr || *isShown;
      if (isShown)
         *isShown = true;
      ObjLoader loader;
      loader.SetCapture(&meshes);
      part->ExportMesh(loader);
      if (isShown)
         *isShown = wasShown;
   }
   const Matrix3D toHologram = m_player->m_vrDevice->GetSpaceToTracking(part->GetPartGroup() ? part->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD) * m_toHologram;
   const auto add = [&](const Material* const material, const string& imageName, const vector<Vertex3D_NoTex2>& vertices, vector<unsigned int>&& indices)
   {
      if (vertices.empty() || indices.empty())
         return;
      HologramSource::Part target;
      target.name = part->GetName();
      Texture* const texture = table->GetImage(imageName);
      target.ambient = true;
      SetLook(target, material, texture);
      if (target.pass == Hologram::Alpha)
         target.opacity = material->m_fOpacity;
      float height = 0.f;
      for (const unsigned int index : indices)
         height += vertices[index].z;
      target.order = (part->GetItemType() == eItemRamp ? static_cast<Ramp*>(part)->m_d.m_depthBias : 0.f) - height / static_cast<float>(indices.size());
      target.image = GetImage(texture);
      const float* const data = reinterpret_cast<const float*>(vertices.data());
      target.ownVertices.assign(data, data + vertices.size() * 8);
      target.ownIndices = std::move(indices);
      target.world = ToArray(toHologram);
      if ((target.pass == Hologram::Alpha || target.pass == Hologram::Blend) && (part->GetItemType() == eItemRamp || part->GetItemType() == eItemSurface))
         AddTransmittedLights(target, Matrix3D::MatrixIdentity(), texture, part->GetItemType() == eItemSurface ? static_cast<Surface*>(part)->m_d.m_disableLightingBelow : 0.f);
      target.levels = recorded.levels;
      AddParts(std::move(target), recorded);
   };
   for (ObjLoader::CapturedMesh& mesh : meshes)
   {
      if (std::ranges::any_of(mesh.indices, [&mesh](const unsigned int index) { return index >= mesh.vertices.size(); }))
         continue;
      if (part->GetItemType() == eItemSurface)
      {
         const SurfaceData& data = static_cast<Surface*>(part)->m_d;
         // Either the top, the sides, or the sides (4 vertices for each point) followed by the top
         const unsigned int topStart = !data.m_topBottomVisible ? ~0u : data.m_sideVisible ? static_cast<unsigned int>(mesh.vertices.size() / 5 * 4) : 0;
         vector<unsigned int> top, side;
         for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
         {
            vector<unsigned int>& target = mesh.indices[i] >= topStart ? top : side;
            target.insert(target.end(), mesh.indices.begin() + static_cast<std::ptrdiff_t>(i), mesh.indices.begin() + static_cast<std::ptrdiff_t>(i + 3));
         }
         add(table->GetMaterial(data.m_szTopMaterial), image, mesh.vertices, std::move(top));
         add(table->GetMaterial(data.m_szSideMaterial), sideImage, mesh.vertices, std::move(side));
      }
      else
         add(mesh.look ? mesh.look : table->GetMaterial(mesh.material), image, mesh.vertices, std::move(mesh.indices));
   }
}

void HologramRoom::Build()
{
   m_state = State::Building;
   m_source->sampleCount = m_sampleCount;
   m_cancel = false;
   m_built = false;
   m_success = false;
   m_progress = 0.f;
   std::error_code ec;
   std::filesystem::create_directories(GetFolder(), ec);
   m_builtPath = GetFolder() / m_player->m_ptable->m_filename.stem();
   m_builtPath += ".hologram";
   const std::filesystem::path sourceTablePath = m_player->m_ptable->m_filename;
   PLOGI << std::format("Hologram: {} parts, {} of them changing their color and {} their image, {} lights seen through {} transparent parts, room light {:.2f}", m_source->parts.size(), m_colorChanges, m_imageChanges, m_transmitted, m_covers, m_surfaceLight);
   m_builder = std::thread(
      [this, sourceTablePath]()
      {
         SetThreadName("Hologram"s);
         const uint64_t start = usec();
         string report;
         try
         {
            if (const std::shared_ptr<Hologram> hologram = HologramBuilder::Build(*m_source, m_cancel, m_progress, report); hologram)
            {
               #if defined(ENABLE_ASTC_TEXTURES)
               report += std::format(", {:.1f} s before the compression", static_cast<double>(usec() - start) * 1e-6);
               if (!m_cancel && AstcCompressor::IsSupported())
                  if (hologram->m_compressed = AstcCompressor::Compress(hologram->m_pixels.data(), Hologram::AtlasSize, Hologram::AtlasSize, 4, true); hologram->m_compressed)
                     hologram->m_pixels.clear();
               #endif
               m_success = !m_cancel && hologram->Save(m_builtPath);
               if (m_success && !sourceTablePath.empty())
               {
                  std::filesystem::path sidecar = m_builtPath;
                  sidecar.replace_extension(".table");
                  if (std::ofstream out(sidecar, std::ios::trunc); out)
                     out << sourceTablePath.string() << '\n';
               }
            }
         }
         catch (const std::exception& e)
         {
            PLOGE << "Hologram: " << e.what();
         }
         PLOGI << std::format("Hologram of '{}' {} in {:.1f} s: {}", m_source->name, m_success ? "saved" : m_cancel ? "cancelled" : "failed", static_cast<double>(usec() - start) * 1e-6, report);
         m_built = true;
      });
}

#endif
