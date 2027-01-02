// license:GPLv3+

#include "core/stdafx.h"
#include "HologramPage.h"

#ifdef ENABLE_XR

#include "core/HologramRoom.h"
#include "renderer/VRDevice.h"
#include "ui/live/LiveUI.h"

namespace VPX::InGameUI
{

HologramPage::HologramPage()
   : InGameUIPage("Holodeck & Holograms (experimental)"s, "Light copies of your tables, standing in the room around the one you play"s, SaveMode::None)
{
}

void HologramPage::Render(const float elapsedS)
{
   // The new hologram can be added as soon as it is ready
   if (m_player->m_holograms && m_player->m_holograms->IsBusy() != m_wasBusy)
      RequestRebuild();
   InGameUIPage::Render(elapsedS);
}

void HologramPage::BuildPage()
{
   HologramRoom* const room = m_player->m_holograms.get();
   PLOGI << std::format("HologramPage::BuildPage() room={} supported={} roomMode={}",
      room != nullptr, HologramRoom::IsSupported(), m_player->IsRoomMode());
   if (room == nullptr || !HologramRoom::IsSupported())
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "Holograms are not available on this device"s));
      return;
   }

   m_wasBusy = room->IsBusy();
   const bool isRoomMode = m_player->IsRoomMode();

   AddItem(std::make_unique<InGameUIItem>("How It Works"s, "What holograms and Holodecks are, how to fill your first one, and the controls"s, "vr/holodeck_help"s));

   // Persistent Holodeck section
   const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
   const vector<PersistentRoom::Manifest> allRooms = PersistentRoom::ListRooms();
   if (activeRoom.has_value())
   {
      const size_t totalMachines = HologramRoom::GetCount() + (isRoomMode ? 0 : 1);
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header,
         std::format("Holodeck: {} ({}/{})", activeRoom->name, totalMachines, activeRoom->maxMachines)));
      if (const size_t unreadable = room->GetUnreadableCount(); unreadable > 0)
         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, std::format("{} saved machine(s) not shown: record their hologram again to get them back", unreadable)));
      AddItem(std::make_unique<InGameUIItem>("Save Holodeck Layout"s,
         "Save the current positions and scales of all machines in this Holodeck"s,
         [this, room]()
         {
            m_player->m_liveUI->PushNotification(room->SaveActiveRoom() ? "Holodeck layout saved"s : "Could not save Holodeck layout"s, 2000);
         }));

      if (activeRoom->IsVirtualArcade() && m_player->m_vrDevice)
      {
         VRDevice* const vr = m_player->m_vrDevice;
         const Vertex3Ds head = vr->GetWorldHeadPosition();
         const int curSubRoom = ArcadeEnvironment::GetSubRoomAt(head.x, head.z);
         static constexpr const char* subRoomNames[ArcadeEnvironment::NumSubRooms] = { "Main Hall", "East Wing", "VIP Back Room" };
         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info,
            std::format("Current Room: {} ({})  |  Main {}, East {}, VIP {}",
               subRoomNames[curSubRoom], room->GetSubRoomMachineCount(curSubRoom),
               room->GetSubRoomMachineCount(0), room->GetSubRoomMachineCount(1), room->GetSubRoomMachineCount(2))));

         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info,
            "Walk Controls: Left Stick = Smooth Move  |  Right Stick Forward = Teleport + Aim Facing  |  X = Walk/Play"s));

         const bool isSnapTurn = vr->GetLocomotionTurnMode() == VRDevice::LocomotionTurnMode::Snap;
         AddItem(std::make_unique<InGameUIItem>(
            std::format("Turning: {}", isSnapTurn ? "Snap Turn (45 deg)" : "Smooth Turn"),
            "Right stick turning in the Virtual Arcade"s,
            [this, vr]()
            {
               const auto next = vr->GetLocomotionTurnMode() == VRDevice::LocomotionTurnMode::Snap
                  ? VRDevice::LocomotionTurnMode::Smooth
                  : VRDevice::LocomotionTurnMode::Snap;
               vr->SetLocomotionTurnMode(next);
               RequestRebuild();
            }));
      }

      const bool showHelp = HologramRoom::IsShowHelpBillboards();
      AddItem(std::make_unique<InGameUIItem>(
         std::format("Floating Help Text: {}", showHelp ? "On" : "Off"),
         "Show or hide floating instruction cards above and beside tables when not playing"s,
         [this]()
         {
            HologramRoom::SetShowHelpBillboards(!HologramRoom::IsShowHelpBillboards());
            RequestRebuild();
         }));
   }
   else
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Holodecks (Temporary Session)"s));
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info,
         "Holograms added from a standalone table are temporary and will not overwrite your saved Holodecks"s));
   }

   for (const PersistentRoom::Manifest& r : allRooms)
   {
      if (activeRoom.has_value() && r.id == activeRoom->id)
         continue;
      const string typeLabel = r.IsMixedReality() ? "Mixed Reality"s : "Virtual Arcade"s;
      AddItem(std::make_unique<InGameUIItem>(std::format("Enter {} ({})", r.name, typeLabel),
         std::format("Load {} ({} saved machine(s), max {})", r.name, r.machines.size(), r.maxMachines),
         [this, room, id = r.id]()
         {
            m_player->m_liveUI->HideUI();
            room->SwitchHolodeck(id);
            RequestRebuild();
         }));
   }

   if (!isRoomMode)
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Active Machine"s));
      AddItem(std::make_unique<InGameUIItem>("Deactivate Machine"s,
         "Cleanly shut down this machine (saving high scores) and return to browsing the Holodeck as holograms"s,
         [this, room]()
         {
            m_player->m_liveUI->HideUI();
            room->DeactivateActiveTable();
         }));
      if (room->IsBusy())
         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "A hologram is being made: it is added to the list below when it is ready"s));
      else
         AddItem(std::make_unique<InGameUIItem>("Record Hologram"s,
            std::format("Select to record the lamps and the display of this table for {:.0f} seconds, without the sound.\nDo it when no game is started. It replaces the previous recording of this table", HologramRoom::RecordingLength),
            [this, room]()
            {
               m_player->m_liveUI->HideUI();
               room->Record();
            }));
   }

   // Selected hologram quick actions (whichever hologram you last pointed at)
   if (const std::optional<HologramRoom::SwitchTarget> selected = room->GetSelectedTarget(); selected.has_value())
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Selected: "s + selected->name));
      if (!selected->tablePath.empty() && !selected->isCurrentTable)
      {
         AddItem(std::make_unique<InGameUIItem>((isRoomMode ? "Activate "s : "Switch to "s) + selected->name,
            "Activate and play this selected machine in its current spot (or point at it and pull Trigger)"s,
            [this, room, index = selected->instanceIndex]()
            {
               m_player->m_liveUI->HideUI();
               room->SwitchTo(index);
            }));
      }
      AddItem(std::make_unique<InGameUIItem>("Remove "s + selected->name,
         "Remove this selected hologram from the Holodeck. Its recording is kept"s,
         [this, room, index = selected->instanceIndex]()
         {
            room->RemoveAt(index);
            RequestRebuild();
         }));
   }

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Add to Holodeck"s));
   const vector<HologramRoom::Recording> recordings = HologramRoom::GetRecordings();
   if (recordings.empty())
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, HologramRoom::HasOldRecordings() ? "Recordings made with a previous test version can not be used anymore: record them again"s : "Nothing was recorded yet"s));
   for (const HologramRoom::Recording& recording : recordings)
      AddItem(std::make_unique<InGameUIItem>("Add "s + recording.name, "Select to add a hologram of this table to this Holodeck"s,
         [this, room, path = recording.path]()
         {
            if (room->Add(path))
               m_player->m_liveUI->PushNotification(std::format("Added, {} in the Holodeck", HologramRoom::GetCount()), 2500);
            RequestRebuild();
         }));

   if (const size_t count = HologramRoom::GetCount(); count > 0 || !isRoomMode)
   {
      const size_t totalInDeck = count + (isRoomMode ? 0 : 1);
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, std::format("In this Holodeck ({})", totalInDeck)));
      if (!isRoomMode && m_player->m_ptable)
      {
         string activeName = m_player->m_ptable->m_filename.stem().string();
         if (activeName.empty())
            activeName = "Current Table"s;
         string locSuffix;
         if (activeRoom.has_value() && activeRoom->IsVirtualArcade() && m_player->m_vrDevice)
         {
            static constexpr const char* subRoomNames[ArcadeEnvironment::NumSubRooms] = { "Main Hall", "East Wing", "VIP Back Room" };
            constexpr float VPUToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);
            const PinTable* const tbl = m_player->m_ptable;
            const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
            const Vertex3Ds c = toTracking.MultiplyVectorNoPerspective({ 0.5f * (tbl->m_left + tbl->m_right), 0.5f * (tbl->m_top + tbl->m_bottom), 0.f });
            const int sr = ArcadeEnvironment::GetSubRoomAt(c.x * VPUToMeters, c.z * VPUToMeters);
            locSuffix = std::format(" [{}]", subRoomNames[sr]);
         }
         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, std::format("Active: {}{}", activeName, locSuffix)));
      }
      const vector<HologramRoom::SwitchTarget> targets = room->GetSwitchTargets();
      for (const HologramRoom::SwitchTarget& target : targets)
      {
         if (target.tablePath.empty() || target.isCurrentTable)
            continue;
         AddItem(std::make_unique<InGameUIItem>((isRoomMode ? "Activate "s : "Switch to "s) + target.name,
            "Select to activate and play this table in its current spot. You can also point at it and pull Trigger"s,
            [this, room, index = target.instanceIndex]()
            {
               m_player->m_liveUI->HideUI();
               room->SwitchTo(index);
            }));
      }
      AddItem(std::make_unique<InGameUIItem>("Move Mode (Y Button)"s,
         "Enable Move Mode, then point at any machine and hold Grip to move/turn it, or both Grips to scale. Press Y or open Menu to finish"s,
         [this]()
         {
            m_player->m_liveUI->HideUI();
            m_player->m_pininput.StartVRTableMove();
         }));
      AddItem(std::make_unique<InGameUIItem>("Place All on Floor"s, "Stand all holograms in the Holodeck level on the floor"s,
         [this]()
         {
            HologramRoom::PlaceAllOnFloor(m_player->m_vrDevice->GetRoomFloorHeight());
            m_player->m_liveUI->PushNotification("All holograms placed on the floor"s, 2000);
         }));

      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Remove Machine"s));
      for (const HologramRoom::SwitchTarget& target : targets)
      {
         AddItem(std::make_unique<InGameUIItem>("Remove "s + target.name,
            "Remove this hologram from the Holodeck. Its recording is kept"s,
            [this, room, index = target.instanceIndex]()
            {
               room->RemoveAt(index);
               RequestRebuild();
            }));
      }
      AddItem(std::make_unique<InGameUIItem>("Remove All"s, "Remove all holograms from this Holodeck. Their recordings are kept"s,
         [this, room]()
         {
            room->RemoveAll();
            RequestRebuild();
         }));
   }

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Table Library"s));
   AddItem(std::make_unique<InGameUIItem>("Open Any Table (Play / Record)..."s,
      "Launch any .vpx table from your library without leaving VR so you can play it or record a new hologram"s,
      "vr/open_table"s));
}

HolodeckHelpPage::HolodeckHelpPage()
   : InGameUIPage("How It Works"s, "Holograms and Holodecks"s, SaveMode::None)
{
}

// Same content as docs/holodeck.md, in short
void HolodeckHelpPage::BuildPage()
{
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Markdown, R"(## What is it?
A hologram is a light 3D recording of a table: it replays 30 seconds of its lights and score display, without sound. It can not be played.
A Holodeck is a room where your holograms stand together. Pick one and it becomes the real table, without leaving the room. One table is playable at a time.

## Fill your first Holodeck
  * Start a table from the list, and wait until its lights are animated, without starting a game
  * Open the menu, then "Holodeck & Holograms" > "Record Hologram". It takes about a minute
  * Do the same with a few other tables
  * Leave the table. In the table list, select "Enter Holodeck" and choose a room
  * Open the menu, then "Holodeck & Holograms", and add your recordings

## The two rooms
Mixed Reality: the tables stand in your real room, up to 8. Walk around for real.
Virtual Arcade: three connected rooms, up to 24 tables. Left stick = walk, right stick sideways = turn, right stick forward = teleport.

## Play a table
  * Point at a hologram close to you with the right controller and pull its trigger: the table loads in its place
  * Stand in front of it and press X to play. Triggers are then the flippers, as usual
  * Press X again to stop playing and look around
  * Point at the table and pull the trigger to turn it back into a hologram. Its scores are saved

## Move a table
  * Press Y, point at a table and hold a grip to move it. Hold both grips to change its size
  * While holding it, the right stick turns and tilts it
  * Press Y again when it is done. The room is saved for you

## Good to know
  * A table without a recording is not kept in the room: record it first
  * To update a hologram, record the table again: the new recording replaces the previous one
  * "Floating Help Text" hides the cards over the tables)"s));
}

OpenTablePage::OpenTablePage()
   : InGameUIPage("Open Table (Play / Record)"s, "Select any table from your library to launch it without leaving VR"s, SaveMode::None)
{
}

void OpenTablePage::BuildPage()
{
   HologramRoom* const room = m_player->m_holograms.get();
   if (room == nullptr)
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "Holograms are not available on this device"s));
      return;
   }

   const vector<HologramRoom::TableEntry> tables = HologramRoom::GetAllTables();
   if (tables.empty())
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "No .vpx tables found in your Tables folder"s));
      return;
   }

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, std::format("Tables ({})", tables.size())));
   for (const HologramRoom::TableEntry& t : tables)
   {
      const string label = t.hasHologram ? t.name : (t.name + " [No Hologram]"s);
      const string desc = t.hasHologram
         ? "Open this table to play or re-record its hologram"s
         : "Open this table so you can record its hologram and add it to a Holodeck"s;
      AddItem(std::make_unique<InGameUIItem>(label, desc,
         [this, room, path = t.path]()
         {
            m_player->m_liveUI->HideUI();
            room->OpenTable(path);
         }));
   }
}

}

#endif
