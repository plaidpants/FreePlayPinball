// license:GPLv3+

#include "core/stdafx.h"
#include "VPinballLib.h"

#include "core/extern.h"
#include "core/AppCommands.h"
#include "core/HologramRoom.h"
#include "core/PersistentRoom.h"
#include "core/TableDB.h"
#include "core/VPApp.h"
#include "core/VPXPluginAPIImpl.h"
#include "parts/pintable.h"
#include "renderer/Renderer.h"
#if defined(ENABLE_XR) && defined(ENABLE_BGFX)
#include "renderer/VRDevice.h"
#include "renderer/Window.h"
#endif
#include "ui/live/LiveUI.h"
#include "VPXProgress.h"
#include "WebServer.h"

#include <zip.h>
#include <filesystem>
#include <chrono>
#include <thread>
#ifdef __ANDROID__
#include <malloc.h>
#endif
#include <set>
#include <map>
#include <queue>
#include <mutex>
#include <nlohmann/json.hpp>

#ifdef __APPLE__
#include "VPinballLib_iOS.h"
#endif


MSGPI_EXPORT void MSGPIAPI AlphaDMDPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI AlphaDMDPluginUnload();
MSGPI_EXPORT void MSGPIAPI AltSoundPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI AltSoundPluginUnload();
MSGPI_EXPORT void MSGPIAPI B2SPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI B2SPluginUnload();
MSGPI_EXPORT void MSGPIAPI B2SLegacyPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI B2SLegacyPluginUnload();
MSGPI_EXPORT void MSGPIAPI DOFPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI DOFPluginUnload();
MSGPI_EXPORT void MSGPIAPI DMDUtilPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI DMDUtilPluginUnload();
MSGPI_EXPORT void MSGPIAPI FlexDMDPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI FlexDMDPluginUnload();
MSGPI_EXPORT void MSGPIAPI InspectorPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI InspectorPluginUnload();
MSGPI_EXPORT void MSGPIAPI PinMAMEPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI PinMAMEPluginUnload();
MSGPI_EXPORT void MSGPIAPI PUPPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI PUPPluginUnload();
MSGPI_EXPORT void MSGPIAPI RemoteControlPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI RemoteControlPluginUnload();
MSGPI_EXPORT void MSGPIAPI ScoreViewPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI ScoreViewPluginUnload();
MSGPI_EXPORT void MSGPIAPI SerumPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI SerumPluginUnload();
MSGPI_EXPORT void MSGPIAPI UpscaleDMDPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI UpscaleDMDPluginUnload();
MSGPI_EXPORT void MSGPIAPI WMPPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI WMPPluginUnload();
MSGPI_EXPORT void MSGPIAPI VNIPluginLoad(const uint32_t sessionId, const MsgPluginAPI* api);
MSGPI_EXPORT void MSGPIAPI VNIPluginUnload();


namespace VPinballLib {

VPinballLib::VPinballLib()
{
}

VPinballLib::~VPinballLib()
{
}

int VPinballLib::AppInit(int argc, char** argv)
{
   if (g_isAndroid)
   {
      SDL_SetHint(SDL_HINT_ANDROID_ALLOW_RECREATE_ACTIVITY, "1");
      // Prefer OpenSL ES over AAudio on Quest/Android 14 to avoid AAudio Binder RefBase crash on sleep/resume
      SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "openslES,aaudio");
   }

   if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
      return 0;

   if (g_isIOS) {
      SDL_PropertiesID props = SDL_CreateProperties();
      SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Visual Pinball Player");
      SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
      m_pWindow = SDL_CreateWindowWithProperties(props);
      SDL_DestroyProperties(props);

      if (!m_pWindow)
         return 0;

      #ifdef __APPLE__
         if (!InitIOS(m_pWindow))
            return 0;
      #endif
   }

   return 1;
}

void VPinballLib::AppIterate()
{
   if (m_gameLoop) {
      m_gameLoop();

      if (g_pplayer && (g_pplayer->GetCloseState() == Player::CS_PLAYING
         || g_pplayer->GetCloseState() == Player::CS_USER_INPUT))
         return;

      if (g_pplayer->GetCloseState() == Player::CS_CLOSE_CAPTURE_SCREENSHOT) {
         if (m_captureInProgress)
            return;

         std::filesystem::path tablePath(m_pTable->m_filename);
         string imageFilename = tablePath.stem().string() + ".jpg";
         std::filesystem::path imagePath = tablePath.parent_path() / imageFilename;

         std::error_code ec;
         if (std::filesystem::exists(imagePath, ec)) {
            g_pplayer->SetCloseState(Player::CS_CLOSE_APP);
            return;
         }

         m_captureInProgress = true;

         g_pplayer->m_renderer->m_renderDevice->CaptureScreenshot({ g_pplayer->m_playfieldWnd }, { imagePath },
            [this, imagePath](bool success) {
               m_captureInProgress = false;

               if (success) {
                  PLOGI.printf("Screenshot saved: %s", imagePath.string().c_str());
               }
               else {
                  PLOGE.printf("Failed to save screenshot: %s", imagePath.string().c_str());
               }

               g_pplayer->SetCloseState(Player::CS_CLOSE_APP);
            });

         return;
      }

      const bool switchingTable = g_pplayer && g_pplayer->GetCloseState() == Player::CS_SWITCH_TABLE;

      PLOGI.printf("Game Loop stopping%s", switchingTable ? " (switching table)" : "");

      m_gameLoop = nullptr;

      delete g_pplayer;
      g_pplayer = nullptr;

      m_pTable->Release();
      m_pTable = nullptr;

      #ifdef __ANDROID__
      // Return freed heap pages from the outgoing table to Android before loading the next table
      mallopt(M_PURGE, 0);
      #endif

      auto startRoom = [this](const string& message) {
         CComObject<PinTable>::CreateInstance(&m_pTable);
         m_pTable->AddRef();
         m_pTable->m_title = "Holodeck"s;
         m_pTable->m_envEmissionScale = 2.0f;
         new Player(m_pTable, Player::PlayMode::Room);
         if (g_pplayer) {
            if (!message.empty() && g_pplayer->m_liveUI)
               g_pplayer->m_liveUI->PushNotification(message, 6000);
            g_pplayer->GameLoop();
         }
         else {
            PLOGE.printf("Failed to create Player for Room mode");
            m_pTable->Release();
            m_pTable = nullptr;
            #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
            DestroyPersistentVRHost();
            #endif
            SendEvent(VPINBALL_EVENT_PLAYER_CLOSED, nullptr);
         }
      };

      if (switchingTable && m_pendingRoomSwitch) {
         m_pendingRoomSwitch = false;
         m_pendingTableSwitch.clear();
         PLOGI.printf("Deactivating table and returning to Room mode");
         startRoom(string());
      }
      else if (switchingTable && !m_pendingTableSwitch.empty()) {
         const std::filesystem::path nextTable = std::move(m_pendingTableSwitch);
         m_pendingTableSwitch.clear();
         PLOGI.printf("Switching to table: %s", nextTable.string().c_str());
         if (LoadTable(nextTable.string()) == VPINBALL_STATUS_SUCCESS && m_pTable) {
            new Player(m_pTable, Player::PlayMode::Play);
            if (g_pplayer)
               g_pplayer->GameLoop();
            else {
               PLOGE.printf("Failed to create Player for %s", nextTable.string().c_str());
               m_pTable->Release();
               m_pTable = nullptr;
               #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
               DestroyPersistentVRHost();
               #endif
               SendEvent(VPINBALL_EVENT_PLAYER_CLOSED, nullptr);
            }
         }
         else {
            PLOGE.printf("Failed to load table for switch: %s", nextTable.string().c_str());
            #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
            if (HologramRoom::GetActiveRoom().has_value()) {
               // Stay in the room, where the machine is still a hologram
               HologramRoom::CancelTableSwitch();
               startRoom("This table could not be loaded: " + nextTable.stem().string());
               return;
            }
            DestroyPersistentVRHost();
            #endif
            SendEvent(VPINBALL_EVENT_PLAYER_CLOSED, nullptr);
         }
      }
   }
}

void VPinballLib::AppQuit()
{
   // The app was closed by the system while playing, for example from the menu of the headset: close the table as usual, otherwise the scores and
   // settings saved by its machine would be lost, and the headset session would prevent the menu from starting again
   m_pendingTableSwitch.clear();
   m_pendingRoomSwitch = false;
   if (!m_gameLoop || !g_pplayer)
   {
      #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
      DestroyPersistentVRHost();
      #endif
      return;
   }
   PLOGI.printf("App closed while playing: closing the table");
   m_captureInProgress = false;
   g_pplayer->SetCloseState(Player::CS_CLOSE_APP);
   AppIterate();
   #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
   DestroyPersistentVRHost();
   #endif
   PLOGI.printf("Table closed");
}

void VPinballLib::AppEvent(SDL_Event* event)
{
#ifdef __APPLE__
   if (event->type == SDL_EVENT_DROP_FILE && event->drop.data) {
      VPinball_CallIOSOpenURLHandler(event->drop.data);
      return;
   }
#endif

   std::lock_guard<std::mutex> lock(m_eventMutex);
   if (m_gameLoop)
      m_eventQueue.push(*event);
   else {
      while (!m_eventQueue.empty())
         m_eventQueue.pop();
   }
}

bool VPinballLib::PollAppEvent(SDL_Event& event)
{
   std::lock_guard<std::mutex> lock(m_eventMutex);
   if (m_eventQueue.empty())
      return false;

   event = m_eventQueue.front();
   m_eventQueue.pop();
   return true;
}

void VPinballLib::Init(VPinballEventCallback eventCallback, VPinballRumbleCallback rumbleCallback)
{
   SetEventCallback(eventCallback);
   SetRumbleCallback(rumbleCallback);

   SDL_RunOnMainThread([](void* userdata) {
      auto* lib = static_cast<VPinballLib*>(userdata);

      g_app = new ::VPApp();
      g_app->SetCommandLineCustomSettingsFileName((g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences) / "VPinballX.ini"sv));
      g_app->InitInstance();

      lib->UpdateWebServer();

      SendEvent(VPINBALL_EVENT_INIT_COMPLETE, nullptr);
   }, this, true);
}

void VPinballLib::SetEventCallback(VPinballEventCallback callback)
{
   m_eventCallback = [callback](VPINBALL_EVENT event, void* data) -> void* {
      thread_local string jsonString;
      const char* jsonData = nullptr;
      nlohmann::json j;

      if (data != nullptr) {
         switch(event) {
            case VPINBALL_EVENT_LOADING:
            case VPINBALL_EVENT_PRERENDERING:
            case VPINBALL_EVENT_EXTRACT_SCRIPT: {
               ProgressData* progressData = (ProgressData*)data;
               j["progress"] = progressData->progress;
               jsonString = j.dump();
               jsonData = jsonString.c_str();
               break;
            }
            case VPINBALL_EVENT_WEB_SERVER: {
               WebServerData* webServerData = (WebServerData*)data;
               j["url"] = webServerData->url;
               jsonString = j.dump();
               jsonData = jsonString.c_str();
               break;
            }
            case VPINBALL_EVENT_COMMAND: {
               CommandData* commandData = (CommandData*)data;
               j["command"] = commandData->command;
               j["data"] = commandData->data;
               jsonString = j.dump();
               jsonData = jsonString.c_str();
               break;
            }
            default:
               break;
         }
      }

      callback(event, jsonData);
      return nullptr;
   };
}

void VPinballLib::PlayRumble(float lowFrequencySpeed, float highFrequencySpeed, unsigned int durationMs)
{
   auto callback = Instance().m_rumbleCallback;
   if (callback)
      callback(lowFrequencySpeed, highFrequencySpeed, durationMs);
}

void VPinballLib::SendEvent(VPINBALL_EVENT event, void* data)
{
   auto callback = Instance().m_eventCallback;
   if (callback)
      callback(event, data);

   if (event == VPINBALL_EVENT_PLAYER_STARTED || event == VPINBALL_EVENT_PLAYER_CLOSED)
      WebServer::BroadcastStatus();
}

void VPinballLib::SetupStaticPlugins(MsgPI::MsgPluginManager& manager)
{
   static constexpr struct {
      const char* id;
      void (*load)(uint32_t, const MsgPluginAPI*);
      void (*unload)();
   } plugins[] = {
      { "AlphaDMD",      &AlphaDMDPluginLoad,      &AlphaDMDPluginUnload      },
      { "AltSound",      &AltSoundPluginLoad,      &AltSoundPluginUnload      },
      { "B2S",           &B2SPluginLoad,           &B2SPluginUnload           },
      { "B2SLegacy",     &B2SLegacyPluginLoad,     &B2SLegacyPluginUnload     },
      { "DOF",           &DOFPluginLoad,           &DOFPluginUnload           },
      { "DMDUtil",       &DMDUtilPluginLoad,       &DMDUtilPluginUnload       },
      { "FlexDMD",       &FlexDMDPluginLoad,       &FlexDMDPluginUnload       },
      { "Inspector",     &InspectorPluginLoad,     &InspectorPluginUnload     },
      { "PinMAME",       &PinMAMEPluginLoad,       &PinMAMEPluginUnload       },
      { "PUP",           &PUPPluginLoad,           &PUPPluginUnload           },
      { "RemoteControl", &RemoteControlPluginLoad, &RemoteControlPluginUnload },
      { "ScoreView",     &ScoreViewPluginLoad,     &ScoreViewPluginUnload     },
      { "Serum",         &SerumPluginLoad,         &SerumPluginUnload         },
      { "WMP",           &WMPPluginLoad,           &WMPPluginUnload           },
      { "UpscaleDMD",    &UpscaleDMDPluginLoad,    &UpscaleDMDPluginUnload    },
      { "VNI",           &VNIPluginLoad,           &VNIPluginUnload           }
   };

   for (size_t i = 0; i < std::size(plugins); ++i) {
      auto& p = plugins[i];
      manager.RegisterPlugin(p.id, p.id, p.id, "", "", "", p.load, p.unload);
   }

}

void VPinballLib::Log(VPINBALL_LOG_LEVEL level, const string& message)
{
   switch (level) {
      case VPINBALL_LOG_LEVEL_DEBUG:
         PLOGD << message;
         break;
      case VPINBALL_LOG_LEVEL_INFO:
         PLOGI << message;
         break;
      case VPINBALL_LOG_LEVEL_WARN:
         PLOGW << message;
         break;
      case VPINBALL_LOG_LEVEL_ERROR:
         PLOGE << message;
         break;
   }
}

int VPinballLib::LoadValueInt(const string& sectionName, const string& key, int defaultValue)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
   {
      const auto* existingProp = Settings::GetRegistry().GetProperty(existingId.value());
      if (existingProp->m_type == VPX::Properties::PropertyDef::Type::Enum ||
          existingProp->m_type == VPX::Properties::PropertyDef::Type::Int ||
          existingProp->m_type == VPX::Properties::PropertyDef::Type::Bool)
         return g_app->m_settings.GetInt(existingId.value());

      PLOGW << "LoadValueInt: property " << sectionName << '.' << key << " exists but is not int-compatible type";
      return defaultValue;
   }

   const auto propId = Settings::GetRegistry().Register(std::make_unique<VPX::Properties::IntPropertyDef>(sectionName, key, ""s, ""s, true, INT_MIN, INT_MAX, defaultValue));
   return g_app->m_settings.GetInt(propId);
}

void VPinballLib::SaveValueInt(const string& sectionName, const string& key, int value)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
      g_app->m_settings.Set(existingId.value(), value, false);
   else
      g_app->m_settings.Set(Settings::GetRegistry().Register(std::make_unique<VPX::Properties::IntPropertyDef>(sectionName, key, ""s, ""s, true, INT_MIN, INT_MAX, value)), value, false);
   g_app->m_settings.Save();
}

float VPinballLib::LoadValueFloat(const string& sectionName, const string& key, float defaultValue)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
   {
      const auto* existingProp = Settings::GetRegistry().GetProperty(existingId.value());
      if (existingProp->m_type == VPX::Properties::PropertyDef::Type::Float)
         return g_app->m_settings.GetFloat(existingId.value());

      PLOGW << "LoadValueFloat: property " << sectionName << '.' << key << " exists but is not float type";
      return defaultValue;
   }

   const auto propId = Settings::GetRegistry().Register(std::make_unique<VPX::Properties::FloatPropertyDef>(sectionName, key, ""s, ""s, true, -FLT_MAX, FLT_MAX, 0.f, defaultValue));
   return g_app->m_settings.GetFloat(propId);
}

void VPinballLib::SaveValueFloat(const string& sectionName, const string& key, float value)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
      g_app->m_settings.Set(existingId.value(), value, false);
   else
      g_app->m_settings.Set(Settings::GetRegistry().Register(std::make_unique<VPX::Properties::FloatPropertyDef>(sectionName, key, ""s, ""s, true, -FLT_MAX, FLT_MAX, 0.f, value)), value, false);
   g_app->m_settings.Save();
}

string VPinballLib::LoadValueString(const string& sectionName, const string& key, const string& defaultValue)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
   {
      const auto* existingProp = Settings::GetRegistry().GetProperty(existingId.value());
      if (existingProp->m_type == VPX::Properties::PropertyDef::Type::String)
         return g_app->m_settings.GetString(existingId.value());

      PLOGW << "LoadValueString: property " << sectionName << '.' << key << " exists but is not string type";
      return defaultValue;
   }

   const auto propId = Settings::GetRegistry().Register(std::make_unique<VPX::Properties::StringPropertyDef>(sectionName, key, ""s, ""s, true, defaultValue));
   return g_app->m_settings.GetString(propId);
}

void VPinballLib::SaveValueString(const string& sectionName, const string& key, const string& value)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
      g_app->m_settings.Set(existingId.value(), value, false);
   else
      g_app->m_settings.Set(Settings::GetRegistry().Register(std::make_unique<VPX::Properties::StringPropertyDef>(sectionName, key, ""s, ""s, true, value)), value, false);
   g_app->m_settings.Save();
}

bool VPinballLib::LoadValueBool(const string& sectionName, const string& key, bool defaultValue)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
   {
      const auto* existingProp = Settings::GetRegistry().GetProperty(existingId.value());
      if (existingProp->m_type == VPX::Properties::PropertyDef::Type::Bool)
         return g_app->m_settings.GetBool(existingId.value());

      PLOGW << "LoadValueBool: property " << sectionName << '.' << key << " exists but is not bool type";
      return defaultValue;
   }

   const auto propId = Settings::GetRegistry().Register(std::make_unique<VPX::Properties::BoolPropertyDef>(sectionName, key, ""s, ""s, true, defaultValue));
   return g_app->m_settings.GetBool(propId);
}

void VPinballLib::SaveValueBool(const string& sectionName, const string& key, bool value)
{
   if (const auto existingId = Settings::GetRegistry().GetPropertyId(sectionName, key); existingId.has_value())
      g_app->m_settings.Set(existingId.value(), value, false);
   else
      g_app->m_settings.Set(Settings::GetRegistry().Register(std::make_unique<VPX::Properties::BoolPropertyDef>(sectionName, key, ""s, ""s, true, value)), value, false);
   g_app->m_settings.Save();
}

VPINBALL_STATUS VPinballLib::ResetIni()
{
   std::filesystem::path iniFilePath = g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences, "VPinballX.ini");
   std::error_code ec;
   if (!std::filesystem::remove(iniFilePath, ec)) {
      PLOGE.printf("Failed to reset ini: path=%s, error=%s", iniFilePath.string().c_str(), ec.message().c_str());
      return VPINBALL_STATUS_FAILURE;
   }

   g_app->m_settings.SetIniPath(iniFilePath.string());
   g_app->m_settings.Load(true);
   g_app->m_settings.Save();
   return VPINBALL_STATUS_SUCCESS;
}

void VPinballLib::UpdateWebServer()
{
   m_webServer.Update();
}

std::filesystem::path VPinballLib::GetPath(VPINBALL_PATH pathType)
{
   switch (pathType) {
      case VPINBALL_PATH_ROOT:
         return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Root);
      case VPINBALL_PATH_TABLES:
         return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Tables);
      case VPINBALL_PATH_PREFERENCES:
         return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences);
      case VPINBALL_PATH_ASSETS:
         return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Assets);
      default:
         return {};
   }
}

VPINBALL_STATUS VPinballLib::LoadTable(const string& tablePath)
{
   if (m_pTable) {
      m_pTable->Release();
      m_pTable = nullptr;
   }

   if (g_app->m_settings.GetGlobal_ResetLogOnPlay())
      Logger::Truncate();

   CComObject<PinTable>::CreateInstance(&m_pTable);
   m_pTable->AddRef();

   VPXProgress progress;
   const HRESULT hr = m_pTable->LoadGameFromFilename(tablePath, progress);
   if (!SUCCEEDED(hr)) {
      m_pTable->Release();
      m_pTable = nullptr;
      return VPINBALL_STATUS_FAILURE;
   }

   m_nextPlayIsRoom = false;
   return VPINBALL_STATUS_SUCCESS;
}

VPINBALL_STATUS VPinballLib::LoadRoom(const string& roomId)
{
   if (m_pTable) {
      m_pTable->Release();
      m_pTable = nullptr;
   }

   if (g_app->m_settings.GetGlobal_ResetLogOnPlay())
      Logger::Truncate();

   PersistentRoom::EnsureDefaultRooms();
   std::optional<PersistentRoom::Manifest> room = PersistentRoom::LoadRoom(roomId);
   if (!room.has_value()) {
      const vector<PersistentRoom::Manifest> rooms = PersistentRoom::ListRooms();
      if (!rooms.empty())
         room = rooms.front();
   }
   if (!room.has_value())
      return VPINBALL_STATUS_FAILURE;

   CComObject<PinTable>::CreateInstance(&m_pTable);
   m_pTable->AddRef();
   m_pTable->m_title = room->name;
   m_pTable->m_envEmissionScale = 2.0f;
   m_nextPlayIsRoom = true;
   #if defined(ENABLE_XR) && defined(ENABLE_BGFX)
   HologramRoom::RequestPendingRoomLoad(room->id);
   #endif
   PLOGI << "Prepared persistent room '" << room->name << "' (" << room->id << ") for Room-Only mode";
   return VPINBALL_STATUS_SUCCESS;
}

string VPinballLib::ListRoomsJson()
{
   const vector<PersistentRoom::Manifest> rooms = PersistentRoom::ListRooms();
   nlohmann::json arr = nlohmann::json::array();
   for (const PersistentRoom::Manifest& r : rooms) {
      arr.push_back({
         { "id", r.id },
         { "name", r.name },
         { "type", r.IsVirtualArcade() ? "arcade" : "mr" },
         { "machineCount", r.machines.size() },
         { "maxMachines", r.maxMachines }
      });
   }
   return arr.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

VPINBALL_STATUS VPinballLib::ExtractTableScript(const string& tablePath)
{
   ProgressData progressData = { 50u };
   SendEvent(VPINBALL_EVENT_EXTRACT_SCRIPT, &progressData);

   ExportVBSCommand cmd(tablePath);
   cmd.Execute();

   std::filesystem::path scriptFilename(tablePath);
   scriptFilename.replace_extension(".vbs");
   if (!FileExists(scriptFilename))
      return VPINBALL_STATUS_FAILURE;

   progressData.progress = 100u;
   SendEvent(VPINBALL_EVENT_EXTRACT_SCRIPT, &progressData);

   return VPINBALL_STATUS_SUCCESS;
}

VPINBALL_STATUS VPinballLib::Play()
{
   if (m_gameLoop)
      return VPINBALL_STATUS_FAILURE;

   if (!m_pTable)
      return VPINBALL_STATUS_FAILURE;

   return SDL_RunOnMainThread([](void*) {
      auto& lib = VPinballLib::Instance();
      const Player::PlayMode mode = lib.m_nextPlayIsRoom ? Player::PlayMode::Room : Player::PlayMode::Play;
      lib.m_nextPlayIsRoom = false;
      new Player(lib.m_pTable, mode);
      if (g_pplayer)
         g_pplayer->GameLoop();
   }, nullptr, true) ? VPINBALL_STATUS_SUCCESS : VPINBALL_STATUS_FAILURE;
}

VPINBALL_STATUS VPinballLib::Stop()
{
   if (!m_pTable)
      return VPINBALL_STATUS_FAILURE;

   m_pTable->QuitPlayer(Player::CS_CLOSE_APP);

   return VPINBALL_STATUS_SUCCESS;
}

void VPinballLib::RequestTableSwitch(const std::filesystem::path& tablePath)
{
   m_pendingRoomSwitch = false;
   m_pendingTableSwitch = tablePath;
}

void VPinballLib::RequestDeactivateToRoom()
{
   m_pendingTableSwitch.clear();
   m_pendingRoomSwitch = true;
}

#if defined(ENABLE_XR) && defined(ENABLE_BGFX)
void VPinballLib::SavePersistentVRHost(VRDevice* const vrDevice, VPX::Window* const playfieldWnd, RenderDevice* const renderDevice)
{
   DestroyPersistentVRHost();
   m_persistentVRDevice = vrDevice;
   m_persistentPlayfieldWnd = playfieldWnd;
   m_persistentRenderDevice = renderDevice;
}

bool VPinballLib::TakePersistentVRHost(VRDevice*& vrDevice, VPX::Window*& playfieldWnd, RenderDevice*& renderDevice)
{
   if (!m_persistentVRDevice || !m_persistentPlayfieldWnd || !m_persistentRenderDevice)
      return false;
   vrDevice = m_persistentVRDevice;
   playfieldWnd = m_persistentPlayfieldWnd;
   renderDevice = m_persistentRenderDevice;
   m_persistentVRDevice = nullptr;
   m_persistentPlayfieldWnd = nullptr;
   m_persistentRenderDevice = nullptr;
   return true;
}

void VPinballLib::DestroyPersistentVRHost()
{
   if (m_persistentRenderDevice)
      HologramRoom::ReleaseKept(); // They were kept for the next table, and use this device
   if (m_persistentVRDevice)
      m_persistentVRDevice->DiscardVisibilityMask();
   delete m_persistentRenderDevice;
   m_persistentRenderDevice = nullptr;
   delete m_persistentPlayfieldWnd;
   m_persistentPlayfieldWnd = nullptr;
   delete m_persistentVRDevice;
   m_persistentVRDevice = nullptr;
}
#endif

}
