#include "LightReach.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {
struct Body { int id; };
struct Light { int id; };

void require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error(message);
}
void check(HRESULT result)
{
    if (FAILED(result))
        throw std::runtime_error("D3D11 call failed");
}
bool approx(float a, float b) { return std::abs(a - b) < 1e-3f; }

void checkReachTable()
{
    std::array<Body, 3> bodies{};
    std::array<Light, 3> lights{};
    LightReachTable<Body, Light, 2> table;
    using Sample = decltype(table)::Sample;

    table.Store(Sample{ &bodies[0], 10, { &lights[0], nullptr, &lights[1], nullptr }, { 1.f, 0.f, 0.f, 0.f } });
    require(approx(*table.Reach(&bodies[0], &lights[0], 12), 1.f), "Lost the hearth's reach");
    require(approx(*table.Reach(&bodies[0], &lights[1], 12), 0.f), "A blocked window light must read as zero reach");
    require(!table.Reach(&bodies[0], &lights[2], 12), "A light on no channel has no reading");
    require(!table.Reach(&bodies[1], &lights[0], 12), "Another bottle has no reading");
    require(!table.Reach(&bodies[0], &lights[0], 10 + decltype(table)::maxAge + 1), "A stale reading must expire");

    // Unseen channels (negative) give no reading.
    table.Store(Sample{ &bodies[0], 11, { &lights[0], nullptr, nullptr, nullptr }, { -1.f, -1.f, -1.f, -1.f } });
    require(!table.Reach(&bodies[0], &lights[0], 12), "An off-screen probe must give no reading");

    // An older readback never replaces a newer one.
    table.Store(Sample{ &bodies[0], 9, { &lights[0], nullptr, nullptr, nullptr }, { .5f, 0.f, 0.f, 0.f } });
    require(!table.Reach(&bodies[0], &lights[0], 12), "An older readback replaced a newer one");

    // Full: the oldest entry makes room.
    table.Store(Sample{ &bodies[1], 20, { &lights[0], nullptr, nullptr, nullptr }, { .25f, 0.f, 0.f, 0.f } });
    table.Store(Sample{ &bodies[2], 21, { &lights[0], nullptr, nullptr, nullptr }, { .75f, 0.f, 0.f, 0.f } });
    require(!table.Reach(&bodies[0], &lights[0], 22), "The oldest bottle should have been replaced");
    require(approx(*table.Reach(&bodies[1], &lights[0], 22), .25f) && approx(*table.Reach(&bodies[2], &lights[0], 22), .75f),
        "Lost a newer bottle when the table was full");

    table.MarkProbed(&bodies[0], 30);
    require(table.ProbedWithin(&bodies[0], 40, 15) && !table.ProbedWithin(&bodies[0], 46, 15), "Probe age is wrong");
    require(!table.ProbedWithin(&bodies[1], 40, 15), "An unprobed bottle counted as probed");
    table.Clear();
    require(!table.Reach(&bodies[1], &lights[0], 22) && !table.ProbedWithin(&bodies[0], 40, 15), "Clear kept a reading");
}

void checkNearestSlots()
{
    std::array<Body, 8> bodies{};
    NearestSlots<Body, 2> slots;
    std::size_t used = 0;
    // Frame 1: two far bottles draw first, then the two near ones. Nothing is
    // reserved yet, so draw order decides.
    auto ask = [&](int i, float distance, std::uint64_t frame) {
        const bool allowed = slots.Allow(&bodies[i], distance, frame, used);
        if (allowed)
            ++used;
        return allowed;
    };
    require(ask(0, 1400, 1) && ask(1, 1300, 1), "The first frame should serve draw order");
    require(!ask(2, 100, 1) && !ask(3, 120, 1), "No slot is left in the first frame");

    // Frame 2: the far bottles draw first again but the near ones keep their slots.
    used = 0;
    require(!ask(0, 1400, 2) && !ask(1, 1300, 2), "A far bottle took a slot kept for a near one");
    require(ask(2, 100, 2) && ask(3, 120, 2), "A near bottle lost its kept slot");

    // Frame 3: a kept bottle out of view this frame leaves its slot only after a frame.
    used = 0;
    require(ask(2, 100, 3), "A near bottle lost its slot");
    require(!ask(0, 1400, 3), "The second kept slot must wait for its bottle this frame");

    // After a gap nothing is reserved.
    used = 0;
    require(ask(0, 1400, 10) && ask(1, 1300, 10), "A skipped frame should drop the reservation");
}

std::string readFile(const char* path)
{
    std::ifstream input(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(input), {} };
}

// The probe compute shader reads the shadow mask around the bottle's base in
// both eyes and returns the largest value per channel, or -1 off screen.
void checkProbeShader()
{
    const auto code = readFile("BottleLightProbeCSVR.cso");
    require(!code.empty(), "Missing BottleLightProbeCSVR.cso");
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context));
    ComPtr<ID3D11ComputeShader> shader;
    check(device->CreateComputeShader(code.data(), code.size(), nullptr, &shader));

    // A double-wide mask: left eye (R=1, B=.5), right eye (G=.25, A=1); the
    // centre pixel of the left eye is dark, as under a bottle.
    constexpr UINT eyeWidth = 32, width = eyeWidth * 2, height = 32;
    std::vector<std::uint32_t> pixels(width * height);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            pixels[y * width + x] = x < eyeWidth ? 0x008000FFu : 0xFF004000u;
    pixels[(height / 2) * width + eyeWidth / 2] = 0;
    D3D11_TEXTURE2D_DESC textureDesc{ width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE };
    D3D11_SUBRESOURCE_DATA initial{ pixels.data(), width * 4 };
    ComPtr<ID3D11Texture2D> mask;
    check(device->CreateTexture2D(&textureDesc, &initial, &mask));
    ComPtr<ID3D11ShaderResourceView> maskView;
    check(device->CreateShaderResourceView(mask.Get(), nullptr, &maskView));

    auto constants = [&](const void* data, UINT bytes) {
        D3D11_BUFFER_DESC desc{ bytes, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
        D3D11_SUBRESOURCE_DATA init{ data };
        ComPtr<ID3D11Buffer> buffer;
        check(device->CreateBuffer(&desc, &init, &buffer));
        return buffer;
    };
    // NativeWorldEyes[2] (row-major 3x4): the bottle 5 units ahead of each eye.
    const float world[2][12]{ { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 5 }, { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 5 } };
    // ViewProjEyes[2] at c16.
    float frame[24][4]{};
    for (int eye = 0; eye < 2; ++eye) {
        float(*m)[4] = &frame[16 + eye * 4];
        m[0][0] = 1.2f;
        m[1][1] = 1.2f;
        m[2][2] = 1.005f;
        m[2][3] = -.1005f;
        m[3][2] = 1;
    }
    auto worldBuffer = constants(world, sizeof(world));
    auto frameBuffer = constants(frame, sizeof(frame));

    D3D11_BUFFER_DESC resultDesc{ 16 * 8, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS };
    ComPtr<ID3D11Buffer> result;
    check(device->CreateBuffer(&resultDesc, nullptr, &result));
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = 8;
    ComPtr<ID3D11UnorderedAccessView> resultView;
    check(device->CreateUnorderedAccessView(result.Get(), &uavDesc, &resultView));
    D3D11_BUFFER_DESC stagingDesc{ 16 * 8, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ };
    ComPtr<ID3D11Buffer> staging;
    check(device->CreateBuffer(&stagingDesc, nullptr, &staging));

    auto probe = [&](float baseZ, UINT slot, bool bindMask = true) {
        struct { float base[4], viewport[4]; UINT slot, pad[3]; } data{ { 0, 0, baseZ, 1 }, { float(width), float(height), 0, 0 }, slot, {} };
        auto probeBuffer = constants(&data, sizeof(data));
        ID3D11Buffer* buffers[]{ worldBuffer.Get() };
        context->CSSetConstantBuffers(2, 1, buffers);
        auto* p = probeBuffer.Get();
        context->CSSetConstantBuffers(6, 1, &p);
        auto* f = frameBuffer.Get();
        context->CSSetConstantBuffers(12, 1, &f);
        auto* view = bindMask ? maskView.Get() : nullptr;
        context->CSSetShaderResources(2, 1, &view);
        auto* uav = resultView.Get();
        context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
        context->CSSetShader(shader.Get(), nullptr, 0);
        context->Dispatch(1, 1, 1);
        context->CopyResource(staging.Get(), result.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        std::array<float, 4> value{};
        std::memcpy(value.data(), static_cast<const float*>(mapped.pData) + slot * 4, sizeof(value));
        context->Unmap(staging.Get(), 0);
        return value;
    };

    const auto visible = probe(0, 3);
    require(approx(visible[0], 1) && approx(visible[1], 64 / 255.f) && approx(visible[2], 128 / 255.f) && approx(visible[3], 1),
        "The probe must take the largest mask value per channel over both eyes, past a dark centre");
    const auto hidden = probe(-10, 5);
    require(hidden[0] < 0 && hidden[1] < 0 && hidden[2] < 0 && hidden[3] < 0, "A bottle behind the camera must read as unseen");
    // Under Open Shaders no mask is bound; a visible bottle must then read as
    // unseen, so the caustic keeps every shadowed light.
    const auto unbound = probe(0, 6, false);
    require(unbound[0] < 0 && unbound[1] < 0 && unbound[2] < 0 && unbound[3] < 0, "Without a bound mask the probe must read as unseen");
}
}

int main()
try {
    checkReachTable();
    checkNearestSlots();
    checkProbeShader();
    std::cout << "PASS: light reach readings, nearest caustic slots and the mask probe shader\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
