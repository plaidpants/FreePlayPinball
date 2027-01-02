// license:GPLv3+

#include "core/stdafx.h"
#include "PersistentRoom.h"

#include "core/VPApp.h"

#include <fstream>
#include <nlohmann/json.hpp>

namespace PersistentRoom
{

namespace
{

string TypeToString(const RoomType type)
{
   return type == RoomType::VirtualArcade ? "arcade"s : "mr"s;
}

RoomType StringToType(const string& value)
{
   return lowerCase(value) == "arcade" ? RoomType::VirtualArcade : RoomType::MixedReality;
}

std::filesystem::path GetRoomPath(const string& id)
{
   return GetRoomsFolder() / (id + ".json");
}

}

std::filesystem::path GetRoomsFolder()
{
   return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences) / "rooms";
}

Manifest CreateDefaultManifest(const string& id, const string& name, const RoomType type)
{
   Manifest m;
   m.version = 1;
   m.id = id;
   m.name = name;
   m.type = type;
   if (type == RoomType::MixedReality)
   {
      m.maxMachines = 8;
      m.maxPerSubRoom = 8;
      m.softWarningCount = 8;
   }
   else
   {
      m.maxMachines = 24;
      m.maxPerSubRoom = 24;
      m.softWarningCount = 24;
   }
   return m;
}

void EnsureDefaultRooms()
{
   const std::filesystem::path folder = GetRoomsFolder();
   std::error_code ec;
   std::filesystem::create_directories(folder, ec);

   bool hasMr = false;
   bool hasArcade = false;
   for (const auto& entry : std::filesystem::directory_iterator(folder, ec))
   {
      if (entry.path().extension() != ".json")
         continue;
      if (auto loaded = LoadRoom(entry.path().stem().string()); loaded.has_value())
      {
         if (loaded->IsMixedReality())
            hasMr = true;
         else
            hasArcade = true;
      }
   }

   if (!hasMr)
      SaveRoom(CreateDefaultManifest("mr_default"s, "Mixed Reality Holodeck"s, RoomType::MixedReality));
   if (!hasArcade)
      SaveRoom(CreateDefaultManifest("arcade_default"s, "Virtual Arcade Holodeck"s, RoomType::VirtualArcade));
}

vector<Manifest> ListRooms()
{
   EnsureDefaultRooms();
   vector<Manifest> rooms;
   std::error_code ec;
   for (const auto& entry : std::filesystem::directory_iterator(GetRoomsFolder(), ec))
   {
      if (entry.path().extension() != ".json")
         continue;
      if (auto loaded = LoadRoom(entry.path().stem().string()); loaded.has_value())
         rooms.push_back(std::move(*loaded));
   }
   std::ranges::sort(rooms, [](const Manifest& a, const Manifest& b)
   {
      if (a.type != b.type)
         return a.type == RoomType::MixedReality;
      return lowerCase(a.name) < lowerCase(b.name);
   });
   return rooms;
}

std::optional<Manifest> LoadRoom(const string& id)
{
   if (id.empty())
      return std::nullopt;
   const std::filesystem::path path = GetRoomPath(id);
   std::ifstream in(path);
   if (!in)
      return std::nullopt;

   try
   {
      nlohmann::json j;
      in >> j;
      Manifest m;
      m.version = j.value("version", 1);
      m.id = j.value("id", id);
      m.type = StringToType(j.value("type", "mr"s));
      m.name = j.value("name", m.IsMixedReality() ? "Mixed Reality Room"s : "Virtual Arcade"s);
      m.maxMachines = m.IsMixedReality() ? 8 : 24;
      m.maxPerSubRoom = m.maxMachines;
      m.softWarningCount = m.maxMachines;
      m.anchorUuid = j.value("anchorUuid", ""s);
      if (j.contains("machines") && j["machines"].is_array())
      {
         for (const auto& item : j["machines"])
         {
            if (!item.is_object())
               continue;
            MachineEntry entry;
            entry.hologramFile = item.value("hologram", ""s);
            if (entry.hologramFile.empty())
               continue;
            entry.tablePath = item.value("tablePath", ""s);
            entry.subRoom = item.value("subRoom", 0);
            entry.placement.orientation = item.value("orientation", 0.f);
            entry.placement.yaw = item.value("yaw", 0.f);
            entry.placement.pitch = clamp(item.value("pitch", 0.f), -15.f, 15.f);
            entry.placement.x = item.value("x", 0.f);
            entry.placement.y = item.value("y", 0.f);
            entry.placement.height = item.value("height", 0.f);
            entry.placement.scale = clamp(item.value("scale", 1.f), VRTableGrab::MinScale, VRTableGrab::MaxScale);
            m.machines.push_back(std::move(entry));
         }
      }
      return m;
   }
   catch (const std::exception& e)
   {
      PLOGE << "Failed to parse room manifest " << path.string() << ": " << e.what();
      return std::nullopt;
   }
}

bool SaveRoom(const Manifest& manifest)
{
   if (manifest.id.empty())
      return false;

   std::error_code ec;
   std::filesystem::create_directories(GetRoomsFolder(), ec);

   nlohmann::json j;
   j["version"] = manifest.version;
   j["id"] = manifest.id;
   j["name"] = manifest.name;
   j["type"] = TypeToString(manifest.type);
   j["maxMachines"] = manifest.maxMachines;
   j["maxPerSubRoom"] = manifest.maxPerSubRoom;
   j["softWarningCount"] = manifest.softWarningCount;
   j["anchorUuid"] = manifest.anchorUuid;

   nlohmann::json machines = nlohmann::json::array();
   for (const MachineEntry& entry : manifest.machines)
   {
      if (entry.hologramFile.empty())
         continue;
      machines.push_back({
         { "hologram", entry.hologramFile },
         { "tablePath", entry.tablePath },
         { "subRoom", entry.subRoom },
         { "orientation", entry.placement.orientation },
         { "yaw", entry.placement.yaw },
         { "pitch", entry.placement.pitch },
         { "x", entry.placement.x },
         { "y", entry.placement.y },
         { "height", entry.placement.height },
         { "scale", entry.placement.scale }
      });
   }
   j["machines"] = std::move(machines);

   const std::filesystem::path path = GetRoomPath(manifest.id);
   const std::filesystem::path tmpPath = path.string() + ".tmp";
   std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
   if (!out)
   {
      PLOGE << "Failed to open room manifest for writing: " << tmpPath.string();
      return false;
   }
   out << j.dump(2, ' ', false, nlohmann::json::error_handler_t::replace); // File names which are not UTF-8 would throw otherwise
   out.close();
   if (!out)
   {
      PLOGE << "Failed to write room manifest: " << tmpPath.string();
      return false;
   }
   std::filesystem::rename(tmpPath, path, ec);
   if (ec)
   {
      PLOGE << "Failed to finalize room manifest " << path.string() << ": " << ec.message();
      return false;
   }
   PLOGI << "Saved persistent room '" << manifest.name << "' (" << manifest.id << ") with " << manifest.machines.size() << " machine(s)";
   return true;
}

}
