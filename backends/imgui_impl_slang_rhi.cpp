// dear imgui: Renderer Backend for Slang RHI
// This needs to be used along with a Platform Backend (e.g. Win32)

// Implemented features:
//  [X] Renderer: User texture binding. Use 'rhi::ITextureView*' as texture identifier. Read the FAQ about ImTextureID/ImTextureRef!
//  [X] Renderer: Large meshes support (64k+ vertices) even with 16-bit indices (ImGuiBackendFlags_RendererHasVtxOffset).
//  [X] Renderer: Texture updates support for dynamic font atlas (ImGuiBackendFlags_RendererHasTextures).
//  [X] Renderer: Expose selected render state for draw callbacks to use. Access in '(ImGui_ImplSlangRHI_RenderState*)GetPlatformIO().Renderer_RenderState'.

// The aim of imgui_impl_slang_rhi.h/.cpp is to be usable in your engine without any modification.
// IF YOU FEEL YOU NEED TO MAKE ANY CHANGE TO THIS CODE, please share them and your feedback at https://github.com/ocornut/imgui/

// You can use unmodified imgui_impl_* files in your project. See examples/ folder for examples of using this.
// Prefer including the entire imgui/ repository into your project (either as a copy or as a submodule), and only build the backends you need.
// Learn about Dear ImGui:
// - FAQ                  https://dearimgui.com/faq
// - Getting Started      https://dearimgui.com/getting-started
// - Documentation        https://dearimgui.com/docs (same as your local docs/ folder).
// - Introduction, links and more at the top of imgui.cpp

#include "imgui.h"
#ifndef IMGUI_DISABLE
#include "imgui_impl_slang_rhi.h"
#include <slang-rhi\shader-cursor.h>
#include <slang-com-ptr.h>
#include <vector>
#include <array>
#include <stdio.h>
#include <string>
#include <span>

using namespace rhi;

// Slang RHI Data
struct ImGui_ImplSlangRHI_Texture
{
    ComPtr<ITexture> Texture;
    ComPtr<ITextureView> View;
};

struct ImGui_ImplSlangRHI_FrameResources
{
    ComPtr<IBuffer> VertexBuffer;
    ComPtr<IBuffer> IndexBuffer;
    size_t VertexBufferSize = 0;
    size_t IndexBufferSize = 0;
};

struct ImGui_ImplSlangRHI_Data
{
    ImGui_ImplSlangRHI_InitInfo InitInfo;
    
    ComPtr<IShaderProgram> ShaderProgram;
    ComPtr<IRenderPipeline> Pipeline;
    ComPtr<IInputLayout> InputLayout;
    ComPtr<IShaderObject> RootShaderObject;
    
    ComPtr<ISampler> SamplerLinear;
    
    ShaderCursor ScaleTranslateCursor;
    ShaderCursor Texture0Cursor;

    std::vector<ImGui_ImplSlangRHI_FrameResources> FrameResources;
    uint32_t FrameIndex = 0;

    ImGui_ImplSlangRHI_Data() {}
};

// Backend data stored in io.BackendRendererUserData to allow support for multiple Dear ImGui contexts
static ImGui_ImplSlangRHI_Data* ImGui_ImplSlangRHI_GetBackendData()
{
    return ImGui::GetCurrentContext() ? (ImGui_ImplSlangRHI_Data*)ImGui::GetIO().BackendRendererUserData : nullptr;
}

static const char* g_ShaderSource = R"(

struct ScaleTranslate
{
    float4 scale_translate;
    float2 getScale()
    {
        return scale_translate.xy;
    }
    float2 getTranslation()
    {
        return scale_translate.zw;
    }
        
};
uniform ScaleTranslate scale_translate;

struct VS_INPUT
{
    float2 pos : POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

struct PS_INPUT
{
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
    float4 col : COLOR0;
};

[shader("vertex")]
PS_INPUT vs_main(VS_INPUT input)
{
    PS_INPUT output;
    output.pos = float4(input.pos * scale_translate.getScale() + scale_translate.getTranslation(), 0, 1);
    output.uv  = input.uv;
    output.col = input.col;
    return output;
}

uniform Texture2D<float4>.Handle texture0;
SamplerState sampler0;

[shader("fragment")]
float4 ps_main(PS_INPUT input) : SV_Target
{
    return input.col * texture0.Sample(sampler0, input.uv);
}
)";

bool ImGui_ImplSlangRHI_Init(ImGui_ImplSlangRHI_InitInfo* info)
{
    // TODO validate if backend can support imgui

    ImGuiIO& io = ImGui::GetIO();
    IMGUI_CHECKVERSION();
    IM_ASSERT(io.BackendRendererUserData == nullptr && "Already initialized a renderer backend!");

    // Setup backend capabilities flags
    ImGui_ImplSlangRHI_Data* bd = new ImGui_ImplSlangRHI_Data();
    io.BackendRendererUserData = (void*)bd;
    io.BackendRendererName = "imgui_impl_slang_rhi";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;  // We can honor the ImDrawCmd::VtxOffset field, allowing for large meshes.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;   // We can honor ImGuiPlatformIO::Textures[] requests during render.

    bd->InitInfo = *info;
    bd->FrameResources.resize(info->NumFramesInFlight);

    // TODO `ImGui_ImplDX12_InitMultiViewportSupport` equiv
    return true;
}

void ImGui_ImplSlangRHI_Shutdown()
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    IM_ASSERT(bd != nullptr && "No renderer backend to shutdown, or already shutdown?");
    ImGuiIO& io = ImGui::GetIO();
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();

    ImGui_ImplSlangRHI_InvalidateDeviceObjects();
    delete bd;

    io.BackendRendererName = nullptr;
    io.BackendRendererUserData = nullptr;
    io.BackendFlags &= ~(ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures);
    platform_io.ClearRendererHandlers();
}

bool ImGui_ImplSlangRHI_CreateDeviceObjects()
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    if (!bd || !bd->InitInfo.Device)
        return false;
    if (bd->Pipeline)
        ImGui_ImplSlangRHI_InvalidateDeviceObjects();

    IDevice* device = bd->InitInfo.Device;

    // Create Shader Program
    {
        ComPtr<slang::IBlob> diagnostics{};
        slang::IModule* module{};
        module = device->getSlangSession()
            ->loadModuleFromSourceString(nullptr, nullptr, g_ShaderSource, diagnostics.writeRef());

        if (diagnostics)
            return false;

        std::array<slang::IEntryPoint*, 2> entryPoints{};
        if (!SLANG_SUCCEEDED(module->findEntryPointByName("vs_main", &entryPoints[0])))
            return false;
        if (!SLANG_SUCCEEDED(module->findEntryPointByName("ps_main", &entryPoints[1])))
            return false;

        ShaderProgramDesc programDesc = {};
        programDesc.linkingStyle = LinkingStyle::SingleProgram;
        programDesc.slangEntryPoints = (slang::IComponentType**)entryPoints.data();
        programDesc.slangEntryPointCount = (uint32_t)entryPoints.size();
        programDesc.slangGlobalScope = module;
        programDesc.label = "ImGui_shader_program";
        device->createShaderProgram(programDesc, bd->ShaderProgram.writeRef(), diagnostics.writeRef());

        if (diagnostics)
            return false;
    }

    // Create Input Layout
    {
        InputElementDesc inputElements[] = {
            { "POSITION", 0, Format::RG32Float, offsetof(ImDrawVert, pos), 0 },
            { "TEXCOORD", 0, Format::RG32Float, offsetof(ImDrawVert, uv), 0 },
            { "COLOR",    0, Format::RGBA8Unorm, offsetof(ImDrawVert, col), 0 },
        };
        InputLayoutDesc inputLayoutDesc = {};
        inputLayoutDesc.inputElementCount = IM_ARRAYSIZE(inputElements);
        inputLayoutDesc.inputElements = inputElements;
        
        VertexStreamDesc vertexStream = {};
        vertexStream.stride = sizeof(ImDrawVert);
        vertexStream.slotClass = InputSlotClass::PerVertex;
        inputLayoutDesc.vertexStreamCount = 1;
        inputLayoutDesc.vertexStreams = &vertexStream;

        if (SLANG_FAILED(device->createInputLayout(inputLayoutDesc, bd->InputLayout.writeRef())))
            return false;
    }

    // Create Pipeline
    {
        RenderPipelineDesc pipelineDesc = {};
        pipelineDesc.program = bd->ShaderProgram;
        pipelineDesc.inputLayout = bd->InputLayout;
        pipelineDesc.primitiveTopology = PrimitiveTopology::TriangleList;
        pipelineDesc.label = "ImGui_render_pipeline";
        pipelineDesc.targetCount = 1;
        
        ColorTargetDesc colorTargetDesc{};
        pipelineDesc.targets = &colorTargetDesc;
        colorTargetDesc.format = bd->InitInfo.RTVFormat;
        colorTargetDesc.enableBlend = true;
        colorTargetDesc.color.srcFactor = BlendFactor::SrcAlpha;
        colorTargetDesc.color.dstFactor = BlendFactor::InvSrcAlpha;
        colorTargetDesc.color.op = BlendOp::Add;

        colorTargetDesc.alpha.srcFactor = BlendFactor::One;
        colorTargetDesc.alpha.dstFactor = BlendFactor::InvSrcAlpha;
        colorTargetDesc.alpha.op = BlendOp::Add;

        colorTargetDesc.writeMask = RenderTargetWriteMask::All;

        pipelineDesc.depthStencil.format = bd->InitInfo.DSVFormat;
        pipelineDesc.depthStencil.depthTestEnable = false;
        pipelineDesc.depthStencil.depthWriteEnable = true;
        pipelineDesc.depthStencil.depthFunc = ComparisonFunc::Always;

        pipelineDesc.depthStencil.stencilEnable = false;
        pipelineDesc.depthStencil.stencilWriteMask = UINT32_MAX;
        pipelineDesc.depthStencil.frontFace.stencilFunc = ComparisonFunc::Always;
        pipelineDesc.depthStencil.frontFace.stencilDepthFailOp = 
            pipelineDesc.depthStencil.frontFace.stencilFailOp =
            pipelineDesc.depthStencil.frontFace.stencilPassOp = 
            StencilOp::Keep;
        pipelineDesc.depthStencil.backFace = pipelineDesc.depthStencil.frontFace;
    

        pipelineDesc.rasterizer.cullMode = CullMode::None;
        pipelineDesc.rasterizer.fillMode = FillMode::Solid;
        pipelineDesc.rasterizer.frontFace = FrontFaceMode::Clockwise;
        pipelineDesc.rasterizer.depthClipEnable = true;
        pipelineDesc.rasterizer.depthBias = 0;
        pipelineDesc.rasterizer.depthBiasClamp = 0;
        pipelineDesc.rasterizer.slopeScaledDepthBias = 0;
        pipelineDesc.rasterizer.enableConservativeRasterization = false;
        pipelineDesc.rasterizer.scissorEnable = true;

        if (SLANG_FAILED(device->createRenderPipeline(pipelineDesc, bd->Pipeline.writeRef())))
            return false;
    }

    // Create Root Shader Object
    {
        if (SLANG_FAILED(device->createRootShaderObject(bd->ShaderProgram, bd->RootShaderObject.writeRef())))
            return false;
    }

    // Create Sampler
    {
        SamplerDesc samplerDesc = {};
        samplerDesc.minFilter = TextureFilteringMode::Linear;
        samplerDesc.magFilter = TextureFilteringMode::Linear;
        samplerDesc.mipFilter = TextureFilteringMode::Linear;
        samplerDesc.addressU = TextureAddressingMode::Wrap;
        samplerDesc.addressV = TextureAddressingMode::Wrap;
        samplerDesc.addressW = TextureAddressingMode::Wrap;
        samplerDesc.label = "ImGui_sampler";

        if (SLANG_FAILED(device->createSampler(samplerDesc, bd->SamplerLinear.writeRef())))
            return false;

    }

    ShaderCursor rootCursor(bd->RootShaderObject);
    bd->ScaleTranslateCursor = rootCursor["scale_translate"];
    if(!bd->ScaleTranslateCursor.isValid())
        return false;
    bd->Texture0Cursor = rootCursor["texture0"];
    if(!bd->Texture0Cursor.isValid())
        return false;
    if(SLANG_FAILED(rootCursor["sampler0"].setBinding(bd->SamplerLinear)))
        return false;

    return true;
}

void ImGui_ImplSlangRHI_InvalidateDeviceObjects()
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    if (!bd || !bd->InitInfo.Device)
        return;

    bd->ShaderProgram.setNull();
    bd->Pipeline.setNull();
    bd->InputLayout.setNull();
    bd->RootShaderObject.setNull();
    bd->SamplerLinear.setNull();

    for (auto& fr : bd->FrameResources)
    {
        fr.VertexBuffer.setNull();
        fr.IndexBuffer.setNull();
        fr.VertexBufferSize = 0;
        fr.IndexBufferSize = 0;
    }

    // Destroy all textures
    for (ImTextureData* tex : ImGui::GetPlatformIO().Textures)
        if (tex->RefCount == 1)
            ImGui_ImplSlangRHI_UpdateTexture(tex);
}

void ImGui_ImplSlangRHI_NewFrame()
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    IM_ASSERT(bd != nullptr && "Context or backend not initialized! Did you call ImGui_ImplSlangRHI_Init()?");

    if (!bd->Pipeline)
        IM_ASSERT(ImGui_ImplSlangRHI_CreateDeviceObjects() && "Failed to create device objects!");
}

struct ScaleTranslate
{
    std::array<float, 4> m_data;
    void setScale(std::array<float, 2> scale)
    {
        m_data[0] = scale[0];
        m_data[1] = scale[1];
    }
    void setTranslation(std::array<float, 2> translate)
    {
        m_data[2] = translate[0];
        m_data[3] = translate[1];
    }
    std::span<float, 2> getScale()
    {
        return std::span<float, 2>{m_data.data(), 2};
    }
};

// Returns the `RenderState` set in-case future modification is needed
static RenderState ImGui_ImplSlangRHI_SetupRenderState(ImDrawData* draw_data, IRenderPassEncoder* render_pass_encoder, ImGui_ImplSlangRHI_FrameResources* fr)
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();

    RenderState render_state = {};

    // Setup viewport
    Viewport viewport;
    viewport.originX = 0;
    viewport.originY = 0;
    viewport.extentX = draw_data->DisplaySize.x * draw_data->FramebufferScale.x;
    viewport.extentY = draw_data->DisplaySize.y * draw_data->FramebufferScale.y;
    viewport.minZ = 0.0f;
    viewport.maxZ = 1.0f;

    render_state.viewports[0] = viewport;
    render_state.viewportCount = 1;

    // Setup shader parameters
    {
        ScaleTranslate scale_translate;
        scale_translate.setScale(
            {
                2.0f / draw_data->DisplaySize.x,
                -2.0f / draw_data->DisplaySize.y
            }
        );
        scale_translate.setTranslation(
            {
                -1.0f - draw_data->DisplayPos.x * scale_translate.getScale()[0],
                1.0f - draw_data->DisplayPos.y * scale_translate.getScale()[1]
            }
        );
        
        // Update constant buffer
        bd->ScaleTranslateCursor.setData(&scale_translate, sizeof(scale_translate));
    }

    // Bind vertex/index buffers
    // Slang RHI bindVertexBuffer takes index, buffer, offset
    render_state.vertexBuffers[0] = fr->VertexBuffer;
    render_state.vertexBufferCount = 1;

    render_state.indexBuffer = fr->IndexBuffer;
    render_state.indexFormat = sizeof(ImDrawIdx) == 2 ? IndexFormat::Uint16 : IndexFormat::Uint32;

    render_pass_encoder->setRenderState(render_state);

    // Bind pipeline
    render_pass_encoder->bindPipeline(bd->Pipeline, bd->RootShaderObject);
    
    return render_state;
}

void ImGui_ImplSlangRHI_RenderDrawData(ImDrawData* draw_data, IRenderPassEncoder* render_pass)
{
    // Avoid rendering when minimized
    int fb_width = (int)(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
    int fb_height = (int)(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);
    if (fb_width <= 0 || fb_height <= 0)
        return;

    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    
    // Catch up with texture updates
    if (draw_data->Textures != nullptr)
        for (ImTextureData* tex : *draw_data->Textures)
            if (tex->Status != ImTextureStatus_OK)
                ImGui_ImplSlangRHI_UpdateTexture(tex);

    bd->FrameIndex = (bd->FrameIndex + 1) % bd->InitInfo.NumFramesInFlight;
    ImGui_ImplSlangRHI_FrameResources* fr = &bd->FrameResources[bd->FrameIndex];

    // Create and grow vertex/index buffers if needed
    if (!fr->VertexBuffer || fr->VertexBufferSize < draw_data->TotalVtxCount)
    {
        fr->VertexBufferSize = draw_data->TotalVtxCount + 5000;
        BufferDesc desc = {};
        desc.size = fr->VertexBufferSize * sizeof(ImDrawVert);
        desc.usage = BufferUsage::VertexBuffer;
        desc.memoryType = MemoryType::Upload;
        desc.defaultState = ResourceState::VertexBuffer;
        desc.label = "ImGui_vertex_buffer";
        bd->InitInfo.Device->createBuffer(desc, nullptr, fr->VertexBuffer.writeRef());
    }
    if (!fr->IndexBuffer || fr->IndexBufferSize < draw_data->TotalIdxCount)
    {
        fr->IndexBufferSize = draw_data->TotalIdxCount + 10000;
        BufferDesc desc = {};
        desc.size = fr->IndexBufferSize * sizeof(ImDrawIdx);
        desc.usage = BufferUsage::IndexBuffer;
        desc.memoryType = MemoryType::Upload;
        desc.defaultState = ResourceState::IndexBuffer;
        desc.label = "ImGui_index_buffer";
        bd->InitInfo.Device->createBuffer(desc, nullptr, fr->IndexBuffer.writeRef());
    }

    // Upload vertex/index data
    {
        ImDrawVert* vtx_dst = nullptr;
        ImDrawIdx* idx_dst = nullptr;
        
        // Map buffers
        // Note: Slang RHI mapBuffer returns void*
        void* vtx_ptr = nullptr;
        void* idx_ptr = nullptr;
        if(SLANG_FAILED(bd->InitInfo.Device->mapBuffer(fr->VertexBuffer, CpuAccessMode::Write, &vtx_ptr)))
            return;
        if(SLANG_FAILED(bd->InitInfo.Device->mapBuffer(fr->IndexBuffer, CpuAccessMode::Write, &idx_ptr)))
            return;
        
        vtx_dst = (ImDrawVert*)vtx_ptr;
        idx_dst = (ImDrawIdx*)idx_ptr;

        for (const ImDrawList* draw_list : draw_data->CmdLists)
        {
            memcpy(vtx_dst, draw_list->VtxBuffer.Data, draw_list->VtxBuffer.Size * sizeof(ImDrawVert));
            memcpy(idx_dst, draw_list->IdxBuffer.Data, draw_list->IdxBuffer.Size * sizeof(ImDrawIdx));
            vtx_dst += draw_list->VtxBuffer.Size;
            idx_dst += draw_list->IdxBuffer.Size;
        }

        bd->InitInfo.Device->unmapBuffer(fr->VertexBuffer);
        bd->InitInfo.Device->unmapBuffer(fr->IndexBuffer);
    }

    // Setup desired render state
    auto last_slang_render_state = ImGui_ImplSlangRHI_SetupRenderState(draw_data, render_pass, fr);

    // Setup render state structure
    ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
    ImGui_ImplSlangRHI_RenderState render_state;
    render_state.Device = bd->InitInfo.Device;
    render_state.RenderPassEncoder = render_pass;
    platform_io.Renderer_RenderState = &render_state;

    // Render command lists
    int global_vtx_offset = 0;
    int global_idx_offset = 0;
    ImVec2 clip_off = draw_data->DisplayPos;
    ImVec2 clip_scale = draw_data->FramebufferScale;

    for (int n = 0; n < draw_data->CmdListsCount; n++)
    {
        const ImDrawList* draw_list = draw_data->CmdLists[n];
        for (int cmd_i = 0; cmd_i < draw_list->CmdBuffer.Size; cmd_i++)
        {
            const ImDrawCmd* pcmd = &draw_list->CmdBuffer[cmd_i];
            if (pcmd->UserCallback != nullptr)
            {
                if (pcmd->UserCallback == ImDrawCallback_ResetRenderState)
                    ImGui_ImplSlangRHI_SetupRenderState(draw_data, render_pass, fr);
                else
                    pcmd->UserCallback(draw_list, pcmd);
            }
            else
            {
                // Project scissor/clipping rectangles into framebuffer space
                ImVec2 clip_min((pcmd->ClipRect.x - clip_off.x) * clip_scale.x, (pcmd->ClipRect.y - clip_off.y) * clip_scale.y);
                ImVec2 clip_max((pcmd->ClipRect.z - clip_off.x) * clip_scale.x, (pcmd->ClipRect.w - clip_off.y) * clip_scale.y);
                if (clip_max.x <= clip_min.x || clip_max.y <= clip_min.y)
                    continue;

                {
                    // Apply scissor/clipping rectangle
                    ScissorRect scissor;
                    scissor.minX = (int)clip_min.x;
                    scissor.minY = (int)clip_min.y;
                    scissor.maxX = (int)clip_max.x;
                    scissor.maxY = (int)clip_max.y;
                    last_slang_render_state.scissorRectCount = 1;
                    last_slang_render_state.scissorRects[0] = scissor;
                    render_pass->setRenderState(last_slang_render_state);
                }
                
                // Bind texture
                ImGui_ImplSlangRHI_Texture* ImGuiTexture = (ImGui_ImplSlangRHI_Texture*)pcmd->GetTexID();
                // QUESTION: Should I delay updating by 1 frame everything so that we don't have a blocking call here?
                // TODO: Compute/Transfer queue
                DescriptorHandle handle{};
                assert(SLANG_SUCCEEDED(ImGuiTexture->View->getDescriptorHandle(DescriptorHandleAccess::Read, &handle)));
                bd->Texture0Cursor.setDescriptorHandle(handle);

                // Draw
                DrawArguments drawArgs = {};
                drawArgs.instanceCount = 1;
                drawArgs.startIndexLocation = pcmd->IdxOffset + global_idx_offset;
                drawArgs.startVertexLocation = pcmd->VtxOffset + global_vtx_offset;
                drawArgs.vertexCount = pcmd->ElemCount;
                render_pass->drawIndexed(drawArgs);
            }
        }
        global_idx_offset += draw_list->IdxBuffer.Size;
        global_vtx_offset += draw_list->VtxBuffer.Size;
    }
    platform_io.Renderer_RenderState = nullptr;
}

static void ImGui_ImplSlangRHI_DestroyTexture(ImTextureData* tex)
{
    if (ImGui_ImplSlangRHI_Texture* backend_tex = (ImGui_ImplSlangRHI_Texture*)tex->BackendUserData)
    {
        delete backend_tex;
        tex->SetTexID(ImTextureID_Invalid);
        tex->BackendUserData = nullptr;
    }
    tex->SetStatus(ImTextureStatus_Destroyed);
}

void ImGui_ImplSlangRHI_UpdateTexture(ImTextureData* tex)
{
    ImGui_ImplSlangRHI_Data* bd = ImGui_ImplSlangRHI_GetBackendData();
    IDevice* device = bd->InitInfo.Device;

    if (tex->Status == ImTextureStatus_WantCreate)
    {
        ImGui_ImplSlangRHI_Texture* backend_tex = new ImGui_ImplSlangRHI_Texture();

        TextureDesc desc = {};
        desc.type = TextureType::Texture2D;
        desc.mipCount = 1;
        desc.arrayLength = 1;
        desc.size.width = tex->Width;
        desc.size.height = tex->Height;
        desc.size.depth = 1;
        desc.format = (tex->Format == ImTextureFormat_RGBA32) ? Format::RGBA8Unorm : Format::R8Unorm;
        desc.usage = TextureUsage::ShaderResource | TextureUsage::CopyDestination;
        desc.defaultState = ResourceState::Undefined;
        auto label = std::string("ImGui_texture") + std::to_string((uint64_t)tex->TexID);
        desc.label = label.c_str();

        SubresourceData initData = {};
        initData.data = tex->GetPixels();
        initData.rowPitch = tex->Width * tex->BytesPerPixel;
        initData.slicePitch = 0;

        if (SLANG_FAILED(device->createTexture(desc, &initData, backend_tex->Texture.writeRef())))
        {
            delete backend_tex;
            return;
        }

        TextureViewDesc viewDesc = {};
        viewDesc.format = desc.format;
        viewDesc.aspect = TextureAspect::All;
        viewDesc.subresourceRange.mipCount = 1;
        viewDesc.subresourceRange.layerCount = 1;
        label += "_view";
        viewDesc.label = label.c_str();
        
        if (SLANG_FAILED(device->createTextureView(backend_tex->Texture, viewDesc, backend_tex->View.writeRef())))
        {
            delete backend_tex;
            return;
        }

        tex->SetTexID((ImTextureID)backend_tex);
        tex->BackendUserData = backend_tex;
        tex->SetStatus(ImTextureStatus_OK);
    }
    else if (tex->Status == ImTextureStatus_WantUpdates)
    {
        ImGui_ImplSlangRHI_Texture* backend_tex = (ImGui_ImplSlangRHI_Texture*)tex->BackendUserData;
        
        // Create a command encoder for upload
        ComPtr<ICommandEncoder> encoder;
        bd->InitInfo.CommandQueue->createCommandEncoder(encoder.writeRef());
        
        for (ImTextureRect& r : tex->Updates)
        {
            SubresourceRange range = {};
            range.mipCount = 1;
            range.layerCount = 1;

            Offset3D offset = { r.x, r.y, 0 };
            Extent3D extent = { r.w, r.h, 1 };

            SubresourceData subData = {};
            subData.data = tex->GetPixelsAt(r.x, r.y);
            subData.rowPitch = tex->Width * tex->BytesPerPixel; // Source pitch is full width
            subData.slicePitch = 0;

            encoder->uploadTextureData(backend_tex->Texture, range, offset, extent, &subData, 1);
        }
        
        encoder->setTextureState(backend_tex->Texture, ResourceState::ShaderResource);
        bd->InitInfo.CommandQueue->submit(encoder->finish());

        // TODO: 
        // sub-optimal to wait here... should have an event that signals `ImTextureStatus_OK` *eventually*?
        bd->InitInfo.CommandQueue->waitOnHost();

        // We can wait or just let it sync naturally with subsequent draw calls on same queue.
        // Since ImGui keeps pixels alive until next frame if needed, this is fine.
        
        tex->SetStatus(ImTextureStatus_OK);
    }
    else if (tex->Status == ImTextureStatus_WantDestroy)
    {
        ImGui_ImplSlangRHI_DestroyTexture(tex);
    }
}

#endif // #ifndef IMGUI_DISABLE
