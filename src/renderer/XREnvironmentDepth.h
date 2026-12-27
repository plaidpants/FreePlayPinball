// license:GPLv3+

#pragma once

#ifdef XR_USE_GRAPHICS_API_VULKAN

#include <vector>

// Depth of the real room, measured by the headset (XR_META_environment_depth, Quest 3 & 3S). It is used in mixed reality to let real objects hide the table.
//
// Everything is done by the render thread. Depth images are only wrapped by BGFX: they always stay in the 'shader read only' layout, as asked by the
// extension, which needs a BGFX that does not change the layout of external depth textures (see platforms/android-arm64-v8a/external.sh).
class XREnvironmentDepth final
{
public:
   XREnvironmentDepth(XrInstance instance, XrSession session)
      : m_session(session)
   {
      const auto get = [instance](const char* name, auto& function) { return XR_SUCCEEDED(xrGetInstanceProcAddr(instance, name, reinterpret_cast<PFN_xrVoidFunction*>(&function))) && function != nullptr; };
      m_hasFunctions = get("xrCreateEnvironmentDepthProviderMETA", m_createProvider) && get("xrDestroyEnvironmentDepthProviderMETA", m_destroyProvider)
         && get("xrStartEnvironmentDepthProviderMETA", m_startProvider) && get("xrStopEnvironmentDepthProviderMETA", m_stopProvider)
         && get("xrCreateEnvironmentDepthSwapchainMETA", m_createSwapchain) && get("xrDestroyEnvironmentDepthSwapchainMETA", m_destroySwapchain)
         && get("xrEnumerateEnvironmentDepthSwapchainImagesMETA", m_enumerateImages) && get("xrGetEnvironmentDepthSwapchainStateMETA", m_getSwapchainState)
         && get("xrAcquireEnvironmentDepthImageMETA", m_acquireImage);
   }

   ~XREnvironmentDepth() { Destroy(); }

   // Start or stop measuring. When stopped, everything is destroyed after a delay as it may slow down the headset, like passthrough does.
   void Update(const bool enable, const uint32_t now)
   {
      if (enable && !m_failed && m_stopTime == 0)
      {
         if (m_provider == XR_NULL_HANDLE)
            Create();
      }
      else if (m_provider != XR_NULL_HANDLE)
      {
         if (m_stopTime == 0)
         {
            m_stopTime = now == 0 ? 1 : now;
            m_stopProvider(m_provider);
            ReleaseTextures();
            PLOGI << "Room depth stopped";
         }
         else if (now - m_stopTime > 1000) // Let the last frames which used the images be finished
            Destroy();
      }
   }

   void ReleaseTextures()
   {
      m_available = false;
      m_samplers.clear();
      for (const bgfx::TextureHandle texture : m_textures)
         bgfx::destroy(texture);
      m_textures.clear();
   }

   // Get the last measure, to be used until xrEndFrame. clipToTracking are the inverse of the view & projection matrices of the eyes
   void Acquire(RenderDevice* const rd, const XrSpace space, const XrTime time, const Matrix3D clipToTracking[2])
   {
      m_available = false;
      if (m_provider == XR_NULL_HANDLE || m_stopTime != 0)
         return;
      const XrEnvironmentDepthImageAcquireInfoMETA info { XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_ACQUIRE_INFO_META, nullptr, space, time };
      XrEnvironmentDepthImageMETA image { XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_META };
      image.views[0].type = image.views[1].type = XR_TYPE_ENVIRONMENT_DEPTH_IMAGE_VIEW_META;
      const XrResult result = m_acquireImage(m_provider, &info, &image);
      if (result != m_lastResult)
      {
         m_lastResult = result;
         if (result == XR_SUCCESS)
         {
            PLOGI << std::format("Room depth received: near {}, far {}, left eye view from {:.0f} to {:.0f} and {:.0f} to {:.0f} degrees", image.nearZ, image.farZ, RADTOANG(image.views[0].fov.angleLeft),
               RADTOANG(image.views[0].fov.angleRight), RADTOANG(image.views[0].fov.angleDown), RADTOANG(image.views[0].fov.angleUp));
         }
         else
         {
            PLOGI << "Room depth not received, result: " << result;
         }
      }
      if (result != XR_SUCCESS || image.swapchainIndex >= m_images.size() || image.nearZ <= 0.f) // XR_ENVIRONMENT_DEPTH_NOT_AVAILABLE_META is not an error
         return;
      if (m_textures.empty() && !CreateTextures(rd))
         return;
      for (int eye = 0; eye < 2; eye++)
      {
         Matrix3D view;
         XrPosef_ToMatrix3D(&view, &image.views[eye].pose);
         m_clipToRoom[eye] = clipToTracking[eye] * view * ViewToImage(image.views[eye].fov);
      }
      const bool infinite = !std::isfinite(image.farZ) || image.farZ < image.nearZ;
      m_params = vec4(1.f / image.nearZ, (infinite ? 1.f : 1.f - image.nearZ / image.farZ) / image.nearZ, static_cast<float>(m_width), static_cast<float>(m_height));
      m_index = image.swapchainIndex;
      m_available = true;
   }

   // Position in the view of a depth camera, to: position in its image * distance, homogeneous coordinate (used to get the distance back), distance
   static Matrix3D ViewToImage(const XrFovf& fov)
   {
      const float l = tanf(fov.angleLeft), r = tanf(fov.angleRight), b = tanf(fov.angleDown), t = tanf(fov.angleUp);
      return Matrix3D { //
         1.f / (r - l), 0.f, 0.f, 0.f, //
         0.f, 1.f / (t - b), 0.f, 0.f, //
         l / (r - l), b / (t - b), 0.f, -1.f, //
         0.f, 0.f, 1.f, 0.f };
   }

   // Used by the logic thread while it prepares the frame
   bool IsAvailable() const { return m_available; }
   const std::shared_ptr<Sampler>& GetSampler() const { return m_samplers[m_index]; }
   const Matrix3D* GetClipToRoom() const { return m_clipToRoom; }
   const vec4& GetParams() const { return m_params; }

private:
   void Create()
   {
      m_failed = true;
      if (!m_hasFunctions)
      {
         PLOGE << "Room depth functions are not available";
         return;
      }
      constexpr XrEnvironmentDepthProviderCreateInfoMETA providerInfo { XR_TYPE_ENVIRONMENT_DEPTH_PROVIDER_CREATE_INFO_META };
      if (Failed(m_createProvider(m_session, &providerInfo, &m_provider), "create the room depth provider"))
      {
         m_provider = XR_NULL_HANDLE;
         return;
      }
      constexpr XrEnvironmentDepthSwapchainCreateInfoMETA swapchainInfo { XR_TYPE_ENVIRONMENT_DEPTH_SWAPCHAIN_CREATE_INFO_META };
      XrEnvironmentDepthSwapchainStateMETA state { XR_TYPE_ENVIRONMENT_DEPTH_SWAPCHAIN_STATE_META };
      uint32_t count = 0;
      if (Failed(m_createSwapchain(m_provider, &swapchainInfo, &m_swapchain), "create the room depth images")
         || Failed(m_getSwapchainState(m_swapchain, &state), "get the size of the room depth images")
         || Failed(m_enumerateImages(m_swapchain, 0, &count, nullptr), "count the room depth images"))
      {
         Destroy();
         return;
      }
      m_images.assign(count, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR });
      if (Failed(m_enumerateImages(m_swapchain, count, &count, reinterpret_cast<XrSwapchainImageBaseHeader*>(m_images.data())), "get the room depth images")
         || Failed(m_startProvider(m_provider), "start the room depth"))
      {
         Destroy();
         return;
      }
      m_width = state.width;
      m_height = state.height;
      m_lastResult = XR_RESULT_MAX_ENUM;
      m_failed = false;
      PLOGI << "Room depth started: " << m_width << 'x' << m_height << ", " << count << " images";
   }

   bool CreateTextures(RenderDevice* const rd)
   {
      for (size_t i = 0; i < m_images.size(); i++)
      {
         const bgfx::TextureHandle texture = bgfx::createTexture2D(static_cast<uint16_t>(m_width), static_cast<uint16_t>(m_height), false, 2, bgfx::TextureFormat::D16, BGFX_TEXTURE_NONE | BGFX_SAMPLER_NONE, nullptr,
            reinterpret_cast<uint64_t>(m_images[i].image));
         if (!bgfx::isValid(texture))
         {
            PLOGE << "Failed to use the room depth images";
            ReleaseTextures();
            m_failed = true;
            return false;
         }
         m_textures.push_back(texture);
         m_samplers.push_back(std::make_shared<Sampler>(rd, "RoomDepth" + std::to_string(i), SurfaceType::RT_STEREO, texture, bgfx::TextureFormat::D16, m_width, m_height, false));
      }
      return !m_textures.empty();
   }

   void Destroy()
   {
      ReleaseTextures();
      m_images.clear();
      if (m_swapchain != XR_NULL_HANDLE)
         m_destroySwapchain(m_swapchain);
      m_swapchain = XR_NULL_HANDLE;
      if (m_provider != XR_NULL_HANDLE)
         m_destroyProvider(m_provider);
      m_provider = XR_NULL_HANDLE;
      m_stopTime = 0;
   }

   static bool Failed(const XrResult result, const char* const what)
   {
      if (XR_SUCCEEDED(result))
         return false;
      PLOGE << "Failed to " << what << ", result: " << result;
      return true;
   }

   const XrSession m_session;
   bool m_hasFunctions = false;
   bool m_failed = false; // Do not try again on each frame
   uint32_t m_stopTime = 0;
   XrResult m_lastResult = XR_RESULT_MAX_ENUM;

   XrEnvironmentDepthProviderMETA m_provider = XR_NULL_HANDLE;
   XrEnvironmentDepthSwapchainMETA m_swapchain = XR_NULL_HANDLE;
   std::vector<XrSwapchainImageVulkanKHR> m_images;
   std::vector<bgfx::TextureHandle> m_textures;
   std::vector<std::shared_ptr<Sampler>> m_samplers;
   uint32_t m_width = 0, m_height = 0;

   bool m_available = false;
   uint32_t m_index = 0;
   Matrix3D m_clipToRoom[2];
   vec4 m_params;

   PFN_xrCreateEnvironmentDepthProviderMETA m_createProvider = nullptr;
   PFN_xrDestroyEnvironmentDepthProviderMETA m_destroyProvider = nullptr;
   PFN_xrStartEnvironmentDepthProviderMETA m_startProvider = nullptr;
   PFN_xrStopEnvironmentDepthProviderMETA m_stopProvider = nullptr;
   PFN_xrCreateEnvironmentDepthSwapchainMETA m_createSwapchain = nullptr;
   PFN_xrDestroyEnvironmentDepthSwapchainMETA m_destroySwapchain = nullptr;
   PFN_xrEnumerateEnvironmentDepthSwapchainImagesMETA m_enumerateImages = nullptr;
   PFN_xrGetEnvironmentDepthSwapchainStateMETA m_getSwapchainState = nullptr;
   PFN_xrAcquireEnvironmentDepthImageMETA m_acquireImage = nullptr;
};

#endif
