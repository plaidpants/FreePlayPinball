// license:GPLv3+

#include "core/stdafx.h"
#include "VRDevice.h"
#include "Renderer.h"
#include "Shader.h"
#include "VRTableFeet.h"

#include "core/VPApp.h"
#include "core/vpversion.h"
#include "parts/primitive.h"
#include "audio/VRSpatialAudio.h"
#include "renderer/ArcadeEnvironment.h"
#include "renderer/MeshBuffer.h"
#include "renderer/IndexBuffer.h"
#include "renderer/RenderTarget.h"
#include "renderer/Sampler.h"
#include "renderer/VertexBuffer.h"
#include "ui/live/LiveUI.h"

// MSVC Concurrency Viewer support
// This requires to add the MSVC Concurrency SDK to the project
//#define MSVC_CONCURRENCY_VIEWER
#ifdef MSVC_CONCURRENCY_VIEWER
#include <cvmarkersobj.h>
using namespace Concurrency::diagnostic;
extern marker_series series;
#endif

#if defined(ENABLE_XR) && defined(ENABLE_BGFX)
   #include "bgfx/bgfx.h"
   #ifdef _far
      #undef _far
   #endif
   #ifdef _near
      #undef _near
   #endif
   #include "bx/math.h"
   #include <map>
   #include <vector>
   #include <time.h>

static inline const char* GetXRErrorString(XrInstance xrInstance, XrResult result)
{
   static char string[XR_MAX_RESULT_STRING_SIZE];
   xrResultToString(xrInstance, result, string);
   return string;
}

#define OPENXR_CHECK(x, y)                                                                                                                                                                   \
   {                                                                                                                                                                                         \
      if (const XrResult res = (x); !XR_SUCCEEDED(res))                                                                                                                                      \
      {                                                                                                                                                                                      \
         PLOGE << "ERROR: OPENXR: " << int(res) << " (" << (m_xrInstance ? GetXRErrorString(m_xrInstance, res) : "") << ") " << (y);                                                         \
      }                                                                                                                                                                                      \
   }

inline static float XrRcpSqrt(const float x)
{
   constexpr float SMALLEST_NON_DENORMAL = FLT_MIN; // ( 1U << 23 )
   const float rcp = (x >= SMALLEST_NON_DENORMAL) ? 1.0f / sqrtf(x) : 1.0f;
   return rcp;
}

inline static void XrVector3f_Lerp(XrVector3f* const result, const XrVector3f* const a, const XrVector3f* const b, const float fraction) {
   result->x = a->x + fraction * (b->x - a->x);
   result->y = a->y + fraction * (b->y - a->y);
   result->z = a->z + fraction * (b->z - a->z);
}

inline static void XrVector3f_Scale(XrVector3f* const result, const XrVector3f* const a, const float scaleFactor) {
   result->x = a->x * scaleFactor;
   result->y = a->y * scaleFactor;
   result->z = a->z * scaleFactor;
}

inline static void XrQuaternionf_Lerp(XrQuaternionf* const result, const XrQuaternionf* const a, const XrQuaternionf* const b, const float fraction) {
   const float s = a->x * b->x + a->y * b->y + a->z * b->z + a->w * b->w;
   const float fa = 1.0f - fraction;
   const float fb = (s < 0.0f) ? -fraction : fraction;
   const float x = a->x * fa + b->x * fb;
   const float y = a->y * fa + b->y * fb;
   const float z = a->z * fa + b->z * fb;
   const float w = a->w * fa + b->w * fb;
   const float lengthRcp = XrRcpSqrt(x * x + y * y + z * z + w * w);
   result->x = x * lengthRcp;
   result->y = y * lengthRcp;
   result->z = z * lengthRcp;
   result->w = w * lengthRcp;
}

inline static void XrPosef_ToMatrix3D(Matrix3D* result, const XrPosef* pose)
{
   const bx::Quaternion orientation(pose->orientation.x, pose->orientation.y, pose->orientation.z, pose->orientation.w);
   const bx::Quaternion invertOrientation = bx::conjugate(orientation);
   bx::mtxFromQuaternion(&result->m[0][0], invertOrientation);
   result->Transpose();
   const bx::Quaternion position(pose->position.x, pose->position.y, pose->position.z, 0.f);
   bx::Quaternion invertPosition = bx::conjugate(position);
   invertPosition = bx::mul(invertPosition, orientation);
   invertPosition = bx::mul(invertOrientation, invertPosition);
   result->m[3][0] += invertPosition.x;
   result->m[3][1] += invertPosition.y;
   result->m[3][2] += invertPosition.z;
}


#ifdef XR_USE_GRAPHICS_API_D3D11
#include "XRD3D11Backend.h"
#endif

#ifdef XR_USE_GRAPHICS_API_D3D12
#include "XRD3D12Backend.h"
#endif

#ifdef XR_USE_GRAPHICS_API_VULKAN
#include "XRVulkanBackend.h"
#include "XREnvironmentDepth.h"
#include "XRFloorProbe.h"
#endif

#endif



// Distance between the bottom of the playfield and the border of the lockbar, in centimeters
static constexpr float LockbarToPlayfield = 5.f;

// A table which is not in a virtual room can be moved up to this distance along each axis, in centimeters
static constexpr float MaxStandaloneTableDistance = 500.f;

VRDevice::VRDevice(const Settings& settings)
{
      // Scene offset (vertical rotation and horizontal shift)
      m_orientation = settings.GetPlayerVR_Orientation();
      m_tablePos.x = settings.GetPlayerVR_TableX();
      m_tablePos.y = settings.GetPlayerVR_TableY();
      // Offset of the playfield from the room ground is defined as an offset from the lockbar, minus bottom glass height and custom adjustment
      m_tablePos.z = settings.GetPlayerVR_TableZ();
      m_tablePitch = settings.GetPlayerVR_TablePitch();
      m_tableYaw = settings.GetPlayerVR_TableYaw();
      // Recover if global standalone settings were previously polluted by a far-away Virtual Arcade Holodeck coordinate
      if (fabsf(m_tablePos.x) > MaxStandaloneTableDistance || fabsf(m_tablePos.y) > MaxStandaloneTableDistance)
      {
         m_orientation = Settings::GetPlayerVR_Orientation_Default();
         m_tablePos.x = Settings::GetPlayerVR_TableX_Default();
         m_tablePos.y = Settings::GetPlayerVR_TableY_Default();
         m_tableYaw = Settings::GetPlayerVR_TableYaw_Default();
         m_tablePitch = Settings::GetPlayerVR_TablePitch_Default();
      }

   #if defined(ENABLE_XR)
      // Relative scale factor and positioning
      m_lockbarWidth = settings.GetPlayer_LockbarWidth();
      m_lockbarHeight = settings.GetPlayer_LockbarHeight();
      m_lockFeetToGround = settings.GetPlayerVR_LockFeetToGround();
      m_tableScale = settings.GetPlayerVR_TableScale();
      m_fitLockbar = settings.GetPlayerVR_FitLockbar();

      // Fill out an XrApplicationInfo structure detailing the names and OpenXR version.
      // The application/engine name and version are user-defined. These may help IHVs or runtimes.
      XrApplicationInfo AI;
      strncpy_s(AI.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "Visual Pinball X");
      constexpr uint32_t ver = (VP_VERSION_MAJOR / 10) << 12 | (VP_VERSION_MAJOR % 10) << 8 | (VP_VERSION_MINOR) << 4 | VP_VERSION_REV; // e.g. 0x1081 for 10.8.1
      AI.applicationVersion = ver;
      strncpy_s(AI.engineName, XR_MAX_ENGINE_NAME_SIZE, "");
      AI.engineVersion = 0;
      AI.apiVersion = XR_MAKE_VERSION(1, 0, 0); //XR_CURRENT_API_VERSION;

      // Get all the API Layers from the OpenXR runtime.
      uint32_t apiLayerCount = 0;
      std::vector<XrApiLayerProperties> apiLayerProperties;
      OPENXR_CHECK(xrEnumerateApiLayerProperties(0, &apiLayerCount, nullptr), "Failed to enumerate ApiLayerProperties.");
      apiLayerProperties.resize(apiLayerCount, { XR_TYPE_API_LAYER_PROPERTIES });
      OPENXR_CHECK(xrEnumerateApiLayerProperties(apiLayerCount, &apiLayerCount, apiLayerProperties.data()), "Failed to enumerate ApiLayerProperties.");

      // Check the requested API layers against the ones from the OpenXR. If found add it to the Active API Layers.
      m_activeAPILayers.clear();
      for (const auto& requestLayer : m_apiLayers)
      {
         for (const auto& layerProperty : apiLayerProperties)
         {
            if (requestLayer == layerProperty.layerName)
            {
               m_activeAPILayers.push_back(requestLayer.c_str());
               break;
            }
         }
      }

      // Get all the Instance Extensions from the OpenXR instance.
      uint32_t extensionCount = 0;
      std::vector<XrExtensionProperties> extensionProperties;
      OPENXR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, 0, &extensionCount, nullptr), "Failed to enumerate InstanceExtensionProperties.");
      extensionProperties.resize(extensionCount, { XR_TYPE_EXTENSION_PROPERTIES });
      OPENXR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, extensionCount, &extensionCount, extensionProperties.data()), "Failed to enumerate InstanceExtensionProperties.");
      #ifdef DEBUG
         for (const auto& extensionProperty : extensionProperties)
         {
            PLOGD << "OpenXR supported extension: " << extensionProperty.extensionName << ", version " << extensionProperty.extensionVersion;
         }
      #endif
      m_activeInstanceExtensions.clear();
      // Add a specific extension to the list of extensions to be enabled, if it is supported.
      auto EnableExtensionIfSupported = [&](const char* extensionName)
      {
         for (uint32_t i = 0; i < extensionCount; i++)
         {
            if (strcmp(extensionProperties[i].extensionName, extensionName) == 0)
            {
               m_activeInstanceExtensions.push_back(extensionName);
               return true;
            }
         }
         return false;
      };
      // VRDevice is created before bgfx initialization (since it creates the graphic context expected by OpenXR), so bgfx::getRendererType() is not defined at this point.
      // Renderer is determined at compile time based on platform: D3D11 for Windows, Vulkan for Android.
      #if BX_PLATFORM_WINDOWS
         const string gfxBackend = g_pplayer->m_ptable->m_settings.GetPlayer_GfxBackend();
         if (gfxBackend == "Vulkan"sv)
         #ifdef _DEBUG
            m_rendererType = bgfx::RendererType::Enum::Vulkan;
         #else
         {
            PLOGI << "Renderer backend enforced to Direct3D11 as Vulkan is still experimental and not enabled in release builds";
            m_rendererType = bgfx::RendererType::Enum::Direct3D11;
         }
         #endif
         else if (gfxBackend == "Direct3D12"sv)
            m_rendererType = bgfx::RendererType::Enum::Direct3D12;
         else
            m_rendererType = bgfx::RendererType::Enum::Direct3D11; // Default to Direct3D 11
      #elif BX_PLATFORM_ANDROID
         m_rendererType = bgfx::RendererType::Enum::Vulkan;
      #else
         #error "Unsupported platform for OpenXR"
      #endif
      bool hasGraphicBackend = false;
      switch (m_rendererType)
      {
      #ifdef XR_USE_GRAPHICS_API_VULKAN
         case bgfx::RendererType::Enum::Vulkan:
            // According to https://github.khronos.org/OpenXR-Inventory/runtime_extension_support.html all runtimes that support XR_KHR_VULKAN_ENABLE_EXTENSION_NAME do support XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME
            hasGraphicBackend = EnableExtensionIfSupported(XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME);
            break;
      #endif
      #ifdef XR_USE_GRAPHICS_API_D3D11
         case bgfx::RendererType::Enum::Direct3D11: hasGraphicBackend = EnableExtensionIfSupported(XR_KHR_D3D11_ENABLE_EXTENSION_NAME); break;
      #endif
      #ifdef XR_USE_GRAPHICS_API_D3D12
         case bgfx::RendererType::Enum::Direct3D12: hasGraphicBackend = EnableExtensionIfSupported(XR_KHR_D3D12_ENABLE_EXTENSION_NAME); break;
      #endif
      }
      assert(hasGraphicBackend);
      if (!hasGraphicBackend)
         return;

      #ifndef __ANDROID__ // Copying the depth buffer is expensive on tiled GPUs, for a small benefit (and would need to be scaled when not rendering at full resolution)
      m_depthExtensionSupported = EnableExtensionIfSupported(XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME);
      #endif
      m_colorSpaceExtensionSupported = EnableExtensionIfSupported(XR_FB_COLOR_SPACE_EXTENSION_NAME);
      m_visibilityMaskExtensionSupported = EnableExtensionIfSupported(XR_KHR_VISIBILITY_MASK_EXTENSION_NAME);
      #if BX_PLATFORM_WINDOWS
         m_win32PerfCounterExtensionSupported = EnableExtensionIfSupported(XR_KHR_WIN32_CONVERT_PERFORMANCE_COUNTER_TIME_EXTENSION_NAME);
      #elif BX_PLATFORM_ANDROID
         m_convertTimespecTimeExtensionSupported = EnableExtensionIfSupported(XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME);
      #endif
      m_passthroughExtensionSupported = EnableExtensionIfSupported(XR_FB_PASSTHROUGH_EXTENSION_NAME);
      #ifdef __ANDROID__
      m_environmentDepthExtensionSupported = EnableExtensionIfSupported(XR_META_ENVIRONMENT_DEPTH_EXTENSION_NAME);
      m_raycastExtensionSupported = EnableExtensionIfSupported(XR_EXT_FUTURE_EXTENSION_NAME) && EnableExtensionIfSupported(XR_META_ENVIRONMENT_RAYCAST_EXTENSION_NAME);
      #endif
      m_performanceSettingsExtensionSupported = EnableExtensionIfSupported(XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME);
      // PICO: the bytedance/* interaction profiles suggested in XRInputHandler are only accepted with this extension
      EnableExtensionIfSupported("XR_BD_controller_interaction");
      m_displayRefreshRateExtensionSupported = EnableExtensionIfSupported(XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME);
      m_displayRefreshRateMode = settings.GetPlayerVR_DisplayRefreshRate();
      m_performanceMetricsExtensionSupported = EnableExtensionIfSupported(XR_META_PERFORMANCE_METRICS_EXTENSION_NAME);
      #ifdef DEBUG
         m_debugUtilsExtensionSupported = EnableExtensionIfSupported(XR_EXT_DEBUG_UTILS_EXTENSION_NAME);
      #endif

      // Fill out an XrInstanceCreateInfo structure and create an XrInstance.
      XrInstanceCreateInfo instanceCI { XR_TYPE_INSTANCE_CREATE_INFO };
      instanceCI.createFlags = 0;
      instanceCI.applicationInfo = AI;
      instanceCI.enabledApiLayerCount = static_cast<uint32_t>(m_activeAPILayers.size());
      instanceCI.enabledApiLayerNames = m_activeAPILayers.data();
      instanceCI.enabledExtensionCount = static_cast<uint32_t>(m_activeInstanceExtensions.size());
      instanceCI.enabledExtensionNames = m_activeInstanceExtensions.data();
      OPENXR_CHECK(xrCreateInstance(&instanceCI, &m_xrInstance), "Failed to create Instance.");
      if (m_xrInstance == XR_NULL_HANDLE)
      {
         assert(false);
         return;
      }

      #if BX_PLATFORM_WINDOWS
      if (m_win32PerfCounterExtensionSupported)
      {
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrConvertTimeToWin32PerformanceCounterKHR", (PFN_xrVoidFunction*)&m_xrConvertTimeToWin32PerformanceCounterKHR),
            "Failed to get xrConvertTimeToWin32PerformanceCounterKHR.");
      }
      #elif BX_PLATFORM_ANDROID
      if (m_convertTimespecTimeExtensionSupported)
      {
         OPENXR_CHECK(
            xrGetInstanceProcAddr(m_xrInstance, "xrConvertTimeToTimespecTimeKHR", (PFN_xrVoidFunction*)&m_xrConvertTimeToTimespecTimeKHR),
            "Failed to get xrConvertTimeToTimespecTimeKHR.");
      }
      #endif
      if (m_displayRefreshRateExtensionSupported)
      {
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrGetDisplayRefreshRateFB", (PFN_xrVoidFunction*)&m_xrGetDisplayRefreshRateFB), "Failed to get xrGetDisplayRefreshRateFB.");
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrRequestDisplayRefreshRateFB", (PFN_xrVoidFunction*)&m_xrRequestDisplayRefreshRateFB), "Failed to get xrRequestDisplayRefreshRateFB.");
      }
      if (m_visibilityMaskExtensionSupported)
      {
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrGetVisibilityMaskKHR", (PFN_xrVoidFunction*)&xrGetVisibilityMaskKHR), "Failed to get xrGetVisibilityMaskKHR.");
      }
      if (m_debugUtilsExtensionSupported)
      {
         // Fill out a XrDebugUtilsMessengerCreateInfoEXT structure specifying all severities and types.
         // Set the userCallback to OpenXRMessageCallbackFunction().
         XrDebugUtilsMessengerCreateInfoEXT debugUtilsMessengerCI { XR_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
         debugUtilsMessengerCI.messageSeverities = XR_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
         debugUtilsMessengerCI.messageTypes = XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_CONFORMANCE_BIT_EXT;
         debugUtilsMessengerCI.userCallback = (PFN_xrDebugUtilsMessengerCallbackEXT)OpenXRMessageCallbackFunction;
         debugUtilsMessengerCI.userData = nullptr;

         // Load xrCreateDebugUtilsMessengerEXT() function pointer as it is not default loaded by the OpenXR loader.
         PFN_xrCreateDebugUtilsMessengerEXT xrCreateDebugUtilsMessengerEXT;
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrCreateDebugUtilsMessengerEXT", (PFN_xrVoidFunction*)&xrCreateDebugUtilsMessengerEXT), "Failed to get InstanceProcAddr.");

         // Finally create and return the XrDebugUtilsMessengerEXT.
         OPENXR_CHECK(xrCreateDebugUtilsMessengerEXT(m_xrInstance, &debugUtilsMessengerCI, &m_debugUtilsMessenger), "Failed to create DebugUtilsMessenger.");
      }

      // Get the instance's properties and log the runtime name and version.
      XrInstanceProperties instanceProperties{XR_TYPE_INSTANCE_PROPERTIES};
      OPENXR_CHECK(xrGetInstanceProperties(m_xrInstance, &instanceProperties), "Failed to get InstanceProperties.");
      PLOGI << "OpenXR Runtime: " << instanceProperties.runtimeName << " - "
                                 << XR_VERSION_MAJOR(instanceProperties.runtimeVersion) << '.'
                                 << XR_VERSION_MINOR(instanceProperties.runtimeVersion) << '.'
                                 << XR_VERSION_PATCH(instanceProperties.runtimeVersion);
   #endif
}

VRDevice::~VRDevice()
{
   #if defined(ENABLE_XR)
      if (m_leftControllerSpace != XR_NULL_HANDLE)
         OPENXR_CHECK(xrDestroySpace(m_leftControllerSpace), "Failed to destroy Left Controller Space.")
      if (m_rightControllerSpace != XR_NULL_HANDLE)
         OPENXR_CHECK(xrDestroySpace(m_rightControllerSpace), "Failed to destroy Right Controller Space.")
      // Destroy the reference XrSpace.
      OPENXR_CHECK(xrDestroySpace(m_referenceSpace), "Failed to destroy Space.")

      m_floorProbe = nullptr;
      m_environmentDepth = nullptr;
      DestroyPassthroughLayer();
      DestroyPassthrough();

      // Destroy the XrSession.
      OPENXR_CHECK(xrDestroySession(m_session), "Failed to destroy Session.");

      m_backend = nullptr;

      if (m_debugUtilsExtensionSupported)
      {
         PFN_xrDestroyDebugUtilsMessengerEXT xrDestroyDebugUtilsMessengerEXT;
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrDestroyDebugUtilsMessengerEXT", (PFN_xrVoidFunction*)&xrDestroyDebugUtilsMessengerEXT), "Failed to get InstanceProcAddr.");
         OPENXR_CHECK(xrDestroyDebugUtilsMessengerEXT(m_debugUtilsMessenger), "Failed to destroy DebugUtilsMessenger.");
      }

      // Destroy the XrInstance.
      OPENXR_CHECK(xrDestroyInstance(m_xrInstance), "Failed to destroy Instance.");
   #endif
}

#ifdef ENABLE_XR

XrBool32 VRDevice::OpenXRMessageCallbackFunction(XrDebugUtilsMessageSeverityFlagsEXT messageSeverity, XrDebugUtilsMessageTypeFlagsEXT messageType, const XrDebugUtilsMessengerCallbackDataEXT* pCallbackData, void* pUserData)
{
   // Lambda to covert an XrDebugUtilsMessageSeverityFlagsEXT to std::string. Bitwise check to concatenate multiple severities to the output string.
   auto GetMessageSeverityString = [](XrDebugUtilsMessageSeverityFlagsEXT messageSeverity) -> std::string
   {
      bool separator = false;

      std::string msgFlags;
      if (messageSeverity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT)
      {
         msgFlags += "VERBOSE"sv;
         separator = true;
      }
      if (messageSeverity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
      {
         if (separator)
            msgFlags += ',';
         msgFlags += "INFO"sv;
         separator = true;
      }
      if (messageSeverity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
      {
         if (separator)
            msgFlags += ',';
         msgFlags += "WARN"sv;
         separator = true;
      }
      if (messageSeverity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
      {
         if (separator)
            msgFlags += ',';
         msgFlags += "ERROR"sv;
      }
      return msgFlags;
   };
   // Lambda to covert an XrDebugUtilsMessageTypeFlagsEXT to std::string. Bitwise check to concatenate multiple types to the output string.
   auto GetMessageTypeString = [](XrDebugUtilsMessageTypeFlagsEXT messageType) -> std::string
   {
      bool separator = false;

      std::string msgFlags;
      if (messageType & XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT)
      {
         msgFlags += "GEN"sv;
         separator = true;
      }
      if (messageType & XR_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT)
      {
         if (separator)
            msgFlags += ',';
         msgFlags += "SPEC"sv;
         separator = true;
      }
      if (messageType & XR_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)
      {
         if (separator)
            msgFlags += ',';
         msgFlags += "PERF"sv;
      }
      return msgFlags;
   };

   std::string functionName = (pCallbackData->functionName) ? pCallbackData->functionName : "";
   std::string messageSeverityStr = GetMessageSeverityString(messageSeverity);
   std::string messageTypeStr = GetMessageTypeString(messageType);
   std::string messageId = (pCallbackData->messageId) ? pCallbackData->messageId : "";
   std::string message = (pCallbackData->message) ? pCallbackData->message : "";
   std::stringstream errorMessage;
   errorMessage << functionName << '(' << messageSeverityStr << " / " << messageTypeStr << "): msgNum: " << messageId << " - " << message;
   if (messageSeverity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
   {
      PLOGE << errorMessage.str();
      // assert(false);
   }
   else
   {
      PLOGI << errorMessage.str();
   }
   return XrBool32();
}

void* VRDevice::GetGraphicContext() const { return m_backend->GetGraphicContext(); }

bgfx::RendererType::Enum VRDevice::GetGraphicContextType() const { return m_backend->GetRendererType(); }

void VRDevice::SetupHMD()
{
   assert(m_backend == nullptr);
   assert(m_xrInstance != XR_NULL_HANDLE);

   // Get the XrSystemId from the instance and the supplied XrFormFactor.
   XrSystemGetInfo systemGI{XR_TYPE_SYSTEM_GET_INFO};
   systemGI.formFactor = m_formFactor;
   OPENXR_CHECK(xrGetSystem(m_xrInstance, &systemGI, &m_systemID), "Failed to get SystemID.");
   // if failed with XR_ERROR_FORM_FACTOR_UNAVAILABLE, then the headset is just not detected, we delay/retry
   // FIXME handle other error return codes
   if (m_systemID == XR_NULL_SYSTEM_ID)
      return;

   // Get the System's properties for some general information about the hardware and the vendor.
   XrSystemColorSpacePropertiesFB colorSpaceProperties { XR_TYPE_SYSTEM_COLOR_SPACE_PROPERTIES_FB };
   if (m_colorSpaceExtensionSupported)
      m_systemProperties.next = &colorSpaceProperties;
   XrSystemEnvironmentDepthPropertiesMETA depthProperties { XR_TYPE_SYSTEM_ENVIRONMENT_DEPTH_PROPERTIES_META };
   if (m_environmentDepthExtensionSupported)
   {
      depthProperties.next = m_systemProperties.next;
      m_systemProperties.next = &depthProperties;
   }
   XrSystemEnvironmentRaycastPropertiesMETA raycastProperties { XR_TYPE_SYSTEM_ENVIRONMENT_RAYCAST_PROPERTIES_META };
   if (m_raycastExtensionSupported)
   {
      raycastProperties.next = m_systemProperties.next;
      m_systemProperties.next = &raycastProperties;
   }
   OPENXR_CHECK(xrGetSystemProperties(m_xrInstance, m_systemID, &m_systemProperties), "Failed to get SystemProperties.");
   m_systemProperties.next = nullptr;
   m_raycastExtensionSupported = raycastProperties.supportsEnvironmentRaycast;
   PLOGI << "Floor measure: " << (m_raycastExtensionSupported ? "supported" : "not supported");
   m_environmentDepthSupported = depthProperties.supportsEnvironmentDepth;
   PLOGI << "Room depth: " << (m_environmentDepthSupported ? "supported" : m_environmentDepthExtensionSupported ? "not supported by this headset" : "extension not available");
   if (m_colorSpaceExtensionSupported)
   {
      PLOGI << "Native XR device colorspace: " << colorSpaceProperties.colorSpace;

      // Set color space to get the same rendering on all HMD and usual desktop play
      PFN_xrEnumerateColorSpacesFB xrEnumerateColorSpacesFB;
      OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrEnumerateColorSpacesFB", (PFN_xrVoidFunction*)&xrEnumerateColorSpacesFB), "Failed to get xrEnumerateColorSpacesFB.");
      PFN_xrSetColorSpaceFB xrSetColorSpaceFB;
      OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrSetColorSpaceFB", (PFN_xrVoidFunction*)&xrSetColorSpaceFB), "Failed to get xrSetColorSpaceFB.");
      uint32_t colorSpaceCount;
      xrEnumerateColorSpacesFB(m_session, 0, &colorSpaceCount, nullptr);
      XrColorSpaceFB* colorSpaces = new XrColorSpaceFB[colorSpaceCount];
      xrEnumerateColorSpacesFB(m_session, colorSpaceCount, &colorSpaceCount, colorSpaces);
      for (uint32_t i = 0; i < colorSpaceCount; i++)
      {
         if (colorSpaces[i] == XR_COLOR_SPACE_REC709_FB)
         {
            xrSetColorSpaceFB(m_session, XR_COLOR_SPACE_REC709_FB);
            break;
         }
      }
   }

   // Gets the View Configuration Types. The first call gets the count of the array that will be returned. The next call fills out the array.
   uint32_t viewConfigurationCount = 0;
   OPENXR_CHECK(xrEnumerateViewConfigurations(m_xrInstance, m_systemID, 0, &viewConfigurationCount, nullptr), "Failed to enumerate View Configurations.");
   m_viewConfigurations.resize(viewConfigurationCount);
   OPENXR_CHECK(xrEnumerateViewConfigurations(m_xrInstance, m_systemID, viewConfigurationCount, &viewConfigurationCount, m_viewConfigurations.data()), "Failed to enumerate View Configurations.");

   // Pick the first application supported View Configuration Type con supported by the hardware.
   for (const XrViewConfigurationType& viewConfiguration : m_applicationViewConfigurations)
   {
      if (std::ranges::find(m_viewConfigurations.begin(), m_viewConfigurations.end(), viewConfiguration) != m_viewConfigurations.end())
      {
         m_viewConfiguration = viewConfiguration;
         break;
      }
   }
   if (m_viewConfiguration == XR_VIEW_CONFIGURATION_TYPE_MAX_ENUM)
   {
      PLOGE << "Failed to find a view configuration type. Defaulting to XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO.";
      m_viewConfiguration = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
   }

   // Gets the View Configuration Views. The first call gets the count of the array that will be returned. The next call fills out the array.
   uint32_t viewConfigurationViewCount = 0;
   OPENXR_CHECK(xrEnumerateViewConfigurationViews(m_xrInstance, m_systemID, m_viewConfiguration, 0, &viewConfigurationViewCount, nullptr), "Failed to enumerate ViewConfiguration Views.");
   m_viewConfigurationViews.resize(viewConfigurationViewCount, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
   OPENXR_CHECK(xrEnumerateViewConfigurationViews(m_xrInstance, m_systemID, m_viewConfiguration, viewConfigurationViewCount, &viewConfigurationViewCount, m_viewConfigurationViews.data()), "Failed to enumerate ViewConfiguration Views.");

   // Retrieves the available blend modes. The first call gets the count of the array that will be returned. The next call fills out the array.
   uint32_t environmentBlendModeCount = 0;
   OPENXR_CHECK(xrEnumerateEnvironmentBlendModes(m_xrInstance, m_systemID, m_viewConfiguration, 0, &environmentBlendModeCount, nullptr), "Failed to enumerate EnvironmentBlend Modes.");
   m_environmentBlendModes.resize(environmentBlendModeCount);
   OPENXR_CHECK(xrEnumerateEnvironmentBlendModes(m_xrInstance, m_systemID, m_viewConfiguration, environmentBlendModeCount, &environmentBlendModeCount, m_environmentBlendModes.data()), "Failed to enumerate EnvironmentBlend Modes.");
   #ifdef DEBUG
      for (const auto environmentBlendMode : m_environmentBlendModes)
      {
         static const char* blendModeNames[] = { "Opaque", "Additive", "Alpha" };
         PLOGD << "OpenXR supported blend mode: " << (1 <= environmentBlendMode && environmentBlendMode < 4 ? blendModeNames[environmentBlendMode - 1] : std::to_string(environmentBlendMode).c_str());
      }
   #endif
   // Pick the first application supported blend mode supported by the hardware.
   for (const XrEnvironmentBlendMode& environmentBlendMode : m_applicationEnvironmentBlendModes)
   {
      if (std::ranges::find(m_environmentBlendModes.begin(), m_environmentBlendModes.end(), environmentBlendMode) != m_environmentBlendModes.end())
      {
         m_environmentBlendMode = environmentBlendMode;
         break;
      }
   }
   if (m_environmentBlendMode == XR_ENVIRONMENT_BLEND_MODE_MAX_ENUM)
   {
      PLOGE << "Failed to find a compatible blend mode. Defaulting to XR_ENVIRONMENT_BLEND_MODE_OPAQUE.";
      m_environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
   }

   // Since we are using texture array rendering, we need target to be stereo views with the same setup
   assert(m_viewConfigurationViews.size() == 2);
   assert(m_viewConfigurationViews[0].recommendedImageRectWidth == m_viewConfigurationViews[1].recommendedImageRectWidth);
   assert(m_viewConfigurationViews[0].recommendedImageRectHeight == m_viewConfigurationViews[1].recommendedImageRectHeight);
   assert(m_viewConfigurationViews[0].recommendedSwapchainSampleCount == m_viewConfigurationViews[1].recommendedSwapchainSampleCount);

   // Let the user choose the down/super sampling
   const float resFactor = g_pplayer ? g_pplayer->m_ptable->m_settings.GetPlayerVR_ResFactor() : -1.f;
   if (resFactor <= 0.1f || resFactor > 10.f)
   {
      m_eyeWidth = m_viewConfigurationViews[0].recommendedImageRectWidth;
      m_eyeHeight = m_viewConfigurationViews[0].recommendedImageRectHeight;
   }
   else
   {
      m_eyeWidth = static_cast<unsigned int>((float)m_viewConfigurationViews[0].maxImageRectWidth * resFactor);
      m_eyeHeight = static_cast<unsigned int>((float)m_viewConfigurationViews[0].maxImageRectHeight * resFactor);
   }

   // Limit to OpenXR declared limits
   const uint32_t maxWidth = std::min(m_viewConfigurationViews[0].maxImageRectWidth, m_systemProperties.graphicsProperties.maxSwapchainImageWidth);
   const uint32_t maxHeight = std::min(m_viewConfigurationViews[0].maxImageRectHeight, m_systemProperties.graphicsProperties.maxSwapchainImageHeight);
   if (m_eyeWidth == 0 || m_eyeHeight == 0 || m_eyeWidth > maxWidth || m_eyeHeight > maxHeight)
   {
      PLOGI << "Requested resolution exceeds OpenXR swapchain limits, defaulting to headset recommended resolution";
      m_eyeWidth = m_viewConfigurationViews[0].recommendedImageRectWidth;
      m_eyeHeight = m_viewConfigurationViews[0].recommendedImageRectHeight;
   }

   // Limit to a resolution, under the maximum texture size supported by the GPU
   // (only if BGFX is already initialized: on Vulkan, this is called before BGFX init and caps are still zeroed)
   const bgfx::Caps* caps = bgfx::getCaps();
   if (caps->limits.maxTextureSize > 0
      && ((static_cast<uint32_t>(m_eyeWidth) >= caps->limits.maxTextureSize) || (static_cast<uint32_t>(m_eyeHeight) >= caps->limits.maxTextureSize)))
   {
      PLOGI << "Requested resolution exceed the GPU capability, defaulting to headset recommended resolution";
      m_eyeWidth = std::min(m_viewConfigurationViews[0].recommendedImageRectWidth, caps->limits.maxTextureSize);
      m_eyeHeight = std::min(m_viewConfigurationViews[0].recommendedImageRectHeight, caps->limits.maxTextureSize);
   }

   PLOGI << "Headset recommended resolution: " << m_viewConfigurationViews[0].recommendedImageRectWidth << 'x' << m_viewConfigurationViews[0].recommendedImageRectHeight;
   PLOGI << "Headset maximum resolution: " << m_viewConfigurationViews[0].maxImageRectWidth << 'x' << m_viewConfigurationViews[0].maxImageRectHeight;
   PLOGI << "Selected resolution: " << m_eyeWidth << 'x' << m_eyeHeight;

   // Create graphics backend early so GetGraphicContext() can provide Vulkan handles to BGFX
   #if BX_PLATFORM_WINDOWS || BX_PLATFORM_ANDROID
   if (m_rendererType == bgfx::RendererType::Vulkan)
   {
      PLOGI << "Creating Vulkan backend for OpenXR (before BGFX initialization)";
      m_backend = std::make_unique<XRVulkanBackend>(m_xrInstance, m_systemID);
   }
   #endif
   #if BX_PLATFORM_WINDOWS
   if (m_rendererType == bgfx::RendererType::Direct3D11)
   {
      PLOGI << "Creating DX11 backend for OpenXR (before BGFX initialization)";
      m_backend = std::make_unique<XRD3D11Backend>(m_xrInstance, m_systemID);
   }
   if (m_rendererType == bgfx::RendererType::Direct3D12)
   {
      PLOGI << "Creating DX12 backend for OpenXR (before BGFX initialization)";
      m_backend = std::make_unique<XRD3D12Backend>(m_xrInstance, m_systemID);
   }
   #endif

   assert(m_backend != nullptr);
}

#ifdef __ANDROID__
// Kept between tables: the answer of the user does not change while playing
static std::atomic<bool> s_roomDepthAllowed = false;
#endif

void VRDevice::SetRealOcclusionEnabled(bool enable)
{
   m_realOcclusionEnabled = enable && m_environmentDepthSupported;
   #ifdef __ANDROID__
   // Shows a dialog of the headset, unless the user already accepted
   if (m_realOcclusionEnabled && !s_roomDepthAllowed)
      SDL_RequestAndroidPermission("com.oculus.permission.USE_SCENE",
         [](void*, const char*, bool granted)
         {
            PLOGI << "Permission to use the depth of the room: " << (granted ? "granted" : "denied");
            s_roomDepthAllowed = granted;
         },
         nullptr);
   #endif
}

bool VRDevice::SetupPassthroughShader(Shader* const shader) const
{
   #if defined(__ANDROID__) && defined(XR_USE_GRAPHICS_API_VULKAN)
   if (m_rendererType != bgfx::RendererType::Vulkan || !m_passthroughAvailable)
      return false;
   if (m_environmentDepth && m_environmentDepth->IsAvailable())
   {
      const vec4& params = m_environmentDepth->GetParams();
      shader->SetVector(ShaderUniform::w_h_height, params.x, params.y, params.z, params.w);
      shader->SetMatrix(ShaderUniform::matProjInv, m_environmentDepth->GetClipToRoom(), 2);
      shader->SetTexture(ShaderUniform::tex_ao_dither, m_environmentDepth->GetSampler(), SamplerFilter::SF_NONE, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
      shader->SetTechnique(ShaderTechnique::vr_passthrough_occlusion);
   }
   else
      shader->SetTechnique(ShaderTechnique::vr_passthrough_mr);
   return true;
   #else
   return false;
   #endif
}

bool VRDevice::SetPassthroughEnabled(bool enable)
{
   if (!m_passthroughAvailable)
      return false;
   m_passthroughEnabled = enable;
   return true;
}

void VRDevice::DestroyPassthroughLayer()
{
   if (m_passthroughLayer == XR_NULL_HANDLE)
      return;
   PFN_xrPassthroughLayerPauseFB xrPassthroughLayerPauseFB = nullptr;
   PFN_xrDestroyPassthroughLayerFB xrDestroyPassthroughLayerFB = nullptr;
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrPassthroughLayerPauseFB", (PFN_xrVoidFunction*)&xrPassthroughLayerPauseFB), "Failed to get xrPassthroughLayerPauseFB.");
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrDestroyPassthroughLayerFB", (PFN_xrVoidFunction*)&xrDestroyPassthroughLayerFB), "Failed to get xrDestroyPassthroughLayerFB.");
   if (xrPassthroughLayerPauseFB)
      xrPassthroughLayerPauseFB(m_passthroughLayer);
   if (xrDestroyPassthroughLayerFB)
      OPENXR_CHECK(xrDestroyPassthroughLayerFB(m_passthroughLayer), "Failed to destroy passthrough layer.");
   m_passthroughLayer = XR_NULL_HANDLE;
}

void VRDevice::DestroyPassthrough()
{
   if (m_passthrough == XR_NULL_HANDLE)
      return;
   PFN_xrPassthroughPauseFB xrPassthroughPauseFB = nullptr;
   PFN_xrDestroyPassthroughFB xrDestroyPassthroughFB = nullptr;
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrPassthroughPauseFB", (PFN_xrVoidFunction*)&xrPassthroughPauseFB), "Failed to get xrPassthroughPauseFB.");
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrDestroyPassthroughFB", (PFN_xrVoidFunction*)&xrDestroyPassthroughFB), "Failed to get xrDestroyPassthroughFB.");
   if (xrPassthroughPauseFB)
      xrPassthroughPauseFB(m_passthrough);
   if (xrDestroyPassthroughFB)
      OPENXR_CHECK(xrDestroyPassthroughFB(m_passthrough), "Failed to destroy passthrough.");
   m_passthrough = XR_NULL_HANDLE;
}

// Start and stop passthrough as requested. This is done between 2 frames by the render thread, which submits the passthrough layer.
//
// The Quest holds the CPU/GPU at levels 3/2 (instead of 4/4) as long as the passthrough feature exists, even if it is paused without any layer,
// and does not raise them back by itself (measured on SoundStage VR). So passthrough is fully shut down when leaving mixed reality: layer first,
// then the feature one second later (doing it with the layer still alive could hang after a few switches), then the levels are requested again.
void VRDevice::UpdatePassthrough()
{
   const uint32_t now = msec();
   #if defined(__ANDROID__) && defined(XR_USE_GRAPHICS_API_VULKAN)
   const bool useRoomDepth = m_passthroughEnabled && m_realOcclusionEnabled && s_roomDepthAllowed && m_passthroughLayer != XR_NULL_HANDLE;
   if (useRoomDepth && m_environmentDepth == nullptr)
      m_environmentDepth = std::make_unique<XREnvironmentDepth>(m_xrInstance, m_session);
   if (m_environmentDepth)
      m_environmentDepth->Update(useRoomDepth, now);
   if (!useRoomDepth)
      m_floorProbe = nullptr;
   else if (m_floorProbe == nullptr && m_floorKnown && m_raycastExtensionSupported)
   {
      m_floorProbe = std::make_unique<XRFloorProbe>(m_xrInstance, m_session);
      m_floorProbeRequested = true;
   }
   #endif
   if (m_passthroughEnabled)
   {
      if (m_passthroughLayer != XR_NULL_HANDLE)
         return;
      XrResult result = XR_SUCCESS;
      if (m_passthrough == XR_NULL_HANDLE)
      {
         PFN_xrCreatePassthroughFB xrCreatePassthroughFB = nullptr;
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrCreatePassthroughFB", (PFN_xrVoidFunction*)&xrCreatePassthroughFB), "Failed to get xrCreatePassthroughFB.");
         XrPassthroughCreateInfoFB passthroughCI { XR_TYPE_PASSTHROUGH_CREATE_INFO_FB };
         passthroughCI.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
         result = xrCreatePassthroughFB ? xrCreatePassthroughFB(m_session, &passthroughCI, &m_passthrough) : XR_ERROR_FUNCTION_UNSUPPORTED;
      }
      if (XR_SUCCEEDED(result))
      {
         PFN_xrCreatePassthroughLayerFB xrCreatePassthroughLayerFB = nullptr;
         OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrCreatePassthroughLayerFB", (PFN_xrVoidFunction*)&xrCreatePassthroughLayerFB), "Failed to get xrCreatePassthroughLayerFB.");
         XrPassthroughLayerCreateInfoFB passthroughLayerCI { XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB };
         passthroughLayerCI.passthrough = m_passthrough;
         passthroughLayerCI.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
         passthroughLayerCI.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
         result = xrCreatePassthroughLayerFB ? xrCreatePassthroughLayerFB(m_session, &passthroughLayerCI, &m_passthroughLayer) : XR_ERROR_FUNCTION_UNSUPPORTED;
      }
      if (XR_FAILED(result))
      {
         PLOGE << "Failed to start passthrough (result: " << result << ')';
         m_passthroughLayer = XR_NULL_HANDLE;
         DestroyPassthrough();
         m_passthroughAvailable = false;
         m_passthroughEnabled = false;
         return;
      }
      m_nPerformanceRequests = 0;
      PLOGI << "Passthrough started";
   }
   else if (m_passthroughLayer != XR_NULL_HANDLE)
   {
      DestroyPassthroughLayer();
      m_passthroughShutdownTime = now + 1000;
      PLOGI << "Passthrough layer removed";
   }
   else if (m_passthrough != XR_NULL_HANDLE && static_cast<int32_t>(now - m_passthroughShutdownTime) >= 0)
   {
      DestroyPassthrough();
      m_performanceRequestTime = now + 500;
      m_nPerformanceRequests = 2;
      PLOGI << "Passthrough shut down";
   }
   else if (m_nPerformanceRequests > 0 && static_cast<int32_t>(now - m_performanceRequestTime) >= 0)
   {
      RequestPerformanceLevels();
      m_performanceRequestTime = now + 1500;
      m_nPerformanceRequests--;
   }
}

void VRDevice::RequestPerformanceLevels()
{
   if (!m_performanceSettingsExtensionSupported || !m_sessionRunning)
      return;
   PFN_xrPerfSettingsSetPerformanceLevelEXT xrPerfSettingsSetPerformanceLevelEXT = nullptr;
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrPerfSettingsSetPerformanceLevelEXT", (PFN_xrVoidFunction*)&xrPerfSettingsSetPerformanceLevelEXT), "Failed to get xrPerfSettingsSetPerformanceLevelEXT.");
   if (xrPerfSettingsSetPerformanceLevelEXT == nullptr)
      return;
   const XrResult cpu = xrPerfSettingsSetPerformanceLevelEXT(m_session, XR_PERF_SETTINGS_DOMAIN_CPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
   const XrResult gpu = xrPerfSettingsSetPerformanceLevelEXT(m_session, XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT);
   PLOGI << "Requested high CPU/GPU levels (results: " << cpu << ", " << gpu << ')';
}

// Last resolution and refresh rate selected, to start the next table from them
static float s_autoResolutionScale = 0.8f;
static float s_autoRefreshRate = 72.f;

void VRDevice::SetDisplayRefreshRateMode(int mode)
{
   m_displayRefreshRateMode = mode;
   m_displayRefreshRateDirty = true; // Applied by the render thread
}

void VRDevice::LogDisplayRefreshRates() const
{
   PFN_xrEnumerateDisplayRefreshRatesFB xrEnumerateDisplayRefreshRatesFB = nullptr;
   if (!m_displayRefreshRateExtensionSupported
      || xrGetInstanceProcAddr(m_xrInstance, "xrEnumerateDisplayRefreshRatesFB", (PFN_xrVoidFunction*)&xrEnumerateDisplayRefreshRatesFB) != XR_SUCCESS || xrEnumerateDisplayRefreshRatesFB == nullptr)
      return;
   uint32_t count = 0;
   if (xrEnumerateDisplayRefreshRatesFB(m_session, 0, &count, nullptr) != XR_SUCCESS || count == 0)
      return;
   vector<float> rates(count);
   if (xrEnumerateDisplayRefreshRatesFB(m_session, count, &count, rates.data()) != XR_SUCCESS)
      return;
   string list;
   for (const float rate : rates)
      list += std::format(" {:.0f}", rate);
   PLOGI << "Refresh rates offered by the headset:" << list;
}

void VRDevice::ApplyDisplayRefreshRate()
{
   if (!m_displayRefreshRateExtensionSupported)
      return;
   const float rates[] = { 0.f, 72.f, 80.f, 90.f, 120.f, s_autoRefreshRate };
   const float requested = rates[clamp(m_displayRefreshRateMode, 0, static_cast<int>(std::size(rates)) - 1)];
   float rate = 0.f;
   if (m_xrGetDisplayRefreshRateFB(m_session, &rate) == XR_SUCCESS && rate > 0.f && g_pplayer && g_pplayer->m_playfieldWnd)
      g_pplayer->m_playfieldWnd->SetRefreshRate(rate);
   if (requested > 0.f && requested != rate)
   {
      const XrResult result = m_xrRequestDisplayRefreshRateFB(m_session, requested);
      if (result != XR_SUCCESS)
         PLOGW << "Headset refused refresh rate " << requested << " Hz (result: " << result << ')';
   }
}

void VRDevice::CreateSession()
{
   assert(m_xrInstance != XR_NULL_HANDLE);
   assert(m_systemID != XR_NULL_SYSTEM_ID);
   assert(m_session == XR_NULL_HANDLE);
   assert(m_backend != nullptr);

   m_visibilityMaskDirty = true;

   // Evaluate scene size to be able to define a good far plane
   // Adjust near/far plane for each projected bounding box
   vector<Vertex3Ds> bounds;
   bounds.reserve(16);
   Vertex3Ds sceneMin(FLT_MAX, FLT_MAX, FLT_MAX);
   Vertex3Ds sceneMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
   for (IEditable* editable : g_pplayer->m_ptable->GetParts())
   {
      bool prevVisibility;
      Primitive* prim = editable->GetItemType() == ItemTypeEnum::eItemPrimitive ? static_cast<Primitive*>(editable) : nullptr;
      if (prim)
      {
         prevVisibility = prim->m_d.m_visible;
         prim->m_d.m_visible = true;
      }
      editable->GetBoundingVertices(bounds, nullptr);
      if (prim)
         prim->m_d.m_visible = prevVisibility;
      for (const auto& v : bounds)
      {
         sceneMin.x = min(sceneMin.x, v.x);
         sceneMin.y = min(sceneMin.y, v.y);
         sceneMin.z = min(sceneMin.z, v.z);
         sceneMax.x = max(sceneMax.x, v.x);
         sceneMax.y = max(sceneMax.y, v.y);
         sceneMax.z = max(sceneMax.z, v.z);
      }
      bounds.clear();
   }
   m_sceneSize = (sceneMax - sceneMin).Length();

   // Create an XrSessionCreateInfo structure.
   XrSessionCreateInfo sessionCI { XR_TYPE_SESSION_CREATE_INFO };
   sessionCI.next = m_backend->GetGraphicsBinding();
   sessionCI.createFlags = 0;
   sessionCI.systemId = m_systemID;
   OPENXR_CHECK(xrCreateSession(m_xrInstance, &sessionCI, &m_session), "Failed to create Session.");
   assert(m_session);

   // Passthrough (Meta Quest MR feature) only exists while mixed reality is on, see UpdatePassthrough
   m_passthroughAvailable = m_passthroughExtensionSupported && g_pplayer;
   const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
   const bool wantPassthrough = activeRoom.has_value()
      ? activeRoom->IsMixedReality()
      : g_pplayer->m_ptable->m_settings.GetPlayerVR_UsePassthroughColor();
   m_passthroughEnabled = m_passthroughAvailable && wantPassthrough;
   SetRealOcclusionEnabled(m_passthroughEnabled && g_pplayer->m_ptable->m_settings.GetPlayerVR_RealOcclusion());

   // Fill out an XrReferenceSpaceCreateInfo structure and create a reference XrSpace, specifying an identity pose as the origin and a stage space, defaulting to a local space.
   uint32_t referenceSpaceCount;
   xrEnumerateReferenceSpaces(m_session, 0, &referenceSpaceCount, nullptr);
   XrReferenceSpaceType* referenceSpaces = new XrReferenceSpaceType[referenceSpaceCount];
   xrEnumerateReferenceSpaces(m_session, referenceSpaceCount, &referenceSpaceCount, referenceSpaces);
   XrReferenceSpaceCreateInfo referenceSpaceCI { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
   for (uint32_t i = 0; i < referenceSpaceCount; i++)
      if (referenceSpaces[i] == XR_REFERENCE_SPACE_TYPE_STAGE)
         referenceSpaceCI.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
      else if ((referenceSpaces[i] == XR_REFERENCE_SPACE_TYPE_LOCAL) && (referenceSpaceCI.referenceSpaceType != XR_REFERENCE_SPACE_TYPE_STAGE))
         referenceSpaceCI.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
   referenceSpaceCI.poseInReferenceSpace = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
   OPENXR_CHECK(xrCreateReferenceSpace(m_session, &referenceSpaceCI, &m_referenceSpace), "Failed to create ReferenceSpace.");
   delete[] referenceSpaces;
   m_floorKnown = referenceSpaceCI.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE;

   // Get the supported swapchain formats as an array of int64_t and ordered by runtime preference.
   uint32_t formatCount = 0;
   OPENXR_CHECK(xrEnumerateSwapchainFormats(m_session, 0, &formatCount, nullptr), "Failed to enumerate Swapchain Formats");
   std::vector<int64_t> formats(formatCount);
   OPENXR_CHECK(xrEnumerateSwapchainFormats(m_session, formatCount, &formatCount, formats.data()), "Failed to enumerate Swapchain Formats");
   if (m_backend->SelectDepthSwapchainFormat(formats) == 0)
   {
      PLOGE << "Failed to find depth format for Swapchain." ;
      assert(false);
   }

   for (int i = 0; i < 2; i++)
   {
      SwapchainInfo& swapchain = i == 0 ? m_colorSwapchainInfo : m_depthSwapchainInfo;
      swapchain.backendFormat = i == 0 ? m_backend->SelectColorSwapchainFormat(formats) : m_backend->SelectDepthSwapchainFormat(formats);
      swapchain.width = m_eyeWidth;
      swapchain.height = m_eyeHeight;
      swapchain.arraySize = static_cast<uint32_t>(m_viewConfigurationViews.size());

      XrSwapchainCreateInfo swapchainCreateInfo { XR_TYPE_SWAPCHAIN_CREATE_INFO };
      swapchainCreateInfo.arraySize = swapchain.arraySize;
      swapchainCreateInfo.format = swapchain.backendFormat;
      swapchainCreateInfo.width = swapchain.width;
      swapchainCreateInfo.height = swapchain.height;
      swapchainCreateInfo.mipCount = 1;
      swapchainCreateInfo.faceCount = 1;
      swapchainCreateInfo.sampleCount = m_viewConfigurationViews[0].recommendedSwapchainSampleCount;
      swapchainCreateInfo.createFlags = 0;
      swapchainCreateInfo.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT
         | (i == 0 ? (XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT) : (XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT));
      OPENXR_CHECK(xrCreateSwapchain(m_session, &swapchainCreateInfo, &swapchain.swapchain), "Failed to create Swapchain");

      uint32_t swapchainImageCount;
      OPENXR_CHECK(xrEnumerateSwapchainImages(swapchain.swapchain, 0, &swapchainImageCount, nullptr), "Failed to enumerate Swapchain Images.");
      XrSwapchainImageBaseHeader* swapchainImages = m_backend->AllocateSwapchainImageData(swapchain.swapchain, i == 0 ? SwapchainType::COLOR : SwapchainType::DEPTH, swapchainImageCount);
      OPENXR_CHECK(xrEnumerateSwapchainImages(swapchain.swapchain, swapchainImageCount, &swapchainImageCount, swapchainImages), "Failed to enumerate Swapchain Images.");
      m_backend->CreateImageViews(swapchain);
   }
   m_swapchainRenderTargets.resize(m_colorSwapchainInfo.imageViews.size() * m_depthSwapchainInfo.imageViews.size());

   auto inputHandler = std::make_unique<XRInputHandler>(g_pplayer->m_pininput, m_xrInstance, m_session);
   XrAction leftPoseAction = inputHandler->GetAction("/user/hand/left/input/grip/pose");
   if (leftPoseAction != XR_NULL_HANDLE)
   {
      XrActionSpaceCreateInfo actionSpaceInfo { XR_TYPE_ACTION_SPACE_CREATE_INFO };
      actionSpaceInfo.action = leftPoseAction;
      actionSpaceInfo.poseInActionSpace = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
      OPENXR_CHECK(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_leftControllerSpace), "Failed to create Left Controller Action Space.");
   }
   XrAction rightPoseAction = inputHandler->GetAction("/user/hand/right/input/grip/pose");
   if (rightPoseAction != XR_NULL_HANDLE)
   {
      XrActionSpaceCreateInfo actionSpaceInfo { XR_TYPE_ACTION_SPACE_CREATE_INFO };
      actionSpaceInfo.action = rightPoseAction;
      actionSpaceInfo.poseInActionSpace = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
      OPENXR_CHECK(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_rightControllerSpace), "Failed to create Right Controller Action Space.");
   }
   XrAction leftAimAction = inputHandler->GetAction("/user/hand/left/input/aim/pose");
   if (leftAimAction != XR_NULL_HANDLE)
   {
      XrActionSpaceCreateInfo actionSpaceInfo { XR_TYPE_ACTION_SPACE_CREATE_INFO };
      actionSpaceInfo.action = leftAimAction;
      actionSpaceInfo.poseInActionSpace = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
      OPENXR_CHECK(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_leftAimSpace), "Failed to create Left Aim Action Space.");
   }
   XrAction rightAimAction = inputHandler->GetAction("/user/hand/right/input/aim/pose");
   if (rightAimAction != XR_NULL_HANDLE)
   {
      XrActionSpaceCreateInfo actionSpaceInfo { XR_TYPE_ACTION_SPACE_CREATE_INFO };
      actionSpaceInfo.action = rightAimAction;
      actionSpaceInfo.poseInActionSpace = { { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
      OPENXR_CHECK(xrCreateActionSpace(m_session, &actionSpaceInfo, &m_rightAimSpace), "Failed to create Right Aim Action Space.");
   }
   m_xrInputHandler = inputHandler.get();
   m_xrInputHandler->SetSessionActive(m_sessionRunning && m_sessionState == XR_SESSION_STATE_FOCUSED);
   g_pplayer->m_pininput.AddInputHandler(std::move(inputHandler));
}

void VRDevice::DetachInput(InputManager& pininput)
{
   m_viewAdjustMode = ViewAdjustMode::None;
   m_grabEnabled = false;
   if (m_xrInputHandler && !m_detachedInputHandler)
   {
      m_xrInputHandler->DetachInputManager();
      m_detachedInputHandler = pininput.RemoveInputHandler(m_xrInputHandler);
   }
}

void VRDevice::AttachInput(InputManager& pininput)
{
   if (m_xrInputHandler && m_detachedInputHandler)
   {
      m_xrInputHandler->RegisterWithInputManager(pininput);
      pininput.AddInputHandler(std::move(m_detachedInputHandler));
   }
}

void VRDevice::OnTableSwitched(const PinTable* const table)
{
   if (table == nullptr)
      return;
   Vertex3Ds sceneMin(FLT_MAX, FLT_MAX, FLT_MAX);
   Vertex3Ds sceneMax(-FLT_MAX, -FLT_MAX, -FLT_MAX);
   vector<Vertex3Ds> bounds;
   for (IEditable* editable : table->GetParts())
   {
      if (editable->GetPartGroup() && editable->GetPartGroup()->GetReferenceSpace() != PartGroupData::SpaceReference::SR_PLAYFIELD)
         continue;
      Primitive* prim = editable->GetItemType() == eItemPrimitive ? static_cast<Primitive*>(editable) : nullptr;
      bool prevVisibility = false;
      if (prim)
      {
         prevVisibility = prim->m_d.m_visible;
         prim->m_d.m_visible = true;
      }
      editable->GetBoundingVertices(bounds, nullptr);
      if (prim)
         prim->m_d.m_visible = prevVisibility;
      for (const auto& v : bounds)
      {
         sceneMin.x = min(sceneMin.x, v.x);
         sceneMin.y = min(sceneMin.y, v.y);
         sceneMin.z = min(sceneMin.z, v.z);
         sceneMax.x = max(sceneMax.x, v.x);
         sceneMax.y = max(sceneMax.y, v.y);
         sceneMax.z = max(sceneMax.z, v.z);
      }
      bounds.clear();
   }
   m_sceneSize = (sceneMax - sceneMin).Length();
   const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
   const bool wantPassthrough = activeRoom.has_value()
      ? activeRoom->IsMixedReality()
      : table->m_settings.GetPlayerVR_UsePassthroughColor();
   m_passthroughEnabled = m_passthroughAvailable && wantPassthrough;
   SetRealOcclusionEnabled(m_passthroughEnabled && table->m_settings.GetPlayerVR_RealOcclusion());
   m_viewAdjustMode = ViewAdjustMode::None;
   m_grabEnabled = false;
   // In any Holodeck (Virtual Arcade or Mixed Reality), keep the player out of Play Mode after activating a machine until they press X to play
   m_walkModeOverride = activeRoom.has_value();
   m_feetHeight = 0.f;
   m_feetMeasureDelay = 60;
   m_slope = 0.f;
   m_worldDirty = true;
}

void VRDevice::ReleaseSession()
{
   assert(m_session);
   VPX::VRSpatialAudio::Disable();

   if (m_xrInputHandler)
   {
      if (m_detachedInputHandler)
         m_detachedInputHandler.reset();
      else if (g_pplayer)
         g_pplayer->m_pininput.RemoveInputHandler(m_xrInputHandler);
      m_xrInputHandler = nullptr;
   }

   // Destroy the swapchian render targets, and color/depth image views
   m_lastProjectionViews.clear();
   m_swapchainRenderTargets.clear();
   #ifdef XR_USE_GRAPHICS_API_VULKAN
   if (m_environmentDepth)
      m_environmentDepth->ReleaseTextures();
   #endif
   for (const auto& imageView : m_colorSwapchainInfo.imageViews)
      bgfx::destroy(imageView);
   for (const auto& imageView : m_depthSwapchainInfo.imageViews)
      bgfx::destroy(imageView);

   // Free the Swapchain Image Data.
   if (m_colorSwapchainInfo.swapchain)
      m_backend->FreeSwapchainImageData(m_colorSwapchainInfo.swapchain);
   if (m_depthSwapchainInfo.swapchain)
      m_backend->FreeSwapchainImageData(m_depthSwapchainInfo.swapchain);

   // Destroy the swapchains.
   if (m_colorSwapchainInfo.swapchain)
      OPENXR_CHECK(xrDestroySwapchain(m_colorSwapchainInfo.swapchain), "Failed to destroy Color Swapchain");
   if (m_depthSwapchainInfo.swapchain)
      OPENXR_CHECK(xrDestroySwapchain(m_depthSwapchainInfo.swapchain), "Failed to destroy Depth Swapchain");

   DiscardVisibilityMask();
}

void VRDevice::PollEvents()
{
   assert(m_session);

   // Poll OpenXR for a new event.
   XrEventDataBuffer eventData { XR_TYPE_EVENT_DATA_BUFFER };
   auto XrPollEvents = [&]() -> bool
   {
      eventData = { XR_TYPE_EVENT_DATA_BUFFER };
      return xrPollEvent(m_xrInstance, &eventData) == XR_SUCCESS;
   };

   while (XrPollEvents())
   {
      switch (eventData.type)
      {
      // Log the number of lost events from the runtime.
      case XR_TYPE_EVENT_DATA_EVENTS_LOST:
      {
         XrEventDataEventsLost* eventsLost = reinterpret_cast<XrEventDataEventsLost*>(&eventData);
         PLOGI << "OPENXR: Events Lost: " << eventsLost->lostEventCount;
         break;
      }
      // Log that an instance loss is pending and shutdown the application.
      case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
      {
         XrEventDataInstanceLossPending* instanceLossPending = reinterpret_cast<XrEventDataInstanceLossPending*>(&eventData);
         PLOGI << "OPENXR: Instance Loss Pending at: " << instanceLossPending->lossTime;
         m_sessionRunning = false;
         m_applicationRunning = false;
         break;
      }
      // Log that the interaction profile has changed.
      case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
      {
         XrEventDataInteractionProfileChanged* interactionProfileChanged = reinterpret_cast<XrEventDataInteractionProfileChanged*>(&eventData);
         PLOGI << "OPENXR: Interaction Profile changed for Session: " << interactionProfileChanged->session;
         if (interactionProfileChanged->session != m_session)
         {
            PLOGI << "XrEventDataInteractionProfileChanged for unknown Session";
            break;
         }
         break;
      }
      // Log that there's a reference space change pending.
      case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
      {
         XrEventDataReferenceSpaceChangePending* referenceSpaceChangePending = reinterpret_cast<XrEventDataReferenceSpaceChangePending*>(&eventData);
         PLOGI << "OPENXR: Reference Space Change pending for Session: " << referenceSpaceChangePending->session;
         if (referenceSpaceChangePending->session != m_session)
         {
            PLOGI << "XrEventDataReferenceSpaceChangePending for unknown Session";
            break;
         }
         // The headset may have adjusted its floor
         m_floorProbeRequested = true;
         if (m_floorProbe == nullptr && m_floorHeight != 0.f)
         {
            m_floorHeight = 0.f;
            m_worldDirty = true;
         }
         break;
      }
      case XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB:
      {
         const XrEventDataDisplayRefreshRateChangedFB* refreshRateChanged = reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB*>(&eventData);
         PLOGI << "OPENXR: Headset refresh rate changed from " << refreshRateChanged->fromDisplayRefreshRate << " Hz to " << refreshRateChanged->toDisplayRefreshRate << " Hz";
         if (g_pplayer && g_pplayer->m_playfieldWnd)
            g_pplayer->m_playfieldWnd->SetRefreshRate(refreshRateChanged->toDisplayRefreshRate);
         break;
      }
      // Session State changes:
      case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
      {
         XrEventDataSessionStateChanged* sessionStateChanged = reinterpret_cast<XrEventDataSessionStateChanged*>(&eventData);
         if (sessionStateChanged->session != m_session)
         {
            PLOGI << "XrEventDataSessionStateChanged for unknown Session";
            break;
         }

         if (sessionStateChanged->state == XR_SESSION_STATE_READY)
         {
            // SessionState is ready. Begin the XrSession using the XrViewConfigurationType.
            XrSessionBeginInfo sessionBeginInfo { XR_TYPE_SESSION_BEGIN_INFO };
            sessionBeginInfo.primaryViewConfigurationType = m_viewConfiguration;
            OPENXR_CHECK(xrBeginSession(m_session, &sessionBeginInfo), "Failed to begin Session.");
            m_sessionRunning = true;
            ApplyDisplayRefreshRate();
            RequestPerformanceLevels();
            EnablePerformanceMetrics();
            LogDisplayRefreshRates();
         }
         if (sessionStateChanged->state == XR_SESSION_STATE_STOPPING)
         {
            // Stop XRInputHandler from calling xrSyncActions/haptics concurrently with xrEndSession
            if (m_xrInputHandler)
               m_xrInputHandler->SetSessionActive(false);
            // SessionState is stopping. End the XrSession.
            OPENXR_CHECK(xrEndSession(m_session), "Failed to end Session.");
            m_sessionRunning = false;
         }
         if (sessionStateChanged->state == XR_SESSION_STATE_EXITING)
         {
            if (m_xrInputHandler)
               m_xrInputHandler->SetSessionActive(false);
            // SessionState is exiting. Exit the application.
            m_sessionRunning = false;
            m_applicationRunning = false;
         }
         if (sessionStateChanged->state == XR_SESSION_STATE_LOSS_PENDING)
         {
            if (m_xrInputHandler)
               m_xrInputHandler->SetSessionActive(false);
            // SessionState is loss pending. Exit the application.
            // It's possible to try a reestablish an XrInstance and XrSession, but we will simply exit here.
            m_sessionRunning = false;
            m_applicationRunning = false;
         }
         // Store state for reference across the application.
         m_sessionState = sessionStateChanged->state;
         if (m_xrInputHandler)
            m_xrInputHandler->SetSessionActive(m_sessionRunning && m_sessionState == XR_SESSION_STATE_FOCUSED);
         break;
      }
      // Visibility mask changed
      case XR_TYPE_EVENT_DATA_VISIBILITY_MASK_CHANGED_KHR:
      {
         m_visibilityMaskDirty = true;
         break;
      }
      default:
      {
         break;
      }
      }
   }

   if (m_session != XR_NULL_HANDLE)
      UpdatePassthrough();
}

void VRDevice::UpdateVisibilityMask(RenderDevice* rd)
{
   assert(m_session);

   if (m_visibilityMaskExtensionSupported && m_visibilityMaskDirty)
   {
      DiscardVisibilityMask();
      uint32_t indexCount = 0, vertexCount = 0, maxVertexCount = 0;
      for (size_t view = 0; view < m_viewConfigurationViews.size(); view++)
      {
         XrVisibilityMaskKHR visibilityMask { XR_TYPE_VISIBILITY_MASK_KHR };
         xrGetVisibilityMaskKHR(m_session, m_viewConfiguration, (uint32_t)view, XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &visibilityMask);
         indexCount += visibilityMask.indexCountOutput;
         vertexCount += visibilityMask.vertexCountOutput;
         maxVertexCount = max(maxVertexCount, visibilityMask.vertexCountOutput);
      }
      if ((indexCount > 0) && (vertexCount > 0))
      {
         std::shared_ptr<IndexBuffer> indexBuffer = std::make_shared<IndexBuffer>(rd, indexCount, false, IndexBuffer::FMT_INDEX32);
         std::shared_ptr<VertexBuffer> vertexBuffer = std::make_shared<VertexBuffer>(rd, vertexCount);
         XrVector2f* const vert2d = new XrVector2f[maxVertexCount];
         uint32_t* indices;
         indexBuffer->Lock(indices);
         Vertex3D_NoTex2* vertices;
         vertexBuffer->Lock(vertices);
         uint32_t vertexOffset = 0;
         for (size_t view = 0; view < m_viewConfigurationViews.size(); view++)
         {
            XrVisibilityMaskKHR visibilityMask { XR_TYPE_VISIBILITY_MASK_KHR };
            xrGetVisibilityMaskKHR(m_session, m_viewConfiguration, (uint32_t)view, XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &visibilityMask);
            visibilityMask.indexCapacityInput = visibilityMask.indexCountOutput;
            visibilityMask.vertexCapacityInput = visibilityMask.vertexCountOutput;
            visibilityMask.vertices = vert2d;
            visibilityMask.indices = indices;
            xrGetVisibilityMaskKHR(m_session, m_viewConfiguration, (uint32_t)view, XR_VISIBILITY_MASK_TYPE_HIDDEN_TRIANGLE_MESH_KHR, &visibilityMask);
            for (uint32_t i = 0; i < visibilityMask.vertexCountOutput; i++)
            {
               vertices->x = vert2d[i].x;
               vertices->y = vert2d[i].y;
               vertices->z = -1.f;
               vertices->nx = static_cast<float>(view);
               vertices->ny = 0.f;
               vertices->nz = 0.f;
               vertices->tu = 0.f;
               vertices->tv = 0.f;
               vertices++;
            }
            #if defined(__ANDROID__) && !defined(QUEST_RELEASE)
            // Log the shape, to be able to check it
            {
               string text;
               const auto flush = [&text, view](const size_t limit)
               {
                  if (text.length() > limit)
                  {
                     PLOGI << "VIEWMASK " << view << text;
                     text.clear();
                  }
               };
               for (uint32_t i = 0; i < visibilityMask.vertexCountOutput; i++, flush(850))
                  text += std::format(" {:.4f},{:.4f}", vert2d[i].x, vert2d[i].y);
               flush(0);
               for (uint32_t i = 0; i < visibilityMask.indexCountOutput; i++, flush(850))
                  text += std::format(" #{}", indices[i]);
               flush(0);
            }
            #endif
            for (uint32_t i = 0; i < visibilityMask.indexCountOutput; i++)
            {
               (*indices) += vertexOffset;
               indices++;
            }
            vertexOffset += visibilityMask.vertexCountOutput;
         }
         indexBuffer->Unlock();
         vertexBuffer->Unlock();
         delete[] vert2d;
         m_visibilityMask = std::make_shared<MeshBuffer>("VisibilityMask"s, vertexBuffer, indexBuffer, true);
         m_visibilityMaskDirty = false;
         PLOGI << "Headset visibility mask acquired";
      }
      else
      {
         m_visibilityMask = nullptr; 
         m_visibilityMaskDirty = false;
         PLOGI << "Headset visibility mask defined to none (empty mask returned by headset)";
      }
   }
}

// Enlarge the views to avoid black borders when the head turns faster than predicted
void VRDevice::UpdateViewMargin(const XrFrameState& frameState, vector<XrView>& views)
{
   const auto locate = [this, &views](const XrTime time, VRViewMargin::Quat& orientation)
   {
      vector<XrView> located(views.size(), { XR_TYPE_VIEW });
      XrViewState viewState { XR_TYPE_VIEW_STATE };
      XrViewLocateInfo locateInfo { XR_TYPE_VIEW_LOCATE_INFO };
      locateInfo.viewConfigurationType = m_viewConfiguration;
      locateInfo.displayTime = time;
      locateInfo.space = m_referenceSpace;
      uint32_t count = 0;
      if (xrLocateViews(m_session, &locateInfo, &viewState, static_cast<uint32_t>(located.size()), &count, located.data()) != XR_SUCCESS
         || (viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0)
         return false;
      const XrQuaternionf& q = located[0].pose.orientation;
      orientation = { q.x, q.y, q.z, q.w };
      return true;
   };

   const XrQuaternionf& q = views[0].pose.orientation;
   const VRViewMargin::Quat predicted { q.x, q.y, q.z, q.w };
   constexpr XrDuration interval = 10000000; // 10ms
   VRViewMargin::Quat earlier;
   const bool hasSpeed = locate(frameState.predictedDisplayTime - interval, earlier);
   const float elapsed = static_cast<float>(static_cast<double>(frameState.predictedDisplayTime - m_viewMarginLastFrame) * 1e-9);
   m_viewMarginLastFrame = frameState.predictedDisplayTime;
   const VRViewMargin::Angles& margin = m_viewMargin.Update(hasSpeed ? earlier : predicted, predicted, static_cast<float>(interval) * 1e-9f, elapsed);
   constexpr float maxAngle = 1.31f; // 75 degrees
   for (XrView& view : views)
   {
      view.fov.angleLeft = min(view.fov.angleLeft, max(view.fov.angleLeft - margin.left, -maxAngle));
      view.fov.angleRight = max(view.fov.angleRight, min(view.fov.angleRight + margin.right, maxAngle));
      view.fov.angleUp = max(view.fov.angleUp, min(view.fov.angleUp + margin.up, maxAngle));
      view.fov.angleDown = min(view.fov.angleDown, max(view.fov.angleDown - margin.down, -maxAngle));
   }
   m_viewMargin.Submitted(frameState.predictedDisplayTime, predicted);

   // Compare the frames that have been displayed with the real orientation of the head
   VRViewMargin::Frame frame;
   int64_t lastDisplay;
   if (m_viewMargin.PopDisplayed(frameState.predictedDisplayTime - 90000000, frameState.predictedDisplayPeriod, frame, lastDisplay))
      if (VRViewMargin::Quat real; locate(lastDisplay, real))
         m_viewMargin.AddMeasure(frame, real);
}

void VRDevice::RenderFrame(RenderDevice* rd, const std::function<void(RenderTarget* vrRenderTarget)>& submitFrame)
{
   assert(m_session);

   bool rendered = true;
   if (!m_sessionRunning)
   {
      // FIXME we should perform preview rendering here
      submitFrame(nullptr);
      return;
   }

   // Let OpenXR throttle frame submission and get the XrFrameState for timing and rendering info.
   #ifdef MSVC_CONCURRENCY_VIEWER
   span *tagSpanFF = new span(series, 1, _T("xrWaitFrame"));
   #endif
   g_pplayer->m_renderProfiler->EnterProfileSection(FrameProfiler::PROFILE_RENDER_FLIP);
   XrFrameState frameState { XR_TYPE_FRAME_STATE };
   constexpr XrFrameWaitInfo frameWaitInfo { XR_TYPE_FRAME_WAIT_INFO, nullptr };
   Jitter::RenderMark(Jitter::Render::Other);
   OPENXR_CHECK(xrWaitFrame(m_session, &frameWaitInfo, &frameState), "Failed to wait for XR Frame.");
   Jitter::RenderMark(Jitter::Render::HeadsetWait);
   g_pplayer->m_renderProfiler->ExitProfileSection();
   #ifdef MSVC_CONCURRENCY_VIEWER
   delete tagSpanFF;
   #endif

   // Tell the OpenXR compositor that the application is beginning the frame.
   constexpr XrFrameBeginInfo frameBeginInfo { XR_TYPE_FRAME_BEGIN_INFO, nullptr };
   OPENXR_CHECK(xrBeginFrame(m_session, &frameBeginInfo), "Failed to begin the XR Frame.");

   // Variables for rendering and layer composition.
   RenderLayerInfo renderLayerInfo;
   renderLayerInfo.predictedDisplayTime = frameState.predictedDisplayTime;

   m_predictedDisplayTimestamp = static_cast<float>((double)usec() / 1000000.);
   #if BX_PLATFORM_WINDOWS
   if (m_xrConvertTimeToWin32PerformanceCounterKHR)
   {
      LARGE_INTEGER displayTime;
      m_xrConvertTimeToWin32PerformanceCounterKHR(m_xrInstance, frameState.predictedDisplayTime, &displayTime);
      LARGE_INTEGER now;
      QueryPerformanceCounter(&now);
      LARGE_INTEGER TimerFreq;
      QueryPerformanceFrequency(&TimerFreq);
      m_predictedDisplayTimestamp += static_cast<float>(displayTime.QuadPart - now.QuadPart) / static_cast<float>(TimerFreq.QuadPart);
   }
   #elif BX_PLATFORM_ANDROID
   if (m_xrConvertTimeToTimespecTimeKHR)
   {
      timespec displayTime;
      m_xrConvertTimeToTimespecTimeKHR(m_xrInstance, frameState.predictedDisplayTime, &displayTime);
      timespec now;
      clock_gettime(CLOCK_MONOTONIC, &now);
      time_t sec_diff = displayTime.tv_sec - now.tv_sec;
      long long nsec_diff = displayTime.tv_nsec - now.tv_nsec;
      int64_t total_nsec = sec_diff * 1000000000LL + nsec_diff;
      m_predictedDisplayTimestamp += (float)(static_cast<double>(total_nsec) / 1000000000.0);
   }
   #endif

   // Check that the session is active and that we should render.
   const bool sessionActive = (m_sessionState == XR_SESSION_STATE_SYNCHRONIZED || m_sessionState == XR_SESSION_STATE_VISIBLE || m_sessionState == XR_SESSION_STATE_FOCUSED);
   if (!sessionActive || !frameState.shouldRender)
      rendered = false;

   const bool isPlaying = rendered && m_sessionState == XR_SESSION_STATE_FOCUSED && g_pplayer->IsPlaying(false) && !g_pplayer->IsLoading();
   #ifdef ENABLE_JITTER_RECORDER
   Jitter::RenderFrame(frameState.predictedDisplayTime, frameState.predictedDisplayPeriod, isPlaying ? QueryPerformanceMetric(m_gpuTimePath) : 0.f, isPlaying);
   #endif
   UpdateAutoResolution(frameState, isPlaying);

   if (rendered)
   {
      // Locate the views from the view configuration within the (reference) space at the predicted display time.
      std::vector<XrView> views(m_viewConfigurationViews.size(), { XR_TYPE_VIEW });

      XrViewState viewState { XR_TYPE_VIEW_STATE }; // Will contain information on whether the position and/or orientation is valid and/or tracked.
      XrViewLocateInfo viewLocateInfo { XR_TYPE_VIEW_LOCATE_INFO };
      viewLocateInfo.viewConfigurationType = m_viewConfiguration;
      viewLocateInfo.displayTime = renderLayerInfo.predictedDisplayTime;
      viewLocateInfo.space = m_referenceSpace;
      uint32_t viewCount = 0;
      const XrResult result = xrLocateViews(m_session, &viewLocateInfo, &viewState, static_cast<uint32_t>(views.size()), &viewCount, views.data());
      if (result != XR_SUCCESS)
      {
         PLOGE << "Failed to locate Views.";
         rendered = false;
      }
      if (rendered)
      {
         const XrFovf headsetFov[2] = { views[0].fov, views[1].fov };
         UpdateViewMargin(frameState, views);

         // The steps that leads to the matrix stack implemented below are the followings, with first matrix being view, 
         // second being projection, i.e. notation is (view) * (projection):
         // - What would be right: (sceneScale * sceneBasis * VPUToWorldScale * viewOffset * view[eye]) * (projection[eye])
         // - Single view matrix:  (sceneScale * sceneBasis * VPUToWorldScale * viewOffset * medianView) * (inv(medianView) * view[eye] * projection[eye])
         //                        (sceneScale * sceneBasis * viewOffsetInVPU * medianViewInVPU) * (inv(medianViewInVPU) * VPUToWorldScale * view[eye] * projection[eye])
         // - Orthonormal shading: (sceneBasis * viewOffsetInVPU * medianViewInVPU) * (inv(sceneBasis * viewOffsetInVPU * medianViewInVPU) * sceneScale * sceneBasis * viewOffsetInVPU * VPUToWorldScale * view[eye] * projection[eye])
         // - Therefore, we define:
         //   . m_pfWorld = sceneBasis * viewOffsetInVPU
         //   . m_pfMatView = m_pfWorld * medianViewInVPU
         //   . m_pfMatProj[eye] = inv(m_pfMatView) * sceneScale * m_pfWorld * VPUToWorldScale * view[eye] * projection[eye]
         // TODO Note that this is not the way it should be done: shading should use each eye view matrix, leading to slightly different shading per eye
         constexpr float vpuToWorldScale = static_cast<float>(0.0254 * 1.0625 / 50.); // VPU to meters
         constexpr float zNear = 0.1f; // 10cm in front of player
         const float zFar = max(max(5.f, m_sceneRange.load()), m_sceneSize * vpuToWorldScale); // This could be fairly optimized for better accuracy (as well as use an optimized depth buffer for rendering)

         // Fixed value of 5 cm between playfield bottom and lockbar border
         // We could (should ?) make this a table data but this does not vary that much so this seems fine for the time being
         constexpr float lockbarToPlayfield = LockbarToPlayfield;

         const bool needControllers = m_trackControllers || m_grabEnabled || HologramRoom::IsShown() || (g_pplayer && g_pplayer->IsRoomMode());
         if (needControllers)
         {
            const std::lock_guard lock(m_controllerPoseMutex);
            const XrSpace spaces[2] = { m_leftControllerSpace, m_rightControllerSpace };
            const XrSpace aimSpaces[2] = { m_leftAimSpace, m_rightAimSpace };
            for (int hand = 0; hand < 2; hand++)
            {
               XrSpaceLocation location { XR_TYPE_SPACE_LOCATION };
               constexpr XrSpaceLocationFlags wanted = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
               m_controllerPoses[hand].tracked = spaces[hand] != XR_NULL_HANDLE
                  && xrLocateSpace(spaces[hand], m_referenceSpace, renderLayerInfo.predictedDisplayTime, &location) == XR_SUCCESS && (location.locationFlags & wanted) == wanted;
               if (m_controllerPoses[hand].tracked)
               {
                  const XrPosef worldPose = ApplyLocomotion(location.pose);
                  m_controllerPoses[hand].position = { worldPose.position.x, worldPose.position.y, worldPose.position.z };
                  if (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)
                     m_controllerPoses[hand].orientation = worldPose.orientation;
               }
               XrSpaceLocation aimLoc { XR_TYPE_SPACE_LOCATION };
               const bool aimTracked = aimSpaces[hand] != XR_NULL_HANDLE
                  && xrLocateSpace(aimSpaces[hand], m_referenceSpace, renderLayerInfo.predictedDisplayTime, &aimLoc) == XR_SUCCESS && (aimLoc.locationFlags & wanted) == wanted;
               if (aimTracked)
               {
                  const XrPosef worldAim = ApplyLocomotion(aimLoc.pose);
                  m_aimPoses[hand].tracked = true;
                  m_aimPoses[hand].position = { worldAim.position.x, worldAim.position.y, worldAim.position.z };
                  if (aimLoc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)
                     m_aimPoses[hand].orientation = worldAim.orientation;
               }
               else
               {
                  m_aimPoses[hand] = m_controllerPoses[hand];
               }
            }
            // Compare with the right side of the head
            const XrPosef headWorld = ApplyLocomotion(views[0].pose);
            const XrQuaternionf& q = headWorld.orientation;
            const Vertex3Ds headRight { 1.f - 2.f * (q.y * q.y + q.z * q.z), 2.f * (q.x * q.y + q.w * q.z), 2.f * (q.x * q.z - q.w * q.y) };
            const Vertex3Ds axis = m_controllerPoses[1].position - m_controllerPoses[0].position;
            m_controllersSwapped = axis.x * headRight.x + axis.y * headRight.y + axis.z * headRight.z < 0.f;
         }

         // Continuous space positioning based on controller pose (for setup where controllers can be placed along a VR cabinet and used for XR play)
         if (m_controllerViewCentering)
         {
            bool leftControllerActive = false;
            XrSpaceLocation leftSpaceLocation { XR_TYPE_SPACE_LOCATION };
            if (m_leftControllerSpace != XR_NULL_HANDLE && xrLocateSpace(m_leftControllerSpace, m_referenceSpace, renderLayerInfo.predictedDisplayTime, &leftSpaceLocation) == XR_SUCCESS)
               leftControllerActive = leftSpaceLocation.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT;

            bool rightControllerActive = false;
            XrSpaceLocation rightSpaceLocation { XR_TYPE_SPACE_LOCATION };
            if (m_rightControllerSpace != XR_NULL_HANDLE && xrLocateSpace(m_rightControllerSpace, m_referenceSpace, renderLayerInfo.predictedDisplayTime, &rightSpaceLocation) == XR_SUCCESS)
               rightControllerActive = rightSpaceLocation.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT;

            if (leftControllerActive && rightControllerActive)
            {
               const XrVector3f& left = leftSpaceLocation.pose.position;
               const XrVector3f& right = rightSpaceLocation.pose.position;
               PlaceTableFromControllers({ left.x, left.y, left.z }, { right.x, right.y, right.z });
            }
         }

         UpdateFloorHeight(renderLayerInfo.predictedDisplayTime, views);
         UpdateTableGrab();

         // Space positioning based on head pose (not continuous)
         if (m_headsetViewCentering)
         {
            // Compute the eye median pose in VPU coordinates
            Matrix3D medianView;
            XrPosef medianPoseInVPU;
            XrVector3f_Lerp(&medianPoseInVPU.position, &views[0].pose.position, &views[1].pose.position, 0.5f);
            XrQuaternionf_Lerp(&medianPoseInVPU.orientation, &views[0].pose.orientation, &views[1].pose.orientation, 0.5f);
            XrVector3f_Scale(&medianPoseInVPU.position, &medianPoseInVPU.position, 1.f / vpuToWorldScale); // Convert position from meters to VPU
            XrPosef_ToMatrix3D(&medianView, &medianPoseInVPU);

            m_headsetViewCentering = false;
            const float angle = atan2f(medianView.m[0][2], medianView.m[0][0]);
            const float c = cosf(angle);
            const float s = sinf(angle);
            const float dx = -VPUTOCM(medianPoseInVPU.position.x);
            const float dy = -VPUTOCM(medianPoseInVPU.position.z);
            const Settings& settings = g_pplayer->m_ptable->m_settings;

            // Rotate the tracking-space translation into the table's yaw frame, just as
            // controller centering does. Player X/Y is the desired standing position
            // relative to the lockbar, so add it after transforming the headset pose.
            m_orientation = RADTOANG(angle);
            m_tablePos.x = dx * c - dy * s + settings.GetPlayer_ScreenPlayerX();
            m_tablePos.y = dx * s + dy * c + settings.GetPlayer_ScreenPlayerY();
            m_tablePos.z = 0.f;
            //m_tablePos.z = abs(m_tablePos.z) > 10.f ? 0.f : m_tablePos.z; // Keep user custom offset except if it seems out of normal range
            m_worldDirty = true;
         }

         // Prepare the view/projection matrices for the 4 space references we use:
         // - Room is the VR room, offseted and rotated to the table orientation (rotation around vertical axis)
         // - Cabinet feet is the same as the room with cabinet scaling applied (to match lockbar width)
         // - Cabinet is the same as the cabinet feet but also applying depth offset (to match lockbar height)
         // - Playfield is the main space reference where the simulation happens (only one to support physics), relative to the cabinet, with inclination and table coordinate system

         // playfield is inclined at a fixed slope that should be defined with the table (it corresponds to the cabinet design),
         // then player adjust the play angle by adjusting the feet casters, so the whole cab rotates.
         const PinTable* const table = g_pplayer->m_ptable;
         if (const float liveSlope = table->GetPlayfieldSlope(); m_worldDirty || m_slope != liveSlope)
         {
            m_worldDirty = false;
            m_slope = liveSlope;

            // Update fixed scaling, considering lockbar size to be the width of the playfield + 2"1/4
            // (when it does not have to fit a real lockbar, the table has the size of the real machine, including its height)
            m_scale = ComputeScale();
            const float lockbarHeight = GetStandingLockbarHeight(m_scale);
            // Height of the floor of the VR room and of the feet: the offset is only the one of the table, except if the headset does not know where the floor is
            const float floorZ = m_floorKnown ? 0.f : m_tablePos.z;
            const Matrix3D sceneScale = Matrix3D::MatrixScale(m_scale);
            const Matrix3D invSceneScale = Matrix3D::MatrixScale(1.f / m_scale);

            // Move table (in VPU coordinates), adjust coord from RH to LH system
            const Matrix3D coords = Matrix3D::MatrixScale(1.f, -1.f, 1.f);
            const Matrix3D rotz = Matrix3D::MatrixRotateZ(ANGTORAD(m_orientation));
            const Matrix3D rotx2 = Matrix3D::MatrixRotateX(ANGTORAD(-90.f));
            const Matrix3D viewOrientation = Matrix3D::MatrixTranslate(0.f, 0.f, CMTOVPU(GetFloorHeight())) * rotz * rotx2; // Everything stands on the real floor

            // The users define in their settings the real world height where they want the top of the lockbar to be.
            // The real world playfield height is then computed by removing the glass distance at the playfield bottom (typically 2 to 3").
            // The m_tablePos allows to slightly adjust this height on a per table basis.
            // In the end Playfield height = m_tablePos.z (User adjustement) + m_lockBatHeight (Real world lockbar height) - glass distance * scale
            const float scaledGlassHeight = m_scale * VPUTOCM(table->m_glassBottomHeight);

            // The table defines the height of the lockbar of its cabinet model, as well as the playfield base inclination.
            // This allows to fit the cabinet & playfield models to the real world space.
            // If user adjust the inclination, then the cab is rotated as it would in real life (still missing the legs stretching a bit using caster adjustments)
            const float groundToPlayfieldHeight = m_scale * (table->m_groundToLockbarHeight - table->m_glassBottomHeight);
            const float baseSlope = lerp(table->m_angletiltMin, table->m_angletiltMax, table->m_difficulty);

            // Before 10.8.1, there weren't multiple space reference, so room used to be inclined to compensate the playfield inclination.
            // This may leads to slight visual artefact for old VR room (that is to say very slightly inclined room).
            const Matrix3D playfieldSlope = Matrix3D::MatrixRotateX(ANGTORAD(liveSlope));
            const Matrix3D playfieldSlopeInv = Matrix3D::MatrixRotateX(-ANGTORAD(liveSlope));
            const Matrix3D tableCoords = Matrix3D::MatrixTranslate(
               - m_scale * (table->m_right - table->m_left) * 0.5f,
               + m_scale * (table->m_bottom - table->m_top),
               0.f);
            const Matrix3D playfieldPos = Matrix3D::MatrixTranslate(
               -CMTOVPU(m_tablePos.x),
                CMTOVPU(m_tablePos.y + lockbarToPlayfield),
                CMTOVPU(m_tablePos.z + lockbarHeight - scaledGlassHeight));
            const Matrix3D playfieldPosInv = Matrix3D::MatrixInverse(playfieldPos);

            // User defined table angles: the horizontal angle rotates the table and the room around the playfield center,
            // the vertical angle tilts the table and cabinet (but not the room which stays level) around the lockbar.
            const Matrix3D tableYaw = Matrix3D::MatrixTranslate(CMTOVPU(m_tablePos.x), -CMTOVPU(m_tablePos.y + lockbarToPlayfield) - 0.5f * m_scale * (table->m_bottom - 3.f * table->m_top), 0.f)
               * Matrix3D::MatrixRotateZ(ANGTORAD(m_tableYaw))
               * Matrix3D::MatrixTranslate(-CMTOVPU(m_tablePos.x), CMTOVPU(m_tablePos.y + lockbarToPlayfield) + 0.5f * m_scale * (table->m_bottom - 3.f * table->m_top), 0.f);
            const Matrix3D tablePitch = Matrix3D::MatrixTranslate(0.f, -CMTOVPU(m_tablePos.y), -CMTOVPU(m_tablePos.z + lockbarHeight))
               * Matrix3D::MatrixRotateX(ANGTORAD(m_tablePitch))
               * Matrix3D::MatrixTranslate(0.f, CMTOVPU(m_tablePos.y), CMTOVPU(m_tablePos.z + lockbarHeight));
            const Matrix3D roomOrientation = tableYaw * viewOrientation;
            const Matrix3D tableOrientation = tablePitch * roomOrientation;
            const Matrix3D tableOrientationInv = Matrix3D::MatrixInverse(tableOrientation);

            m_pfWorld.m_toWorld = sceneScale * coords * tableCoords * playfieldSlope * playfieldPos * tableOrientation;

            const Matrix3D cabinetSlope = playfieldPosInv * Matrix3D::MatrixRotateX(ANGTORAD(liveSlope - baseSlope)) * playfieldPos;
            const Matrix3D pfToCab = tableOrientationInv // Revert view orientation
               * playfieldPosInv * playfieldSlopeInv // Revert playfield slope
               * Matrix3D::MatrixTranslate(
                  -CMTOVPU(m_tablePos.x),
                   CMTOVPU(m_tablePos.y + lockbarToPlayfield),
                   // Cabinet model has its z origin at the feet level, m_groundToLockbarHeight corresponding to the playfield level, so we move it down (to real world ground) then up to match user seyup (where we placed the playfield)
                   CMTOVPU(m_tablePos.z + lockbarHeight - scaledGlassHeight) - groundToPlayfieldHeight)
               * cabinetSlope // Apply cabinet slope
               * tableOrientation; // Reapply view orientation
            m_cabWorld.m_toWorld = m_pfWorld.m_toWorld * pfToCab;

            // Feet are always touching the ground, scaled against the real world vs model defined playfield level
            // Note that since we are rotating the cabinet with its feet, the feet may slightly leave or enter the ground.
            if (m_lockFeetToGround)
            {
               constexpr float cabHeight
                  = 0.4f * INCHESTOVPU(16.25f); // Magic value where the top of the leg should approximately stand (16.25" is the front height of a modern Stern cabinet)
               const float feetScale = (CMTOVPU(m_tablePos.z + lockbarHeight - floorZ) / m_scale - cabHeight) / (table->m_groundToLockbarHeight - cabHeight);
               //const float feetScale = (CMTOVPU(m_tablePos.z + m_lockbarHeight) / m_scale - table->m_glassBottomHeight) / (table->m_groundToLockbarHeight - table->m_glassBottomHeight);
               //const float feetScale = (m_tablePos.z + m_lockbarHeight - scaledGlassHeight) / VPUTOCM(groundToPlayfieldHeight);
               const Matrix3D pfToFeet = tableOrientationInv // Revert view orientation
                  * playfieldPosInv * playfieldSlopeInv // Revert playfield slope
                  * Matrix3D::MatrixTranslate(-CMTOVPU(m_tablePos.x), CMTOVPU(m_tablePos.y + lockbarToPlayfield),
                     0.f)
                  * Matrix3D::MatrixScale(1.f, 1.f, feetScale) // Scale feets in order to match feet bottom to real world floor
                  * Matrix3D::MatrixTranslate(0.f, 0.f, CMTOVPU(floorZ))
                  * cabinetSlope // Apply cabinet slope
                  * tableOrientation; // Reapply view orientation
               m_feetWorld.m_toWorld = m_pfWorld.m_toWorld * pfToFeet;
            }
            else
            {
               m_feetWorld.m_toWorld = m_cabWorld.m_toWorld;
            }

            // Room does not apply the cabinet scaling nor any inclination, as it is the real world room
            const Matrix3D pfToRoom = tableOrientationInv // Revert view orientation
               * playfieldPosInv * playfieldSlopeInv // Revert playfield slope
               * Matrix3D::MatrixTranslate( // Apply table coordinate but without table scale
                   - (1.f - m_scale) * (table->m_right - table->m_left) * 0.5f,
                   + (1.f - m_scale) * (table->m_bottom - table->m_top),
                   0.f)
               * Matrix3D::MatrixTranslate(
                  -CMTOVPU(m_tablePos.x), // For the ease of positioning, align the room to the table view setting, except for z which must stay on ground
                   CMTOVPU(m_tablePos.y + lockbarToPlayfield),
                   CMTOVPU(floorZ))
               * roomOrientation; // Reapply view orientation (without the table tilt, the room stays level)
            m_roomWorld.m_toWorld = invSceneScale * m_pfWorld.m_toWorld * pfToRoom;
         }

         // As we only have one view matrix for shading, each eye view is integrated in the projection matrix, by reverting the 'shading' view matrix then
         // applying the eye view matrix, we also apply scale in the projection matrix as it would break shading otherwise (it needs an orthonormal view matrix)

         // Update Virtual Arcade locomotion (always disabled & reset in Mixed Reality Holodeck)
         {
            const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
            const bool isArcadeHolodeck = activeRoom.has_value() && activeRoom->IsVirtualArcade();
            const bool liveUIOpen = g_pplayer && g_pplayer->m_liveUI && g_pplayer->m_liveUI->IsOpened();
            const bool isRoomMode = g_pplayer && g_pplayer->IsRoomMode();
            const bool locomotionAllowed = isArcadeHolodeck && !liveUIOpen && m_xrInputHandler && m_xrInputHandler->AreSticksLive() && (m_grabEnabled || isRoomMode || !m_inPlayZone);
            UpdateArcadeLocomotion(locomotionAllowed, views[0].pose);
         }

         const Matrix3D vpuScale = Matrix3D::MatrixScale(vpuToWorldScale);
         const Matrix3D invVpuScale = Matrix3D::MatrixScale(1.f / vpuToWorldScale);
         const Matrix3D sceneScale = Matrix3D::MatrixScale(m_scale);
         const Matrix3D invSceneScale = Matrix3D::MatrixScale(1.f / m_scale);

         XrPosef worldEyePoses[2];
         for (unsigned int eye = 0; eye < 2; eye++)
         {
            worldEyePoses[eye] = ApplyLocomotion(views[eye].pose);
            Matrix3D view;
            XrPosef_ToMatrix3D(&view, &worldEyePoses[eye]);
            m_uiHead.m_view[eye] = view;
            view = vpuScale * view * invVpuScale;
            m_trackingView[eye] = view;
            m_visibilityMaskProj[eye].SetPerspectiveFovRH(headsetFov[eye].angleLeft, headsetFov[eye].angleRight, headsetFov[eye].angleDown, headsetFov[eye].angleUp, zNear, zFar);
            m_nextProj[eye].SetPerspectiveFovRH(views[eye].fov.angleLeft, views[eye].fov.angleRight, views[eye].fov.angleDown, views[eye].fov.angleUp, zNear, zFar);

            // View is per eye, must be orthonormal (so every scale must be compensated)
            const Matrix3D viewInvSceneScale = view * invSceneScale;
            m_pfWorld.m_view[eye] = m_pfWorld.m_toWorld * viewInvSceneScale;
            m_cabWorld.m_view[eye] = m_cabWorld.m_toWorld * viewInvSceneScale;
            m_feetWorld.m_view[eye] = m_feetWorld.m_toWorld * viewInvSceneScale;
            m_roomWorld.m_view[eye] = m_roomWorld.m_toWorld * view;

            m_roomProj[eye] = vpuScale * m_nextProj[eye];
            m_sceneProj[eye] = sceneScale * m_roomProj[eye];
            m_uiHead.m_proj[eye] = m_nextProj[eye];
         }

         #if defined(__ANDROID__) && defined(XR_USE_GRAPHICS_API_VULKAN)
         if (m_environmentDepth)
         {
            const Matrix3D clipToTracking[2] = { Matrix3D::MatrixInverse(m_uiHead.m_view[0] * m_nextProj[0]), Matrix3D::MatrixInverse(m_uiHead.m_view[1] * m_nextProj[1]) };
            m_environmentDepth->Acquire(rd, m_referenceSpace, renderLayerInfo.predictedDisplayTime, clipToTracking);
         }
         #endif

         // Head pose used to place the UI (eyes are parallel on supported headsets, so the first one gives the orientation)
         {
            const bx::Quaternion orientation(worldEyePoses[0].orientation.x, worldEyePoses[0].orientation.y, worldEyePoses[0].orientation.z, worldEyePoses[0].orientation.w);
            const bx::Vec3 forward = bx::mul(bx::Vec3(0.f, 0.f, -1.f), orientation);
            const bx::Vec3 up = bx::mul(bx::Vec3(0.f, 1.f, 0.f), orientation);
            m_uiHead.m_forward = Vertex3Ds { forward.x, forward.y, forward.z };
            m_uiHead.m_up = Vertex3Ds { up.x, up.y, up.z };
            m_uiHead.m_position = Vertex3Ds { //
               0.5f * (worldEyePoses[0].position.x + worldEyePoses[1].position.x), //
               0.5f * (worldEyePoses[0].position.y + worldEyePoses[1].position.y), //
               0.5f * (worldEyePoses[0].position.z + worldEyePoses[1].position.z) };
            m_uiHead.m_tanWidth = tanf(headsetFov[0].angleRight) - tanf(headsetFov[0].angleLeft);
            m_uiHeadValid = m_uiHead.m_tanWidth > 0.f;
         }

         // Swapchain is acquired, rendered to, and released together for all views as a texture array

         // Resize the layer projection views to match the view count. The layer projection views are used in the layer projection.
         renderLayerInfo.layerProjectionViews.resize(viewCount, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW });
         if (m_depthExtensionSupported)
            renderLayerInfo.depthInfoViews.resize(viewCount, { XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR });

         // Acquire and wait for an image from the swapchains (the timeout is infinite)
         uint32_t colorImageIndex = 0;
         uint32_t depthImageIndex = 0;
         Jitter::RenderMark(Jitter::Render::Other);
         constexpr XrSwapchainImageAcquireInfo acquireInfo { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO, nullptr };
         OPENXR_CHECK(xrAcquireSwapchainImage(m_colorSwapchainInfo.swapchain, &acquireInfo, &colorImageIndex), "Failed to acquire Image from the Color Swapchian");
         OPENXR_CHECK(xrAcquireSwapchainImage(m_depthSwapchainInfo.swapchain, &acquireInfo, &depthImageIndex), "Failed to acquire Image from the Depth Swapchian");

         XrSwapchainImageWaitInfo waitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
         waitInfo.timeout = XR_INFINITE_DURATION;
         OPENXR_CHECK(xrWaitSwapchainImage(m_colorSwapchainInfo.swapchain, &waitInfo), "Failed to wait for Image from the Color Swapchain");
         OPENXR_CHECK(xrWaitSwapchainImage(m_depthSwapchainInfo.swapchain, &waitInfo), "Failed to wait for Image from the Depth Swapchain");
         Jitter::RenderMark(Jitter::Render::ImageWait);

         // Use the full range of recommended image size to achieve optimum resolution
         const XrRect2Di imageRect = { { 0, 0 }, { (int32_t)m_colorSwapchainInfo.width, (int32_t)m_colorSwapchainInfo.height } };
         assert(m_colorSwapchainInfo.width == m_depthSwapchainInfo.width);
         assert(m_colorSwapchainInfo.height == m_depthSwapchainInfo.height);

         // Fill out the XrCompositionLayerProjectionView structure specifying the pose and fov from the view.
         for (uint32_t i = 0; i < viewCount; i++)
         {
            renderLayerInfo.layerProjectionViews[i] = { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
            renderLayerInfo.layerProjectionViews[i].pose = views[i].pose;
            renderLayerInfo.layerProjectionViews[i].fov = views[i].fov;
            renderLayerInfo.layerProjectionViews[i].subImage.swapchain = m_colorSwapchainInfo.swapchain;
            renderLayerInfo.layerProjectionViews[i].subImage.imageRect = imageRect;
            renderLayerInfo.layerProjectionViews[i].subImage.imageArrayIndex = i;
            if (m_depthExtensionSupported)
            {
               renderLayerInfo.depthInfoViews[i] = { XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR };
               renderLayerInfo.depthInfoViews[i].minDepth = 0;
               renderLayerInfo.depthInfoViews[i].maxDepth = 1;
               renderLayerInfo.depthInfoViews[i].nearZ = zNear;
               renderLayerInfo.depthInfoViews[i].farZ = zFar;
               renderLayerInfo.depthInfoViews[i].subImage.swapchain = m_depthSwapchainInfo.swapchain;
               renderLayerInfo.depthInfoViews[i].subImage.imageRect = imageRect;
               renderLayerInfo.depthInfoViews[i].subImage.imageArrayIndex = i;
               renderLayerInfo.layerProjectionViews[i].next = &renderLayerInfo.depthInfoViews[i];
            }
         }

         // Prepare frame with the acquired views to limit position-visual latency (limit motion sickness)
         // This can't be done earlier since view acquisition is done for the predicted frame display time (which we have only after xrWaitFrame) 
         // and we also need OpenXR to selected color/depth render target from xrAcquireSwapchainImage
         RenderTarget* vrRenderTarget = m_swapchainRenderTargets[colorImageIndex + depthImageIndex * m_colorSwapchainInfo.imageViews.size()].get();
         if (vrRenderTarget == nullptr)
         {
            const uint16_t nViews = static_cast<uint16_t>(m_viewConfigurationViews.size());
            bgfx::Attachment colorAttachment, depthAttachment;
            colorAttachment.init(m_colorSwapchainInfo.imageViews[colorImageIndex], bgfx::Access::Write, 0, nViews, 0, BGFX_RESOLVE_NONE);
            depthAttachment.init(m_depthSwapchainInfo.imageViews[depthImageIndex], bgfx::Access::Write, 0, nViews, 0, BGFX_RESOLVE_NONE);
            const bgfx::Attachment attachments[] = { colorAttachment, depthAttachment };
            const bgfx::FrameBufferHandle fbh = bgfx::createFrameBuffer(2, attachments);
            m_swapchainRenderTargets[colorImageIndex + depthImageIndex * m_colorSwapchainInfo.imageViews.size()]
               = std::make_unique<RenderTarget>(rd, SurfaceType::RT_STEREO, fbh, colorAttachment.handle, m_colorSwapchainInfo.format, depthAttachment.handle, m_depthSwapchainInfo.format,
                  std::format("VRSwapchain [{}/{}]", colorImageIndex, depthImageIndex), m_colorSwapchainInfo.width, m_colorSwapchainInfo.height, colorFormat::RGBA);
            vrRenderTarget = m_swapchainRenderTargets[colorImageIndex + depthImageIndex * m_colorSwapchainInfo.imageViews.size()].get();
         }
         submitFrame(vrRenderTarget);

         // Low resolution frames only use a part of the image, which is enlarged by the headset
         if (rd->m_outputArea.target == vrRenderTarget)
            for (XrCompositionLayerProjectionView& view : renderLayerInfo.layerProjectionViews)
               view.subImage.imageRect.extent = { rd->m_outputArea.width, rd->m_outputArea.height };

         // Fill out the XrCompositionLayerProjection structure for usage with xrEndFrame().
         renderLayerInfo.layerProjection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_CORRECT_CHROMATIC_ABERRATION_BIT;
         renderLayerInfo.layerProjection.space = m_referenceSpace;
         renderLayerInfo.layerProjection.viewCount = static_cast<uint32_t>(renderLayerInfo.layerProjectionViews.size());
         renderLayerInfo.layerProjection.views = renderLayerInfo.layerProjectionViews.data();

         // Give the swapchain image back to OpenXR, allowing the compositor to use the image.
         constexpr XrSwapchainImageReleaseInfo releaseInfo { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO, nullptr };
         OPENXR_CHECK(xrReleaseSwapchainImage(m_colorSwapchainInfo.swapchain, &releaseInfo), "Failed to release Image back to the Color Swapchain");
         OPENXR_CHECK(xrReleaseSwapchainImage(m_depthSwapchainInfo.swapchain, &releaseInfo), "Failed to release Image back to the Depth Swapchain");

         // Add passthrough layer first (background)
         if (m_passthroughEnabled && m_passthroughLayer != XR_NULL_HANDLE)
         {
            renderLayerInfo.layerPassthrough.layerHandle = m_passthroughLayer;
            renderLayerInfo.layerPassthrough.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            renderLayerInfo.layerPassthrough.space = XR_NULL_HANDLE;
            renderLayerInfo.layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&renderLayerInfo.layerPassthrough));
         }

         renderLayerInfo.layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&renderLayerInfo.layerProjection));
         m_lastProjectionViews = renderLayerInfo.layerProjectionViews;
         for (auto& view : m_lastProjectionViews)
            view.next = nullptr;
      }
   }

   // Tell OpenXR that we are finished with this frame; specifying its display time, environment blending and layers.
   XrFrameEndInfo frameEndInfo { XR_TYPE_FRAME_END_INFO };
   frameEndInfo.displayTime = frameState.predictedDisplayTime;
   frameEndInfo.environmentBlendMode = m_environmentBlendMode;
   frameEndInfo.layerCount = static_cast<uint32_t>(renderLayerInfo.layers.size());
   frameEndInfo.layers = renderLayerInfo.layers.data();
   Jitter::RenderMark(Jitter::Render::Other);
   OPENXR_CHECK(xrEndFrame(m_session, &frameEndInfo), "Failed to end the XR Frame.");
   Jitter::RenderMark(Jitter::Render::HeadsetSubmit);

   // Perform preview window rendering only
   if (!rendered)
      submitFrame(nullptr);
}

void VRDevice::RenderStandbyFrame()
{
   if (!m_sessionRunning)
   {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      return;
   }

   UpdatePassthrough();

   XrFrameState frameState { XR_TYPE_FRAME_STATE };
   constexpr XrFrameWaitInfo frameWaitInfo { XR_TYPE_FRAME_WAIT_INFO };
   OPENXR_CHECK(xrWaitFrame(m_session, &frameWaitInfo, &frameState), "Failed to wait for XR Standby Frame.");

   constexpr XrFrameBeginInfo frameBeginInfo { XR_TYPE_FRAME_BEGIN_INFO };
   OPENXR_CHECK(xrBeginFrame(m_session, &frameBeginInfo), "Failed to begin XR Standby Frame.");

   std::vector<XrCompositionLayerBaseHeader*> layers;
   XrCompositionLayerPassthroughFB layerPassthrough { XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB };
   XrCompositionLayerProjection layerProjection { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
   if (frameState.shouldRender)
   {
      if (m_passthroughEnabled && m_passthroughLayer != XR_NULL_HANDLE)
      {
         layerPassthrough.layerHandle = m_passthroughLayer;
         layerPassthrough.flags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
         layerPassthrough.space = XR_NULL_HANDLE;
         layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layerPassthrough));
      }
      if (!m_lastProjectionViews.empty())
      {
         layerProjection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT | XR_COMPOSITION_LAYER_CORRECT_CHROMATIC_ABERRATION_BIT;
         layerProjection.space = m_referenceSpace;
         layerProjection.viewCount = static_cast<uint32_t>(m_lastProjectionViews.size());
         layerProjection.views = m_lastProjectionViews.data();
         layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&layerProjection));
      }
   }

   XrFrameEndInfo frameEndInfo { XR_TYPE_FRAME_END_INFO };
   frameEndInfo.displayTime = frameState.predictedDisplayTime;
   frameEndInfo.environmentBlendMode = m_environmentBlendMode;
   frameEndInfo.layerCount = static_cast<uint32_t>(layers.size());
   frameEndInfo.layers = layers.data();
   OPENXR_CHECK(xrEndFrame(m_session, &frameEndInfo), "Failed to end XR Standby Frame.");
}
#endif

void VRDevice::OffsetTable(float dx, float dy, float dz)
{
   m_tablePos.x = clamp(m_tablePos.x + dx, -500.0f, 500.0f);
   m_tablePos.y = clamp(m_tablePos.y + dy, -500.0f, 500.0f);
   m_tablePos.z = clamp(m_tablePos.z + dz, -100.0f, 100.0f);
   m_worldDirty = true;
}

void VRDevice::UpdateTrackingPosition(ModelViewProj& mvp) const
{
   for (unsigned int eye = 0; eye < 2; eye++)
   {
      mvp.SetView(eye, m_trackingView[eye]);
      mvp.SetProj(eye, m_roomProj[eye]);
   }
}

Matrix3D VRDevice::GetSpaceToTracking(const PartGroupData::SpaceReference spaceRef) const
{
   switch (spaceRef)
   {
   case PartGroupData::SpaceReference::SR_CABINET: return m_cabWorld.m_toWorld;
   case PartGroupData::SpaceReference::SR_CABINET_FEET: return m_feetWorld.m_toWorld;
   case PartGroupData::SpaceReference::SR_ROOM: return m_roomWorld.m_toWorld;
   default: return m_pfWorld.m_toWorld;
   }
}

void VRDevice::UpdateVRPosition(PartGroupData::SpaceReference spaceRef, ModelViewProj& mvp)
{
   using enum PartGroupData::SpaceReference;

   const Matrix3D* viewpoint = nullptr;
   const Matrix3D* proj = nullptr;
   switch (spaceRef)
   {
   case SR_PLAYFIELD: viewpoint = m_pfWorld.m_view; proj = m_sceneProj; break;
   case SR_CABINET: viewpoint = m_cabWorld.m_view; proj = m_sceneProj; break;
   case SR_CABINET_FEET: viewpoint = m_feetWorld.m_view; proj = m_sceneProj; break;
   case SR_ROOM: viewpoint = m_roomWorld.m_view; proj = m_roomProj; break;
   default: assert(false); return;
   }
   for (unsigned int eye = 0; eye < 2; eye++)
   {
      mvp.SetView(eye, viewpoint[eye]);
      mvp.SetProj(eye, proj[eye]);
   }
}

#if defined(ENABLE_XR)
void VRDevice::GetControllerPoses(ControllerPose& left, ControllerPose& right) const
{
   const std::lock_guard lock(m_controllerPoseMutex);
   left = m_controllerPoses[0];
   right = m_controllerPoses[1];
}

void VRDevice::PlaceTableFromControllers(const Vertex3Ds& leftPos, const Vertex3Ds& rightPos)
{
   const PinTable* const table = g_pplayer->m_ptable;
   const Vertex3Ds lockbarAxis = rightPos - leftPos;
   const float lockbarAngle = atan2f(-lockbarAxis.z, lockbarAxis.x);
   m_headsetViewCentering = false;
   m_lockbarSetByControllers = true;
   m_fitLockbar = true;
   m_lockbarWidth = lockbarAxis.Length() * 100.f * table->m_settings.GetPlayerVR_ControllerLockbarScale();

   // Update fixed scaling, considering lockbar size to be the width of the playfield + 2"1/4
   const float tableWidth = VPUTOCM(table->m_right - table->m_left) + 2.25f * 2.54f;
   const float scale = clamp(m_lockbarWidth / tableWidth, 0.1f, 2.0f);

   const float c = cosf(lockbarAngle);
   const float s = sinf(lockbarAngle);
   const float dx = -(rightPos.x + leftPos.x) * 50.f; // Opposite of the center, in centimeters
   const float dy = -(rightPos.z + leftPos.z) * 50.f;
   m_lockbarHeight = (rightPos.y + leftPos.y) * 50.f;
   m_orientation = RADTOANG(lockbarAngle);
   m_tablePos.x = dx * c - dy * s;
   m_tablePos.y = dx * s + dy * c + table->m_settings.GetPlayerVR_ControllerCabYOffset() + LockbarToPlayfield * scale;
   m_tablePos.z = 0.f;
   m_worldDirty = true;
}

void VRDevice::SaveArcadePlacement()
{
   m_lockbarSetByControllers = false; // Now the size selected by the user: do not get back to the previous one
   g_app->m_settings.SetPlayer_LockbarWidth(m_lockbarWidth, false);
   g_app->m_settings.SetPlayer_LockbarHeight(m_lockbarHeight, false);
   SaveVRSettings(g_app->m_settings);
}
#endif

void VRDevice::RecenterTable()
{
#if defined(ENABLE_XR)
   m_headsetViewCentering = true;
   m_controllerViewCentering = false;
   // Controller view centering adapts the cabinet size to the controllers: get back to the user defined cabinet size
   if (m_lockbarSetByControllers && g_pplayer)
   {
      m_lockbarSetByControllers = false;
      m_lockbarWidth = g_pplayer->m_ptable->m_settings.GetPlayer_LockbarWidth();
      m_lockbarHeight = g_pplayer->m_ptable->m_settings.GetPlayer_LockbarHeight();
      m_fitLockbar = g_pplayer->m_ptable->m_settings.GetPlayerVR_FitLockbar();
      m_worldDirty = true;
   }
#endif
}

#if defined(ENABLE_XR)
float VRDevice::StartAutoResolution(const Settings& tableSettings)
{
   const std::lock_guard lock(m_autoResolutionMutex);
   m_autoResolutionEnabled = tableSettings.GetPlayerVR_AutoResolution();
   m_fastShadingMode = tableSettings.GetPlayerVR_FastShading();
   m_halfReflectionsMode = tableSettings.GetPlayerVR_HalfReflections();
   m_simplifiedPartsMode = tableSettings.GetPlayerVR_SimplifiedParts();
   RenderProbe::m_useRefractions = true;
   m_autoResolution.Start(s_autoResolutionScale, m_displayRefreshRateMode == AutoRefreshRateMode, s_autoRefreshRate);
   const float scale = m_autoResolutionEnabled ? GetAutoResolutionScale() : tableSettings.GetPlayer_AAFactor();
   PLOGI << "Automatic resolution: " << (m_autoResolutionEnabled ? "enabled" : "disabled") << ", starting at scale: " << scale;
   return scale;
}

void VRDevice::UpdateLiveSwitches(const float elapsed, const float gpuMs, const bool isPlaying)
{
   if (m_fastShadingMode != SwitchCompare)
      Shader::m_useFastPrograms = m_fastShadingMode == SwitchOn;
   if (m_halfReflectionsMode != SwitchCompare)
      RenderProbe::m_halfResolutionReflections = m_halfReflectionsMode == SwitchOn;

   if (m_simplifiedPartsMode != SwitchCompare)
      Primitive::m_useSimplifiedMeshes = m_simplifiedPartsMode == SwitchOn;

   // Only one comparison at a time
   std::atomic<bool>* const flag = m_fastShadingMode == SwitchCompare ? &Shader::m_useFastPrograms
      : m_halfReflectionsMode == SwitchCompare                        ? &RenderProbe::m_halfResolutionReflections
      : m_simplifiedPartsMode == SwitchCompare                        ? &Primitive::m_useSimplifiedMeshes
                                                                      : nullptr;
   if (flag != m_comparison.flag)
   {
      m_comparison = {};
      m_comparison.flag = flag;
   }
   if (flag == nullptr)
      return;
   if (!isPlaying || elapsed <= 0.f || elapsed >= 1.f)
      return;
   auto& c = m_comparison;
   c.time += elapsed;
   const int mode = *flag ? 1 : 0;
   if (c.time > 1.f && gpuMs > 0.f) // Measures are averaged and delayed by the headset, so skip the ones just after a switch
   {
      c.gpuMs[mode] += gpuMs;
      c.count[mode]++;
   }
   if (c.time < 5.f)
      return;
   c.time = 0.f;
   c.nSwitches++;
   *flag = mode == 0;
   if (c.nSwitches % 2 == 0 && c.count[0] > 0 && c.count[1] > 0)
   {
      PLOGI << std::format("Comparison of {} after {} s: GPU {:.2f} ms when off, {:.2f} ms when on (scale {:.1f})", flag == &Shader::m_useFastPrograms ? "fast shading" : flag == &Primitive::m_useSimplifiedMeshes ? "simplified parts" : "half resolution reflections", 5 * c.nSwitches, c.gpuMs[0] / c.count[0], c.gpuMs[1] / c.count[1], m_autoResolution.GetScale());
   }
}

void VRDevice::UpdateAutoResolution(const XrFrameState& frameState, const bool isPlaying)
{
   const std::lock_guard lock(m_autoResolutionMutex);
   if (m_displayRefreshRateDirty.exchange(false))
   {
      m_autoResolution.SetSelectRate(m_displayRefreshRateMode == AutoRefreshRateMode, s_autoRefreshRate);
      ApplyDisplayRefreshRate();
   }
   const float gpuMs = isPlaying ? QueryPerformanceMetric(m_gpuTimePath) : 0.f;
   if (m_autoResolutionEnabled && m_comparison.flag == nullptr) // Keep the resolution while comparing
   {
      const float prevScale = m_autoResolution.GetScale();
      const VRAutoResolution::Change change = m_autoResolution.AddFrame({ frameState.predictedDisplayTime, frameState.predictedDisplayPeriod, gpuMs, isPlaying });
      if (change != VRAutoResolution::Change::None)
      {
         PLOGI << std::format("Automatic resolution: scale {:.1f} -> {:.1f}, {:.0f} Hz (late frames: {:.1f}%, GPU: {:.1f} ms)", //
            prevScale, m_autoResolution.GetScale(), m_autoResolution.GetRate(), 100.f * m_autoResolution.GetLate(), m_autoResolution.GetGpuMs());
         s_autoResolutionScale = m_autoResolution.GetScale();
         if (m_autoResolution.GetScale() < prevScale && m_autoResolution.GetScale() < 0.75f && RenderProbe::m_useRefractions.exchange(false))
            PLOGI << "Table too heavy for the headset: refractions disabled";
      }
      if (change == VRAutoResolution::Change::Rate)
         RequestRefreshRate(m_autoResolution.GetRate());
   }

   // Log the state from time to time, to be able to analyze performance
   const float elapsed = static_cast<float>(static_cast<double>(frameState.predictedDisplayTime - m_autoResolutionLastFrame) * 1e-9);
   m_autoResolutionLastFrame = frameState.predictedDisplayTime;
   UpdateLiveSwitches(elapsed, gpuMs, isPlaying);
   if (isPlaying && elapsed > 0.f && elapsed < 1.f)
      m_autoResolutionLogTime += elapsed;
   #ifdef QUEST_RELEASE
   constexpr float logPeriod = 60.f; // Only a short summary, to be able to help users
   #else
   constexpr float logPeriod = 10.f;
   #endif
   if (m_autoResolutionLogTime >= logPeriod)
   {
      m_autoResolutionLogTime = 0.f;
      #if defined(ENABLE_BGFX) && !defined(QUEST_RELEASE)
      // Details from time to time: what is drawn, and the GPU time of each pass
      if (static int nLogs = 0; nLogs++ % 4 == 2 && g_pplayer && g_pplayer->m_renderer)
         g_pplayer->m_renderer->m_renderDevice->m_logPerformanceDetails = true;
      #endif
      PLOGI << std::format("Performance: {:.1f} ms per frame, scale {:.1f}, late frames: {:.1f}%, GPU: {:.1f} ms, CPU: {:.1f} ms, fast shading: {}, half reflections: {}, simplified parts: {}, refractions: {}, holograms: {} ({}k triangles)", static_cast<double>(frameState.predictedDisplayPeriod) * 1e-6,
         m_autoResolution.GetScale(), 100.f * m_autoResolution.GetLate(), gpuMs, QueryPerformanceMetric(m_cpuTimePath), Shader::m_useFastPrograms ? "on" : "off", RenderProbe::m_halfResolutionReflections ? "on" : "off", Primitive::m_useSimplifiedMeshes ? "on" : "off", RenderProbe::m_useRefractions ? "on" : "off",
         #if defined(ENABLE_BGFX)
         HologramRoom::GetCount(), HologramRoom::GetTriangleCount() / 1000);
         #else
         0, 0);
         #endif
      const VRViewMargin::Stats border = m_viewMargin.PopStats();
      #ifdef QUEST_RELEASE
      (void)border;
      #else
      PLOGI << std::format("View border: {} frames, {} with a head rotation error above 0.5 degree (max {:.1f}), {} not covered by the margin (max {:.1f}), largest margin {:.1f}", border.frames, border.withoutMargin,
         RADTOANG(border.maxError), border.visible, RADTOANG(max(border.maxVisible, 0.f)), RADTOANG(border.maxMargin));
      #endif
   }
}

void VRDevice::RequestRefreshRate(const float rate)
{
   if (!m_displayRefreshRateExtensionSupported)
   {
      m_autoResolution.RateRefused();
      return;
   }
   const XrResult result = m_xrRequestDisplayRefreshRateFB(m_session, rate);
   if (result == XR_SUCCESS)
   {
      s_autoRefreshRate = rate;
      return;
   }
   PLOGW << "Headset refused refresh rate " << rate << " Hz (result: " << result << ')';
   m_autoResolution.RateRefused();
}

void VRDevice::EnablePerformanceMetrics()
{
   if (!m_performanceMetricsExtensionSupported)
      return;
   PFN_xrSetPerformanceMetricsStateMETA xrSetPerformanceMetricsStateMETA = nullptr;
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrSetPerformanceMetricsStateMETA", (PFN_xrVoidFunction*)&xrSetPerformanceMetricsStateMETA), "Failed to get xrSetPerformanceMetricsStateMETA.");
   OPENXR_CHECK(xrGetInstanceProcAddr(m_xrInstance, "xrQueryPerformanceMetricsCounterMETA", (PFN_xrVoidFunction*)&m_xrQueryPerformanceMetricsCounterMETA), "Failed to get xrQueryPerformanceMetricsCounterMETA.");
   if (xrSetPerformanceMetricsStateMETA == nullptr || m_xrQueryPerformanceMetricsCounterMETA == nullptr)
      return;
   XrPerformanceMetricsStateMETA state { XR_TYPE_PERFORMANCE_METRICS_STATE_META };
   state.enabled = XR_TRUE;
   const XrResult result = xrSetPerformanceMetricsStateMETA(m_session, &state);
   PLOGI << "Headset performance metrics: " << (result == XR_SUCCESS ? "enabled" : "not available");
   if (result != XR_SUCCESS)
      return;
   xrStringToPath(m_xrInstance, "/perfmetrics_meta/app/gpu_frametime", &m_gpuTimePath);
   xrStringToPath(m_xrInstance, "/perfmetrics_meta/app/cpu_frametime", &m_cpuTimePath);
}

float VRDevice::QueryPerformanceMetric(const XrPath path) const
{
   if (path == XR_NULL_PATH || m_xrQueryPerformanceMetricsCounterMETA == nullptr)
      return 0.f;
   XrPerformanceMetricsCounterMETA counter { XR_TYPE_PERFORMANCE_METRICS_COUNTER_META };
   if (m_xrQueryPerformanceMetricsCounterMETA(m_session, path, &counter) != XR_SUCCESS || (counter.counterFlags & XR_PERFORMANCE_METRICS_COUNTER_FLOAT_VALUE_VALID_BIT_META) == 0)
      return 0.f;
   return counter.floatValue;
}

bool VRDevice::GetUIMatrices(const bool interactive, const float uiWidth, const float uiHeight, Matrix3D uiToClip[2])
{
   if (!m_uiHeadValid || uiWidth <= 0.f || uiHeight <= 0.f)
      return false;
   m_uiPanel.Update(m_uiHead, interactive, uiWidth, uiHeight, uiToClip);
   return true;
}

void VRDevice::UpdateFloorHeight(XrTime time, const vector<XrView>& views)
{
   #if defined(__ANDROID__) && defined(XR_USE_GRAPHICS_API_VULKAN)
   if (m_floorProbe == nullptr)
      return;
   if (m_floorProbeRequested.exchange(false))
      m_floorProbe->Request();
   const XrVector3f& p = views[0].pose.position;
   const XrQuaternionf& q = views[0].pose.orientation;
   const Vertex3Ds forward { -2.f * (q.x * q.z + q.w * q.y), -2.f * (q.y * q.z - q.w * q.x), 2.f * (q.x * q.x + q.y * q.y) - 1.f };
   const PinTable* const table = g_pplayer->m_ptable;
   const float angle = ANGTORAD(m_orientation), x = -m_tablePos.x, y = m_tablePos.y + LockbarToPlayfield + 0.5f * m_scale * VPUTOCM(table->m_bottom - 3.f * table->m_top); // See VRTableGrab
   const Vertex3Ds center { 0.01f * (x * cosf(angle) - y * sinf(angle)), 0.f, -0.01f * (x * sinf(angle) + y * cosf(angle)) };
   float height;
   if (m_floorProbe->Update(m_referenceSpace, time, { p.x, p.y, p.z }, forward, center, height))
   {
      m_floorHeight = 100.f * height;
      m_worldDirty = true;
   }
   #endif
}

void VRDevice::UpdateTableGrab()
{
   const bool isRoomMode = g_pplayer && g_pplayer->IsRoomMode();
   const bool liveUIOpen = g_pplayer && g_pplayer->m_liveUI && g_pplayer->m_liveUI->IsOpened();
   const PinTable* const table = g_pplayer ? g_pplayer->m_ptable : nullptr;
   const float scale = ComputeScale();

   // Proximity + in-front-of-machine check: compute m_nearActiveTable every frame so Left X can refuse entering Play Mode from afar.
   // Accounts for tiny/miniature scales by keeping a comfortable minimum reach (~1.15 m front, ~0.85 m lateral).
   bool nearActiveTable = !isRoomMode;
   if (!isRoomMode && table && m_uiHeadValid && HologramRoom::IsShown())
   {
      constexpr float vpuToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);
      const Matrix3D toPlayfield = Matrix3D::MatrixInverse(m_pfWorld.m_toWorld);
      const Vertex3Ds headPF = toPlayfield.MultiplyVectorNoPerspective({
         m_uiHead.m_position.x / vpuToMeters,
         m_uiHead.m_position.y / vpuToMeters,
         m_uiHead.m_position.z / vpuToMeters });
      const float centerX = 0.5f * (table->m_left + table->m_right);
      const float dxMeters = (headPF.x - centerX) * vpuToMeters * scale;
      const float dyMeters = (headPF.y - table->m_bottom) * vpuToMeters * scale;
      static bool wasNear = false;
      const float margin = wasNear ? 0.15f : 0.f;
      const float maxFront = max(1.15f, 1.35f * scale) + margin;
      const float minFront = -0.35f * scale - margin;
      const float maxSide = max(0.85f, 0.95f * scale) + margin;
      nearActiveTable = (dyMeters >= minFront && dyMeters <= maxFront && fabsf(dxMeters) <= maxSide);
      wasNear = nearActiveTable;
   }
   m_nearActiveTable = nearActiveTable;
   if (!nearActiveTable && !m_walkModeOverride.load())
   {
      // Never leave Play Mode armed when walking away from the table in any Holodeck
      const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
      if (activeRoom.has_value())
         m_walkModeOverride = true;
   }
   const bool inPlayZone = !isRoomMode && !m_grabEnabled && !m_walkModeOverride.load() && nearActiveTable;
   m_inPlayZone = inPlayZone;

   // Update 3D spatialized audio frame for active table (playfield + left/right backbox speakers)
   if (!isRoomMode && table && m_uiHeadValid)
   {
      constexpr float vpuToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);
      const float cx = 0.5f * (table->m_left + table->m_right);
      const float cy = 0.5f * (table->m_top + table->m_bottom);
      const Vertex3Ds pfC = m_pfWorld.m_toWorld.MultiplyVectorNoPerspective({ cx, cy, 0.f }) * vpuToMeters;
      const Vertex3Ds pfR = m_pfWorld.m_toWorld.MultiplyVectorNoPerspective({ table->m_right, cy, 0.f }) * vpuToMeters;
      const Vertex3Ds pfF = m_pfWorld.m_toWorld.MultiplyVectorNoPerspective({ cx, table->m_bottom, 0.f }) * vpuToMeters;
      const Vertex3Ds pfB = m_pfWorld.m_toWorld.MultiplyVectorNoPerspective({ cx, table->m_top, 0.f }) * vpuToMeters;
      const Vertex3Ds halfRight = pfR - pfC;
      const Vertex3Ds halfFront = pfF - pfC;
      // Backbox speakers sit above the rear of the playfield, spaced left/right
      const Vertex3Ds bgCenter { pfB.x, pfB.y + 0.65f * scale, pfB.z };
      const Vertex3Ds bgLeft = bgCenter - halfRight * 0.78f;
      const Vertex3Ds bgRight = bgCenter + halfRight * 0.78f;
      // Head right = normalize(cross(forward, up))
      const Vertex3Ds& hf = m_uiHead.m_forward;
      const Vertex3Ds& hu = m_uiHead.m_up;
      Vertex3Ds hr { hf.y * hu.z - hf.z * hu.y, hf.z * hu.x - hf.x * hu.z, hf.x * hu.y - hf.y * hu.x };
      const float hrLen = sqrtf(hr.x * hr.x + hr.y * hr.y + hr.z * hr.z);
      if (hrLen > 0.001f)
      {
         hr.x /= hrLen;
         hr.y /= hrLen;
         hr.z /= hrLen;
      }
      VPX::VRSpatialAudio::Frame af;
      af.active = true;
      af.headPos[0] = m_uiHead.m_position.x; af.headPos[1] = m_uiHead.m_position.y; af.headPos[2] = m_uiHead.m_position.z;
      af.headRight[0] = hr.x; af.headRight[1] = hr.y; af.headRight[2] = hr.z;
      af.headFwd[0] = hf.x; af.headFwd[1] = hf.y; af.headFwd[2] = hf.z;
      af.pfCenter[0] = pfC.x; af.pfCenter[1] = pfC.y; af.pfCenter[2] = pfC.z;
      af.pfHalfRight[0] = halfRight.x; af.pfHalfRight[1] = halfRight.y; af.pfHalfRight[2] = halfRight.z;
      af.pfHalfFront[0] = halfFront.x; af.pfHalfFront[1] = halfFront.y; af.pfHalfFront[2] = halfFront.z;
      af.bgLeft[0] = bgLeft.x; af.bgLeft[1] = bgLeft.y; af.bgLeft[2] = bgLeft.z;
      af.bgRight[0] = bgRight.x; af.bgRight[1] = bgRight.y; af.bgRight[2] = bgRight.z;
      VPX::VRSpatialAudio::Update(af);
   }
   else
   {
      VPX::VRSpatialAudio::Disable();
   }

   if (m_xrInputHandler)
   {
      m_xrInputHandler->SetUIOpen(liveUIOpen);
      m_xrInputHandler->SetGameplayInputEnabled(inPlayZone && !m_grabEnabled);
   }

   // Y button toggles Move Mode (m_grabEnabled); grips move/turn/scale while Move Mode is ON
   const bool hologramGrabEnabled = m_grabEnabled && !liveUIOpen;
   const bool allowPointActivate = !liveUIOpen && !m_grabEnabled && !inPlayZone;

   VRTableGrab::Hand hands[2];
   VRTableGrab::Hand aimHands[2];
   bool triggerHeld[2] = { false, false };
   if (m_xrInputHandler)
   {
      for (int hand = 0; hand < 2; hand++)
      {
         const ControllerPose& pose = m_controllerPoses[hand];
         const ControllerPose& aim = m_aimPoses[hand].tracked ? m_aimPoses[hand] : pose;
         const bool gripHeld = m_xrInputHandler->IsGripHeld(hand);
         hands[hand].holding = pose.tracked && hologramGrabEnabled && gripHeld;
         hands[hand].position = { pose.position.x, pose.position.y, pose.position.z };
         hands[hand].orientation[0] = pose.orientation.x;
         hands[hand].orientation[1] = pose.orientation.y;
         hands[hand].orientation[2] = pose.orientation.z;
         hands[hand].orientation[3] = pose.orientation.w;

         aimHands[hand].holding = aim.tracked;
         aimHands[hand].position = { aim.position.x, aim.position.y, aim.position.z };
         aimHands[hand].orientation[0] = aim.orientation.x;
         aimHands[hand].orientation[1] = aim.orientation.y;
         aimHands[hand].orientation[2] = aim.orientation.z;
         aimHands[hand].orientation[3] = aim.orientation.w;

         triggerHeld[hand] = pose.tracked && m_xrInputHandler->IsTriggerHeld(hand);
      }
   }
   bool pointingAtActiveTable = false;
   #if defined(ENABLE_BGFX)
   if (table)
   {
      HologramRoom::UpdateGrab(hologramGrabEnabled, allowPointActivate, !isRoomMode, hands, aimHands, triggerHeld,
         m_pfWorld.m_toWorld, table->m_right - table->m_left, table->m_top, table->m_bottom, true, GetFloorHeight(), pointingAtActiveTable);
   }
   #endif
   if (isRoomMode || !m_grabEnabled || !table)
      return;
   // Either Left or Right Grip can initiate grabbing the pointed active table, and the other Grip joins for two-hand scaling
   if (!m_tableGrab.IsHolding() && !pointingAtActiveTable)
   {
      hands[0].holding = false;
      hands[1].holding = false;
   }
   // Changing the size means that the table does not have to fit a real lockbar anymore
   if (hands[0].holding && hands[1].holding && m_fitLockbar)
      SetTableScale(m_scale);
   const bool allowBelowFloor = !HologramRoom::GetActiveRoom().has_value();
   const VRTableGrab::Table geometry { 0.5f * VPUTOCM(table->m_bottom - 3.f * table->m_top), LockbarToPlayfield, m_fitLockbar ? m_lockbarHeight : GetStandingLockbarHeight(1.f), m_fitLockbar, m_floorKnown, GetFloorHeight(), allowBelowFloor };
   VRTableGrab::Placement placement { m_orientation, m_tableYaw, m_tablePitch, m_tablePos.x, m_tablePos.y, m_tablePos.z + GetFloorHeight() + GetStandingLockbarHeight(scale), scale };
   if (!m_tableGrab.Update(hands, geometry, placement))
      return;
   m_tableYaw = placement.yaw;
   m_tablePitch = placement.pitch;
   const float maxDistance = allowBelowFloor ? MaxStandaloneTableDistance : 2500.f; // Without a room, so that it is still accepted when the settings are read
   m_tablePos.x = clamp(placement.x, -maxDistance, maxDistance);
   m_tablePos.y = clamp(placement.y, -maxDistance, maxDistance);
   if (!m_fitLockbar)
      m_tableScale = placement.scale;
   m_tablePos.z = clamp(placement.height - GetFloorHeight() - GetStandingLockbarHeight(ComputeScale()), -150.f, 150.f);
   m_worldDirty = true;
   #if defined(ENABLE_BGFX)
   HologramRoom::MarkRoomDirty();
   #endif
}

XrPosef VRDevice::ApplyLocomotion(const XrPosef& rawPose) const
{
   if (m_locomotionX == 0.f && m_locomotionZ == 0.f && m_locomotionYaw == 0.f)
      return rawPose;
   const float c = cosf(m_locomotionYaw), s = sinf(m_locomotionYaw);
   const float hy = 0.5f * m_locomotionYaw;
   const float cy = cosf(hy), sy = sinf(hy);
   XrPosef out;
   out.position.x = c * rawPose.position.x + s * rawPose.position.z + m_locomotionX;
   out.position.y = rawPose.position.y;
   out.position.z = -s * rawPose.position.x + c * rawPose.position.z + m_locomotionZ;
   const XrQuaternionf& rq = rawPose.orientation;
   out.orientation.w = cy * rq.w - sy * rq.y;
   out.orientation.x = cy * rq.x + sy * rq.z;
   out.orientation.y = cy * rq.y + sy * rq.w;
   out.orientation.z = cy * rq.z - sy * rq.x;
   return out;
}

bool VRDevice::GetTeleportArc(Vertex3Ds& origin, Vertex3Ds& target, float& facingYawRad, bool& valid) const
{
   const std::lock_guard lock(m_teleportMutex);
   if (!m_teleportArcActive)
      return false;
   origin = m_teleportOrigin;
   target = m_teleportTarget;
   facingYawRad = m_teleportFacingYaw;
   valid = m_teleportValid;
   return true;
}

void VRDevice::UpdateArcadeLocomotion(const bool allowed, const XrPosef& rawHeadPose)
{
   const uint64_t now = usec();
   const float dt = m_locomotionLastUs != 0 ? min(static_cast<float>(now - m_locomotionLastUs) * 1e-6f, 0.1f) : 0.f;
   m_locomotionLastUs = now;

   const std::optional<PersistentRoom::Manifest> activeRoom = HologramRoom::GetActiveRoom();
   const bool isArcade = activeRoom.has_value() && activeRoom->IsVirtualArcade();
   if (m_locomotionResetRequested.exchange(false) || !isArcade)
   {
      m_locomotionX = 0.f;
      m_locomotionZ = 0.f;
      m_locomotionYaw = 0.f;
      if (!activeRoom.has_value())
         m_walkModeOverride = false;
      m_snapTurnLatch = false;
      m_teleportAiming = false;
      m_teleportDeltaYaw = 0.f;
      {
         const std::lock_guard lock(m_teleportMutex);
         m_teleportArcActive = false;
      }
      // Allow Right Stick rotate (360) and front-to-back tilt while gripping a machine in Mixed Reality and standalone Move Mode
      if (m_grabEnabled && m_xrInputHandler)
      {
         const bool holdingActiveTable = m_tableGrab.IsHolding();
         const bool holdingHologram = HologramRoom::IsHoldingAny();
         if (holdingActiveTable || holdingHologram)
         {
            const float rightX = m_xrInputHandler->GetStickAxis(2);
            const float rightY = m_xrInputHandler->GetStickAxis(3);
            if (fabsf(rightX) > 0.20f)
            {
               const float deltaDeg = -rightX * 90.f * dt;
               if (holdingHologram)
                  HologramRoom::AddHeldYawOffset(deltaDeg);
               else if (holdingActiveTable)
               {
                  m_tableGrab.AddYawOffset(deltaDeg);
                  m_tableYaw = std::remainder(m_tableYaw + deltaDeg, 360.f);
                  m_worldDirty = true;
               }
            }
            if (fabsf(rightY) > 0.20f)
            {
               const float deltaPitch = rightY * 25.f * dt;
               if (holdingHologram)
                  HologramRoom::AddHeldPitchOffset(deltaPitch);
               else if (holdingActiveTable)
               {
                  m_tableGrab.AddPitchOffset(deltaPitch);
                  m_tablePitch = clamp(m_tablePitch + deltaPitch, -15.f, 15.f);
                  m_worldDirty = true;
               }
            }
         }
      }
      return;
   }

   if (!allowed || !m_xrInputHandler)
   {
      m_snapTurnLatch = false;
      m_teleportAiming = false;
      m_teleportDeltaYaw = 0.f;
      const std::lock_guard lock(m_teleportMutex);
      m_teleportArcActive = false;
      return;
   }

   const float leftX = m_xrInputHandler->GetStickAxis(0);
   const float leftY = m_xrInputHandler->GetStickAxis(1);
   const float rightX = m_xrInputHandler->GetStickAxis(2);
   const float rightY = m_xrInputHandler->GetStickAxis(3);

   // Helper to compute current world head XZ
   auto getWorldHeadXZ = [&](float& hx, float& hz)
   {
      const float c = cosf(m_locomotionYaw), s = sinf(m_locomotionYaw);
      hx = c * rawHeadPose.position.x + s * rawHeadPose.position.z + m_locomotionX;
      hz = -s * rawHeadPose.position.x + c * rawHeadPose.position.z + m_locomotionZ;
   };

   // Helper to rotate m_locomotionYaw in place around current world head XZ
   auto pivotYaw = [&](const float deltaYaw)
   {
      if (fabsf(deltaYaw) < 1e-5f)
         return;
      float hx, hz;
      getWorldHeadXZ(hx, hz);
      m_locomotionYaw += deltaYaw;
      while (m_locomotionYaw > static_cast<float>(M_PI))
         m_locomotionYaw -= 2.f * static_cast<float>(M_PI);
      while (m_locomotionYaw < -static_cast<float>(M_PI))
         m_locomotionYaw += 2.f * static_cast<float>(M_PI);
      const float c = cosf(m_locomotionYaw), s = sinf(m_locomotionYaw);
      const float rx = c * rawHeadPose.position.x + s * rawHeadPose.position.z;
      const float rz = -s * rawHeadPose.position.x + c * rawHeadPose.position.z;
      m_locomotionX = hx - rx;
      m_locomotionZ = hz - rz;
   };

   const bool holdingActiveTable = m_grabEnabled && m_tableGrab.IsHolding();
   const bool holdingHologram = m_grabEnabled && HologramRoom::IsHoldingAny();
   const bool carryingMachine = holdingActiveTable || holdingHologram;

   HologramRoom::ActiveTableBox activeBox;
   if (g_pplayer && !g_pplayer->IsRoomMode() && g_pplayer->m_ptable)
   {
      const PinTable* const tbl = g_pplayer->m_ptable;
      const Matrix3D toTracking = GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
      const float centerX = 0.5f * (tbl->m_left + tbl->m_right), centerY = 0.5f * (tbl->m_top + tbl->m_bottom);
      const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
      const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
      activeBox.valid = true;
      activeBox.x = -VPUTOCM(center.x);
      activeBox.y = -VPUTOCM(center.z);
      activeBox.yaw = RADTOANG(atan2f(-right.z, right.x));
      activeBox.scale = GetTableScale();
      const float halfW = 0.005f * VPUTOCM(tbl->m_right - tbl->m_left) + 0.06f;
      const float halfL = 0.005f * VPUTOCM(tbl->m_bottom - tbl->m_top) + 0.08f;
      activeBox.minX = -halfW;
      activeBox.maxX = halfW;
      activeBox.minZ = -halfL;
      activeBox.maxZ = halfL;
   }

   // 1. Left Stick = Smooth Walk / Strafe (also lets you carry a grabbed machine across rooms!)
   if (fabsf(leftX) > 0.18f || fabsf(leftY) > 0.18f)
   {
      const XrPosef worldHead = ApplyLocomotion(rawHeadPose);
      const bx::Quaternion hq(worldHead.orientation.x, worldHead.orientation.y, worldHead.orientation.z, worldHead.orientation.w);
      const bx::Vec3 hfwd = bx::mul(bx::Vec3(0.f, 0.f, -1.f), hq);
      float fx = hfwd.x, fz = hfwd.z;
      const float flen = sqrtf(fx * fx + fz * fz);
      if (flen > 0.01f)
      {
         fx /= flen;
         fz /= flen;
         const float rx = -fz;
         const float rz = fx;
         constexpr float moveSpeed = 2.2f; // m/s
         const float mx = (fx * leftY + rx * leftX) * moveSpeed * dt;
         const float mz = (fz * leftY + rz * leftX) * moveSpeed * dt;
         const float curX = worldHead.position.x;
         const float curZ = worldHead.position.z;
         float nextX = curX + mx;
         float nextZ = curZ + mz;
         ArcadeEnvironment::ClampWalkable(curX, curZ, nextX, nextZ);
         if (!carryingMachine)
         {
            HologramRoom::ResolveMachineCollision(curX, curZ, nextX, nextZ, &activeBox);
            ArcadeEnvironment::ClampWalkable(curX, curZ, nextX, nextZ);
         }
         m_locomotionX += (nextX - curX);
         m_locomotionZ += (nextZ - curZ);
      }
   }

   // While carrying a machine with Right Grip in the Virtual Arcade:
   // Right Stick X turns the player (carrying the machine around corners with you), Right Stick Y tilts front-to-back.
   if (carryingMachine)
   {
      m_teleportAiming = false;
      {
         const std::lock_guard lock(m_teleportMutex);
         m_teleportArcActive = false;
      }
      float deltaYaw = 0.f;
      if (m_locomotionTurnMode.load() == LocomotionTurnMode::Snap)
      {
         if (!m_snapTurnLatch && fabsf(rightX) > 0.65f)
         {
            deltaYaw = (rightX > 0.f) ? -ANGTORAD(45.f) : ANGTORAD(45.f);
            m_snapTurnLatch = true;
         }
         else if (m_snapTurnLatch && fabsf(rightX) < 0.35f)
         {
            m_snapTurnLatch = false;
         }
      }
      else if (fabsf(rightX) > 0.20f)
      {
         deltaYaw = -rightX * ANGTORAD(90.f) * dt;
      }
      pivotYaw(deltaYaw);

      if (fabsf(rightY) > 0.25f)
      {
         const float deltaPitch = rightY * 25.f * dt;
         if (holdingHologram)
            HologramRoom::AddHeldPitchOffset(deltaPitch);
         else if (holdingActiveTable)
         {
            m_tableGrab.AddPitchOffset(deltaPitch);
            m_tablePitch = clamp(m_tablePitch + deltaPitch, -15.f, 15.f);
            m_worldDirty = true;
         }
      }
      return;
   }

   // 2. Right Stick = Push Forward to Aim Teleport Arc + Rotate Stick for Landing Facing Arrow;
   //                  Push Left/Right (without aiming teleport) for Snap or Smooth Turn.
   const float rightMag = hypotf(rightX, rightY);
   if (!m_teleportAiming && rightY > 0.50f)
   {
      m_teleportAiming = true;
      m_snapTurnLatch = true; // Prevent accidental snap turn while releasing stick
   }

   if (m_teleportAiming)
   {
      if (rightMag > 0.30f)
      {
         // Rotate stick around 360 deg to choose landing orientation relative to current head forward
         m_teleportDeltaYaw = -atan2f(rightX, rightY);

         // Aim from right controller aim pose (falls back to left controller aim pose)
         const ControllerPose& aimPose = m_aimPoses[1].tracked ? m_aimPoses[1] : m_aimPoses[0];
         const float floorY = 0.01f * GetFloorHeight();
         const XrPosef worldHead = ApplyLocomotion(rawHeadPose);
         const Vertex3Ds origin = aimPose.tracked ? aimPose.position : Vertex3Ds { worldHead.position.x, worldHead.position.y - 0.25f, worldHead.position.z };
         const XrQuaternionf& q = aimPose.tracked ? aimPose.orientation : worldHead.orientation;
         // Use bx::mul matching m_uiHead.m_forward so forward is guaranteed accurate out the front of the controller
         const bx::Vec3 fwd = bx::mul(bx::Vec3(0.f, 0.f, -1.f), bx::Quaternion(q.x, q.y, q.z, q.w));
         const bx::Vec3 hfwd = bx::mul(bx::Vec3(0.f, 0.f, -1.f), bx::Quaternion(worldHead.orientation.x, worldHead.orientation.y, worldHead.orientation.z, worldHead.orientation.w));
         const float headYaw = atan2f(-hfwd.x, -hfwd.z);
         float facingYaw = headYaw + m_teleportDeltaYaw;

         // Smooth parabolic throw (v0 = 6.8 m/s, g = 9.8 m/s^2) down to floorY
         const float v0 = 6.8f;
         const float g = 9.8f;
         const float vy = fwd.y * v0;
         const float h = max(origin.y - floorY, 0.05f);
         const float disc = vy * vy + 2.f * g * h;
         const float tHit = clamp((vy + sqrtf(max(disc, 0.f))) / g, 0.05f, 1.45f);
         float tx = origin.x + fwd.x * v0 * tHit;
         float tz = origin.z + fwd.z * v0 * tHit;
         float spotX = 0.f, spotZ = 0.f, spotYaw = 0.f;
         bool valid = false;
         if (HologramRoom::FindTeleportSnapSpot(tx, tz, &activeBox, spotX, spotZ, spotYaw)
            && ArcadeEnvironment::HasLineOfSight(worldHead.position.x, worldHead.position.z, spotX, spotZ))
         {
            // Snap cleanly to the machine's Play Spot and align facing directly toward the table
            tx = spotX;
            tz = spotZ;
            facingYaw = spotYaw;
            float delta = spotYaw - headYaw;
            while (delta > static_cast<float>(M_PI))
               delta -= 2.f * static_cast<float>(M_PI);
            while (delta < -static_cast<float>(M_PI))
               delta += 2.f * static_cast<float>(M_PI);
            m_teleportDeltaYaw = delta;
            valid = true;
         }
         else
         {
            valid = ArcadeEnvironment::IsWalkable(tx, tz)
               && ArcadeEnvironment::HasLineOfSight(worldHead.position.x, worldHead.position.z, tx, tz)
               && !HologramRoom::IsInsideAnyMachine(tx, tz, &activeBox);
         }
         const std::lock_guard lock(m_teleportMutex);
         m_teleportArcActive = true;
         m_teleportOrigin = origin;
         m_teleportTarget = { tx, floorY, tz };
         m_teleportFacingYaw = facingYaw;
         m_teleportValid = valid;
      }
      else
      {
         // Stick released -> execute teleport + apply chosen landing orientation
         m_teleportAiming = false;
         const float applyDeltaYaw = m_teleportDeltaYaw;
         m_teleportDeltaYaw = 0.f;
         bool doTeleport = false;
         Vertex3Ds target { 0.f, 0.f, 0.f };
         {
            const std::lock_guard lock(m_teleportMutex);
            doTeleport = m_teleportArcActive && m_teleportValid;
            target = m_teleportTarget;
            m_teleportArcActive = false;
         }
         if (doTeleport)
         {
            float hx, hz;
            getWorldHeadXZ(hx, hz);
            m_locomotionX += (target.x - hx);
            m_locomotionZ += (target.z - hz);
            pivotYaw(applyDeltaYaw);
         }
      }
   }
   else
   {
      // Turning (Right Stick X) when not aiming teleport
      float deltaYaw = 0.f;
      if (m_locomotionTurnMode.load() == LocomotionTurnMode::Snap)
      {
         if (!m_snapTurnLatch && fabsf(rightX) > 0.65f)
         {
            deltaYaw = (rightX > 0.f) ? -ANGTORAD(45.f) : ANGTORAD(45.f);
            m_snapTurnLatch = true;
         }
         else if (m_snapTurnLatch && fabsf(rightX) < 0.35f)
         {
            m_snapTurnLatch = false;
         }
      }
      else if (fabsf(rightX) > 0.2f)
      {
         deltaYaw = -rightX * ANGTORAD(90.f) * dt;
      }
      pivotYaw(deltaYaw);
   }
}

VRDevice::ViewAdjustMode VRDevice::ToggleViewAdjustMode(ViewAdjustMode mode)
{
   m_viewAdjustMode = (m_viewAdjustMode == mode) ? ViewAdjustMode::None : mode;
   m_grabEnabled = m_viewAdjustMode != ViewAdjustMode::None;
   #if defined(ENABLE_BGFX)
   if (m_grabEnabled && HologramRoom::GetActiveRoom().has_value())
      m_walkModeOverride = true;
   #endif
   m_floorProbeRequested = true; // Under the new place of the table
   m_feetMeasureDelay = 1;
   if (m_xrInputHandler)
      m_xrInputHandler->SetViewAdjustHandler(nullptr);
   // Persist the adjustments when leaving Move Mode
   if (m_viewAdjustMode == ViewAdjustMode::None)
   {
      SaveVRSettings(g_app->m_settings);
      #if defined(ENABLE_BGFX)
      HologramRoom::MarkRoomDirty();
      #endif
      PLOGI << std::format("Table moved: size {:.0f}%, {:.1f} cm above the floor, floor at {:.1f} cm from the one of the headset", 100.f * m_scale, m_tablePos.z, GetFloorHeight());
   }
   return m_viewAdjustMode;
}
#endif

void VRDevice::ResetView()
{
   if (m_viewAdjustMode != ViewAdjustMode::None)
   {
      m_viewAdjustMode = ViewAdjustMode::None;
      m_grabEnabled = false;
      if (m_xrInputHandler)
         m_xrInputHandler->SetViewAdjustHandler(nullptr);
   }
   m_headsetViewCentering = false;
   m_controllerViewCentering = false;
   m_lockbarSetByControllers = false;
   m_orientation = Settings::GetPlayerVR_Orientation_Default();
   m_tablePos.x = Settings::GetPlayerVR_TableX_Default();
   m_tablePos.y = Settings::GetPlayerVR_TableY_Default();
   m_tablePos.z = Settings::GetPlayerVR_TableZ_Default();
   m_tablePitch = Settings::GetPlayerVR_TablePitch_Default();
   m_tableYaw = Settings::GetPlayerVR_TableYaw_Default();
   m_lockbarWidth = Settings::GetPlayer_LockbarWidth_Default();
   m_lockbarHeight = Settings::GetPlayer_LockbarHeight_Default();
   m_tableScale = Settings::GetPlayerVR_TableScale_Default();
   m_fitLockbar = Settings::GetPlayerVR_FitLockbar_Default();
   m_worldDirty = true;
   g_app->m_settings.SetPlayer_LockbarWidth(m_lockbarWidth, false);
   g_app->m_settings.SetPlayer_LockbarHeight(m_lockbarHeight, false);
   SaveVRSettings(g_app->m_settings);
}

void VRDevice::PlaceAtHologram(const VRTableGrab::Placement& placement, const PinTable* const table)
{
   m_orientation = 0.f;
   m_tableYaw = placement.yaw;
   m_tablePitch = clamp(placement.pitch, -15.f, 15.f);
   m_fitLockbar = false;
   m_tableScale = clamp(placement.scale, VRTableGrab::MinScale, VRTableGrab::MaxScale);
   const float scale = m_tableScale;
   const float pivotCm = table ? 0.5f * VPUTOCM(scale * (table->m_bottom - 3.f * table->m_top)) : 0.f;
   m_tablePos.x = clamp(placement.x, -2500.f, 2500.f);
   m_tablePos.y = clamp(placement.y - LockbarToPlayfield - pivotCm, -2500.f, 2500.f);
   m_tablePos.z = clamp(placement.height, -150.f, 150.f);
   #if defined(ENABLE_XR)
   m_headsetViewCentering = false;
   m_controllerViewCentering = false;
   #endif
   m_worldDirty = true;
}

void VRDevice::SaveVRSettings(Settings& settings) const
{
   #if defined(ENABLE_XR)
   // Holodeck machine poses are saved in the Holodeck manifest JSON, not global standalone VR table settings.
   // Saving Holodeck coordinates (e.g. several meters away in an Arcade wing) here would push standalone tables far away.
   if (HologramRoom::GetActiveRoom().has_value())
      return;
   #endif
   settings.SetPlayerVR_Orientation(m_orientation, false);
   settings.SetPlayerVR_TableX(m_tablePos.x, false);
   settings.SetPlayerVR_TableY(m_tablePos.y, false);
   settings.SetPlayerVR_TableZ(m_tablePos.z, false);
   settings.SetPlayerVR_TablePitch(m_tablePitch, false);
   settings.SetPlayerVR_TableYaw(m_tableYaw, false);
   #if defined(ENABLE_XR)
   if (!m_lockbarSetByControllers)
   #endif
   {
      settings.SetPlayerVR_TableScale(m_tableScale, false);
      settings.SetPlayerVR_FitLockbar(m_fitLockbar, false);
   }
}

float VRDevice::ComputeScale() const
{
   if (!m_fitLockbar)
      return clamp(m_tableScale, 0.1f, 2.f);
   // Lockbar is the width of the playfield + 2"1/4
   const PinTable* const table = g_pplayer->m_ptable;
   return clamp(m_lockbarWidth / (VPUTOCM(table->m_right - table->m_left) + 2.25f * 2.54f), 0.1f, 2.0f);
}

float VRDevice::GetStandingLockbarHeight(float scale) const
{
   if (m_fitLockbar)
      return m_lockbarHeight;
   if (const float feetHeight = m_feetHeight; feetHeight > 0.f)
      return scale * feetHeight;
   return scale * clamp(VPUTOCM(g_pplayer->m_ptable->m_groundToLockbarHeight), 50.f, 150.f); // Do not trust tables which have a wrong value
}

void VRDevice::MeasureTableFeetNow()
{
   m_feetMeasureDelay = 1;
   UpdateTableFeet();
   m_feetMeasureDelay = 60; // Re-check after 1s in case scripts toggle cabinet parts lazily
}

void VRDevice::UpdateTableFeet()
{
   if (m_feetMeasureDelay == 0 || --m_feetMeasureDelay != 0)
      return;

   // Same transforms as the ones used for rendering (see RenderFrame), before placing the table in the room and without the tilt set by the user
   PinTable* const table = g_pplayer->m_ptable;
   const float width = table->m_right - table->m_left, length = table->m_bottom - table->m_top;
   const float slope = table->GetPlayfieldSlope(), baseSlope = lerp(table->m_angletiltMin, table->m_angletiltMax, table->m_difficulty);
   const Matrix3D flat = Matrix3D::MatrixScale(1.f, -1.f, 1.f) * Matrix3D::MatrixTranslate(-0.5f * width, length, 0.f);
   const Matrix3D glass = Matrix3D::MatrixTranslate(0.f, 0.f, -table->m_glassBottomHeight);
   const Matrix3D playfieldToLockbar = flat * Matrix3D::MatrixRotateX(ANGTORAD(slope)) * glass;
   const Matrix3D cabinetToLockbar = flat * Matrix3D::MatrixTranslate(0.f, 0.f, table->m_glassBottomHeight - table->m_groundToLockbarHeight) * Matrix3D::MatrixRotateX(ANGTORAD(slope - baseSlope)) * glass;
   VRTableFeet feet;
   string lowestName[4];
   vector<Vertex3Ds> vertices;
   for (IEditable* const part : table->GetParts())
   {
      if (part->GetItemType() != ItemTypeEnum::eItemPrimitive || part->m_desktopBackdrop || !static_cast<Primitive*>(part)->m_d.m_visible || g_pplayer->IsVRRoomPart(part))
         continue;
      const PartGroupData::SpaceReference space = part->GetPartGroup() ? part->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD;
      if (space == PartGroupData::SpaceReference::SR_ROOM || (space == PartGroupData::SpaceReference::SR_CABINET_FEET && m_lockFeetToGround)) // These feet are always on the floor
         continue;
      vertices.clear();
      static_cast<Primitive*>(part)->GetPlacedVertices(vertices);
      const Matrix3D& toLockbar = space == PartGroupData::SpaceReference::SR_PLAYFIELD ? playfieldToLockbar : cabinetToLockbar;
      float minX = FLT_MAX, maxX = -FLT_MAX;
      for (Vertex3Ds& v : vertices)
      {
         v = toLockbar.MultiplyVectorNoPerspective(v);
         minX = min(minX, v.x);
         maxX = max(maxX, v.x);
      }
      if (maxX - minX > 1.6f * width) // Floor, carpet, shadow...
         continue;
      const VRTableFeet previous = feet;
      for (const Vertex3Ds& v : vertices)
         feet.Add(v.x / width, v.y / length - 0.5f, VPUTOCM(-v.z));
      for (int i = 0; i < 4; i++)
         if (feet.GetCorner(i) > previous.GetCorner(i))
            lowestName[i] = part->GetName();
   }

   const float height = feet.GetStandingHeight(), previousHeight = m_feetHeight;
   if (previousHeight > 0.f && height > 0.f && !m_fitLockbar && m_tablePos.z != 0.f) // Not standing on the floor: keep it where the user put it
      m_tablePos.z = clamp(m_tablePos.z + m_scale * (previousHeight - height), -100.f, 100.f);
   m_feetHeight = height;
   m_worldDirty = true;
   if (height != previousHeight)
      PLOGI << std::format("Table stands {:.1f} cm under its lockbar (table file: {:.1f} cm). Lowest parts: {} {:.1f}, {} {:.1f}, {} {:.1f}, {} {:.1f} cm", height, VPUTOCM(table->m_groundToLockbarHeight), //
         lowestName[0], feet.GetCorner(0), lowestName[1], feet.GetCorner(1), lowestName[2], feet.GetCorner(2), lowestName[3], feet.GetCorner(3));
}

void VRDevice::SetTableScale(float scale)
{
   if (m_fitLockbar)
   { // Keep the current height
      const float height = m_tablePos.z + m_lockbarHeight;
      m_fitLockbar = false;
      #if defined(ENABLE_XR)
      m_tablePos.z = clamp(height - m_floorHeight - GetStandingLockbarHeight(ComputeScale()), -100.f, 100.f);
      if (m_floorKnown && fabsf(m_tablePos.z) < 7.f)
         m_tablePos.z = 0.f;
      m_lockbarSetByControllers = false; // Size is now user defined, keep it on recentering
      #endif
   }
   m_tableScale = clamp(scale, VRTableGrab::MinScale, VRTableGrab::MaxScale);
   m_worldDirty = true;
}

void VRDevice::PlaceOnFloor()
{
   m_tablePos.z = 0.f;
   m_tablePitch = 0.f;
   m_feetMeasureDelay = 1;
   m_worldDirty = true;
   #if defined(ENABLE_XR)
   #if defined(ENABLE_BGFX)
   HologramRoom::PlaceAllOnFloor(GetFloorHeight());
   #endif
   m_floorProbeRequested = true;
   PLOGI << std::format("Table placed on the floor, size {:.0f}%, floor at {:.1f} cm from the one of the headset", 100.f * m_scale, GetFloorHeight());
   #endif
   SaveVRSettings(g_app->m_settings);
}
