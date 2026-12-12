// Point shadow atlas detection for the soft see-through bottle shadow.
//
// The native layout is one writable slice of a D16 array, split into two
// full-width, half-height viewports. Open Shaders draws point shadows into
// square tiles of one D16 2D atlas: an omnidirectional light uses two
// half-height viewports of its tile, a hemisphere light fills it. Each check
// must accept its own layout only, and only while depth writes are on. A
// depth texture drawn whole is not an Open Shaders tile.
#include "NativePointShadowAtlas.h"

#include <iostream>
#include <stdexcept>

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

struct Device {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    Device()
    {
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                  &device, nullptr, &context),
            "WARP device");
    }

    ComPtr<ID3D11DepthStencilView> depth(UINT width, UINT height, UINT arraySize)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = arraySize;
        desc.Format = DXGI_FORMAT_R16_TYPELESS;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> texture;
        check(device->CreateTexture2D(&desc, nullptr, &texture), "depth texture");
        D3D11_DEPTH_STENCIL_VIEW_DESC view{};
        view.Format = DXGI_FORMAT_D16_UNORM;
        if (arraySize > 1) {
            view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
            view.Texture2DArray.ArraySize = 1;
        } else {
            view.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        }
        ComPtr<ID3D11DepthStencilView> dsv;
        check(device->CreateDepthStencilView(texture.Get(), &view, &dsv), "depth view");
        return dsv;
    }

    void bind(ID3D11DepthStencilView* dsv, float x, float y, float width, float height, bool write = true)
    {
        context->OMSetRenderTargets(0, nullptr, dsv);
        const D3D11_VIEWPORT viewport{x, y, width, height, 0, 1};
        context->RSSetViewports(1, &viewport);
        D3D11_DEPTH_STENCIL_DESC desc{};
        desc.DepthEnable = TRUE;
        desc.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        desc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
        ComPtr<ID3D11DepthStencilState> state;
        check(device->CreateDepthStencilState(&desc, &state), "depth state");
        context->OMSetDepthStencilState(state.Get(), 0);
    }

    bool native()
    {
        ComPtr<ID3D11DepthStencilView> dsv;
        D3D11_VIEWPORT viewport{};
        return dbl::GetNativePointShadowAtlas(context.Get(), dsv, viewport);
    }

    bool open(D3D11_VIEWPORT& viewport) { return dbl::GetOpenPointShadowTile(context.Get(), viewport); }
};

void checkNative(Device& d)
{
    const auto atlas = d.depth(256, 256, 2);
    D3D11_VIEWPORT viewport{};
    d.bind(atlas.Get(), 0, 128, 256, 128);
    require(d.native(), "Native atlas lower half rejected");
    require(!d.open(viewport), "Open check accepted the native array atlas");
    d.bind(atlas.Get(), 0, 0, 256, 128, false);
    require(!d.native(), "Native atlas accepted without depth writes");
}

void checkOpen(Device& d)
{
    const auto atlas = d.depth(1024, 1024, 1);
    D3D11_VIEWPORT viewport{};
    d.bind(atlas.Get(), 256, 384, 256, 128);
    require(d.open(viewport) && viewport.Width == 256 && viewport.Height == 128, "Open omni half rejected");
    require(!d.native(), "Native check accepted an Open tile");
    d.bind(atlas.Get(), 512, 512, 256, 256);
    require(d.open(viewport) && viewport.Width == 256 && viewport.Height == 256, "Open hemisphere tile rejected");
    d.bind(atlas.Get(), 512, 512, 256, 256, false);
    require(!d.open(viewport), "Open tile accepted without depth writes");
    d.bind(atlas.Get(), 0, 0, 256, 200);
    require(!d.open(viewport), "Open check accepted a viewport that isn't a paraboloid");
    d.bind(atlas.Get(), 896, 0, 256, 256);
    require(!d.open(viewport), "Open check accepted a viewport outside the atlas");
    const auto whole = d.depth(512, 512, 1);
    d.bind(whole.Get(), 0, 0, 512, 512);
    require(!d.open(viewport), "Open check accepted a depth texture drawn whole");
}
}

// Open Shaders ships CommunityShaders.dll like Community Shaders Expanded, so
// the light-reach gate reads the shaders: only Open Shaders declares the atlas.
void checkShaderDetection()
{
    const auto root = std::filesystem::temp_directory_path() / "DBLPointShadowAtlasTests";
    std::filesystem::remove_all(root);
    const auto write = [&](const char* folder, const char* text) {
        const auto dir = root / folder / "LightLimitFix";
        std::filesystem::create_directories(dir);
        std::ofstream(dir / "LightLimitFix.hlsli") << text;
        return root / folder;
    };
    const auto open = write("open", "Texture2D<float> ShadowAtlasTex : register(t104);\n");
    const auto expanded = write("expanded", "StructuredBuffer<LightData> lights : register(t50);\n");
    require(dbl::ShadersUseOpenPointShadowAtlas(open), "Open Shaders' atlas declaration must be detected");
    require(!dbl::ShadersUseOpenPointShadowAtlas(expanded), "Shaders without the atlas must keep light reach");
    require(!dbl::ShadersUseOpenPointShadowAtlas(root / "missing"), "Missing shaders must keep light reach");
    std::filesystem::remove_all(root);
}

int main()
{
    try {
        checkShaderDetection();
        Device device;
        checkNative(device);
        checkOpen(device);
        std::cout << "PointShadowAtlasTests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
