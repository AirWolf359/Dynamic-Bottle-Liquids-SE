// Skyrim VR: see-through bottle shadows through DBL's Open Shaders overlay.
//
// The VR receiver gate must let Open Shaders draws through without the
// engine's mask or a readable Light Limit Fix list. The overlay's shader
// function must read DBL's transmission at the draw's own pixel in VR's
// double-wide target, so each eye's half reads its own shadow, and must leave
// light unchanged unless DBL's receiver light matches. Open Shaders compiles
// VR shaders with VR defined, which moves the overlay off t115 and t116,
// the slots Open Shaders 2.26 uses for Physical Sky and View Medium.
#include "VRReceiverGate.h"

#include <d3d11.h>
#include <d3d11shader.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace {
void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}

void check(HRESULT result, const char* message)
{
    if (FAILED(result))
        throw std::runtime_error(message);
}

void checkGate()
{
    static_assert(VRReceiverMaskUsable(true, false, false), "Open Shaders needs neither the engine mask nor the light list");
    static_assert(VRReceiverMaskUsable(true, true, true));
    static_assert(VRReceiverMaskUsable(false, true, true), "Community Shaders Expanded with both inputs");
    static_assert(!VRReceiverMaskUsable(false, false, true), "Community Shaders Expanded without the engine mask");
    static_assert(!VRReceiverMaskUsable(false, true, false), "Community Shaders Expanded with an unreadable light list");
    static_assert(!VRReceiverMaskUsable(false, false, false));

    // Shader Bridge's answers for DBL's receiver pack.
    static_assert(BridgeReceiverSlotsValid(100, 101));
    static_assert(BridgeReceiverSlotsValid(46, 90), "Shader Bridge may move the pack off t100 and t101");
    static_assert(!BridgeReceiverSlotsValid(-1, 101), "No register for the transmission");
    static_assert(!BridgeReceiverSlotsValid(100, -1), "No register for the receiver light");
    static_assert(!BridgeReceiverSlotsValid(14, 101), "A game texture slot");
    static_assert(!BridgeReceiverSlotsValid(100, 100), "One slot for both");
    static_assert(!BridgeReceiverSlotsValid(100, 128));
    static_assert(BridgePackMayBeIn(0), "Unknown while the shader cache is used");
    static_assert(BridgePackMayBeIn(1), "Injected");
    static_assert(!BridgePackMayBeIn(2) && !BridgePackMayBeIn(3) && !BridgePackMayBeIn(4), "Left out, skipped or not in the file");
}

std::string overlaySource()
{
    std::ifstream file(DBL_SOURCE_DIR "/OpenShaders225DBL.hlsli", std::ios::binary);
    require(file.good(), "OpenShaders225DBL.hlsli not found");
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

const D3D_SHADER_MACRO vrDefines[] = {{"VR", "1"}, {nullptr, nullptr}};
// Shader Bridge defines the pack's register macros in front of the shader.
const D3D_SHADER_MACRO bridgeDefines[] = {{"VR", "1"}, {"DBL_OPEN_TRANSMISSION_REG", "t46"}, {"DBL_OPEN_POINT_REG", "t90"}, {nullptr, nullptr}};

// The registers the overlay's two resources compile to, with or without VR.
std::array<UINT, 2> overlaySlots(bool vr, bool bridge = false)
{
    const std::string shader = overlaySource() + R"(
float4 ps(float4 position : SV_Position) : SV_Target {
    return DBLOpenPointTransmission(position.xyz, position.w, int2(position.xy));
}
)";
    ComPtr<ID3DBlob> code, errors;
    check(D3DCompile(shader.data(), shader.size(), "OpenReceiverSlots", bridge ? bridgeDefines : vr ? vrDefines : nullptr, nullptr, "ps", "ps_5_0", 0, 0,
              &code, &errors),
        "Overlay slot shader");
    ComPtr<ID3D11ShaderReflection> reflection;
    check(D3DReflect(code->GetBufferPointer(), code->GetBufferSize(), IID_PPV_ARGS(&reflection)), "Overlay reflection");
    D3D11_SHADER_INPUT_BIND_DESC transmission{}, point{};
    check(reflection->GetResourceBindingDescByName("DBLOpenTransmission", &transmission), "DBLOpenTransmission binding");
    check(reflection->GetResourceBindingDescByName("DBLOpenPoint", &point), "DBLOpenPoint binding");
    return {transmission.BindPoint, point.BindPoint};
}

void checkSlots()
{
    const auto vr = overlaySlots(true);
    require(vr[0] == VROpenReceiverSlot && vr[1] == VROpenReceiverSlot + 1, "VR overlay slots differ from VROpenReceiverSlot");
    require(vr[0] != 115 && vr[0] != 116 && vr[1] != 115 && vr[1] != 116, "VR overlay overlaps Open Shaders 2.26 Physical Sky or View Medium");
    const auto flat = overlaySlots(false);
    require(flat[0] == 115 && flat[1] == 116, "SE/AE overlay slots changed");
    const auto bridge = overlaySlots(true, true);
    require(bridge[0] == 46 && bridge[1] == 90, "The Shader Bridge pack ignores the registers Shader Bridge gave it");
}

// VR's double-wide target: the left eye is x 0-3 and the right eye x 4-7.
constexpr UINT width = 8, height = 2;

struct Fixture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> pixel;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> targetView;
    ComPtr<ID3D11ShaderResourceView> transmission, receiverLight;
    ComPtr<ID3D11Buffer> receiverBuffer;

    Fixture()
    {
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                  &device, nullptr, &context),
            "WARP device");
        const std::string shader = overlaySource() + R"(
cbuffer Light : register(b0) { float4 LightPositionRadius; };
float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id == 2 ? 3 : -1, id == 1 ? 3 : -1, 0, 1); }
float ps(float4 position : SV_Position) : SV_Target {
    return DBLOpenPointTransmission(LightPositionRadius.xyz, LightPositionRadius.w, int2(position.xy));
}
)";
        ComPtr<ID3DBlob> code, errors;
        check(D3DCompile(shader.data(), shader.size(), "OpenReceiverTest", vrDefines, nullptr, "vs", "vs_5_0", 0, 0, &code, &errors), "Vertex shader");
        check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vertex), "Vertex shader object");
        code.Reset();
        if (FAILED(D3DCompile(shader.data(), shader.size(), "OpenReceiverTest", vrDefines, nullptr, "ps", "ps_5_0", 0, 0, &code, &errors))) {
            if (errors)
                std::cerr << static_cast<const char*>(errors->GetBufferPointer()) << '\n';
            throw std::runtime_error("Overlay function does not compile");
        }
        check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &pixel), "Pixel shader object");

        D3D11_BUFFER_DESC constantDesc{};
        constantDesc.ByteWidth = 16;
        constantDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        check(device->CreateBuffer(&constantDesc, nullptr, &constants), "Constant buffer");

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_R32_FLOAT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        check(device->CreateTexture2D(&desc, nullptr, &target), "Target");
        check(device->CreateRenderTargetView(target.Get(), nullptr, &targetView), "Target view");
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&desc, nullptr, &staging), "Staging");

        // DBL's mask format, with a different value in every pixel.
        std::array<UINT, width * height> texels{};
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                texels[y * width + x] = 16 * (y * width + x) + 8;
        D3D11_TEXTURE2D_DESC maskDesc = desc;
        maskDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        maskDesc.Usage = D3D11_USAGE_DEFAULT;
        maskDesc.CPUAccessFlags = 0;
        maskDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA maskData{texels.data(), width * 4, 0};
        ComPtr<ID3D11Texture2D> mask;
        check(device->CreateTexture2D(&maskDesc, &maskData, &mask), "Mask");
        check(device->CreateShaderResourceView(mask.Get(), nullptr, &transmission), "Mask view");

        D3D11_BUFFER_DESC lightDesc{};
        lightDesc.ByteWidth = 16;
        lightDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        lightDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        lightDesc.StructureByteStride = 16;
        const float light[] = {100.f, -250.f, 40.f, 500.f};
        D3D11_SUBRESOURCE_DATA lightData{light, 0, 0};
        check(device->CreateBuffer(&lightDesc, &lightData, &receiverBuffer), "Receiver light");
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.NumElements = 1;
        check(device->CreateShaderResourceView(receiverBuffer.Get(), &view, &receiverLight), "Receiver light view");
    }

    // The overlay function's result at every pixel for a light seen by Open Shaders.
    std::array<float, width * height> Draw(std::array<float, 4> light, bool bindDBL)
    {
        context->UpdateSubresource(constants.Get(), 0, nullptr, light.data(), 0, 0);
        ID3D11ShaderResourceView* views[] = {bindDBL ? transmission.Get() : nullptr, bindDBL ? receiverLight.Get() : nullptr};
        context->PSSetShaderResources(VROpenReceiverSlot, 2, views);
        auto* buffer = constants.Get();
        context->PSSetConstantBuffers(0, 1, &buffer);
        auto* rtv = targetView.Get();
        context->OMSetRenderTargets(1, &rtv, nullptr);
        const D3D11_VIEWPORT viewport{0, 0, float(width), float(height), 0, 1};
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vertex.Get(), nullptr, 0);
        context->PSSetShader(pixel.Get(), nullptr, 0);
        context->Draw(3, 0);
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Read back");
        std::array<float, width * height> result{};
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                result[y * width + x] = reinterpret_cast<const float*>(static_cast<const char*>(mapped.pData) + y * mapped.RowPitch)[x];
        context->Unmap(staging.Get(), 0);
        return result;
    }
};

bool allOnes(const std::array<float, width * height>& values)
{
    for (float value : values)
        if (value != 1.f)
            return false;
    return true;
}

void checkOverlay()
{
    Fixture fixture;
    // Open Shaders adds the eye's camera position back to the per-eye light
    // position, so both eyes see the same world position DBL sent.
    const auto matched = fixture.Draw({100.2f, -250.f, 40.f, 504.f}, true);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            const float expected = (16 * (y * width + x) + 8) / 255.f;
            require(std::abs(matched[y * width + x] - expected) < 1e-4f,
                x < width / 2 ? "Left eye read the wrong transmission pixel" : "Right eye read the wrong transmission pixel");
        }
    require(allOnes(fixture.Draw({102.f, -250.f, 40.f, 500.f}, true)), "A different light took the bottle shadow");
    require(allOnes(fixture.Draw({100.f, -250.f, 40.f, 520.f}, true)), "A light with another radius took the bottle shadow");
    require(allOnes(fixture.Draw({100.f, -250.f, 40.f, 500.f}, false)), "Light changed with nothing bound in the overlay slots");
}
}

int main()
{
    try {
        checkGate();
        checkSlots();
        checkOverlay();
        std::cout << "PASS: VR receiver gate; Open overlay uses its VR slots, reads each eye's half of the double-wide mask, ignores other lights and unbound slots\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
