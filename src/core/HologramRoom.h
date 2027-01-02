// license:GPLv3+

#pragma once

#include "core/PersistentRoom.h"
#include "math/matrix.h"
#include "renderer/ArcadeEnvironment.h"
#include "renderer/Hologram.h"
#include "renderer/VRTableGrab.h"

#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

class Light;
class ObjLoader;
class Renderer;

// Light copies (holograms) of tables standing in the room, next to the table which is played (standalone headsets only).
//
// A table is recorded while it runs, by keeping the level of its lamps and its score display. Its shapes and images are then reduced in the background,
// and saved. The copies stay in the room when another table is started.
class HologramRoom final
{
public:
   explicit HologramRoom(class Player* player);
   ~HologramRoom();

   static bool IsSupported();
   static bool IsShown() { return s_shown; } // At least one copy in the room

   static constexpr float RecordingLength = 30.f; // Seconds
   void Record(); // The table which is played
   bool IsBusy() const { return m_state != State::Idle; }

   struct Recording
   {
      std::filesystem::path path;
      string name;
   };
   static vector<Recording> GetRecordings();
   static bool HasOldRecordings(); // Which can't be read by this version

   struct TableEntry
   {
      std::filesystem::path path;
      string name;
      bool hasHologram = false;
   };
   static vector<TableEntry> GetAllTables();
   bool OpenTable(const std::filesystem::path& tablePath);

   bool Add(const std::filesystem::path& path); // Next to the table (or in front of player in Room mode)
   bool RemoveAt(size_t instanceIndex);
   void RemoveLast();
   void RemoveAll();
   static size_t GetCount();
   int GetSubRoomMachineCount(int subRoom) const;
   static size_t GetTriangleCount() { return s_drawnTriangles; } // Drawn by the last frame

   // Persistent room management
   // For devices which outlive the table
   static vector<uint64_t> GetKeptTextures(); // Live hash of the ones of the room
   static void ReleaseKept(); // Before deleting the device when there is no next table
   static void CancelTableSwitch(); // The table could not be loaded: its hologram stays in the room
   size_t GetUnreadableCount() const { const std::lock_guard lock(s_mutex); return s_unreadable.size(); }

   static void RequestPendingRoomLoad(const string& roomId);
   void ApplyPendingRoomLoad();
   bool LoadPersistentRoom(const string& roomId);
   bool SwitchHolodeck(const string& roomId);
   bool SaveActiveRoom();
   void SaveActiveRoomIfNeeded();
   static void MarkRoomDirty();
   static std::optional<PersistentRoom::Manifest> GetActiveRoom();

   struct SwitchTarget
   {
      size_t instanceIndex = 0;
      string name;
      std::filesystem::path tablePath;
      bool isCurrentTable = false;
      int subRoom = 0;
   };
   vector<SwitchTarget> GetSwitchTargets() const;
   std::optional<SwitchTarget> GetSelectedTarget() const;
   bool SwitchTo(size_t instanceIndex);
   bool DeactivateActiveTable(); // Cleanly shut down active machine (saving high scores) and return to Room mode
   void OnTableLoaded(); // Removes the target hologram once the live table finished loading
   void SetKeepGpuResources(bool keep) { m_keepGpuResources = keep; }
   static void PlaceAllOnFloor(float floorHeight);
   static bool ConsumePendingTablePlacement(VRTableGrab::Placement& placement);
   struct ActiveTableBox
   {
      bool valid = false;
      float x = 0.f; // Placement X in cm (matching VRTableGrab::Placement)
      float y = 0.f; // Placement Y in cm
      float yaw = 0.f; // Degrees
      float scale = 1.f;
      float minX = -0.35f; // Local meters
      float maxX = 0.35f;
      float minZ = -0.65f;
      float maxZ = 0.65f; // +Z is front (player/lockdown bar side)
   };
   static bool IsInsideAnyMachine(float x, float z, const ActiveTableBox* activeTable = nullptr, float sideMargin = 0.18f, float frontMargin = 0.08f);
   static void ResolveMachineCollision(float fromX, float fromZ, float& toX, float& toZ, const ActiveTableBox* activeTable = nullptr, float sideMargin = 0.18f, float frontMargin = 0.08f);
   static bool FindTeleportSnapSpot(float aimX, float aimZ, const ActiveTableBox* activeTable, float& outX, float& outZ, float& outFacingYawRad, float snapRadius = 0.95f);
   static bool IsHoldingAny() { return s_holdingAny.load(); }
   static void AddHeldYawOffset(float deltaYawDeg);
   static void AddHeldPitchOffset(float deltaPitchDeg);
   static bool IsShowHelpBillboards() { return s_showHelpBillboards.load(); }
   static void SetShowHelpBillboards(bool show) { s_showHelpBillboards.store(show); }

   void Update(); // Called for each frame by the logic thread
   void Render(Renderer* renderer, const bool isLoading = false); // Called while the scene is prepared

   // Called by the render thread when moving things by hand or pointing to activate.
   // Takes the hands which point at a hologram (they are then released for the table).
   static void UpdateGrab(bool grabEnabled, bool allowPointActivate, bool hasActiveTable, VRTableGrab::Hand hands[2], const VRTableGrab::Hand aimHands[2], const bool triggerHeld[2],
      const Matrix3D& playfieldToTracking, float tableWidth, float tableTop, float tableBottom, bool hasFloor, float floor, bool& pointingAtActiveTable);

private:
   struct Model // Shared by the copies of the same table
   {
      std::shared_ptr<Hologram> hologram;
      std::filesystem::path path;
      std::filesystem::path tablePath;
      bool tablePathChecked = false;
      // For the current renderer
      std::shared_ptr<class MeshBuffer> mesh;
      std::shared_ptr<class MeshBuffer> displayMesh;
      std::shared_ptr<class BaseTexture> atlas;
      std::shared_ptr<class BaseTexture> display;
      int displayFrame = -1;
      void Release();
      bool Setup(Renderer* renderer);
      void UpdateDisplay(size_t sample);
   };
   struct Instance
   {
      std::shared_ptr<Model> model;
      VRTableGrab::Placement placement; // The offset is the opposite of the horizontal position, see VRTableGrab
      VRTableGrab grab;
      int subRoom = 0;
      bool pointed = false;
      bool switchingOut = false; // Kept visible during loading, then removed when the live table starts
      Hologram::Detail detail = Hologram::Far;
   };
   bool m_keepGpuResources = false;
   string m_lastPointedHint;
   unsigned int m_pointHintNotification = 0;
   static std::filesystem::path FindTablePath(const std::filesystem::path& hologramPath, const std::filesystem::path& currentTablePath);
   static vector<Instance> s_instances;
   static std::mutex s_mutex; // Of the list and of the placements
   static std::atomic<size_t> s_drawnTriangles;
   static std::atomic<bool> s_shown;
   static bool s_hasPendingTablePlacement;
   static VRTableGrab::Placement s_pendingTablePlacement;
   static std::optional<PersistentRoom::Manifest> s_activeRoom;
   static vector<PersistentRoom::MachineEntry> s_unreadable; // Of the active room, kept when it is saved
   static float s_placementFloor; // Height of the floor the placements were made for, in cm
   static void SyncFloor(float floorHeight); // The floor may be measured after the room was loaded. Must own the mutex
   static string s_pendingRoomLoadId;
   static std::atomic<bool> s_roomDirty;
   static std::atomic<bool> s_skipSaveOnShutdown;
   static std::atomic<int> s_pendingActivateIndex;
   static std::atomic<bool> s_holdingAny;
   static std::atomic<float> s_pendingHeldYawDeg;
   static std::atomic<float> s_pendingHeldPitchDeg;
   static std::atomic<bool> s_showHelpBillboards;
   static int s_selectedIndex;
   static string s_pointedName;
   static bool s_pointerActive;
   static bool s_pointerHit;
   static Vertex3Ds s_pointerOrigin;
   static Vertex3Ds s_pointerEnd;
   static ArcadeEnvironment s_arcadeEnv;
   static std::shared_ptr<class BaseTexture> s_holodeckEnvTex;
   static std::shared_ptr<class BaseTexture> s_holodeckRadianceTex;
   static float s_holodeckEnvIrradiance;

   enum class State
   {
      Idle,
      Waiting, // For the menu to be closed
      Recording,
      Capturing, // Shapes, a few at each frame
      Building // In the background
   };
   enum class PartKind
   {
      Shape, // Any part, with a constant level
      Primitive,
      Flasher,
      Light,
      Backglass
   };
   struct RecordedPart
   {
      class IEditable* part;
      PartKind kind;
      Light* lightmap = nullptr;
      bool additive = false;
      vector<float> levels;
      struct Color
      {
         size_t sample;
         COLORREF color, color2;
      };
      vector<Color> colors; // Each time they change
      vector<float> alphas; // Of primitives which are not additive
      vector<std::pair<size_t, string>> images;
   };

   void StartRecording();
   void Sample();
   void SampleDisplay();
   float GetLevel(const RecordedPart& recorded) const;
   float GetUnlitLevel(const class Primitive* primitive) const; // When it is visible
   vector<string> m_litLightmaps; // Name of the baked lights (LM_light_part) which were seen while recording
   bool Capture(); // Returns true when everything was captured
   void CapturePart(RecordedPart& recorded);
   void CaptureShape(RecordedPart& recorded);
   void AddParts(HologramSource::Part&& target, const RecordedPart& recorded);
   int m_colorChanges = 0, m_imageChanges = 0, m_transmitted = 0, m_covers = 0, m_loggedLights = 0;
   // Lights which are seen through transparent parts (inserts, plastics, ramps)
   struct Transmitter
   {
      size_t part; // Index in m_parts
      const Light* light;
   };
   vector<Transmitter> m_transmitters;
   struct LightField // Lights which always change together
   {
      static constexpr float CellSize = 8.f; // VP units
      size_t part; // Index in m_parts of the first one, which gives the levels and the color
      float peak; // Its highest level
      int width, height;
      float left, top;
      vector<float> cells;
      int minX = 1 << 20, minY = 1 << 20, maxX = -1, maxY = -1; // Area which receives light
      float Get(const float x, const float y) const
      {
         const float u = (x - left) / CellSize - 0.5f, v = (y - top) / CellSize - 0.5f;
         if (!(u >= 0.f && v >= 0.f && u < static_cast<float>(width - 1) && v < static_cast<float>(height - 1)))
            return 0.f;
         const size_t i = static_cast<size_t>(v) * width + static_cast<size_t>(u);
         const float fu = u - floorf(u), fv = v - floorf(v);
         return (cells[i] * (1.f - fu) + cells[i + 1] * fu) * (1.f - fv) + (cells[i + width] * (1.f - fu) + cells[i + width + 1] * fu) * fv;
      }
   };
   vector<LightField> m_lightFields;
   void BuildLightFields();
   void AddTransmittedLights(const HologramSource::Part& cover, const Matrix3D& toPlayfield, class Texture* image, float below);
   enum class ImageUse
   {
      Color,
      Embossed, // With the relief of its normal map
      Transmission // How much it lets the light through
   };
   int GetImage(class Texture* texture, ImageUse use = ImageUse::Color, class Texture* normalMap = nullptr);
   std::map<std::tuple<class Texture*, ImageUse, class Texture*>, int> m_imageIndices;
   int GetImage(class Texture* imageA, class Texture* imageB, int filter, float amount);
   std::map<std::tuple<class Texture*, class Texture*, int, float>, int> m_imagePairs;
   int CaptureBackglass(float width, float height, float& light); // Returns the index of the image, or -1
   void Build();
   void Notify(const string& message, int lengthMs);

   Player* const m_player;
   State m_state = State::Idle;
   uint64_t m_start = 0; // us
   size_t m_sampleCount = 0;
   vector<RecordedPart> m_parts;
   size_t m_captured = 0;
   float m_surfaceLight = 1.f;
   Matrix3D m_toHologram; // From the tracking space of the headset, in VP units
   std::unique_ptr<HologramSource> m_source;
   std::map<std::array<int, 7>, int> m_spots; // Image of the lights of each color
   struct Cover // Last image used by a light, only used by the builder
   {
      const Texture* texture = nullptr;
      std::vector<uint8_t> pixels;
      unsigned int width = 0, height = 0;
      float range = 1.f;
   } m_cover;
   unsigned int m_displayFrameId = ~0u;
   class Flasher* m_displayPart = nullptr;
   class Flasher* m_segmentPart = nullptr; // Standard display of machines with segments, used when there is no other display
   vec3 m_segmentColor;
   vector<float> m_segmentStates; // Of the last frame
   std::unordered_map<uint64_t, uint16_t> m_segmentFrames; // Hash of the states to frame
   std::map<std::pair<int, int>, vector<uint8_t>> m_segmentShapes; // 16 shapes of 96 x 128 for each layout and style
   const vector<uint8_t>& GetSegmentShapes(int type, int hint);
   bool SampleSegments();
   float m_environmentLight = 0.f; // Part of the light which comes from the environment
   unsigned int m_notification = 0;
   uint32_t m_lastStatus = 0;

   std::thread m_builder;
   std::atomic<bool> m_cancel = false;
   std::atomic<bool> m_built = false;
   std::atomic<float> m_progress = 0.f;
   bool m_success = false; // Written by the builder before m_built
   std::filesystem::path m_builtPath;
};
