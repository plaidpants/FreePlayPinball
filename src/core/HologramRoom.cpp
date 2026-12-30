// license:GPLv3+

#include "core/stdafx.h"
#include "HologramRoom.h"

#if defined(ENABLE_XR) && defined(ENABLE_BGFX)

#include "core/VPApp.h"
#include "math/MeshUtils.h"
#include "parts/bumper.h"
#include "parts/flasher.h"
#include "parts/flipper.h"
#include "parts/gate.h"
#include "parts/hittarget.h"
#include "parts/kicker.h"
#include "parts/light.h"
#include "parts/primitive.h"
#include "parts/ramp.h"
#include "parts/rubber.h"
#include "parts/spinner.h"
#include "parts/surface.h"
#include "parts/trigger.h"
#include "renderer/AstcCompressor.h"
#include "renderer/IndexBuffer.h"
#include "renderer/MeshBuffer.h"
#include "renderer/RenderDevice.h"
#include "renderer/Renderer.h"
#include "renderer/VertexBuffer.h"
#include "renderer/VRDevice.h"
#include "ui/live/LiveUI.h"
#include "utils/color.h"
#include "utils/objloader.h"

#include <numeric>

vector<HologramRoom::Instance> HologramRoom::s_instances;
std::mutex HologramRoom::s_mutex;
std::atomic<size_t> HologramRoom::s_drawnTriangles = 0;
std::atomic<bool> HologramRoom::s_shown = false;

namespace
{

constexpr float VPUToMeters = static_cast<float>(0.0254 * 1.0625 / 50.);

std::filesystem::path GetFolder() { return g_app->m_fileLocator.GetAppPath(FileLocator::AppSubFolder::Preferences) / "holograms"; }

// Position in the room of a copy, from meters to the tracking space in VP units
Matrix3D GetPlacementMatrix(const VRTableGrab::Placement& placement)
{
   const float yaw = ANGTORAD(placement.yaw), c = cosf(yaw), s = sinf(yaw);
   Matrix3D rotation = Matrix3D::MatrixIdentity(); // Around the vertical axis, counterclockwise when seen from above
   rotation._11 = c;
   rotation._13 = -s;
   rotation._31 = s;
   rotation._33 = c;
   return Matrix3D::MatrixScale(placement.scale / VPUToMeters) * rotation
      * Matrix3D::MatrixTranslate(-0.01f * placement.x / VPUToMeters, 0.01f * placement.height / VPUToMeters, -0.01f * placement.y / VPUToMeters);
}

std::array<float, 12> ToArray(const Matrix3D& m)
{
   std::array<float, 12> result;
   for (int i = 0; i < 4; i++)
      for (int j = 0; j < 3; j++)
         result[i * 3 + j] = m.m[i][j];
   return result;
}

uint8_t ToSRGB(const float value)
{
   const float v = value > 0.f ? min(value, 1.f) : 0.f;
   return static_cast<uint8_t>((v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.f / 2.4f) - 0.055f) * 255.f + 0.5f);
}

float FromSRGB(const uint8_t value)
{
   const float v = static_cast<float>(value) / 255.f;
   return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

bool Decode(const BaseTexture& bitmap, std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
{
   width = bitmap.width();
   height = bitmap.height();
   range = 1.f;
   const size_t count = static_cast<size_t>(width) * height;
   const size_t channels = bitmap.HasAlpha() ? 4 : 3;
   if (bitmap.datac() == nullptr)
      return false;
   pixels.resize(count * 4);
   uint8_t* to = pixels.data();
   switch (bitmap.m_format)
   {
   case BaseTexture::BW:
      for (const uint8_t* from = static_cast<const uint8_t*>(bitmap.datac()); to < pixels.data() + pixels.size(); to += 4, from++)
      {
         to[0] = to[1] = to[2] = *from;
         to[3] = 255;
      }
      return true;

   case BaseTexture::RGB:
   case BaseTexture::RGBA:
   case BaseTexture::SRGB:
   case BaseTexture::SRGBA:
      for (const uint8_t* from = static_cast<const uint8_t*>(bitmap.datac()); to < pixels.data() + pixels.size(); to += 4, from += channels)
      {
         to[0] = from[0];
         to[1] = from[1];
         to[2] = from[2];
         to[3] = channels == 4 ? from[3] : 255;
      }
      return true;

   case BaseTexture::RGB_FP16:
   case BaseTexture::RGBA_FP16:
   case BaseTexture::RGB_FP32:
   case BaseTexture::RGBA_FP32:
   {
      const bool isHalf = bitmap.m_format == BaseTexture::RGB_FP16 || bitmap.m_format == BaseTexture::RGBA_FP16;
      const auto get = [&](const size_t i) { return isHalf ? half2float(static_cast<const uint16_t*>(bitmap.datac())[i]) : static_cast<const float*>(bitmap.datac())[i]; };
      float peak = 0.f;
      for (size_t i = 0; i < count; i++)
         for (size_t c = 0; c < 3; c++)
            if (const float v = get(i * channels + c); std::isfinite(v))
               peak = max(peak, v);
      range = clamp(peak, 0.05f, 16.f);
      std::array<uint8_t, 4096> encode;
      for (size_t i = 0; i < encode.size(); i++)
      {
         const float v = static_cast<float>(i) / static_cast<float>(encode.size() - 1);
         encode[i] = static_cast<uint8_t>((v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.f / 2.4f) - 0.055f) * 255.f + 0.5f);
      }
      const float scale = static_cast<float>(encode.size() - 1) / range;
      for (size_t i = 0; i < count; i++, to += 4)
      {
         for (size_t c = 0; c < 3; c++)
         {
            const float v = get(i * channels + c) * scale;
            to[c] = encode[v > 0.f ? min(static_cast<size_t>(min(v, 65535.f)), encode.size() - 1) : 0];
         }
         const float alpha = channels == 4 ? get(i * channels + 3) : 1.f;
         to[3] = static_cast<uint8_t>((alpha > 0.f ? min(alpha, 1.f) : 0.f) * 255.f + 0.5f);
      }
      return true;
   }
   default: return false;
   }
}

}


///////////////////////////////////////////////////////////////////////////////
//
// Copies in the room

HologramRoom::HologramRoom(Player* const player)
   : m_player(player)
{
}

HologramRoom::~HologramRoom()
{
   m_cancel = true;
   if (m_builder.joinable())
      m_builder.join(); // It reads the shapes and the images of the table
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
      instance.model->Release();
}

bool HologramRoom::IsSupported() { return g_isMobile && g_pplayer && g_pplayer->m_vrDevice && g_pplayer->m_renderer->m_renderDevice->m_basicShader->HasHologramPrograms(); }

vector<HologramRoom::Recording> HologramRoom::GetRecordings()
{
   vector<Recording> recordings;
   std::error_code ec;
   for (const auto& entry : std::filesystem::directory_iterator(GetFolder(), ec))
      if (entry.path().extension() == ".hologram")
         if (string name = Hologram::LoadName(entry.path()); !name.empty())
            recordings.push_back({ entry.path(), std::move(name) });
   std::ranges::sort(recordings, [](const Recording& a, const Recording& b) { return lowerCase(a.name) < lowerCase(b.name); });
   return recordings;
}

bool HologramRoom::HasOldRecordings()
{
   std::error_code ec;
   for (const auto& entry : std::filesystem::directory_iterator(GetFolder(), ec))
      if (entry.path().extension() == ".hologram" && Hologram::LoadName(entry.path()).empty())
         return true;
   return false;
}

size_t HologramRoom::GetCount()
{
   const std::lock_guard lock(s_mutex);
   return s_instances.size();
}

bool HologramRoom::Add(const std::filesystem::path& path)
{
   std::shared_ptr<Model> model;
   {
      const std::lock_guard lock(s_mutex);
      for (const Instance& instance : s_instances)
         if (instance.model->path == path)
            model = instance.model;
   }
   if (model == nullptr)
   {
      std::shared_ptr<Hologram> hologram = Hologram::Load(path);
      if (hologram == nullptr)
      {
         PLOGE << "Failed to load hologram " << path.string();
         return false;
      }
      model = std::make_shared<Model>();
      model->hologram = std::move(hologram);
      model->path = path;
   }

   // On the right of the table, then on its left, then further
   const PinTable* const table = m_player->m_ptable;
   const Matrix3D toTracking = m_player->m_vrDevice->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
   const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
   const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
   const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
   const float length = max(sqrtf(right.x * right.x + right.z * right.z), 0.001f);
   const std::lock_guard lock(s_mutex);
   const int rank = static_cast<int>(s_instances.size());
   const float offset = 0.9f * static_cast<float>(rank / 2 + 1) * (rank % 2 == 0 ? 1.f : -1.f);
   Instance& instance = s_instances.emplace_back();
   instance.model = std::move(model);
   instance.placement.x = -100.f * (center.x * VPUToMeters + right.x / length * offset);
   instance.placement.y = -100.f * (center.z * VPUToMeters + right.z / length * offset);
   instance.placement.yaw = RADTOANG(atan2f(-right.z, right.x));
   instance.placement.height = m_player->m_vrDevice->GetRoomFloorHeight();
   PLOGI << std::format("Hologram of '{}' added, {} in the room", instance.model->hologram->m_name, s_instances.size());
   return true;
}

void HologramRoom::RemoveLast()
{
   const std::lock_guard lock(s_mutex);
   if (s_instances.empty())
      return;
   const std::shared_ptr<Model> model = s_instances.back().model;
   s_instances.pop_back();
   if (std::ranges::none_of(s_instances, [&model](const Instance& instance) { return instance.model == model; }))
      model->Release();
}

void HologramRoom::RemoveAll()
{
   const std::lock_guard lock(s_mutex);
   for (const Instance& instance : s_instances)
      instance.model->Release();
   s_instances.clear();
}

void HologramRoom::Model::Release()
{
   mesh = nullptr;
   displayMesh = nullptr;
   if (g_pplayer && g_pplayer->m_renderer)
      for (const std::shared_ptr<BaseTexture>& texture : { atlas, display })
         if (texture)
            g_pplayer->m_renderer->m_renderDevice->m_texMan.UnloadTexture(texture.get());
   atlas = nullptr;
   display = nullptr;
   displayFrame = -1;
}

bool HologramRoom::Model::Setup(Renderer* const renderer)
{
   if (mesh)
      return true;
   static_assert(sizeof(Hologram::Vertex) == sizeof(Vertex3D_NoTex2));
   RenderDevice* const rd = renderer->m_renderDevice;

   atlas = BaseTexture::Create(Hologram::AtlasSize, Hologram::AtlasSize, BaseTexture::SRGBA);
   if (atlas == nullptr)
      return false;
   atlas->SetName("Hologram");
   atlas->SetIsOpaque(false);
   #if defined(ENABLE_ASTC_TEXTURES)
   if (hologram->m_compressed && AstcCompressor::IsSupported())
   {
      atlas->m_astc = hologram->m_compressed;
      atlas->ReleaseData();
   }
   else
   #endif
   if (hologram->m_pixels.size() == static_cast<size_t>(Hologram::AtlasSize) * Hologram::AtlasSize * 4)
      memcpy(atlas->data(), hologram->m_pixels.data(), hologram->m_pixels.size());
   else
   {
      atlas = nullptr;
      return false;
   }

   const auto createMesh = [rd](const string& name, const Hologram::Vertex* const vertices, const size_t vertexCount, const vector<unsigned int>& indices)
   {
      auto vertexBuffer = std::make_shared<VertexBuffer>(rd, static_cast<unsigned int>(vertexCount), reinterpret_cast<const float*>(vertices));
      auto indexBuffer = std::make_shared<IndexBuffer>(rd, indices);
      return std::make_shared<MeshBuffer>(name, vertexBuffer, indexBuffer, true);
   };
   if (const Hologram::Display& source = hologram->m_display; source.IsValid())
   {
      Hologram::Vertex corners[4];
      constexpr float uv[4][2] = { { 0.f, 0.f }, { 0.f, 1.f }, { 1.f, 1.f }, { 1.f, 0.f } };
      for (int i = 0; i < 4; i++)
         corners[i] = { source.corners[i * 3], source.corners[i * 3 + 1], source.corners[i * 3 + 2], 0.f, 1.3f, 1.f, uv[i][0], uv[i][1] };
      displayMesh = createMesh("Hologram.Display"s, corners, 4, { 0, 1, 2, 0, 2, 3 });
   }
   mesh = createMesh("Hologram"s, hologram->m_vertices.data(), hologram->m_vertices.size(), hologram->m_indices);
   return true;
}

void HologramRoom::Model::UpdateDisplay(const size_t sample)
{
   const Hologram::Display& source = hologram->m_display;
   const int frame = source.samples[sample % source.samples.size()];
   if (frame == displayFrame && display)
      return;
   displayFrame = frame;
   // Dots of 4 x 4 pixels, or the plain image for screens which are not made of large dots
   const unsigned int dot = source.width <= 256 ? 4 : 1;
   const unsigned int width = source.width * dot, height = source.height * dot;
   vector<uint32_t> pixels(static_cast<size_t>(width) * height);
   const uint8_t* from = source.GetFrame(sample);
   constexpr unsigned int mask[4] = { 70, 255, 255, 70 };
   unsigned int tint[3];
   const float peak = max(max(source.tint[0], source.tint[1]), max(source.tint[2], 0.001f));
   for (int i = 0; i < 3; i++)
      tint[i] = static_cast<unsigned int>(powf(clamp(source.tint[i] / peak, 0.f, 1.f), 1.f / 2.2f) * 255.f + 0.5f);
   for (unsigned int y = 0; y < source.height; y++)
      for (unsigned int x = 0; x < source.width; x++, from += source.channels)
      {
         const unsigned int color[3] = { source.channels == 3 ? from[0] : from[0] * tint[0] / 255u, source.channels == 3 ? from[1] : from[0] * tint[1] / 255u, source.channels == 3 ? from[2] : from[0] * tint[2] / 255u };
         for (unsigned int dy = 0; dy < dot; dy++)
            for (unsigned int dx = 0; dx < dot; dx++)
            {
               const unsigned int light = dot == 1 ? 255 : mask[dx] * mask[dy] / 255;
               pixels[static_cast<size_t>(y * dot + dy) * width + x * dot + dx] = 0xFF000000u | (color[2] * light / 255) << 16 | (color[1] * light / 255) << 8 | (color[0] * light / 255);
            }
      }
   BaseTexture::Update(display, width, height, BaseTexture::SRGBA, pixels.data());
   if (display)
      display->SetIsOpaque(true);
}

void HologramRoom::Render(Renderer* const renderer)
{
   const std::lock_guard lock(s_mutex);
   m_player->m_vrDevice->SetSceneRange(s_instances.empty() ? 0.f : 15.f);
   s_shown = !s_instances.empty();
   s_drawnTriangles = 0;
   if (s_instances.empty() || !IsSupported())
      return;
   RenderDevice* const rd = renderer->m_renderDevice;
   Shader* const shader = rd->m_basicShader;
   const double time = static_cast<double>(usec()) * 1e-6;

   struct Visible
   {
      Instance* instance;
      float distance; // Meters, at real size
      float angle; // From the direction the head is looking to, in degrees
   };
   renderer->SetTrackingReference();
   vector<Visible> visible;
   for (Instance& instance : s_instances)
   {
      if (!instance.model->Setup(renderer))
         continue;
      // Skip the ones which are out of view
      const Hologram& hologram = *instance.model->hologram;
      renderer->UpdateBasicShaderMatrix(GetPlacementMatrix(instance.placement));
      bool isVisible = false;
      for (int eye = 0; eye < rd->m_nEyes; eye++)
      {
         const Matrix3D& mvp = renderer->GetMVP().GetModelViewProj(eye);
         unsigned int outside = 0x1F;
         for (int i = 0; i < 8; i++)
         {
            const float x = (i & 1) ? hologram.m_min[0] : hologram.m_max[0], y = (i & 2) ? hologram.m_min[1] : hologram.m_max[1], z = (i & 4) ? hologram.m_min[2] : hologram.m_max[2];
            const float xp = mvp._11 * x + mvp._21 * y + mvp._31 * z + mvp._41;
            const float yp = mvp._12 * x + mvp._22 * y + mvp._32 * z + mvp._42;
            const float wp = mvp._14 * x + mvp._24 * y + mvp._34 * z + mvp._44;
            outside &= (xp < -wp ? 0x01 : 0) | (xp > wp ? 0x02 : 0) | (yp < -wp ? 0x04 : 0) | (yp > wp ? 0x08 : 0) | (wp <= 0.f ? 0x10 : 0);
         }
         isVisible |= outside == 0;
      }
      if (!isVisible)
      {
         instance.detail = Hologram::Far; // So that nothing changes in front of the player: the best one is used again as soon as it is looked at
         continue;
      }
      // From the place where it is the most detailed: the middle of the playfield
      const Vertex3Ds center = renderer->GetMVP().GetModelView(0).MultiplyVectorNoPerspective({ 0.f, 1.f, 0.f });
      const float distance = sqrtf(center.x * center.x + center.y * center.y + center.z * center.z) * VPUToMeters / instance.placement.scale;
      visible.push_back({ &instance, distance, RADTOANG(atan2f(sqrtf(center.x * center.x + center.y * center.y), -center.z)) });
   }

   // Level of detail: the best one is only used for the closest ones which are looked at. When playing, these are not the holograms, so they do not cost much
   std::ranges::sort(visible, [](const Visible& a, const Visible& b) { return a.distance < b.distance; });
   size_t nearCount = 0, budget = 700000;
   for (const Visible& item : visible)
   {
      Hologram::Detail& detail = item.instance->detail;
      const Hologram& hologram = *item.instance->model->hologram;
      // Margins avoid going back and forth between two levels
      const float nearDistance = detail == Hologram::Near ? 3.f : 2.6f, mediumDistance = detail == Hologram::Far ? 5.f : 5.6f, nearAngle = detail == Hologram::Near ? 50.f : 44.f;
      const auto fits = [&](const Hologram::Detail wanted) { return hologram.GetTriangleCount(wanted) <= budget; };
      if (item.distance < nearDistance && item.angle < nearAngle && nearCount < 2 && fits(Hologram::Near))
      {
         detail = Hologram::Near;
         nearCount++;
      }
      else
         detail = item.distance < mediumDistance && fits(Hologram::Medium) ? Hologram::Medium : Hologram::Far;
      const size_t count = hologram.GetTriangleCount(detail);
      budget -= min(budget, count);
      s_drawnTriangles += count;
   }

   std::ranges::reverse(visible); // Transparent parts are drawn from the furthest
   const std::shared_ptr<Sampler> environment = renderer->GetEnvironment();
   const float surfaceLight = renderer->GetSurfaceLight(), envScale = renderer->GetEnvironmentScale();
   const std::shared_ptr<Sampler> radiance = renderer->GetEnvironmentRadiance();
   const float otherLight = max(0.f, surfaceLight - envScale * renderer->GetEnvironmentIrradiance()); // Lamps above the table
   int rank = 0;
   for (const Visible& item : visible)
   {
      const Instance& instance = *item.instance;
      Model& model = *instance.model;
      const Hologram& hologram = *model.hologram;
      renderer->UpdateBasicShaderMatrix(GetPlacementMatrix(instance.placement));
      auto lamps = std::make_shared<vector<vec4>>(Shader::HologramUniformCount + Shader::HologramMaterialUniformCount);
      hologram.GetLamps(time, instance.grab.IsHolding() ? 1.7f : instance.pointed ? 1.35f : 1.f, surfaceLight, reinterpret_cast<float*>(lamps->data()));
      (*lamps)[Hologram::MaxLamps] = vec4(hologram.m_pull[instance.detail] * instance.placement.scale / VPUToMeters, otherLight, envScale, static_cast<float>(environment->GetHeight()));
      static_assert(Hologram::MaxMaterials * 2 == Shader::HologramMaterialUniformCount && sizeof(Hologram::Material) == 2 * sizeof(vec4));
      if (!hologram.m_materials.empty())
         memcpy(static_cast<void*>(lamps->data() + Shader::HologramUniformCount), hologram.m_materials.data(), hologram.m_materials.size() * sizeof(Hologram::Material));
      rd->m_hologramLamps = lamps;
      shader->SetVector(ShaderUniform::staticColor_Alpha, 1.f, 1.f, 1.f, 1.f);
      shader->SetTechnique(ShaderTechnique::unshaded_with_texture);
      shader->SetTexture(ShaderUniform::tex_base_color, model.atlas.get(), false, instance.detail == Hologram::Near ? SamplerFilter::SF_ANISOTROPIC : SamplerFilter::SF_TRILINEAR, SamplerAddressMode::SA_CLAMP,
         SamplerAddressMode::SA_CLAMP);
      static constexpr Vertex3Ds pos { 0.f, 0.f, 0.f };
      uint32_t start = 0;
      for (int detail = 0; detail < instance.detail; detail++)
         for (const Hologram::Run& run : hologram.m_runs[detail])
            start += run.count;
      int call = 0;
      for (const Hologram::Run& run : hologram.m_runs[instance.detail])
      {
         const int pass = static_cast<int>(run.pass);
         const uint32_t count = run.count;
         if (count == 0)
            continue;
         const bool isTransparent = pass >= Hologram::Alpha;
         rd->m_hologramPass = pass;
         rd->m_hologramEnvironment = Hologram::HasMaterial(pass) ? environment : nullptr;
         rd->m_hologramRadiance = Hologram::HasMaterial(pass) ? radiance : nullptr;
         rd->ResetRenderState();
         rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE); // Machines are often modeled with single sided panels
         if (isTransparent)
         {
            rd->SetRenderState(RenderState::ZWRITEENABLE, pass == Hologram::Alpha ? RenderState::RS_TRUE : RenderState::RS_FALSE);
            rd->SetRenderState(RenderState::ALPHABLENDENABLE, RenderState::RS_TRUE);
            rd->SetRenderState(RenderState::SRCBLEND, pass == Hologram::Glow ? RenderState::SRC_ALPHA : RenderState::ONE);
            rd->SetRenderState(RenderState::DESTBLEND, pass == Hologram::Glow ? RenderState::INVSRC_COLOR : RenderState::INVSRC_ALPHA);
            rd->SetRenderState(RenderState::BLENDOP, pass == Hologram::Glow ? RenderState::BLENDOP_REVSUBTRACT : RenderState::BLENDOP_ADD);
         }
         // The highest depth is drawn first: before the transparent parts of the table
         rd->DrawMesh(shader, isTransparent, pos, isTransparent ? 50000.f - static_cast<float>(rank * 64 + call) : -10000.f - static_cast<float>(pass), model.mesh, RenderDevice::TRIANGLELIST, start, count);
         start += count;
         call++;
      }
      if (model.displayMesh)
      {
         model.UpdateDisplay(static_cast<size_t>(time * Hologram::SampleRate));
         if (model.display)
         {
            rd->m_hologramPass = Hologram::Opaque;
            rd->m_hologramEnvironment = nullptr;
            rd->ResetRenderState();
            rd->SetRenderState(RenderState::CULLMODE, RenderState::CULL_NONE);
            shader->SetTexture(ShaderUniform::tex_base_color, model.display.get(), false, SamplerFilter::SF_ANISOTROPIC, SamplerAddressMode::SA_CLAMP, SamplerAddressMode::SA_CLAMP);
            rd->DrawMesh(shader, false, pos, -10010.f, model.displayMesh, RenderDevice::TRIANGLELIST, 0, 6);
         }
      }
      rank++;
   }
   rd->m_hologramLamps = nullptr;
   rd->m_hologramEnvironment = nullptr;
   rd->ResetRenderState();
   renderer->SetSpaceReference(PartGroupData::SpaceReference::SR_PLAYFIELD, true);
}

void HologramRoom::UpdateGrab(const bool enabled, VRTableGrab::Hand hands[2], const Matrix3D& playfieldToTracking, const float tableWidth, const float tableTop, const float tableBottom, const bool hasFloor, const float floor)
{
   static Instance* held[2] = {}; // For each hand. Only compared, as the list may change
   static bool wasHolding[2] = {};

   const std::unique_lock lock(s_mutex);
   for (Instance& instance : s_instances)
      instance.pointed = false;
   if (s_instances.empty() || !enabled)
   {
      held[0] = held[1] = nullptr;
      wasHolding[0] = hands[0].holding;
      wasHolding[1] = hands[1].holding;
      const VRTableGrab::Hand released[2];
      for (Instance& instance : s_instances)
         instance.grab.Update(released, {}, instance.placement);
      return;
   }

   // Only the horizontal direction is used: it does not depend on how the controller is held, and tables stand on the floor.
   // 'toLocal' gives the position in the axis of an object from the one of the room, and the size of its unit in meters
   const auto getDistance = [](const float x, const float z, const float dx, const float dz, const float minX, const float maxX, const float minZ, const float maxZ)
   {
      float enter = 0.f, leave = 6.f; // Meters
      for (const auto& [p, d, low, high] : { std::array { x, dx, minX, maxX }, std::array { z, dz, minZ, maxZ } })
      {
         if (fabsf(d) < 1e-5f)
         {
            if (p < low || p > high)
               return FLT_MAX;
            continue;
         }
         const float a = (low - p) / d, b = (high - p) / d;
         enter = max(enter, min(a, b));
         leave = min(leave, max(a, b));
      }
      return enter <= leave ? enter : FLT_MAX;
   };
   const Matrix3D toPlayfield = Matrix3D::MatrixInverse(playfieldToTracking);
   for (int hand = 0; hand < 2; hand++)
   {
      Instance* pointed = nullptr;
      const float* const q = hands[hand].orientation;
      float dx = -2.f * (q[0] * q[2] + q[3] * q[1]), dz = 2.f * (q[0] * q[0] + q[1] * q[1]) - 1.f; // Forward
      const float length = sqrtf(dx * dx + dz * dz);
      const VRTableGrab::Vec& p = hands[hand].position;
      if (length > 0.15f && (p.x != 0.f || p.y != 0.f || p.z != 0.f)) // Seen by the headset
      {
         dx /= length;
         dz /= length;
         // The real table, its position being the one of its playfield
         const Vertex3Ds from = toPlayfield.MultiplyVectorNoPerspective({ p.x / VPUToMeters, playfieldToTracking._42, p.z / VPUToMeters });
         const Vertex3Ds to = toPlayfield.MultiplyVectorNoPerspective({ (p.x + dx) / VPUToMeters, playfieldToTracking._42, (p.z + dz) / VPUToMeters });
         float best = getDistance(from.x, from.y, to.x - from.x, to.y - from.y, -60.f, tableWidth + 60.f, tableTop - 200.f, tableBottom + 100.f);
         for (Instance& instance : s_instances)
         {
            const VRTableGrab::Placement& placement = instance.placement;
            const Hologram& hologram = *instance.model->hologram;
            const float yaw = ANGTORAD(placement.yaw), c = cosf(yaw) / placement.scale, s = sinf(yaw) / placement.scale;
            const float x = p.x + 0.01f * placement.x, z = p.z + 0.01f * placement.y;
            const float distance = getDistance(c * x - s * z, s * x + c * z, c * dx - s * dz, s * dx + c * dz, hologram.m_min[0] - 0.05f, hologram.m_max[0] + 0.05f, hologram.m_min[2] - 0.05f, hologram.m_max[2] + 0.05f);
            if (distance < best)
            {
               best = distance;
               pointed = &instance;
            }
         }
      }
      if (hands[hand].holding && !wasHolding[hand])
         held[hand] = pointed;
      else if (!hands[hand].holding)
         held[hand] = nullptr;
      wasHolding[hand] = hands[hand].holding;
      if (pointed && !hands[hand].holding)
         pointed->pointed = true;
   }

   for (Instance& instance : s_instances)
   {
      VRTableGrab::Hand own[2] = { hands[0], hands[1] };
      for (int hand = 0; hand < 2; hand++)
         own[hand].holding = hands[hand].holding && held[hand] == &instance;
      VRTableGrab::Table geometry;
      geometry.hasFloor = hasFloor;
      geometry.floor = floor;
      instance.grab.Update(own, geometry, instance.placement);
   }
   for (int hand = 0; hand < 2; hand++)
      if (held[hand] != nullptr)
         hands[hand].holding = false; // Not for the table
}


///////////////////////////////////////////////////////////////////////////////
//
// Recording

void HologramRoom::Notify(const string& message, const int lengthMs)
{
   if (m_player->m_liveUI)
      m_notification = m_player->m_liveUI->PushNotification(message, lengthMs, m_notification);
}

void HologramRoom::Record()
{
   if (IsBusy())
      return;
   m_state = State::Waiting;
   m_start = usec();
}

void HologramRoom::StartRecording()
{
   PinTable* const table = m_player->m_ptable;
   Renderer* const renderer = m_player->m_renderer.get();
   m_parts.clear();
   m_images.clear();
   m_spots.clear();
   m_colorChanges = m_imageChanges = m_transmitted = 0;
   m_covers.clear();
   m_source = std::make_unique<HologramSource>();
   m_source->name = std::ranges::all_of(table->m_title, [](const char c) { return c == ' '; }) ? table->m_filename.stem().string() : table->m_title;
   m_captured = 0;
   m_sampleCount = 0;
   m_displayFrameId = ~0u;
   m_displayPart = nullptr;
   m_surfaceLight = renderer->GetSurfaceLight();
   for (IEditable* const part : table->GetParts())
   {
      if (part->m_desktopBackdrop || m_player->IsVRRoomPart(part) || (part->GetPartGroup() != nullptr && (part->GetPartGroup()->GetPlayerModeVisibilityMask() & renderer->GetPlayerModeVisibilityMask()) == 0)
         || (part->GetPartGroup() != nullptr && part->GetPartGroup()->GetReferenceSpace() == PartGroupData::SpaceReference::SR_ROOM))
         continue;
      const string name = lowerCase(part->GetName());
      RecordedPart recorded { part, PartKind::Shape };
      switch (part->GetItemType())
      {
      case eItemPrimitive:
      {
         const Primitive* const primitive = static_cast<Primitive*>(part);
         recorded.kind = PartKind::Primitive;
         recorded.lightmap = table->GetLight(primitive->m_d.m_szLightmap);
         recorded.additive = primitive->m_d.m_addBlend;
         // Transparent parts through which lights are seen
         const PrimitiveData& data = primitive->m_d;
         const Material* const material = table->GetMaterial(data.m_szMaterial);
         if (!data.m_addBlend && !data.m_staticRendering && data.m_disableLightingBelow < 0.99f && material->m_bOpacityActive && material->m_fOpacity < 1.f)
         {
            Cover3D cover { Vertex3Ds(FLT_MAX, FLT_MAX, FLT_MAX), Vertex3Ds(-FLT_MAX, -FLT_MAX, -FLT_MAX), data.m_depthBias - data.m_vPosition.z, (1.f - max(data.m_disableLightingBelow, 0.f)) * material->m_fOpacity };
            vector<Vertex3Ds> bounds;
            part->GetBoundingVertices(bounds, nullptr);
            for (const Vertex3Ds& v : bounds)
            {
               cover.low = Vertex3Ds(min(cover.low.x, v.x), min(cover.low.y, v.y), min(cover.low.z, v.z));
               cover.high = Vertex3Ds(max(cover.high.x, v.x), max(cover.high.y, v.y), max(cover.high.z, v.z));
            }
            if (cover.high.x - cover.low.x < 320.f && cover.high.y - cover.low.y < 320.f)
               m_covers.push_back(cover);
         }
         break;
      }
      case eItemFlasher:
      {
         Flasher* const flasher = static_cast<Flasher*>(part);
         if (flasher->m_d.m_renderMode == FlasherData::DMD)
         {
            if (flasher->m_d.m_isVisible && m_displayPart == nullptr)
               m_displayPart = flasher;
            continue;
         }
         if (flasher->m_d.m_renderMode == FlasherData::EXT_RENDER && flasher->m_d.m_renderStyle == VPXWindowId::VPXWINDOW_Backglass)
            recorded.kind = PartKind::Backglass;
         else if (flasher->m_d.m_renderMode == FlasherData::FLASHER && name.find("shadow") == string::npos)
         {
            recorded.kind = PartKind::Flasher;
            recorded.lightmap = table->GetLight(flasher->m_d.m_szLightmap);
            recorded.additive = flasher->m_d.m_addBlend != FlasherData::AB_NONE;
         }
         else
            continue;
         break;
      }
      case eItemLight:
         recorded.kind = PartKind::Light;
         recorded.additive = true;
         break;
      case eItemSurface:
      case eItemRamp:
      case eItemRubber:
      case eItemFlipper:
      case eItemBumper:
      case eItemGate:
      case eItemHitTarget:
      case eItemKicker:
      case eItemSpinner:
      case eItemTrigger: break;
      default: continue;
      }
      m_parts.push_back(std::move(recorded));
   }

   // Space of the copy: standing on the floor under the center of the playfield, at real size, the player being towards +z
   const VRDevice* const vr = m_player->m_vrDevice;
   const Matrix3D toTracking = vr->GetSpaceToTracking(PartGroupData::SpaceReference::SR_PLAYFIELD);
   const float centerX = 0.5f * (table->m_left + table->m_right), centerY = 0.5f * (table->m_top + table->m_bottom);
   const Vertex3Ds center = toTracking.MultiplyVectorNoPerspective({ centerX, centerY, 0.f });
   const Vertex3Ds right = toTracking.MultiplyVectorNoPerspective({ centerX + 1000.f, centerY, 0.f }) - center;
   const float length = max(sqrtf(right.x * right.x + right.z * right.z), 0.001f), c = right.x / length, s = -right.z / length;
   Matrix3D unturn = Matrix3D::MatrixIdentity();
   unturn._11 = c;
   unturn._13 = s;
   unturn._31 = -s;
   unturn._33 = c;
   const float floor = 0.01f / VPUToMeters * (vr->GetRoomFloorHeight() + (vr->IsLockFeetToGround() && vr->IsFloorKnown() ? 0.f : vr->GetSceneOffset().z));
   m_toHologram = Matrix3D::MatrixTranslate(-center.x, -floor, -center.z) * unturn * Matrix3D::MatrixScale(VPUToMeters / vr->GetTableScale());

   m_state = State::Recording;
   m_start = usec();
   m_lastStatus = 0;
   PLOGI << "Recording a hologram of '" << m_source->name << "', " << m_parts.size() << " parts" << (m_displayPart ? ", display '" + m_displayPart->GetName() + '\'' : ", no display"s);
}

float HologramRoom::GetLevel(const RecordedPart& recorded) const
{
   const auto withLightmap = [&recorded](const float alpha)
   {
      if (recorded.lightmap == nullptr)
         return alpha;
      const LightData& light = recorded.lightmap->m_d;
      return light.m_intensity != 0.f && light.m_intensity_scale != 0.f ? alpha * recorded.lightmap->m_currentIntensity / (light.m_intensity * light.m_intensity_scale) : 0.f;
   };
   switch (recorded.kind)
   {
   case PartKind::Primitive:
   {
      const Primitive* const primitive = static_cast<Primitive*>(recorded.part);
      if (!primitive->m_d.m_visible || (primitive->m_lockedByLS && !primitive->m_inPlayState))
         return 0.f;
      if (recorded.additive)
      {
         const float alpha = max(0.f, withLightmap(primitive->m_d.m_alpha) * 0.01f);
         return alpha * alpha; // The color is already multiplied by the opacity, see Primitive::Render
      }
      const float unlit = clamp(primitive->m_d.m_disableLightingTop, 0.f, 100.f); // The opacity is recorded apart
      return 2.f * unlit + max(0.f, 1.f - unlit) * m_surfaceLight;
   }
   case PartKind::Flasher:
   {
      const Flasher* const flasher = static_cast<Flasher*>(recorded.part);
      if (!flasher->m_d.m_isVisible || (flasher->m_lockedByLS && !flasher->m_inPlayState))
         return 0.f;
      const float level = max(0.f, withLightmap(static_cast<float>(flasher->m_d.m_alpha)) * 0.01f * flasher->m_d.m_intensity_scale);
      return recorded.additive ? min(level, 20.f) : min(level, 1.f);
   }
   case PartKind::Light:
   {
      const Light* const light = static_cast<Light*>(recorded.part);
      if (!light->m_d.m_visible)
         return 0.f;
      return clamp(light->m_currentIntensity, 0.f, 200.f);
   }
   default: return 1.f;
   }
}

void HologramRoom::SampleDisplay()
{
   Hologram::Display& display = m_source->display;
   if (m_displayPart == nullptr)
      return;
   PinballPlugin::ResURIResolver::DisplayState dmd { nullptr };
   if (!m_displayPart->m_d.m_imageSrcLink.empty())
      dmd = m_player->m_resURIResolver.GetDisplayState(m_displayPart->m_d.m_imageSrcLink);
   if (dmd.state.frame == nullptr)
      dmd = m_player->m_resURIResolver.GetDisplayState("ctrl://default/display?dmd_only=1"s);
   const unsigned int width = dmd.source ? dmd.source->width : 0, height = dmd.source ? dmd.source->height : 0;
   const unsigned int channels = dmd.source && dmd.source->frameFormat == CTLPI_DISPLAY_FORMAT_LUM32F ? 1 : 3;
   if (dmd.state.frame != nullptr && display.samples.empty() && width > 0 && height > 0 && width <= 1024 && height <= 512)
   {
      display.width = width;
      display.height = height;
      display.channels = channels;
      display.samples.assign(m_sampleCount, 0);
   }
   if (display.width == 0)
      return;
   const bool usable = dmd.state.frame != nullptr && display.width == width && display.height == height && display.channels == channels;
   const size_t frameSize = static_cast<size_t>(display.width) * display.height * display.channels;
   constexpr size_t maxSize = 24 * 1024 * 1024;
   if (display.frames.empty() || (usable && dmd.state.frameId != m_displayFrameId && display.frames.size() + frameSize <= maxSize))
   {
      const size_t offset = display.frames.size();
      display.frames.resize(offset + frameSize, 0);
      uint8_t* const to = display.frames.data() + offset;
      if (usable)
      {
         m_displayFrameId = dmd.state.frameId;
         if (channels == 1)
            for (size_t i = 0; i < frameSize; i++)
               to[i] = static_cast<uint8_t>(powf(clamp(static_cast<const float*>(dmd.state.frame)[i], 0.f, 1.f), 1.f / 2.2f) * 255.f + 0.5f);
         else if (dmd.source->frameFormat == CTLPI_DISPLAY_FORMAT_SRGB888)
            memcpy(to, dmd.state.frame, frameSize);
         else
            for (size_t i = 0; i < frameSize / 3; i++)
            {
               const uint16_t v = static_cast<const uint16_t*>(dmd.state.frame)[i];
               to[i * 3 + 0] = static_cast<uint8_t>((v >> 11) * 255 / 31);
               to[i * 3 + 1] = static_cast<uint8_t>(((v >> 5) & 63) * 255 / 63);
               to[i * 3 + 2] = static_cast<uint8_t>((v & 31) * 255 / 31);
            }
      }
   }
   display.samples.push_back(static_cast<uint16_t>(display.frames.size() / frameSize - 1));
}

void HologramRoom::Sample()
{
   for (RecordedPart& recorded : m_parts)
      if (recorded.kind == PartKind::Primitive || recorded.kind == PartKind::Flasher || recorded.kind == PartKind::Light)
      {
         recorded.levels.push_back(GetLevel(recorded));
         // Tables also change colors and images
         COLORREF color, color2 = 0;
         const string* image = nullptr;
         if (recorded.kind == PartKind::Primitive)
         {
            const PrimitiveData& data = static_cast<Primitive*>(recorded.part)->m_d;
            color = recorded.additive ? data.m_color : m_player->m_ptable->GetMaterial(data.m_szMaterial)->m_cBase;
            if (!recorded.additive)
            {
               color2 = data.m_color;
               float alpha = data.m_alpha * 0.01f;
               if (recorded.lightmap)
               {
                  const LightData& light = recorded.lightmap->m_d;
                  alpha = light.m_intensity != 0.f && light.m_intensity_scale != 0.f ? alpha * recorded.lightmap->m_currentIntensity / (light.m_intensity * light.m_intensity_scale) : 0.f;
               }
               recorded.alphas.push_back(clamp(alpha, 0.f, 1.f));
            }
            image = &data.m_szImage;
         }
         else if (recorded.kind == PartKind::Flasher)
         {
            const FlasherData& data = static_cast<Flasher*>(recorded.part)->m_d;
            color = data.m_color;
            image = &data.m_szImageA;
         }
         else
         {
            const LightData& data = static_cast<Light*>(recorded.part)->m_d;
            color = data.m_color;
            color2 = data.m_color2;
         }
         if (recorded.colors.empty() || recorded.colors.back().color != color || recorded.colors.back().color2 != color2)
            recorded.colors.push_back({ m_sampleCount, color, color2 });
         if (image && (recorded.images.empty() || recorded.images.back().second != *image))
            recorded.images.emplace_back(m_sampleCount, *image);
      }
   SampleDisplay();
   m_sampleCount++;
}

void HologramRoom::Update()
{
   constexpr uint64_t samplePeriod = static_cast<uint64_t>(1000000.f / Hologram::SampleRate);
   constexpr size_t sampleCount = static_cast<size_t>(RecordingLength * Hologram::SampleRate);
   const uint32_t now = msec();
   const bool showStatus = m_state != State::Idle && now - m_lastStatus > 500;
   if (showStatus)
      m_lastStatus = now;
   switch (m_state)
   {
   case State::Idle: break;

   case State::Waiting:
      // Let the lamps go back to normal after the pause
      if (!m_player->IsPlaying())
         m_start = usec();
      else if (usec() - m_start > 1000000)
         StartRecording();
      break;

   case State::Recording:
      if (!m_player->IsPlaying()) // Paused: go on afterwards
      {
         m_start = usec() - m_sampleCount * samplePeriod;
         break;
      }
      if (usec() - m_start >= m_sampleCount * samplePeriod)
         Sample();
      if (showStatus)
         Notify(std::format("Recording a hologram: {} of {} seconds", static_cast<int>(static_cast<float>(m_sampleCount) / Hologram::SampleRate), static_cast<int>(RecordingLength)), 1500);
      if (m_sampleCount >= sampleCount)
         m_state = State::Capturing;
      break;

   case State::Capturing:
      if (showStatus)
         Notify("Making the hologram..."s, 1500);
      if (Capture())
         Build();
      break;

   case State::Building:
      if (showStatus)
         Notify(m_progress < 1.f ? std::format("Making the hologram: {} %. You can go on playing", static_cast<int>(100.f * m_progress)) : "Making the hologram: compressing its images, nearly done"s, 1500);
      if (m_built)
      {
         m_builder.join();
         m_source = nullptr;
         m_cover = Cover();
         m_state = State::Idle;
         if (m_success)
         {
            // Copies which are already in the room keep the previous recording: it is replaced the next time one is added
            const std::lock_guard lock(s_mutex);
            for (const Instance& instance : s_instances)
               if (instance.model->path == m_builtPath)
                  instance.model->path.clear();
         }
         Notify(m_success ? "Hologram ready: add it with Holograms in the menu"s : "The hologram could not be made"s, 6000);
      }
      break;
   }
}

int HologramRoom::GetImage(Texture* const texture)
{
   if (texture == nullptr)
      return -1;
   const auto it = std::ranges::find(m_images, texture);
   if (it != m_images.end())
      return static_cast<int>(it - m_images.begin());
   m_images.push_back(texture);
   m_source->images.push_back({ [texture](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
      {
         const std::shared_ptr<const BaseTexture> bitmap = BaseTexture::CreateFromData(texture->GetFileRaw(), texture->GetFileSize());
         return bitmap != nullptr && Decode(*bitmap, pixels, width, height, range);
      } });
   return static_cast<int>(m_images.size()) - 1;
}

bool HologramRoom::Capture()
{
   const uint64_t start = usec();
   while (m_captured < m_parts.size())
   {
      CapturePart(m_parts[m_captured++]);
      if (usec() - start > 2000) // Do not make the headset wait
         return false;
   }
   if (m_displayPart && m_source->display.width > 0)
   {
      const FlasherData& data = m_displayPart->m_d;
      const vec3 dotColor = convertColor(data.m_color);
      const int profile = clamp(data.m_renderStyle, 0, 6);
      const vec3 tint = m_player->m_renderer->IsLegacyDMDRenderer(profile) ? vec3(1.f, 1.f, 1.f) : m_player->m_renderer->GetDMDDotColor(profile);
      m_source->display.tint = { dotColor.x * tint.x, dotColor.y * tint.y, dotColor.z * tint.z };
      const DragPointCurve& curve = m_displayPart->m_curve;
      const Vertex2D center = curve.GetCenter();
      const Matrix3D matrix = Matrix3D::MatrixTranslate(-center.x, -center.y, 0.f) * Matrix3D::MatrixRotateZ(ANGTORAD(data.m_rotZ)) * Matrix3D::MatrixRotateY(ANGTORAD(data.m_rotY))
         * Matrix3D::MatrixRotateX(ANGTORAD(data.m_rotX)) * Matrix3D::MatrixTranslate(center.x, center.y, data.m_height)
         * m_player->m_vrDevice->GetSpaceToTracking(m_displayPart->GetPartGroup() ? m_displayPart->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD) * m_toHologram;
      const float left = curve.GetMinBound().x, right = curve.GetMaxBound().x, top = curve.GetMinBound().y, bottom = curve.GetMaxBound().y;
      const Vertex3Ds corners[4] = { { left, top, 0.f }, { left, bottom, 0.f }, { right, bottom, 0.f }, { right, top, 0.f } };
      for (int i = 0; i < 4; i++)
      {
         const Vertex3Ds p = matrix.MultiplyVectorNoPerspective(corners[i]);
         m_source->display.corners[i * 3] = p.x;
         m_source->display.corners[i * 3 + 1] = p.y;
         m_source->display.corners[i * 3 + 2] = p.z;
      }
   }
   else
      m_source->display = Hologram::Display();
   m_parts.clear();
   return true;
}

// How a part is drawn, from its material and its image
static void SetLook(HologramSource::Part& target, const Material* const material, const Texture* const image, const bool hasDepth = true, const bool isFaded = false)
{
   const vec3 color = convertColor(material->m_cBase);
   target.color[0] = color.x;
   target.color[1] = color.y;
   target.color[2] = color.z;
   target.shade = 0.5f;
   const bool hasAlpha = image != nullptr && !image->IsOpaque();
   const bool isTransparent = material->m_bOpacityActive && (hasAlpha || isFaded || material->m_fOpacity < 0.999f);
   if (isTransparent)
      target.pass = hasDepth ? Hologram::Alpha : Hologram::Blend;
   else if (hasAlpha && image->m_alphaTestValue >= 0.f)
      target.pass = Hologram::Cutout;
   else
      target.pass = target.ambient ? Hologram::Lit : Hologram::Opaque;
   if (Hologram::HasMaterial(target.pass))
   {
      const bool isMetal = material->m_type == Material::MaterialType::METAL;
      const vec3 glossy = convertColor(material->m_cGlossy), coat = convertColor(material->m_cClearcoat);
      const float scale = isMetal ? 0.f : 0.08f;
      target.material = { glossy.x * scale, glossy.y * scale, glossy.z * scale, exp2f(10.f * material->m_fRoughness + 1.f), coat.x * 0.08f, coat.y * 0.08f, coat.z * 0.08f,
         0.99f * clamp(material->m_fEdge, 0.f, 1.f) + (target.ambient ? (isMetal ? 1.f : 0.f) : 2.f) };
      target.shade = 0.f; // Done by the shader
      target.ambient = false; // Same
   }
}

// Adds the part, or one for each of its images when it is changed while recording
void HologramRoom::AddParts(HologramSource::Part&& target, const RecordedPart& recorded)
{
   if (recorded.colors.size() > 1 && target.colors.empty())
   {
      target.colors.reserve(m_sampleCount * 3);
      size_t change = 0;
      for (size_t sample = 0; sample < m_sampleCount; sample++)
      {
         while (change + 1 < recorded.colors.size() && recorded.colors[change + 1].sample <= sample)
            change++;
         vec3 color = convertColor(recorded.colors[change].color);
         if (recorded.kind == PartKind::Light)
         {
            const vec3 inner = convertColor(recorded.colors[change].color2);
            color = vec3(0.5f * (color.x + inner.x), 0.5f * (color.y + inner.y), 0.5f * (color.z + inner.z));
         }
         else if (recorded.kind == PartKind::Primitive && !recorded.additive)
         {
            const vec3 tint = convertColor(recorded.colors[change].color2);
            color = vec3(color.x * tint.x, color.y * tint.y, color.z * tint.z);
         }
         target.colors.insert(target.colors.end(), { color.x, color.y, color.z });
      }
      target.color[0] = target.color[1] = target.color[2] = 1.f;
      m_colorChanges++;
   }
   vector<string> names;
   for (const auto& [sample, name] : recorded.images)
      if (std::ranges::find(names, name) == names.end())
         names.push_back(name);
   if (names.size() < 2 || names.size() > 6 || target.levels.size() != m_sampleCount)
   {
      m_source->parts.push_back(std::move(target));
      return;
   }
   m_imageChanges++;
   for (const string& name : names)
   {
      HologramSource::Part copy = target;
      copy.image = GetImage(m_player->m_ptable->GetImage(name));
      size_t change = 0;
      for (size_t sample = 0; sample < m_sampleCount; sample++)
      {
         while (change + 1 < recorded.images.size() && recorded.images[change + 1].first <= sample)
            change++;
         if (recorded.images[change].second != name)
            copy.levels[sample] = 0.f;
      }
      m_source->parts.push_back(std::move(copy));
   }
}

void HologramRoom::CapturePart(RecordedPart& recorded)
{
   IEditable* const part = recorded.part;
   PinTable* const table = m_player->m_ptable;
   const PartGroupData::SpaceReference space = part->GetPartGroup() ? part->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD;
   const Matrix3D toHologram = m_player->m_vrDevice->GetSpaceToTracking(space) * m_toHologram;
   const float average = recorded.levels.empty() ? 1.f : std::accumulate(recorded.levels.begin(), recorded.levels.end(), 0.f) / static_cast<float>(recorded.levels.size());

   switch (recorded.kind)
   {
   case PartKind::Shape: CaptureShape(part); break;

   case PartKind::Primitive:
   {
      Primitive* const primitive = static_cast<Primitive*>(part);
      Mesh& mesh = primitive->m_mesh;
      if (mesh.NumVertices() == 0 || mesh.NumIndices() == 0 || primitive->m_vrBackglassPlaceholder)
         return;
      const Matrix3D matrix = primitive->RecalculateMatrices();
      if (space == PartGroupData::SpaceReference::SR_PLAYFIELD)
      {
         // Under the playfield
         mesh.UpdateBounds();
         Vertex3Ds low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
         for (int i = 0; i < 8; i++)
         {
            const Vertex3Ds corner = matrix.MultiplyVectorNoPerspective(
               { (i & 1) ? mesh.m_minAABound.x : mesh.m_maxAABound.x, (i & 2) ? mesh.m_minAABound.y : mesh.m_maxAABound.y, (i & 4) ? mesh.m_minAABound.z : mesh.m_maxAABound.z });
            low = Vertex3Ds(min(low.x, corner.x), min(low.y, corner.y), min(low.z, corner.z));
            high = Vertex3Ds(max(high.x, corner.x), max(high.y, corner.y), max(high.z, corner.z));
         }
         if (high.z < -80.f && low.x > table->m_left && high.x < table->m_right && low.y > table->m_top && high.y < table->m_bottom)
            return;
      }
      HologramSource::Part target;
      target.name = primitive->GetName();
      Texture* const image = table->GetImage(primitive->m_d.m_szImage);
      target.levels = std::move(recorded.levels);
      if (recorded.additive)
      {
         const vec3 color = convertColor(primitive->m_d.m_color);
         target.color[0] = color.x;
         target.color[1] = color.y;
         target.color[2] = color.z;
         target.additive = true;
         target.pass = Hologram::Blend;
      }
      else
      {
         if (average <= 0.f)
            return;
         const Material* const material = table->GetMaterial(primitive->m_d.m_szMaterial);
         // Only lit by the room: keep how much it is, and not how bright the room was
         const float peak = *std::ranges::max_element(target.levels), room = max(m_surfaceLight, 0.0001f);
         target.ambient = primitive->m_d.m_disableLightingTop < 0.02f && peak <= 1.05f * room;
         if (target.ambient)
            for (float& level : target.levels)
               level /= room;
         float low = FLT_MAX, high = 0.f, opacity = 0.f, lowOpacity = 1.f;
         int nVisible = 0;
         for (size_t i = 0; i < target.levels.size(); i++)
            if (target.levels[i] > 0.f)
            {
               low = min(low, target.levels[i]);
               high = max(high, target.levels[i]);
               opacity += recorded.alphas[i];
               lowOpacity = min(lowOpacity, recorded.alphas[i]);
               nVisible++;
            }
         opacity /= static_cast<float>(nVisible);
         SetLook(target, material, image, primitive->m_d.m_useDepthMask, lowOpacity < 0.99f);
         const vec3 tint = convertColor(primitive->m_d.m_color);
         target.color[0] *= tint.x;
         target.color[1] *= tint.y;
         target.color[2] *= tint.z;
         if (target.pass == Hologram::Alpha || target.pass == Hologram::Blend)
         {
            if (opacity <= 0.f)
               return;
            if (lowOpacity > 0.8f * opacity || high > 1.1f * low)
               target.opacity = opacity * material->m_fOpacity; // The levels are the brightness
            else
            {
               target.light = high;
               for (size_t i = 0; i < target.levels.size(); i++)
                  target.levels[i] = target.levels[i] > 0.f ? recorded.alphas[i] * material->m_fOpacity : 0.f;
            }
         }
         target.shade *= clamp(1.f - primitive->m_d.m_disableLightingTop, 0.f, 1.f);
      }
      target.order = primitive->m_d.m_depthBias - primitive->m_d.m_vPosition.z;
      if (primitive->IsPlayfield())
         target.detail = 1.8f;
      target.image = GetImage(image);
      static_assert(sizeof(Vertex3D_NoTex2) == 8 * sizeof(float));
      target.vertices = reinterpret_cast<const float*>(mesh.m_vertices.data()); // Not modified while the table is opened
      target.vertexCount = mesh.NumVertices();
      target.indices = mesh.m_indices.data();
      target.indexCount = mesh.NumIndices();
      target.world = ToArray(matrix * toHologram);
      AddParts(std::move(target), recorded);
      break;
   }

   case PartKind::Flasher:
   case PartKind::Backglass:
   {
      const Flasher* const flasher = static_cast<Flasher*>(part);
      const FlasherData& data = flasher->m_d;
      const DragPointCurve& curve = flasher->m_curve;
      const Vertex2D low = curve.GetMinBound(), high = curve.GetMaxBound(), center = curve.GetCenter();
      if (!(high.x > low.x) || !(high.y > low.y))
         return;
      HologramSource::Part target;
      target.name = flasher->GetName();
      vector<RenderVertex> outline;
      if (recorded.kind == PartKind::Backglass)
      {
         std::shared_ptr<const BaseTexture> picture = m_player->GetVRBackglassPicture();
         if (!data.m_isVisible || picture == nullptr)
            return;
         target.image = static_cast<int>(m_source->images.size());
         m_images.push_back(nullptr);
         m_source->images.push_back({ [picture](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range) { return Decode(*picture, pixels, width, height, range); } });
         target.light = 1.8f;
         target.detail = 1.5f;
         outline.resize(4);
         outline[0].set(Vertex3Ds(low.x, low.y, 0.f));
         outline[1].set(Vertex3Ds(low.x, high.y, 0.f));
         outline[2].set(Vertex3Ds(high.x, high.y, 0.f));
         outline[3].set(Vertex3Ds(high.x, low.y, 0.f));
      }
      else
      {
         curve.GetRgVertex(outline);
         if (outline.size() < 3)
            return;
         const vec3 color = convertColor(data.m_color);
         target.color[0] = color.x;
         target.color[1] = color.y;
         target.color[2] = color.z;
         target.additive = recorded.additive;
         target.pass = data.m_addBlend == FlasherData::AB_ADD ? Hologram::Glow : Hologram::Blend;
         target.modulate = data.m_modulate_vs_add;
         target.order = data.m_depthBias - data.m_height;
         target.levels = std::move(recorded.levels);
         Texture* const imageA = table->GetImage(data.m_szImageA);
         target.image = GetImage(imageA ? imageA : table->GetImage(data.m_szImageB));
      }
      vector<unsigned int> polygon(outline.size());
      std::iota(polygon.begin(), polygon.end(), 0u);
      vector<WORD> triangles;
      PolygonToTriangles(outline, polygon, triangles, true);
      const bool wrap = recorded.kind == PartKind::Backglass || data.m_imagealignment == ImageModeWrap;
      for (const RenderVertex& v : outline)
      {
         const float tu = wrap ? (v.x - low.x) / (high.x - low.x) : v.x / (table->m_right - table->m_left);
         const float tv = wrap ? (v.y - low.y) / (high.y - low.y) : v.y / (table->m_bottom - table->m_top);
         target.ownVertices.insert(target.ownVertices.end(), { v.x, v.y, 0.f, 0.f, 0.f, 1.f, tu, tv });
      }
      target.ownIndices.assign(triangles.begin(), triangles.end());
      const Matrix3D matrix = Matrix3D::MatrixTranslate(-center.x, -center.y, 0.f) * Matrix3D::MatrixRotateZ(ANGTORAD(data.m_rotZ)) * Matrix3D::MatrixRotateY(ANGTORAD(data.m_rotY))
         * Matrix3D::MatrixRotateX(ANGTORAD(data.m_rotX)) * Matrix3D::MatrixTranslate(center.x, center.y, data.m_height);
      target.world = ToArray(matrix * toHologram);
      AddParts(std::move(target), recorded);
      break;
   }

   case PartKind::Light:
   {
      const Light* const light = static_cast<Light*>(part);
      if (average <= 0.f)
         return;
      vector<RenderVertex> outline;
      light->m_curve.GetRgVertex(outline);
      if (outline.size() < 3)
         return;
      const LightData& data = light->m_d;
      const bool isWhite = recorded.colors.size() > 1; // The color is then given for each sample
      const vec3 inner = isWhite ? vec3(1.f, 1.f, 1.f) : convertColor(data.m_color2), outer = isWhite ? vec3(1.f, 1.f, 1.f) : convertColor(data.m_color);
      const float falloff = max(data.m_falloff, 0.1f), power = max(data.m_falloff_power, 0.01f);
      // Same as the shaders of lights: the color goes from the one of the center to the one of the border
      const auto getColor = [inner, outer, power](const float distance)
      {
         const float level = powf(max(0.f, 1.f - distance), power), blend = sqrtf(min(distance, 1.f));
         return vec3((inner.x + (outer.x - inner.x) * blend) * level, (inner.y + (outer.y - inner.y) * blend) * level, (inner.z + (outer.z - inner.z) * blend) * level);
      };
      HologramSource::Part target;
      target.name = light->GetName();
      target.additive = true;
      target.levels = std::move(recorded.levels);
      float u0, v0, uSize, vSize; // Area covered by the image
      Texture* const cover = data.m_BulbLight ? nullptr : m_player->m_ptable->GetImage(data.m_szImage);
      if (cover == nullptr)
      {
         u0 = data.m_vCenter.x - falloff;
         v0 = data.m_vCenter.y - falloff;
         uSize = vSize = 2.f * falloff;
         if (data.m_BulbLight)
         {
            target.pass = Hologram::Glow;
            target.modulate = data.m_modulate_vs_add;
         }
         else
         {
            target.pass = Hologram::Blend;
            target.light = 0.3f;
         }
         // The same spot is used by all the lights of this color
         const std::array<int, 7> key { isWhite ? 0 : static_cast<int>(data.m_color), isWhite ? 0 : static_cast<int>(data.m_color2), static_cast<int>(power * 100.f), isWhite ? 1 : 0, 0, 0, 0 };
         const auto it = m_spots.find(key);
         if (it != m_spots.end())
            target.image = it->second;
         else
         {
            target.image = m_spots[key] = static_cast<int>(m_source->images.size());
            m_images.push_back(nullptr);
            m_source->images.push_back({ [getColor](std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
               {
                  width = height = 64;
                  range = 1.f;
                  pixels.assign(static_cast<size_t>(width) * height * 4, 255);
                  for (unsigned int y = 0; y < height; y++)
                     for (unsigned int x = 0; x < width; x++)
                     {
                        const vec3 color = getColor(hypotf(static_cast<float>(x) - 31.5f, static_cast<float>(y) - 31.5f) / 31.f);
                        uint8_t* const to = &pixels[(static_cast<size_t>(y) * width + x) * 4];
                        to[0] = ToSRGB(color.x);
                        to[1] = ToSRGB(color.y);
                        to[2] = ToSRGB(color.z);
                     }
                  return true;
               }, 64 });
         }
      }
      else
      {
         // The light goes through the image of the insert: what is seen when it is lit is made here, as it is not simply added to what is under (see fs_classic_light.sc)
         target.pass = Hologram::Blend;
         Vertex2D low(FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX);
         for (const RenderVertex& v : outline)
         {
            low = Vertex2D(min(low.x, v.x), min(low.y, v.y));
            high = Vertex2D(max(high.x, v.x), max(high.y, v.y));
         }
         u0 = low.x;
         v0 = low.y;
         uSize = max(high.x - low.x, 0.1f);
         vSize = max(high.y - low.y, 0.1f);
         const float peak = max(*std::ranges::max_element(target.levels), 0.0001f);
         for (float& level : target.levels)
            level /= peak;
         const float tableWidth = m_player->m_ptable->m_right - m_player->m_ptable->m_left, tableHeight = m_player->m_ptable->m_bottom - m_player->m_ptable->m_top;
         target.image = static_cast<int>(m_source->images.size());
         m_images.push_back(nullptr);
         m_source->images.push_back({ [this, cover, getColor, u0, v0, uSize, vSize, tableWidth, tableHeight, peak, falloff, center = data.m_vCenter, surfaceLight = m_surfaceLight](
                                         std::vector<uint8_t>& pixels, unsigned int& width, unsigned int& height, float& range)
            {
               // Most of the time, all the lights use the image of the playfield
               if (m_cover.texture != cover)
               {
                  m_cover = Cover();
                  const std::shared_ptr<const BaseTexture> bitmap = BaseTexture::CreateFromData(cover->GetFileRaw(), cover->GetFileSize());
                  if (bitmap == nullptr || !Decode(*bitmap, m_cover.pixels, m_cover.width, m_cover.height, m_cover.range))
                     return false;
                  m_cover.texture = cover;
               }
               width = clamp(static_cast<unsigned int>(uSize / tableWidth * static_cast<float>(m_cover.width)), 8u, 256u);
               height = clamp(static_cast<unsigned int>(vSize / tableHeight * static_cast<float>(m_cover.height)), 8u, 256u);
               vector<float> result(static_cast<size_t>(width) * height * 3);
               range = 0.05f;
               for (unsigned int y = 0; y < height; y++)
                  for (unsigned int x = 0; x < width; x++)
                  {
                     const float px = u0 + (static_cast<float>(x) + 0.5f) / static_cast<float>(width) * uSize, py = v0 + (static_cast<float>(y) + 0.5f) / static_cast<float>(height) * vSize;
                     const unsigned int cx = static_cast<unsigned int>(clamp(px / tableWidth, 0.f, 0.9999f) * static_cast<float>(m_cover.width));
                     const unsigned int cy = static_cast<unsigned int>(clamp(py / tableHeight, 0.f, 0.9999f) * static_cast<float>(m_cover.height));
                     const uint8_t* const from = &m_cover.pixels[(static_cast<size_t>(cy) * m_cover.width + cx) * 4];
                     const vec3 color = getColor(hypotf(px - center.x, py - center.y) / falloff);
                     const float light[3] = { color.x * peak, color.y * peak, color.z * peak };
                     for (int c = 0; c < 3; c++)
                     {
                        const float p = min(FromSRGB(from[c]) * m_cover.range, 1.f);
                        const float lit = p * surfaceLight + light[c];
                        const float overlay = p < 0.5f ? 2.f * p * lit : 1.f - 2.f * (1.f - p) * (1.f - lit);
                        const float value = clamp(1.f - (1.f - p) * (1.f - overlay), 0.f, 16.f);
                        result[(static_cast<size_t>(y) * width + x) * 3 + c] = value;
                        range = max(range, value);
                     }
                  }
               pixels.assign(static_cast<size_t>(width) * height * 4, 255);
               for (size_t i = 0; i < static_cast<size_t>(width) * height; i++)
                  for (int c = 0; c < 3; c++)
                     pixels[i * 4 + c] = ToSRGB(result[i * 3 + c] / range);
               return true;
            }, 256 });
      }
      vector<unsigned int> polygon(outline.size());
      std::iota(polygon.begin(), polygon.end(), 0u);
      vector<WORD> triangles;
      PolygonToTriangles(outline, polygon, triangles, true);
      for (const RenderVertex& v : outline)
         target.ownVertices.insert(target.ownVertices.end(), { v.x, v.y, light->m_surfaceHeight + 0.5f, 0.f, 0.f, 1.f, clamp((v.x - u0) / uSize, 0.f, 1.f), clamp((v.y - v0) / vSize, 0.f, 1.f) });
      target.ownIndices.assign(triangles.begin(), triangles.end());
      target.world = ToArray(toHologram);
      target.order = data.m_depthBias - light->m_surfaceHeight;
      // Inserts and plastics are also lit from below. Here, the light is drawn again on them, where it keeps their color
      if (data.m_BulbLight && data.m_transmissionScale > 0.f)
      {
         const Cover3D* best = nullptr;
         for (const Cover3D& other : m_covers)
            if (other.low.x <= data.m_vCenter.x && data.m_vCenter.x <= other.high.x && other.low.y <= data.m_vCenter.y && data.m_vCenter.y <= other.high.y
               && other.high.z > light->m_surfaceHeight - 1.f && other.high.z < light->m_surfaceHeight + 60.f && (best == nullptr || other.high.z > best->high.z))
               best = &other;
         if (best)
         {
            HologramSource::Part copy = target;
            for (size_t i = 2; i < copy.ownVertices.size(); i += 8)
               copy.ownVertices[i] = best->high.z + 0.5f;
            copy.order = best->order - 0.01f;
            copy.light *= 2.f * data.m_transmissionScale * best->transmission;
            copy.modulate = 0.9f;
            m_transmitted++;
            AddParts(std::move(copy), recorded);
         }
      }
      AddParts(std::move(target), recorded);
      break;
   }
   }
}

void HologramRoom::CaptureShape(IEditable* const part)
{
   PinTable* const table = m_player->m_ptable;
   // Their geometry only exists in the graphics memory: use the one made to export the table
   bool visible = true;
   string image, sideImage;
   switch (part->GetItemType())
   {
   case eItemSurface:
      if (static_cast<Surface*>(part)->m_d.m_topBottomVisible)
         image = static_cast<Surface*>(part)->m_d.m_szImage;
      sideImage = static_cast<Surface*>(part)->m_d.m_szSideImage;
      break;
   case eItemRamp:
      visible = static_cast<Ramp*>(part)->m_d.m_visible;
      image = static_cast<Ramp*>(part)->m_d.m_szImage;
      break;
   case eItemRubber:
      visible = static_cast<Rubber*>(part)->m_d.m_visible;
      image = static_cast<Rubber*>(part)->m_d.m_szImage;
      break;
   case eItemFlipper:
      visible = static_cast<Flipper*>(part)->m_d.m_visible;
      image = static_cast<Flipper*>(part)->m_d.m_szImage;
      break;
   case eItemHitTarget:
      visible = static_cast<HitTarget*>(part)->m_d.m_visible;
      image = static_cast<HitTarget*>(part)->m_d.m_szImage;
      break;
   case eItemSpinner:
      visible = static_cast<Spinner*>(part)->m_d.m_visible;
      image = static_cast<Spinner*>(part)->m_d.m_szImage;
      break;
   case eItemGate: visible = static_cast<Gate*>(part)->m_d.m_visible; break;
   case eItemTrigger: visible = static_cast<Trigger*>(part)->m_d.m_visible; break;
   default: break;
   }
   if (!visible)
      return;
   vector<ObjLoader::CapturedMesh> meshes;
   {
      ObjLoader loader;
      loader.SetCapture(&meshes);
      part->ExportMesh(loader);
   }
   const Matrix3D toHologram = m_player->m_vrDevice->GetSpaceToTracking(part->GetPartGroup() ? part->GetPartGroup()->GetReferenceSpace() : PartGroupData::SpaceReference::SR_PLAYFIELD) * m_toHologram;
   const auto add = [&](const Material* const material, const string& imageName, const vector<Vertex3D_NoTex2>& vertices, vector<unsigned int>&& indices)
   {
      if (vertices.empty() || indices.empty())
         return;
      HologramSource::Part target;
      target.name = part->GetName();
      Texture* const texture = table->GetImage(imageName);
      target.ambient = true;
      SetLook(target, material, texture);
      if (target.pass == Hologram::Alpha)
         target.opacity = material->m_fOpacity;
      float height = 0.f;
      for (const unsigned int index : indices)
         height += vertices[index].z;
      target.order = (part->GetItemType() == eItemRamp ? static_cast<Ramp*>(part)->m_d.m_depthBias : 0.f) - height / static_cast<float>(indices.size());
      target.image = GetImage(texture);
      const float* const data = reinterpret_cast<const float*>(vertices.data());
      target.ownVertices.assign(data, data + vertices.size() * 8);
      target.ownIndices = std::move(indices);
      target.world = ToArray(toHologram);
      m_source->parts.push_back(std::move(target));
   };
   for (ObjLoader::CapturedMesh& mesh : meshes)
   {
      if (std::ranges::any_of(mesh.indices, [&mesh](const unsigned int index) { return index >= mesh.vertices.size(); }))
         continue;
      if (part->GetItemType() == eItemSurface)
      {
         const SurfaceData& data = static_cast<Surface*>(part)->m_d;
         // Either the top, the sides, or the sides (4 vertices for each point) followed by the top
         const unsigned int topStart = !data.m_topBottomVisible ? ~0u : data.m_sideVisible ? static_cast<unsigned int>(mesh.vertices.size() / 5 * 4) : 0;
         vector<unsigned int> top, side;
         for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
         {
            vector<unsigned int>& target = mesh.indices[i] >= topStart ? top : side;
            target.insert(target.end(), mesh.indices.begin() + static_cast<std::ptrdiff_t>(i), mesh.indices.begin() + static_cast<std::ptrdiff_t>(i + 3));
         }
         add(table->GetMaterial(data.m_szTopMaterial), image, mesh.vertices, std::move(top));
         add(table->GetMaterial(data.m_szSideMaterial), sideImage, mesh.vertices, std::move(side));
      }
      else
         add(mesh.look ? mesh.look : table->GetMaterial(mesh.material), image, mesh.vertices, std::move(mesh.indices));
   }
}

void HologramRoom::Build()
{
   m_state = State::Building;
   m_source->sampleCount = m_sampleCount;
   m_cancel = false;
   m_built = false;
   m_success = false;
   m_progress = 0.f;
   std::error_code ec;
   std::filesystem::create_directories(GetFolder(), ec);
   m_builtPath = GetFolder() / m_player->m_ptable->m_filename.stem();
   m_builtPath += ".hologram";
   PLOGI << std::format("Hologram: {} parts, {} of them changing their color and {} their image, {} lights seen through one of {} covers, room light {:.2f}", m_source->parts.size(), m_colorChanges, m_imageChanges, m_transmitted, m_covers.size(), m_surfaceLight);
   m_builder = std::thread(
      [this]()
      {
         SetThreadName("Hologram"s);
         const uint64_t start = usec();
         string report;
         try
         {
            if (const std::shared_ptr<Hologram> hologram = HologramBuilder::Build(*m_source, m_cancel, m_progress, report); hologram)
            {
               #if defined(ENABLE_ASTC_TEXTURES)
               report += std::format(", {:.1f} s before the compression", static_cast<double>(usec() - start) * 1e-6);
               if (!m_cancel && AstcCompressor::IsSupported())
                  if (hologram->m_compressed = AstcCompressor::Compress(hologram->m_pixels.data(), Hologram::AtlasSize, Hologram::AtlasSize, 4, true); hologram->m_compressed)
                     hologram->m_pixels.clear();
               #endif
               m_success = !m_cancel && hologram->Save(m_builtPath);
            }
         }
         catch (const std::exception& e)
         {
            PLOGE << "Hologram: " << e.what();
         }
         PLOGI << std::format("Hologram of '{}' {} in {:.1f} s: {}", m_source->name, m_success ? "saved" : m_cancel ? "cancelled" : "failed", static_cast<double>(usec() - start) * 1e-6, report);
         m_built = true;
      });
}

#endif
