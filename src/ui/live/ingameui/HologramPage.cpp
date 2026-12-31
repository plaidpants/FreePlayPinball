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
   : InGameUIPage("Holograms (experimental)"s, "Light copies of your tables, standing in the room around the one you play"s, SaveMode::None)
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
   if (room == nullptr || !HologramRoom::IsSupported())
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "Holograms are not available on this device"s));
      return;
   }

   m_wasBusy = room->IsBusy();
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "This table"s));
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

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Add to the room"s));
   const vector<HologramRoom::Recording> recordings = HologramRoom::GetRecordings();
   if (recordings.empty())
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, HologramRoom::HasOldRecordings() ? "Recordings made with a previous test version can not be used anymore: record them again"s : "Nothing was recorded yet"s));
   for (const HologramRoom::Recording& recording : recordings)
      AddItem(std::make_unique<InGameUIItem>("Add "s + recording.name, "Select to add a hologram of this table beside the ones which are there. You can add several of them"s,
         [this, room, path = recording.path]()
         {
            m_player->m_liveUI->PushNotification(room->Add(path) ? std::format("Added, {} in the room", HologramRoom::GetCount()) : "This hologram can not be read: record it again"s, 2500);
            RequestRebuild();
         }));

   if (const size_t count = HologramRoom::GetCount(); count > 0)
   {
      AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, std::format("In the room: {}", count)));
      for (const HologramRoom::SwitchTarget& target : room->GetSwitchTargets())
      {
         if (target.tablePath.empty() || target.isCurrentTable)
            continue;
         AddItem(std::make_unique<InGameUIItem>("Switch to "s + target.name,
            "Select to play this table in its current spot. The current table stays in the room as a hologram if it was recorded"s,
            [this, room, index = target.instanceIndex]()
            {
               m_player->m_liveUI->HideUI();
               room->SwitchTo(index);
            }));
      }
      AddItem(std::make_unique<InGameUIItem>("Move"s, "Select, then point at a hologram and hold a grip to move and turn it, or both to change its size.\nThe table is moved in the same way. Open the menu again to finish"s,
         [this]()
         {
            m_player->m_liveUI->HideUI();
            m_player->m_pininput.StartVRTableMove();
         }));
      AddItem(std::make_unique<InGameUIItem>("Place All on Floor"s, "Stand all holograms in the room level on the floor"s,
         [this]()
         {
            HologramRoom::PlaceAllOnFloor(m_player->m_vrDevice->GetRoomFloorHeight());
            m_player->m_liveUI->PushNotification("All holograms placed on the floor"s, 2000);
         }));
      AddItem(std::make_unique<InGameUIItem>("Remove the Last One"s, "Select to remove the last hologram which was added. Its recording is kept"s,
         [this, room]()
         {
            room->RemoveLast();
            RequestRebuild();
         }));
      AddItem(std::make_unique<InGameUIItem>("Remove All"s, "Select to remove all the holograms from the room. Their recordings are kept"s,
         [this, room]()
         {
            room->RemoveAll();
            RequestRebuild();
         }));
   }
}

}

#endif
