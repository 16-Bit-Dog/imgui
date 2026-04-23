// dear imgui: Renderer Backend for Slang RHI
// This needs to be used along with a Platform Backend (e.g. Win32)

// The aim of imgui_impl_slang_rhi.h/.cpp is to be usable in your engine without any modification.

#pragma once
#include "imgui.h"      // IMGUI_IMPL_API
#ifndef IMGUI_DISABLE
#include <slang-rhi.h>

// Initialization data, for ImGui_ImplSlangRHI_Init()
struct ImGui_ImplSlangRHI_InitInfo
{
    rhi::IDevice*               Device;
    rhi::ICommandQueue*         CommandQueue;       // Command queue used for queuing texture uploads.
    int                         NumFramesInFlight;
    rhi::Format                 RTVFormat;          // RenderTarget format.
    rhi::Format                 DSVFormat;          // DepthStencilView format.
    void*                       UserData;

    ImGui_ImplSlangRHI_InitInfo()   { memset((void*)this, 0, sizeof(*this)); }
};

// Follow "Getting Started" link and check examples/ folder to learn about using backends!
IMGUI_IMPL_API bool     ImGui_ImplSlangRHI_Init(ImGui_ImplSlangRHI_InitInfo* info);
IMGUI_IMPL_API void     ImGui_ImplSlangRHI_Shutdown();
IMGUI_IMPL_API void     ImGui_ImplSlangRHI_NewFrame();
IMGUI_IMPL_API void     ImGui_ImplSlangRHI_RenderDrawData(ImDrawData* draw_data, rhi::IRenderPassEncoder* render_pass);

// Use if you want to reset your rendering device without losing Dear ImGui state.
IMGUI_IMPL_API bool     ImGui_ImplSlangRHI_CreateDeviceObjects();
IMGUI_IMPL_API void     ImGui_ImplSlangRHI_InvalidateDeviceObjects();

// (Advanced) Use e.g. if you need to precisely control the timing of texture updates (e.g. for staged rendering), by setting ImDrawData::Textures = nullptr to handle this manually.
IMGUI_IMPL_API void     ImGui_ImplSlangRHI_UpdateTexture(ImTextureData* tex);

// [BETA] Selected render state data shared with callbacks.
// This is temporarily stored in GetPlatformIO().Renderer_RenderState during the ImGui_ImplSlangRHI_RenderDrawData() call.
// (Please open an issue if you feel you need access to more data)
struct ImGui_ImplSlangRHI_RenderState
{
    rhi::IDevice*                   Device;
    rhi::IRenderPassEncoder*        RenderPassEncoder;
};

#endif // #ifndef IMGUI_DISABLE
