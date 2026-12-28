// Render the encoder on WARP. Local runs also compare against installed SteamVR.
#define NOMINMAX
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
#include "../src/shader_patch.h"

using Microsoft::WRL::ComPtr;
using Pixels = std::vector<std::array<float, 4>>;
constexpr unsigned side = 64;

#define REQUIRE(x) do { if (!(x)) { \
    std::fprintf(stderr, "Render test failed at line %d: %s\n", __LINE__, #x); \
    std::exit(1); } } while (0)

static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;

static ComPtr<ID3D11ShaderResourceView> input(const Pixels& pixels, unsigned n, bool msaa) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = n;
    desc.MipLevels = desc.ArraySize = 1;
    desc.SampleDesc.Count = msaa ? 4 : 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA data{pixels.data(), n * 16, 0};
    ComPtr<ID3D11Texture2D> texture;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, msaa ? nullptr : &data, &texture)));
    if (msaa) {
        ComPtr<ID3D11RenderTargetView> view;
        REQUIRE(SUCCEEDED(device->CreateRenderTargetView(texture.Get(), nullptr, &view)));
        context->ClearRenderTargetView(view.Get(), pixels.front().data());
    }
    ComPtr<ID3D11ShaderResourceView> srv;
    REQUIRE(SUCCEEDED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv)));
    return srv;
}

static Pixels draw(pt_pc_shader_id_t id, const Pixels& image, const Pixels& chroma,
                   const std::filesystem::path& stock = {}) {
    const unsigned n = (id == PT_PC_SHADER_ENCODE_CHROMA ||
                        id == PT_PC_SHADER_ENCODE_LEGACY_CHROMA) ? side / 2 : side;
    auto rgb = input(image, side, id == PT_PC_SHADER_RESOLVE_4X);
    auto uv = input(chroma, side / 2, false);
    ID3D11ShaderResourceView *views[] = {rgb.Get(), uv.Get()};
    context->PSSetShaderResources(0, 2, views);

    float b[28]{};
    if (id == PT_PC_SHADER_STREAM_VIEW_INSET) b[8] = b[9] = side;
    if (id == PT_PC_SHADER_RESAMPLE_LANCZOS3_Y) { b[0] = b[1] = side; b[2] = 1; }
    if (id >= PT_PC_SHADER_COPY_VIEW) {
        b[0] = b[1] = b[2] = b[3] = 1;
        b[4] = b[5] = side;
        b[7] = -.15f;
        const int rect[] = {0, 0, side - 1, side - 1};
        for (int i = 12; i < 28; i += 4) std::memcpy(b + i, rect, sizeof(rect));
    }
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(b);
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA init{b, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    REQUIRE(SUCCEEDED(device->CreateBuffer(&bd, &init, &buffer)));
    context->PSSetConstantBuffers(id < PT_PC_SHADER_COPY_VIEW ? 0 : 2, 1, buffer.GetAddressOf());

    ComPtr<ID3D11PixelShader> shader;
    if (stock.empty()) {
        const uint8_t *bytes;
        size_t length;
        REQUIRE(pt_get_patched_shader_dxbc(id, &bytes, &length, nullptr, 0));
        REQUIRE(SUCCEEDED(device->CreatePixelShader(bytes, length, nullptr, &shader)));
    } else {
        auto base = id < PT_PC_SHADER_COPY_VIEW ? stock : stock / "drivers/vrlink";
        std::ifstream file(base / "resources/shaders/d3d11" /
                           (std::string(pt_pc_shader_name(id)) + ".fxo"), std::ios::binary);
        REQUIRE(file.good());
        std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
        REQUIRE(SUCCEEDED(device->CreatePixelShader(bytes.data(), bytes.size(), nullptr, &shader)));
    }
    context->PSSetShader(shader.Get(), nullptr, 0);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = n;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> output, staging;
    ComPtr<ID3D11RenderTargetView> target;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &output)));
    REQUIRE(SUCCEEDED(device->CreateRenderTargetView(output.Get(), nullptr, &target)));
    context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    D3D11_VIEWPORT viewport{0, 0, float(n), float(n), 0, 1};
    context->RSSetViewports(1, &viewport);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0;
    REQUIRE(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)));
    context->CopyResource(staging.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    REQUIRE(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)));
    Pixels result(n * n);
    for (unsigned y = 0; y < n; ++y)
        std::memcpy(&result[n * y], static_cast<char*>(mapped.pData) + y * mapped.RowPitch, n * 16);
    context->Unmap(staging.Get(), 0);
    return result;
}

int wmain(int argc, wchar_t **argv) {
    REQUIRE(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, nullptr, &context)));
    const char vs[] = "float4 main(uint id:SV_VertexID):SV_Position {"
                      "return float4(id==1?3:-1,id==2?-3:1,0,1);}";
    ComPtr<ID3DBlob> code;
    REQUIRE(SUCCEEDED(D3DCompile(vs, sizeof(vs)-1, nullptr, nullptr, nullptr, "main", "vs_5_0",
                                 0, 0, &code, nullptr)));
    ComPtr<ID3D11VertexShader> vertex;
    REQUIRE(SUCCEEDED(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                nullptr, &vertex)));
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex.Get(), nullptr, 0);
    Pixels image(side * side), uv(side * side / 4, {.5f, .5f, 0, 1});
    for (unsigned i = 0; i < image.size(); ++i)
        image[i] = {float((31*i+7)%97)/96, float(i%53)/52, float((17*i+4)%61)/60, 1};
    for (int i = 1; i <= PT_PC_SHADER_ENCODE_LEGACY_Y; ++i) {
        auto id = static_cast<pt_pc_shader_id_t>(i);
        if (argc == 3 && std::wstring(argv[1]) == L"--proxy") {
            // Present the original shaders to the actual DLL in an isolated test directory.
            draw(id, image, uv, argv[2]);
            continue;
        }
        auto actual = draw(id, image, uv);
        for (auto& pixel : actual) for (float channel : pixel) REQUIRE(std::isfinite(channel));
        // High-contrast reference pixels for runners without SteamVR.
        if (id == PT_PC_SHADER_COPY_VIEW_CAS) REQUIRE(actual[4048][2] < .001f);
        if (id == PT_PC_SHADER_ENCODE_LEGACY_CHROMA)
            REQUIRE(std::abs(actual[727][0] - .574814f) < .0001f);
        if (argc == 2 && std::wstring(argv[1]) != L"--warp") {
            auto expected = draw(id, image, uv, argv[1]);
            float worst = 0;
            for (size_t j = 0; j < actual.size(); ++j)
                for (int k = 0; k < 4; ++k)
                    worst = std::max(worst, std::abs(actual[j][k] - expected[j][k]));
            std::printf("[render] %s max error %.8f\n", pt_pc_shader_name(id), worst);
            REQUIRE(worst < 1.f / 1023);
        }
        if (id == PT_PC_SHADER_ENCODE_CHROMA) uv = actual;
    }
    if (argc == 3) return 0;
    for (bool legacy : {false, true}) {
        std::fill(image.begin(), image.end(), std::array<float,4>{.8f,.25f,.1f,.5f});
        // Place all 16 opacity patterns in separate 2x2 blocks.
        for (unsigned mask = 0; mask < 16; ++mask)
            for (unsigned k = 0; k < 4; ++k)
                if (!(mask & (1u << k))) image[2*mask + k%2 + side*(k/2)] = {};
        uv = draw(legacy ? PT_PC_SHADER_ENCODE_LEGACY_CHROMA : PT_PC_SHADER_ENCODE_CHROMA, image, uv);
        auto y = draw(legacy ? PT_PC_SHADER_ENCODE_LEGACY_Y : PT_PC_SHADER_ENCODE_Y, image, uv);
        REQUIRE(uv[31][0] == 1 && uv[31][1] == 0 && y[63][0] == .5f);
        REQUIRE(std::abs(uv[500][1] - .782366f) < .00001f);
        for (unsigned mask = 0; mask < 16; ++mask) {
            bool key = !mask || !(mask & (mask-1));
            REQUIRE((uv[mask][0] == 0 && uv[mask][1] == 1) == key);
            for (unsigned k = 0; k < 4; ++k)
                REQUIRE((y[2*mask + k%2 + side*(k/2)][0] == 0) == (key || !(mask & (1u << k))));
        }
    }
    std::puts("WARP rendering tests passed");
}
