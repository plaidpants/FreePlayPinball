// license:GPLv3+

#include "core/stdafx.h"
#include "LightingSettingsPage.h"

#include "renderer/Renderer.h"
#include "utils/TimeZoneLocation.h"


namespace VPX::InGameUI
{

LightingSettingsPage::LightingSettingsPage()
   : InGameUIPage("Lighting"s, ""s, SaveMode::Both)
{
}

void LightingSettingsPage::Open(bool isBackwardAnimation)
{
   InGameUIPage::Open(isBackwardAnimation);
   m_player->m_renderer->DisableStaticPrePass(true); // Show the changes at once
}

void LightingSettingsPage::Close(bool isBackwardAnimation)
{
   InGameUIPage::Close(isBackwardAnimation);
   m_player->m_renderer->DisableStaticPrePass(false);
}

void LightingSettingsPage::OnLightingChanged()
{
   m_player->m_renderer->MarkShaderDirty();
   m_player->m_ptable->FireOptionEvent(PinTable::OptionEventType::Changed);
}

void LightingSettingsPage::BuildPage()
{
   Renderer* const renderer = m_player->m_renderer.get();
   using SceneLighting = Renderer::SceneLighting;

   //////////////////////////////////////////////////////////////////////////////////////////////////

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Scene"s));

   AddItem(std::make_unique<InGameUIItem>(
      VPX::Properties::EnumPropertyDef(""s, ""s, "Scene Lighting"s,
         "Light which surrounds the table: the one chosen by its author, your own level, or the one of the author during the day, darker when the sun is low and at night.\nIt does not change parts whose light is painted in their images"s, false, 0, 0,
         vector { "Table's default"s, "Custom fixed value"s, "Time of day"s }),
      [renderer]() { return static_cast<int>(renderer->m_sceneLighting.GetMode()); }, // Live
      [](const Settings& settings) { return !settings.GetPlayer_OverrideTableEmissionScale() ? 0 : settings.GetPlayer_DynamicDayNight() ? 2 : 1; }, // Stored
      [this, renderer](int, int v)
      {
         renderer->m_sceneLighting.SetMode(static_cast<SceneLighting::Mode>(v));
         OnLightingChanged();
         RequestRebuild();
      },
      [](Settings& settings)
      {
         settings.ResetPlayer_OverrideTableEmissionScale();
         settings.ResetPlayer_DynamicDayNight();
      },
      [](int v, Settings& settings, bool isTableOverride)
      {
         settings.SetPlayer_OverrideTableEmissionScale(v != 0, isTableOverride);
         settings.SetPlayer_DynamicDayNight(v == 2, isTableOverride);
      }));

   if (renderer->m_sceneLighting.GetMode() == SceneLighting::Mode::User)
   {
      Settings::SetPlayer_EmissionScale_Default(m_player->m_ptable->m_globalEmissionScale);
      AddItem(std::make_unique<InGameUIItem>(
         Settings::m_propPlayer_EmissionScale, 100.f, "%4.1f %%"s, //
         [renderer]() { return renderer->m_sceneLighting.GetUserLightLevel(); },
         [this, renderer](float, float v)
         {
            renderer->m_sceneLighting.SetUserLightLevel(v);
            OnLightingChanged();
         }));
   }
   else if (renderer->m_sceneLighting.GetMode() == SceneLighting::Mode::DayNight)
   {
      const string zone = GetTimeZoneName();
      if (float latitude, longitude; GetTimeZoneLocation(zone, latitude, longitude))
         AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Info, "By default, the position is the one of the time zone of the headset (" + zone + ')'));
      AddItem(std::make_unique<InGameUIItem>(
         *Settings::GetPlayer_Latitude_Property(), 1.f, "%4.1f deg"s, //
         [renderer]() { return renderer->m_sceneLighting.GetLatitude(); }, // Live
         [](const Settings& settings) { return settings.GetPlayer_Latitude(); }, // Stored
         [this, renderer](float, float v)
         {
            renderer->m_sceneLighting.SetLatitude(v);
            OnLightingChanged();
         }, //
         [](Settings& settings) { settings.ResetPlayer_Latitude(); },
         [](float v, Settings& settings, bool isTableOverride)
         {
            if (v != Settings::GetPlayer_Latitude_Default()) // Otherwise keep following the time zone
               settings.SetPlayer_Latitude(v, isTableOverride);
            else
               settings.ResetPlayer_Latitude();
         }));
      AddItem(std::make_unique<InGameUIItem>(
         *Settings::GetPlayer_Longitude_Property(), 1.f, "%4.1f deg"s, //
         [renderer]() { return renderer->m_sceneLighting.GetLongitude(); }, // Live
         [](const Settings& settings) { return settings.GetPlayer_Longitude(); }, // Stored
         [this, renderer](float, float v)
         {
            renderer->m_sceneLighting.SetLongitude(v);
            OnLightingChanged();
         }, //
         [](Settings& settings) { settings.ResetPlayer_Longitude(); },
         [](float v, Settings& settings, bool isTableOverride)
         {
            if (v != Settings::GetPlayer_Longitude_Default()) // Otherwise keep following the time zone
               settings.SetPlayer_Longitude(v, isTableOverride);
            else
               settings.ResetPlayer_Longitude();
         }));
   }

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayerVR_RoomLight, //
      [renderer]() { return static_cast<int>(renderer->m_roomLight.m_mode); }, //
      [this, renderer](int, int v)
      {
         renderer->m_roomLight.m_mode = static_cast<Renderer::RoomLight::Mode>(v);
         renderer->MarkShaderDirty();
         RequestRebuild();
      }));

   if (renderer->m_roomLight.m_mode != Renderer::RoomLight::Mode::Off)
      AddItem(std::make_unique<InGameUIItem>( //
         Settings::m_propPlayerVR_RoomLightLevel, 100.f, "%4.0f %%"s, //
         [renderer]() { return renderer->m_roomLight.m_level; }, //
         [renderer](float, float v)
         {
            renderer->m_roomLight.m_level = v;
            renderer->MarkShaderDirty();
         }));

   //////////////////////////////////////////////////////////////////////////////////////////////////

   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Lights of the table"s));

   // Bloom has 2 settings, a switch and a strength: only show the strength, which is 0 when it is switched off
   {
      const VPX::Properties::FloatPropertyDef& prop = *Settings::GetPlayer_BloomScale_Property();
      AddItem(std::make_unique<InGameUIItem>(
         prop, 100.f, "%3.0f %%"s, //
         [renderer]() { return renderer->m_bloomOff ? 0.f : renderer->m_bloomScale; }, // Live
         [](const Settings& settings) { return settings.GetPlayer_ForceBloomOff() ? 0.f : settings.GetPlayer_BloomScale(); }, // Stored
         [renderer](float, float v)
         {
            renderer->m_bloomOff = false;
            renderer->m_bloomScale = v;
         },
         [](Settings& settings)
         {
            settings.ResetPlayer_ForceBloomOff();
            settings.ResetPlayer_BloomScale();
         },
         [](float v, Settings& settings, bool isTableOverride)
         {
            settings.SetPlayer_ForceBloomOff(false, isTableOverride);
            settings.SetPlayer_BloomScale(v, isTableOverride);
         }));
   }

   AddItem(std::make_unique<InGameUIItem>( //
      Settings::m_propPlayer_MaxLight, 100.f, "%3.0f %%"s, //
      [renderer]() { return renderer->m_maxLight; }, //
      [renderer](float, float v) { renderer->m_maxLight = v; }));

   //////////////////////////////////////////////////////////////////////////////////////////////////

   // These ones replace a choice of the author of the table: they are always saved for this table, even when the page is saved for all of them
   AddItem(std::make_unique<InGameUIItem>(InGameUIItem::LabelType::Header, "Image (this table only)"s));

   Settings::SetTableOverride_Exposure_Default(m_player->m_ptable->GetExposure());
   AddItem(std::make_unique<InGameUIItem>(
      *Settings::GetTableOverride_Exposure_Property(), 100.f, "%4.1f %%"s, //
      [renderer]() { return renderer->m_exposure; }, // Live
      [](const Settings& settings) { return settings.GetTableOverride_Exposure(); }, // Stored
      [this, renderer](float, float v)
      {
         renderer->m_exposure = v;
         m_player->m_ptable->FireOptionEvent(PinTable::OptionEventType::Changed);
      }, //
      [](Settings& settings) { settings.ResetTableOverride_Exposure(); },
      [this](float v, Settings&, bool isTableOverride)
      {
         Settings& settings = m_player->m_ptable->m_settings;
         if (v != Settings::GetTableOverride_Exposure_Default())
            settings.SetTableOverride_Exposure(v, true);
         if (!isTableOverride)
            settings.Save();
      }));

   Settings::SetTableOverride_ToneMapper_Default(m_player->m_ptable->GetToneMapper());
   AddItem(std::make_unique<InGameUIItem>(
      *Settings::GetTableOverride_ToneMapper_Property(), //
      [renderer]() { return static_cast<int>(renderer->m_toneMapper); }, // Live
      [](const Settings& settings) { return static_cast<int>(settings.GetTableOverride_ToneMapper()); }, // Stored
      [renderer](int, int v) { renderer->m_toneMapper = static_cast<ToneMapper>(v); }, //
      [](Settings& settings) { settings.ResetTableOverride_ToneMapper(); },
      [this](int v, Settings&, bool isTableOverride)
      {
         Settings& settings = m_player->m_ptable->m_settings;
         if (v != static_cast<int>(Settings::GetTableOverride_ToneMapper_Default()))
            settings.SetTableOverride_ToneMapper(static_cast<ToneMapper>(v), true);
         if (!isTableOverride)
            settings.Save();
      }));
}

}
