// SPDX-License-Identifier: MIT
#pragma once

#include "panel_transform.hpp"
#include "toss_surface_win32.hpp"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace domiro::panel {

// The overlay's existing UpdateLayeredWindow/alpha input transport takes a
// DIB. Render the panel transform to a hardware-owned texture and read back
// only the active rectangle. This device is independent of the scene renderer.
class GpuPanelTransform {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    struct alignas(16) Params {
        float inverse[4]; // cos, sin and per-axis forward scale
        float bounds[4];  // destination center, source size
    };
public:
    GpuPanelTransform() {
        constexpr auto flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED;
        constexpr D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0};
        require(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 1,
                                 D3D11_SDK_VERSION, &device_, nullptr, &context_), "cannot initialize hardware D3D11 panel transform");
        Ptr<IDXGIDevice> dxgi;
        Ptr<IDXGIAdapter> adapter;
        require(device_.As(&dxgi), "cannot identify D3D11 panel device");
        require(dxgi->GetAdapter(&adapter), "cannot identify D3D11 panel adapter");
        Ptr<IDXGIAdapter1> adapter1;
        require(adapter.As(&adapter1), "cannot inspect D3D11 panel adapter");
        require(adapter1->GetDesc1(&adapter_), "cannot describe D3D11 panel adapter");
        if (adapter_.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
            throw std::runtime_error("software adapter cannot run hardware panel transform");
        UINT support = 0;
        require(device_->CheckFormatSupport(format, &support), "cannot query BGRA transform support");
        constexpr UINT needed = D3D11_FORMAT_SUPPORT_RENDER_TARGET | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE |
                                D3D11_FORMAT_SUPPORT_MIP_AUTOGEN;
        if ((support & needed) != needed) throw std::runtime_error("hardware panel transform requires BGRA sampling and mip generation");

        auto vertex = compile("vertex", "vs_5_0"), fragment = compile("fragment", "ps_5_0");
        require(device_->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr, &vertex_),
                "cannot create panel transform vertex shader");
        require(device_->CreatePixelShader(fragment->GetBufferPointer(), fragment->GetBufferSize(), nullptr, &fragment_),
                "cannot create panel transform pixel shader");
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = sizeof(Params);
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        require(device_->CreateBuffer(&cb, nullptr, &params_), "cannot allocate panel transform constants");
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler.MaxAnisotropy = 1;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        require(device_->CreateSamplerState(&sampler, &sampler_), "cannot create panel texture sampler");
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertex_.Get(), nullptr, 0);
        context_->PSSetShader(fragment_.Get(), nullptr, 0);
        auto* cb_view = params_.Get();
        context_->PSSetConstantBuffers(0, 1, &cb_view);
        auto* sampler_view = sampler_.Get();
        context_->PSSetSamplers(0, 1, &sampler_view);
    }

    // Snapshot taken from the panel's own window procedures, already opaque
    // premultiplied BGRA. Upload only once per launch, preserving mip storage.
    void upload(const std::uint32_t* pixels, int width, int height, int extent = 1) {
        if (!pixels || width < 1 || height < 1 || width > 4096 || height > 4096 || extent > 4096)
            throw std::invalid_argument("embedded panel exceeds hardware transform bounds");
        const auto edge = static_cast<UINT>(std::min(4096, std::max({width, height, extent, static_cast<int>(edge_ + edge_ / 2)})));
        if (width != width_ || height != height_ || static_cast<UINT>(extent) > edge_) allocate(width, height, edge);
        context_->UpdateSubresource(source_.Get(), 0, nullptr, pixels,
                                    static_cast<UINT>(width * sizeof(std::uint32_t)), 0);
        context_->GenerateMips(texture_.Get());
        rendered_ = {};
    }

    bool paint(const TransformFrame& frame) noexcept {
        if (!source_ || frame.width <= 0 || frame.height <= 0 ||
            static_cast<UINT>(frame.width) > edge_ || static_cast<UINT>(frame.height) > edge_) return false;
        if (rendered_.width == frame.width && rendered_.height == frame.height &&
            rendered_.scale_x == frame.scale_x && rendered_.scale_y == frame.scale_y && rendered_.radians == frame.radians) return true;
        if (frame.scale_x < 1e-12 || frame.scale_y < 1e-12) {
            // Entire quad covers much less than even one BGRA8 alpha unit.
            std::fill_n(pixels_.data(), static_cast<std::size_t>(frame.width) * frame.height, 0u);
            rendered_ = frame;
            return true;
        }
        TossPaintTiming timing(true);
        const auto c = static_cast<float>(std::cos(frame.radians));
        const auto s = static_cast<float>(std::sin(frame.radians));
        const Params constant{{c, s, static_cast<float>(frame.scale_x), static_cast<float>(frame.scale_y)},
                              {static_cast<float>(frame.width) / 2, static_cast<float>(frame.height) / 2,
                               static_cast<float>(width_), static_cast<float>(height_)}};
        const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(frame.width), static_cast<float>(frame.height), 0, 1};
        context_->RSSetViewports(1, &viewport);
        context_->UpdateSubresource(params_.Get(), 0, nullptr, &constant, 0, 0);
        auto* input = texture_.Get();
        auto* output = rtv_.Get();
        context_->PSSetShaderResources(0, 1, &input);
        context_->OMSetRenderTargets(1, &output, nullptr);
        context_->Draw(3, 0); // One viewport-filling triangle, no CPU geometry or transformed bitmap.
        timing.mark(TossPaintStage::GpuTransform);
        const D3D11_BOX active{0, 0, 0, static_cast<UINT>(frame.width), static_cast<UINT>(frame.height), 1};
        context_->CopySubresourceRegion(staging_.Get(), 0, 0, 0, 0, target_.Get(), 0, &active);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        const auto* source = static_cast<const unsigned char*>(mapped.pData);
        const auto row_bytes = static_cast<std::size_t>(frame.width) * sizeof(std::uint32_t);
        for (int y = 0; y < frame.height; ++y)
            std::memcpy(pixels_.data() + static_cast<std::size_t>(y) * frame.width,
                        source + static_cast<std::size_t>(y) * mapped.RowPitch, row_bytes);
        context_->Unmap(staging_.Get(), 0);
        timing.mark(TossPaintStage::Readback);
        rendered_ = frame;
        return true;
    }

    const std::uint32_t* pixels() const noexcept { return pixels_.data(); }
    bool fits(const TransformFrame& frame) const noexcept {
        return source_ && static_cast<UINT>(frame.width) <= edge_ && static_cast<UINT>(frame.height) <= edge_;
    }
    const DXGI_ADAPTER_DESC1& adapter() const noexcept { return adapter_; }

private:
    static constexpr auto format = DXGI_FORMAT_B8G8R8A8_UNORM;
    Ptr<ID3D11Device> device_;
    Ptr<ID3D11DeviceContext> context_;
    Ptr<ID3D11VertexShader> vertex_;
    Ptr<ID3D11PixelShader> fragment_;
    Ptr<ID3D11Buffer> params_;
    Ptr<ID3D11SamplerState> sampler_;
    Ptr<ID3D11Texture2D> source_, target_, staging_;
    Ptr<ID3D11RenderTargetView> rtv_;
    Ptr<ID3D11ShaderResourceView> texture_;
    DXGI_ADAPTER_DESC1 adapter_{};
    std::vector<std::uint32_t> pixels_;
    int width_ = 0, height_ = 0;
    UINT edge_ = 0;
    TransformFrame rendered_{};

    static void require(HRESULT status, const char* reason) {
        if (FAILED(status)) throw std::runtime_error(reason);
    }

    void allocate(int width, int height, UINT edge) {
        Ptr<ID3D11Texture2D> source, target, staging;
        Ptr<ID3D11ShaderResourceView> texture;
        Ptr<ID3D11RenderTargetView> rtv;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        require(device_->CreateTexture2D(&desc, nullptr, &source), "cannot allocate panel source texture");
        require(device_->CreateShaderResourceView(source.Get(), nullptr, &texture), "cannot view panel source texture");
        desc.Width = desc.Height = edge;
        desc.MipLevels = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        desc.MiscFlags = 0;
        require(device_->CreateTexture2D(&desc, nullptr, &target), "cannot allocate transformed panel texture");
        require(device_->CreateRenderTargetView(target.Get(), nullptr, &rtv), "cannot view transformed panel texture");
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.BindFlags = 0;
        require(device_->CreateTexture2D(&desc, nullptr, &staging), "cannot allocate panel readback texture");
        pixels_.resize(static_cast<std::size_t>(edge) * edge);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* no_input = nullptr;
        context_->PSSetShaderResources(0, 1, &no_input);
        source_ = std::move(source);
        target_ = std::move(target);
        staging_ = std::move(staging);
        texture_ = std::move(texture);
        rtv_ = std::move(rtv);
        width_ = width;
        height_ = height;
        edge_ = edge;
    }

    static Ptr<ID3DBlob> compile(const char* entry, const char* model) {
        // Linear mip sampling for minification, exact single-edge box
        // coverage, and bounded 4×4 sampling only for near-corner pixels.
        static constexpr char shader[] = R"(
Texture2D panelTexture : register(t0);
SamplerState panelSampler : register(s0);
cbuffer Transform : register(b0) { float4 axes; float4 bounds; }
float4 vertex(uint i : SV_VertexID) : SV_POSITION {
    return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1);
}
float coverage(float2 source, float2 distance, float2 dx, float2 dy) {
    float major = max(abs(axes.x), abs(axes.y)), minor = min(abs(axes.x), abs(axes.y)), halfWidth = .5 * (major + minor);
    float nearest = min(distance.x, distance.y);
    if (nearest >= halfWidth) return 1;
    if (nearest <= -halfWidth) return 0;
    if (max(distance.x, distance.y) >= halfWidth && min(bounds.z * axes.z, bounds.w * axes.w) >= 2 * halfWidth) {
        float d = abs(nearest), area = .5 + d / major;
        if (minor > 0 && d > .5 * (major - minor)) {
            float corner = halfWidth - d;
            area = 1 - corner * corner / (2 * major * minor);
        }
        return nearest < 0 ? 1 - area : area;
    }
    float sum = 0;
    [unroll] for (int y = 0; y < 4; ++y) {
        [unroll] for (int x = 0; x < 4; ++x) {
            float2 tap = source + dx * ((x - 1.5) * .25) + dy * ((y - 1.5) * .25);
            sum += all(tap >= 0) && all(tap < bounds.zw) ? 1.0 : 0.0;
        }
    }
    return sum * .0625;
}
float4 fragment(float4 position : SV_POSITION) : SV_TARGET {
    float2 dx = float2(axes.x, -axes.y) / axes.zw, dy = float2(axes.y, axes.x) / axes.zw;
    float2 p = position.xy - bounds.xy;
    float2 source = bounds.zw * .5 + p.x * dx + p.y * dy;
    float a = coverage(source, min(source, bounds.zw - source) * axes.zw, dx, dy);
    if (a == 0) return 0;
    return panelTexture.SampleGrad(panelSampler, source / bounds.zw, dx / bounds.zw, dy / bounds.zw) * a;
}
)";
        Ptr<ID3DBlob> code;
        require(D3DCompile(shader, sizeof(shader) - 1, "DomiroPanelTransform", nullptr, nullptr, entry, model,
                           D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_ENABLE_STRICTNESS, 0, &code, nullptr),
                "cannot compile D3D11 panel transform shader");
        return code;
    }
};

} // namespace domiro::panel
