// license:GPLv3+

#include "core/stdafx.h"
#include "VRSettingsPage.h"

#include "renderer/VRDevice.h"
#include "parts/flasher.h"
#include "ui/live/LiveUI.h"
#include "utils/color.h"


namespace VPX::InGameUI
{

VRSettingsPage::VRSettingsPage()
   : InGameUIPage("Virtual Reality Settings"s, ""s, SaveMode::Both)
{
   m_enableTableRoom = m_player->m_ptable->m_settings.GetPlayerVR_EnableTableRoom();
}

void VRSettingsPage::BuildPage()
{
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "View Offset"s));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_Orientation, 1.f, "%4.1f deg"s, //
      [this]() { return m_player->m_vrDevice->GetSceneOrientation(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetSceneOrientation(v); }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TableX, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_vrDevice->GetSceneOffset().x; }, //
      [this](float, float v)
      {
         Vertex3Ds offset = m_player->m_vrDevice->GetSceneOffset();
         offset.x = v;
         m_player->m_vrDevice->SetSceneOffset(offset);
      }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TableY, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_vrDevice->GetSceneOffset().y; }, //
      [this](float, float v)
      {
         Vertex3Ds offset = m_player->m_vrDevice->GetSceneOffset();
         offset.y = v;
         m_player->m_vrDevice->SetSceneOffset(offset);
      }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TableZ, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_vrDevice->GetSceneOffset().z; }, //
      [this](float, float v)
      {
         Vertex3Ds offset = m_player->m_vrDevice->GetSceneOffset();
         offset.z = v;
         m_player->m_vrDevice->SetSceneOffset(offset);
      }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TablePitch, 1.f, "%4.1f deg"s, //
      [this]() { return m_player->m_vrDevice->GetTablePitch(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetTablePitch(v); }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TableYaw, 1.f, "%4.1f deg"s, //
      [this]() { return m_player->m_vrDevice->GetTableYaw(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetTableYaw(v); }));

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Cabinet Layout"s));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_TableScale, 100.f, "%4.0f %%"s, //
      [this]() { return m_player->m_vrDevice->GetTableScale(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetTableScale(v); }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_LockbarWidth, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_vrDevice->GetLockbarWidth(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetLockbarWidth(v); }));

#ifdef ENABLE_BGFX
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_LockbarHeight, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_vrDevice->GetLockbarHeight(); }, //
      [this](float, float v) { m_player->m_vrDevice->SetLockbarHeight(v); }));
#endif

   // After the sizes, which change it
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_FitLockbar, //
      [this]() { return m_player->m_vrDevice->IsFitLockbar(); }, //
      [this](bool v) { m_player->m_vrDevice->SetFitLockbar(v); }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_ScreenPlayerX, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_ptable->m_settings.GetPlayer_ScreenPlayerX(); }, //
      [this](float, float v)
      {
         m_notifId = m_player->m_liveUI->PushNotification("This change is directly persisted and is used when centering view"s, 5000, m_notifId);
         m_player->m_ptable->m_settings.SetPlayer_ScreenPlayerX(v, false);
      })).m_excludeFromDefault = true;

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_ScreenPlayerY, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_ptable->m_settings.GetPlayer_ScreenPlayerY(); }, //
      [this](float, float v)
      {
         m_notifId = m_player->m_liveUI->PushNotification("This change is directly persisted and is used when centering view"s, 5000, m_notifId);
         m_player->m_ptable->m_settings.SetPlayer_ScreenPlayerY(v, false);
      })).m_excludeFromDefault = true;

   // On headsets with passthrough, this is only a part of what the mixed reality switch of the home page does
   #ifdef ENABLE_XR
   const bool hasMixedRealitySwitch = m_player->m_vrDevice->IsPassthroughSupported();
   #else
   constexpr bool hasMixedRealitySwitch = false;
   #endif
   if (!hasMixedRealitySwitch)
   {
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Augmented Reality"s));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_UsePassthroughColor, //
      [this]() { return m_player->m_renderer->m_vrApplyColorKey; }, //
      [this](bool v) { m_player->m_renderer->m_vrApplyColorKey = v; }));
   }

   if (!g_isMobile) // Headsets have a lighting page
   {
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Lighting"s));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_RoomLight, //
      [this]() { return static_cast<int>(m_player->m_renderer->m_roomLight.m_mode); }, //
      [this](int, int v)
      {
         m_player->m_renderer->m_roomLight.m_mode = static_cast<Renderer::RoomLight::Mode>(v);
         m_player->m_renderer->MarkShaderDirty();
      }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_RoomLightLevel, 100.f, "%4.0f %%"s, //
      [this]() { return m_player->m_renderer->m_roomLight.m_level; }, //
      [this](float, float v)
      {
         m_player->m_renderer->m_roomLight.m_level = v;
         m_player->m_renderer->MarkShaderDirty();
      }));
   }

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Miscellaneous Settings"s));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_EnableTableRoom, //
      [this]() { return m_enableTableRoom; }, //
      [this](bool v) { m_enableTableRoom = v; }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_LockFeetToGround, //
      [this]() { return m_player->m_vrDevice->IsLockFeetToGround(); }, //
      [this](bool v) { m_player->m_vrDevice->SetLockFeetToGround(v); }));

   // Stored as 2 settings: the first one adds a backglass to any table, the second one only to the tables without one
   AddItem(std::make_unique<InGameUIItem>(
      VPX::Properties::EnumPropertyDef(""s, ""s, "Backglass"s,
         "Automatic: tables without a backglass in VR get one, from their backglass file (directb2s) or else rebuilt from their desktop picture.\nAlways: also show the backglass file on tables which have their own, in front of it"s,
         false, 0, 1, vector { "None"s, "Automatic"s, "Always"s }),
      [this]() { return static_cast<int>(m_player->GetVRBackglassMode()); }, // Live
      [](const Settings& settings) { return settings.GetPlayerVR_AddBackglass() ? 2 : settings.GetPlayerVR_DesktopBackdropBackglass() ? 1 : 0; }, // Stored
      [this](int, int v) { m_player->SetVRBackglassMode(static_cast<Player::VRBackglassMode>(v)); }, //
      [](Settings& settings)
      {
         settings.ResetPlayerVR_AddBackglass();
         settings.ResetPlayerVR_DesktopBackdropBackglass();
      },
      [](int v, Settings& settings, bool isTableOverride)
      {
         settings.SetPlayerVR_AddBackglass(v == 2, isTableOverride);
         settings.SetPlayerVR_DesktopBackdropBackglass(v != 0, isTableOverride);
      }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_BlockStartDuringPlay, //
      [this]() { return m_player->m_pininput.m_vrBlockStartDuringPlay; }, //
      [this](bool v) { m_player->m_pininput.m_vrBlockStartDuringPlay = v; }));

#ifdef ENABLE_XR
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_DisplayRefreshRate, //
      [this]() { return m_player->m_vrDevice->GetDisplayRefreshRateMode(); }, //
      [this](int, int v) { m_player->m_vrDevice->SetDisplayRefreshRateMode(v); }));
#endif

   if (!g_isMobile) // There is no window to preview in
   {
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_VRPreview, //
      [this]() { return static_cast<int>(m_player->m_renderer->m_vrPreview); }, //
      [this](int, int v) { m_player->m_renderer->m_vrPreview = static_cast<VRPreviewMode>(v); }));

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_ShrinkPreview, //
      [this]() { return m_player->m_renderer->m_vrPreviewShrink; }, //
      [this](bool v) { m_player->m_renderer->m_vrPreviewShrink = v; }));
   }

#ifdef ENABLE_XR
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Cabinet positioning using controllers"s));

   if (g_isMobile)
   {
      AddItem(std::make_unique<InGameUIItem>("Set up X-Arcade"s, "Connect an X-Arcade Arcade2TV-XR and place the table on it"s, "arcade/connect"s));
      AddItem(std::make_unique<InGameUIItem>("Align table with controllers"s, "Place the table from the position of both controllers, for example in the holders of an arcade controller"s, "arcade/align"s));
      AddItem(std::make_unique<InGameUIItem>("Test inputs"s, "Show the buttons and axes which are received from game controllers"s, "arcade/inputs"s));
   }

   // TODO this property is directly persisted. It does not follow the overall UI design: App/Table/Live state => Implement live state (will also enable table override)
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_ControllerCabYOffset, 1.f, "%4.1f cm"s, //
      [this]() { return m_player->m_ptable->m_settings.GetPlayerVR_ControllerCabYOffset(); }, //
      [this](float, float v) { m_player->m_ptable->m_settings.SetPlayerVR_ControllerCabYOffset(v, false); }));

   // TODO this property is directly persisted. It does not follow the overall UI design: App/Table/Live state => Implement live state (will also enable table override)
   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_ControllerLockbarScale, 100.f, "%4.1f %%"s, //
      [this]() { return m_player->m_ptable->m_settings.GetPlayerVR_ControllerLockbarScale(); }, //
      [this](float, float v) { m_player->m_ptable->m_settings.SetPlayerVR_ControllerLockbarScale(v, false); }));

   const auto& action = m_player->m_pininput.GetInputActions()[m_player->m_pininput.GetVRControllerViewCenteringActionId()];
   AddItem(std::make_unique<InGameUIItem>(action->GetLabel(), "Select to add a new input binding which can be composed of multiple pressed button."s, action.get()));
#endif
}

void VRSettingsPage::ResetToDefaults()
{
#ifdef ENABLE_XR
   // Recentering the table is asynchronous so define defaults as the last acquired values (not perfect but fine enough for user feedback)
   Settings::SetPlayerVR_Orientation_Default(m_player->m_vrDevice->GetSceneOrientation());
   Settings::SetPlayerVR_TableX_Default(m_player->m_vrDevice->GetSceneOffset().x);
   Settings::SetPlayerVR_TableY_Default(m_player->m_vrDevice->GetSceneOffset().y);
   Settings::SetPlayerVR_TableZ_Default(m_player->m_vrDevice->GetSceneOffset().z);
#endif
   InGameUIPage::ResetToDefaults();
   m_player->m_vrDevice->RecenterTable();
}

}
