// license:GPLv3+

#pragma once

#include "renderer/VRTableGrab.h"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Persistent VR Room manifests (Mixed Reality rooms and Virtual Arcade rooms).
// Stored as JSON files under Preferences/rooms/<id>.json.
namespace PersistentRoom
{

enum class RoomType
{
   MixedReality,
   VirtualArcade
};

struct MachineEntry
{
   string hologramFile; // Filename inside Preferences/holograms/ (e.g. "Table.hologram")
   string tablePath; // Optional cached .vpx path
   int subRoom = 0; // Sub-room index (always 0 for MR; 0..2 for Virtual Arcade)
   VRTableGrab::Placement placement; // height is stored relative to floor (cm)
};

struct Manifest
{
   int version = 1;
   string id;
   string name;
   RoomType type = RoomType::MixedReality;
   int maxMachines = 6;
   int maxPerSubRoom = 6;
   int softWarningCount = 4;
   string anchorUuid; // Meta OpenXR Spatial Anchor UUID (for MR rooms, empty if unanchored)
   vector<MachineEntry> machines;

   bool IsMixedReality() const { return type == RoomType::MixedReality; }
   bool IsVirtualArcade() const { return type == RoomType::VirtualArcade; }
};

std::filesystem::path GetRoomsFolder();
void EnsureDefaultRooms();
vector<Manifest> ListRooms();
std::optional<Manifest> LoadRoom(const string& id);
bool SaveRoom(const Manifest& manifest);
Manifest CreateDefaultManifest(const string& id, const string& name, RoomType type);

}
