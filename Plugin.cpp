#include <SKSE/SKSE.h>
#include <RE/Skyrim.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <MinHook.h>
#include <intrin.h>
#include <spdlog/sinks/base_sink.h>
#include <spdlog/sinks/basic_file_sink.h>
#include "Simulation.h"
#include "BubbleMotion.h"
#include "TranslationMotion.h"
#include "SimulationSchedule.h"
#include "LiquidPose.h"
#include "BubbleBudgetRuntime.h"
#include "PerformanceUI.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <initializer_list>
#include <optional>
#include <span>
#include "DistanceTuning.h"
#include "FillHeightTuning.h"
#include "ProfileLookup.h"
#include "LayeredProfiles.h"
#include "CavityShapeSimplify.h"
#include "TmdReflectionReplay.h"
#include "NativeConstantSlice.h"
#include "ShaderCompatibility.h"
#include "ReplayLightBuffers.h"
#include "NativePointShadowAtlas.h"
#include "OMTargetsGuard.h"
#include "TmdShellCoverage.h"
#include "ProjectionLightChecks.h"
#include "LightReach.h"
#include "VRAtlasLights.h"
#include "VRInventoryModels.h"
#include "ShaderBridgeAPI.h"
#include "SoftParticleReplay.h"
#include "RefractionViewport.h"
#include "CompatibilityPolicy.h"
#include <atomic>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <cctype>

namespace {
using Microsoft::WRL::ComPtr;
// The index count of a shape's whole mesh. Skyrim VR: BSTriShape's triangle
// count reads 0 at CommonLib's VR offset, so it comes from the shape's own
// 16-bit index buffer instead.
UINT TriShapeIndexCount(const RE::BSTriShape& shape){
#ifdef DBL_SKYRIM_VR
    const auto* mesh=shape.GetGeometryRuntimeData().rendererData;
    if(!mesh||!mesh->indexBuffer)return 0;
    D3D11_BUFFER_DESC desc{};
    reinterpret_cast<ID3D11Buffer*>(mesh->indexBuffer)->GetDesc(&desc);
    return desc.ByteWidth/sizeof(std::uint16_t);
#else
    return 3u*shape.GetTrishapeRuntimeData().triangleCount;
#endif
}
#include "LiquidTextureAnimation.h"
#include "LiquidTextureSlosh.h"
using nuka::Vec; using nuka::V4;
const std::filesystem::path root=L"Data/SKSE/Plugins/DynamicBottleLiquidsSE";
std::array<HMODULE,4> LoadedShaderFrameworks(){
    return {GetModuleHandleW(L"CommunityShaders.dll"),GetModuleHandleW(L"BottledShaders.dll"),
        GetModuleHandleW(L"BottledShader.dll"),GetModuleHandleW(L"OpenShaders.dll")};
}
#ifdef DBL_SKYRIM_VR
// Under ENB's d3d11 wrapper, the see-through glass shadow shows up as a
// misplaced copy of the glass in each eye, although every input of the mask
// (depth, camera, receiver constants, target) checks out. Keep it off there.
bool vrGlassShadowsOffForENB=false;
#endif
#include "VisualValues.h"
bool legacyConflictDetected=false;
bool legacyConflictNotified=false;
dbl::RuntimeCompatibilityPolicy runtimeCompat;
dbl::ActiveBottleBudget activeBottleBudget;
std::atomic<DWORD> renderThreadId{0};
bool IsRenderThread() noexcept {
    const DWORD owner=renderThreadId.load(std::memory_order_relaxed);
    return !owner||::GetCurrentThreadId()==owner;
}
struct Profile { VisualValues visual; float designedFill=0;double designedHeight=0; nuka::Settings settings; V4 color; UINT indices; nuka::Constants distant{};
    float glassOpacity=.40f,nativeFrontGlassOpacity=0,liquidAlphaOverride=0,liquidPointLightScattering=1,liquidInteriorPointLightScattering=1;
    bool shieldWetParticles=false,liquidOnly=false,nativeGlassPrototype=false,nativeLiquidDepth=false;
    bool LiquidOpaque() const {return liquidAlphaOverride==1.f;}
    bool DirectNativeLiquid() const {return nativeGlassPrototype&&LiquidOpaque();}
    bool authoredGlass=false;
    bool nativeLiquidGlow=false; bool colorlessGlass=false,neutralGlassTint=false,clearGlassDiffuse=false; int refractionMip=0; float liquidTexture=0; bool liquidNativeUV=false,liquidTextureTint=false,liquidTextureUnmirrored=false; V4 emissionColor{}; float liquidEmission=0,glassRefractionScale=1; bool independentLiquidAnimation=false,bulkLiquidTexture=false; std::array<double,2> liquidScrollRate{}; V4 liquidTextureRect{0,0,1,1}; V4 rusticMapping{}; };
std::unordered_map<std::string,Profile,ProfileNameHash,std::equal_to<>> profiles;
struct Instance { LiquidTextureSlosh textureSlosh; LiquidTextureAnimation liquidScroll; RE::NiPointer<RE::BSGeometry> owner; nuka::Motion motion; BubbleMotion emission; TranslationMotion translation; Vec position{}; double time{}; uint64_t frame=~0ull,nativeGlassFrame=~0ull; nuka::Constants constants; bool distant=false; SimulationSchedule schedule; LiquidPose previous{}; Vec observedUp{},observedRight{};
    uint64_t inventoryGlassFrame=~0ull,nativeGlassInventoryFrame=~0ull,nativeGlassAuxFrame=~0ull;
    const void* nativeGlassAuxTarget=nullptr;
    nuka::BubbleBudgetRequest bubbleRequest;
    nuka::BubbleLimits bubbleQuota{0,0,0};uint64_t bubbleSeen=~0ull;
    uint64_t projectionSeen=~0ull;float projectionDistance{};
    const RE::BSLight* projectionLight{};uint64_t projectionLightFrame=~0ull;
    Instance(){motion.bubbleLimits={0,0,0};}
    const Profile* restingProfile=nullptr;Vec restingUp{};V4 restingPlane{};
    float restingFill=-1,restingViscosity=-1;
    double lastActiveUnpaused=0.0;
    LiquidPose lastPose;bool hasPose=false,suspended=false;
};
// Shared seam for the fading and fully distant liquid pose.
V4 RestingPlane(Instance& instance,const Profile& p,Vec up){
    bool rebuilt=false;
    // Caller supplies the same normalized local gravity used by live simulation.
    // A fill/viscosity edit invalidates instances; the shared profile geometry remains fixed.
    // Cache local gravity, not camera position or the last animated wave crest.
    if(instance.restingProfile!=&p||instance.restingFill!=p.settings.fill||instance.restingViscosity!=p.settings.viscosity||
        up.x!=instance.restingUp.x||up.y!=instance.restingUp.y||up.z!=instance.restingUp.z){
        nuka::Motion settled{};settled.lastUp=up;
        instance.restingPlane=nuka::Simulate(p.settings,settled,{},up,0,false).plane;
        instance.restingProfile=&p;instance.restingFill=p.settings.fill;instance.restingViscosity=p.settings.viscosity;instance.restingUp=up;
        rebuilt=true;
    }
    dblui::RecordRestingPose(!rebuilt);
    return instance.restingPlane;
}
std::unordered_map<RE::BSGeometry*,Instance> instances;
// Previous-frame visibility gives all bottles a fair request before allocation,
// independent of draw order. New bottles start at zero until the next frame.
void AllocateBubbleQuotas(uint64_t currentFrame){
    static std::vector<nuka::BubbleBudgetRequest> requests;requests.clear();requests.reserve(instances.size());
    for(auto& [geometry,i]:instances){
        i.bubbleQuota={0,0,0};
        if(currentFrame>0&&i.bubbleSeen==currentFrame-1){auto r=i.bubbleRequest;r.destination=&i.bubbleQuota;requests.push_back(r);}
    }
    nuka::AllocateSceneBubbles(requests);
    for(auto& [geometry,i]:instances){
        nuka::ApplyBubbleLimits(i.motion,i.bubbleQuota);
        LimitCachedBubbles(i.constants,i.bubbleQuota);
    }
}
DistanceTuning distanceTuning;
uint64_t frame=0;
#ifdef DBL_SKYRIM_VR
constexpr bool vrStereo=true;  // Skyrim VR instanced stereo build
#else
constexpr bool vrStereo=false;
#endif
// VR trace budget: scales each bottle's projected size before the 24-96 step
// choice. 0 keeps the fixed 96 steps of the direct path (1.0.0.0 behaviour).
// In-game A/B (VR timing build, 22-28 bottles): x1.00 saved about 10% of DBL's
// draw time with no visible change; lower scales gave no further measurable gain.
float vrTraceBudget=1.f;
uint64_t unpausedFrame=0;
double unpausedClock=0.0;
double lastPresentWallTime=0.0;
std::atomic<uint64_t> requestedSceneResetEpoch{0};
std::atomic<uint64_t> appliedGlobalResetEpoch{0};
std::mutex sceneResetMutex;
thread_local uint64_t appliedThreadResetEpoch=0;
thread_local RE::BSRenderPass* active=nullptr;
thread_local Profile* profile=nullptr;
using GeometryFn=void(*)(RE::BSShader*,RE::BSRenderPass*,uint32_t);
GeometryFn oldSetup{},oldRestore{};
GeometryFn oldUtilitySetup{},oldUtilityRestore{};
thread_local const RE::BSRenderPass* utilityPass=nullptr;
#ifdef DBL_SKYRIM_VR
thread_local bool observeSharedAtlas=false;
#endif
using DrawFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,INT);
struct IndexedDrawHook {
    void* target{};
    DrawFn original{};
};
std::array<IndexedDrawHook,4> indexedDrawHooks;
thread_local DrawFn indexedDrawOriginal=nullptr;
void STDMETHODCALLTYPE oldDraw(ID3D11DeviceContext*,UINT,UINT,INT);
void STDMETHODCALLTYPE PassThroughDraw(ID3D11DeviceContext*,UINT,UINT,INT);
TmdReflectionReplay tmdReflections([](ID3D11DeviceContext* ctx,ID3D11CommandList* commands){
    dblui::GPUCost timing(ctx,dblui::GPUStage::TmdReflectionReplay);
    ctx->ExecuteCommandList(commands,TRUE);
});
thread_local RE::BSGeometry* tmdReflectionBody=nullptr;
thread_local const RE::BSLight* tmdReflectionPoint=nullptr;
using PresentFn=HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*,UINT,UINT);
PresentFn oldPresent{};
using ResizeBuffersFn=HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*,UINT,UINT,UINT,DXGI_FORMAT,UINT);
ResizeBuffersFn oldResizeBuffers{};
IDXGISwapChain* hookedSwapChain=nullptr;
ComPtr<ID3D11VertexShader> vs;
ComPtr<ID3D11PixelShader> ps,directLiquidPS,directLiquidOnlyCSPS,directLiquidOnlyOpenPS,directLiquidOnlyVanillaPS,nativeDepthPS,shellOpticsPS,shellCoveragePS;
ComPtr<ID3D11Buffer> shellOpticsBuffer;
thread_local float shellBend=0; thread_local int shellMip=0; thread_local float shellNormalScale=1.f;

ComPtr<ID3D11InputLayout> layout;
ComPtr<ID3D11Buffer> buffer;
struct BottleConstantArena {
    static constexpr UINT stride=((4480+255)/256)*256;
    static constexpr UINT slots=64;
    static constexpr UINT constantsPerSlot=stride/16;
    ComPtr<ID3D11Buffer> ring;
    uint64_t arenaFrame=~0ull;
    UINT nextSlot=0;
    bool supported=false;

    void initialize(ID3D11Device* device){
        D3D11_FEATURE_DATA_D3D11_OPTIONS opts{};
        supported=SUCCEEDED(device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,&opts,sizeof(opts)))&&
            opts.ConstantBufferOffsetting&&opts.MapNoOverwriteOnDynamicConstantBuffer;
        if(!supported)return;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth=stride*slots;
        bd.Usage=D3D11_USAGE_DYNAMIC;
        bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
        if(FAILED(device->CreateBuffer(&bd,nullptr,&ring)))supported=false;
    }
    bool write(ID3D11DeviceContext* ctx,ID3D11DeviceContext1* extended,uint64_t currentFrame,const void* data,size_t bytes,
               ID3D11Buffer*& outBuffer,UINT& outFirst,UINT& outCount){
        if(!supported||!ring||!extended||!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
        const bool discard=(arenaFrame!=currentFrame||nextSlot>=slots);
        if(discard){arenaFrame=currentFrame;nextSlot=0;}
        D3D11_MAPPED_SUBRESOURCE map{};
        if(FAILED(ctx->Map(ring.Get(),0,discard?D3D11_MAP_WRITE_DISCARD:D3D11_MAP_WRITE_NO_OVERWRITE,0,&map)))return false;
        std::memcpy(static_cast<uint8_t*>(map.pData)+size_t(nextSlot)*stride,data,bytes);
        ctx->Unmap(ring.Get(),0);
        outBuffer=ring.Get();
        outFirst=nextSlot*constantsPerSlot;
        outCount=constantsPerSlot;
        ++nextSlot;
        return true;
    }
} bottleArena;
ComPtr<ID3D11DeviceContext> cachedImmediateCtx;
ComPtr<ID3D11DeviceContext1> cachedImmediateCtx1;
ID3D11DeviceContext1* ExtendedContext(ID3D11DeviceContext* ctx){
    if(cachedImmediateCtx.Get()!=ctx){
        cachedImmediateCtx=ctx;
        dbl::native_d3d11::QueryExtendedContext(ctx,cachedImmediateCtx1.ReleaseAndGetAddressOf());
    }
    return cachedImmediateCtx1.Get();
}
ComPtr<ID3D11BlendState> blend;
ComPtr<ID3D11DepthStencilState> depth,liquidDepthWrite;

ComPtr<ID3D11RasterizerState> raster,rasterCullBackCW,rasterCullBackCCW,rasterCullFrontCW,rasterCullFrontCCW;
ID3D11RasterizerState* SelectBottleRasterState(ID3D11DeviceContext* ctx,bool cameraOutsideShell){
    if(!cameraOutsideShell||!ctx||!rasterCullBackCW)return raster.Get();
    ComPtr<ID3D11RasterizerState> nativeRS;
    ctx->RSGetState(&nativeRS);
    if(!nativeRS)return rasterCullBackCW.Get();
    static thread_local uint64_t cachedFrame=~0ull;
    static thread_local ID3D11RasterizerState* cachedPtr=nullptr;
    static thread_local D3D11_CULL_MODE cachedCull=D3D11_CULL_NONE;
    static thread_local BOOL cachedCCW=FALSE;
    if(cachedFrame!=frame||cachedPtr!=nativeRS.Get()){
        D3D11_RASTERIZER_DESC desc{};
        nativeRS->GetDesc(&desc);
        cachedFrame=frame;
        cachedPtr=nativeRS.Get();
        cachedCull=desc.CullMode;
        cachedCCW=desc.FrontCounterClockwise;
    }
    if(cachedCull==D3D11_CULL_BACK)return cachedCCW?rasterCullBackCCW.Get():rasterCullBackCW.Get();
    if(cachedCull==D3D11_CULL_FRONT)return cachedCCW?rasterCullFrontCCW.Get():rasterCullFrontCW.Get();
    return raster.Get();
}
struct alignas(16) GPU { V4 eye,plane,wave,detail,color,glass; V4 rings[16]; V4 bounds,refraction,viewport; V4 bubbleInfo,bubbles[64]; V4 wetInfo,wetFilm[64]; V4 cavityPlanes[16]; V4 surfaceBubbles[64]; V4 surfacePop[16]; V4 tunedModes[3],tunedInfo; V4 rippleWeights{1,0,.4535961214f,.8912073601f}; V4 effectWeights[5]{{1,1,1,1},{1,1,1,1},{1,1,1,1},{1,1,1,1},{1,1,1,1}}; V4 appearance{.40f,0,0,0}; V4 viscousSurface{}; V4 authoredSpec{1,1,1,80}; V4 liquidMaterial{}; V4 liquidTextureRect{0,0,1,1}; V4 liquidAnimation{0,0,1,1}; V4 liquidEffects{}; V4 liquidIndependentAnimation{0,0,1,1}; V4 liquidTexturePlane{0,0,1,0}; V4 fittingPosition{},fittingColor{},fittingRows[3]{},emissionColor{},traceSettings{},visualLight{},visualSurface{},rusticMapping{}; };
static_assert(sizeof(GPU)==4480);
#ifdef DBL_SKYRIM_VR
// Under ENB in VR, a dynamic constant buffer rewritten between draws in the
// same frame keeps only its first contents, so every bottle after the first
// drew with the first bottle's constants. Give each bottle draw in a frame
// its own buffer. The pool grows to the most bottle draws seen in one frame.
struct BottleConstantPool {
    std::vector<ComPtr<ID3D11Buffer>> buffers;
    uint64_t poolFrame=~0ull;
    size_t used=0;
    static constexpr size_t limit=256;
    ID3D11Buffer* Next(ID3D11DeviceContext* ctx,uint64_t currentFrame,ID3D11Buffer* fallback){
        if(poolFrame!=currentFrame){poolFrame=currentFrame;used=0;}
        if(used==buffers.size()){
            if(buffers.size()>=limit){
                static bool reported=false;
                if(!reported){reported=true;SKSE::log::warn("[DBL-VR] More than {} bottle draws in one frame; later bottles share a constant buffer",limit);}
                return buffers[used++%limit].Get();
            }
            ComPtr<ID3D11Device> device;ctx->GetDevice(&device);
            D3D11_BUFFER_DESC bd{};bd.ByteWidth=sizeof(GPU);bd.Usage=D3D11_USAGE_DYNAMIC;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            ComPtr<ID3D11Buffer> created;
            if(!device||FAILED(device->CreateBuffer(&bd,nullptr,&created)))return fallback;
            buffers.push_back(created);
        }
        return buffers[used++].Get();
    }
} bottleConstantPool;
#endif
void rippleGPU(GPU& g,double seconds,float viscosity=0){
    constexpr double tau=6.283185307179586;
    const auto response=nuka::Viscosity(viscosity);
    // Fine reflection texture has its own clock and slopes. Scale both here;
    // broad-wave energy alone saturates and leaves thick liquids looking noisy.
    double phase=seconds*3*tau*response.flow;
    g.rippleWeights={float(std::cos(std::remainder(phase,tau))),float(std::sin(std::remainder(phase,tau))),float(std::cos(std::remainder(phase*1.37+1.1,tau))),float(std::sin(std::remainder(phase*1.37+1.1,tau)))};
    g.rippleWeights.x*=response.ripple;g.rippleWeights.y*=response.ripple;
    g.rippleWeights.z*=response.ripple;g.rippleWeights.w*=response.ripple;
}
void tuningGPU(GPU& g,const nuka::Constants& c){std::copy_n(c.tunedModes,3,g.tunedModes);g.tunedInfo=c.tunedInfo;}
void surfaceGPU(GPU& gpu,const nuka::Constants& c){
    gpu.bubbleInfo.y=float(std::min(c.surfaceCount,64));std::copy_n(c.surfacePop,16,gpu.surfacePop);
    std::copy_n(c.bubbles+c.shakingCount,int(gpu.bubbleInfo.y),gpu.surfaceBubbles);
}
uint64_t bubbleBudgetFrame=~0ull;
const RE::NiAVObject* grabbedBottleRoot=nullptr;
float bubblePixelScale=1024;
void BeginBubbleFrame(ID3D11DeviceContext* ctx){
    if(bubbleBudgetFrame==frame)return;bubbleBudgetFrame=frame;AllocateBubbleQuotas(frame);
    grabbedBottleRoot=nullptr;if(auto* player=RE::PlayerCharacter::GetSingleton())if(auto grabbed=player->GetGrabbedRef())grabbedBottleRoot=grabbed->Get3D();
    UINT count=1;D3D11_VIEWPORT viewport{};ctx->RSGetViewports(&count,&viewport);
    float fov=75;if(auto* camera=RE::PlayerCamera::GetSingleton())if(float worldFOV=camera->GetRuntimeData().worldFOV;std::isfinite(worldFOV)&&worldFOV>1&&worldFOV<179)fov=worldFOV;
    // VR draws both eyes side by side in one viewport; each eye gets half the width.
    bubblePixelScale=count==1?viewport.Width*(vrStereo?.5f:1.f)/(2*std::tan(fov*.00872664626f)):1024;
    if(!dblui::Extensive())return;
    static double nextReport=0;auto seconds=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if(seconds>=nextReport){nextReport=seconds+5;unsigned reserved=0,live=0,packed=0;
        for(auto& [g,i]:instances){reserved+=i.bubbleQuota.Total();live+=unsigned(i.motion.shaking.size()+i.motion.surfaceBubbles.size()+i.motion.bubbles.size());packed+=unsigned(i.constants.bubbleCount);}
        SKSE::log::info("[DBL-bubble-budget] maximum=1280 reserved={} retained={} cached={} tracked={}",reserved,live,packed,instances.size());
    }
}
bool InBottleTree(const RE::NiAVObject* object,const RE::NiAVObject* root){
    if(!root)return false;
    for(unsigned depth=0;object&&depth<128;object=object->parent,++depth)if(object==root)return true;
    return false;
}
bool GrabbedBottle(const RE::NiAVObject* object){return InBottleTree(object,grabbedBottleRoot);}

void check(HRESULT hr) { if(FAILED(hr)) throw std::runtime_error(std::format("D3D HRESULT {:08X}",uint32_t(hr))); }
#ifdef DBL_SKYRIM_VR
// Name the file when a shader can't be read; a bare HRESULT doesn't say which
// of DBL's files is missing from the installation.
inline HRESULT ReadShaderFile(LPCWSTR path,ID3DBlob** blob){
    const HRESULT hr=::D3DReadFileToBlob(path,blob);
    if(FAILED(hr))SKSE::log::error("Can't read shader file {} (HRESULT {:08X}); reinstall DBL and DBL VR",
        std::filesystem::path(path).string(),uint32_t(hr));
    return hr;
}
#define D3DReadFileToBlob ReadShaderFile
#endif
#include "RippleTexture.h"
RippleTexture rippleTexture;
#include "RefractionCamera.inc"
#include "SceneViewport.inc"
#include "SharedBlur.inc"
#include "Refraction.inc"
ComPtr<ID3DBlob> LoadPrecompiledShader(const wchar_t* name){
    const auto file=root/name;
    ComPtr<ID3DBlob> code;
    if(FAILED(D3DReadFileToBlob(file.c_str(),&code)))
        throw std::runtime_error("Missing precompiled DBL shader: "+dblconfig::PathToUtf8(file));
    return code;
}
#include "OpticalBuffers.inc"
#include "BottleProjection.inc"
#include "NativeOpaqueShadow.inc"
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
Vec localDirection(const RE::NiTransform& t,Vec p) {
    auto& r=t.rotate.entry;
    return {r[0][0]*p.x+r[1][0]*p.y+r[2][0]*p.z,r[0][1]*p.x+r[1][1]*p.y+r[2][1]*p.z,r[0][2]*p.x+r[1][2]*p.y+r[2][2]*p.z};
}

#include "LateOptics.inc"
bool MeadSurfaceProfile(std::string_view name){
    if(name=="DBL_SSE_nf_1e15df143487ebfe_0_v100_vis2"||
       name=="DBL_SSE_nf_451de57115aaac8d_0_vis2")return true;
    if(name.starts_with("DBL_SSE_XMead_"))
        return name!="DBL_SSE_XMead_Ale"&&name!="DBL_SSE_XMead_Argonian";
    if(name.starts_with("DBL_SSE_MakeWineExtra_"))return name.find("Mead")!=name.npos;
    return (name.starts_with("DBL_SSE_MedievalSpirits_")||name.starts_with("DBL_SSE_VergisOpenBar_"))&&
        (name.ends_with("mead01")||name.ends_with("meadblackbriar")||
         name.ends_with("meadhonningbrew01")||name.ends_with("blackbriarprivatereserve"));
}
void loadProfiles(const std::filesystem::path& path=root/"profiles.json",bool previewTuning=true) {
    const auto documents=dblconfig::ReadProfiles(path,true);const auto& j=documents.values;
    for(const auto& warning:documents.warnings)SKSE::log::warn("[DBL-config] Skipping invalid profile layer: {}",warning);
    decltype(profiles) loaded;
    size_t collapsedCircles=0,collapsedEllipses=0;
    for(auto& item:j) {
        const auto name=item.at("name").get<std::string>();
        try{
        Profile p{};p.refractionMip=std::clamp(item.value("refraction_mip",item.value("downsample_refraction",false)?2:0),0,4); auto& s=p.settings;s.previewTuning=previewTuning;
        s.base.viscousSurface.w=name.starts_with("DBL_SSE_Skyking_")?.5f:0.f;
        s.viscosity=item.value("viscosity",0.f);
        if(!std::isfinite(s.viscosity)||s.viscosity<0||s.viscosity>100)throw std::runtime_error("Invalid viscosity");
        s.fill=item.at("fill"); p.designedFill=s.fill; s.frequency=1.6f; s.damping=.24f; s.gain=1.2f; s.maxTilt=.4f;
        s.waveAmplitude=.28f; s.waveFrequency=.65f; s.settle=.7f; s.shakingBubbles=1; s.base.wetTuning.w=1.2f;
        s.foamStrength=1;s.intensity=1;s.surfaceLifetimeJitter=1.f;
        s.surfaceLifetime=MeadSurfaceProfile(name)?7.f:2.f;
        const auto& rings=item.at("rings");
        if(!rings.is_array()||rings.size()<2||rings.size()>16)throw std::runtime_error("Invalid rings");
        s.base.ringCount=int(rings.size());
        for(int i=0;i<s.base.ringCount;i++){
            const auto& ring=rings.at(i);
            s.base.rings[i]={ring.at(0),ring.at(1),0,0};
        }
        // Binary profile lookup requires strictly ascending finite ring heights.
        for(int i=0;i<s.base.ringCount;++i)if(!std::isfinite(s.base.rings[i].x)||!std::isfinite(s.base.rings[i].y)||s.base.rings[i].y<0||(i&&s.base.rings[i].x<=s.base.rings[i-1].x))
            throw std::runtime_error("Invalid cavity profile: rings must be finite, nonnegative and strictly height-sorted");
        // Fallout uses ring zero z as the cavity radius for bubble size limits.
        for(int i=0;i<s.base.ringCount;++i)s.base.rings[0].z=std::max(s.base.rings[0].z,s.base.rings[i].y);
        if(item.contains("cavity_shape")){
            const auto& shape=item.at("cavity_shape");const auto& planes=shape.at("planes");
            if(!planes.is_array()||planes.size()<3||planes.size()>16)throw std::runtime_error("Invalid cavity polygon");
            for(size_t i=0;i<planes.size();++i){
                const auto& plane=planes.at(i);
                const float px=plane.at(0),py=plane.at(1);
                if(!std::isfinite(px)||!std::isfinite(py))throw std::runtime_error("Invalid cavity plane");
                s.base.cavityPlanes[i]={px,py,0,0};
            }
            const float radiusScale=shape.at("radius_scale");
            if(!std::isfinite(radiusScale)||radiusScale<=0)throw std::runtime_error("Invalid cavity radius scale");
            s.base.cavityPlanes[0].z=radiusScale;s.base.cavityPlanes[0].w=float(planes.size());
            const auto simplified=dblconfig::SimplifyCavityShape(s.base);
            if(simplified==dblconfig::SimplifiedCavityKind::Circle)++collapsedCircles;
            else if(simplified==dblconfig::SimplifiedCavityKind::Ellipse)++collapsedEllipses;
        }
        // Roughly one primary crest/trough across the body, with proportional height.
        s.waveAmplitude=.09f*s.base.rings[0].z;s.surfaceImpactBoost=.6f;s.mediumWaveAmplitude=.055f*s.base.rings[0].z;
        s.waveFrequency=2.6f/std::max(s.base.rings[0].z,.1f);
        nuka::MakeSamples(s);
        if(previewTuning){nuka::BuildCavityEdges(s);s.maxTilt=.5f;}
        // First-pass size response: linear dimension scales with volume^(1/3),
        // and the time scale with its square root. This is tuning, not a mass solver.
        double volume=0;for(const auto& sample:s.samples)volume+=sample.w;
        float responseScale=std::clamp(float(std::pow(std::max(volume*s.fill,1.0)/200.0,1.0/6.0)),.8f,1.6f);
        s.frequency=1.25f/responseScale;s.damping=.11f;
        s.broadWaveDecay=2.0f*responseScale;s.waveTimeScale=.85f/responseScale;
        const auto& color=item.at("color");
        p.color={color.at(0),color.at(1),color.at(2),item.value("extinction",.32f)}; p.indices=item.at("indices");
        if(!std::isfinite(p.color.x)||!std::isfinite(p.color.y)||!std::isfinite(p.color.z)||p.color.x<0||p.color.y<0||p.color.z<0)
            throw std::runtime_error("Invalid liquid color");
        p.glassOpacity=item.value("glass_opacity",.40f);p.liquidOnly=item.value("liquid_only",false);
        p.nativeGlassPrototype=item.value("native_glass_prototype",false);
        p.nativeLiquidDepth=item.value("native_liquid_depth",false);
        p.authoredGlass=item.value("authored_glass",false);
        if(p.authoredGlass&&!p.nativeGlassPrototype)throw std::runtime_error("Authored glass requires native glass");
        p.shieldWetParticles=p.nativeGlassPrototype&&!p.authoredGlass&&name.starts_with("DBL_SSE_TMDWinery_");
        if(p.nativeGlassPrototype&&!p.liquidOnly)throw std::runtime_error("Native glass requires liquid-only rendering");
        p.colorlessGlass=item.value("colorless_glass",false);
        p.neutralGlassTint=item.value("neutral_glass_tint",false);
        p.clearGlassDiffuse=item.value("clear_glass_diffuse",false);
        p.liquidTexture=item.value("liquid_texture_strength",0.f);
        p.nativeLiquidGlow=item.value("native_liquid_glow",false);
        p.liquidNativeUV=item.value("liquid_texture_native_uv",false);
        p.bulkLiquidTexture=item.value("liquid_texture_bulk_slosh",false);
        if(item.contains("liquid_texture_scroll_rate")){
            const auto& rate=item.at("liquid_texture_scroll_rate");
            if(!rate.is_array()||rate.size()!=2)throw std::runtime_error("Liquid scroll rate requires two numbers");
            p.liquidScrollRate={rate[0].get<double>(),rate[1].get<double>()};
            if(!p.liquidNativeUV||!std::isfinite(p.liquidScrollRate[0])||!std::isfinite(p.liquidScrollRate[1]))throw std::runtime_error("Independent liquid scroll requires native UV and finite rates");
            p.independentLiquidAnimation=true;
        }
        p.liquidTextureTint=item.value("liquid_texture_tint",false);
        p.liquidTextureUnmirrored=item.value("liquid_texture_unmirrored",false);
        if(item.contains("liquid_emission_color")){
            auto rgb=item.at("liquid_emission_color").get<std::array<float,3>>();
            for(float v:rgb)if(!std::isfinite(v)||v<0)throw std::runtime_error("Invalid liquid emission color");
            p.emissionColor={rgb[0],rgb[1],rgb[2],1};
        }
        p.liquidEmission=item.value("liquid_emission",0.f);
        p.liquidPointLightScattering=item.value("liquid_point_light_scattering",1.f);
        p.liquidInteriorPointLightScattering=item.value("liquid_interior_point_light_scattering",p.liquidPointLightScattering);
        p.glassRefractionScale=p.shieldWetParticles?0.f:item.value("glass_refraction_scale",1.f);
        p.visual.normalRefraction=item.value("normal_refraction",1.f);
        if(!std::isfinite(p.glassRefractionScale)||p.glassRefractionScale<0||p.glassRefractionScale>8)throw std::runtime_error("Glass refraction scale must be in [0,8]");
        if(!std::isfinite(p.visual.normalRefraction)||p.visual.normalRefraction<0||p.visual.normalRefraction>4)throw std::runtime_error("Normal refraction must be in [0,4]");
        if(!std::isfinite(p.liquidEmission)||p.liquidEmission<0||p.liquidEmission>4)throw std::runtime_error("Liquid emission must be in [0,4]");
        if(!std::isfinite(p.liquidPointLightScattering)||p.liquidPointLightScattering<0||p.liquidPointLightScattering>1)throw std::runtime_error("Liquid point-light scattering must be in [0,1]");
        if(!std::isfinite(p.liquidInteriorPointLightScattering)||p.liquidInteriorPointLightScattering<0||p.liquidInteriorPointLightScattering>1)throw std::runtime_error("Interior liquid point-light scattering must be in [0,1]");
        if(p.liquidNativeUV&&p.liquidTexture<=0)throw std::runtime_error("Native liquid animation requires textured liquid");
        if(!std::isfinite(p.liquidTexture)||p.liquidTexture<0||p.liquidTexture>1||(p.liquidTexture>0&&!p.colorlessGlass))throw std::runtime_error("Liquid texture requires colorless glass and strength in [0,1]");
        if(item.contains("liquid_texture_rect")){
            const auto& r=item.at("liquid_texture_rect");if(!r.is_array()||r.size()!=4)throw std::runtime_error("Liquid texture rectangle requires four values");
            p.liquidTextureRect={r[0],r[1],r[2],r[3]};const auto& t=p.liquidTextureRect;
            if(!std::isfinite(t.x)||!std::isfinite(t.y)||!std::isfinite(t.z)||!std::isfinite(t.w)||t.x<0||t.y<0||t.z>1||t.w>1||t.z<=t.x||t.w<=t.y)throw std::runtime_error("Invalid liquid texture rectangle");
        }
        if(p.nativeLiquidGlow&&name.starts_with("DBL_SSE_Rustic_")&&item.contains("rustic_liquid_uv_bounds")){
            const auto uv=item.at("rustic_liquid_uv_bounds").get<std::array<float,6>>();
            if(!std::all_of(uv.begin(),uv.end(),[](float n){return std::isfinite(n);})||
               uv[2]<=uv[0]||uv[3]<=uv[1]||uv[5]<=uv[4])throw std::runtime_error("Invalid RUSTIC liquid UV bounds");
            p.liquidTextureRect={uv[0],uv[1],uv[2],uv[3]};
            p.rusticMapping={uv[4],uv[5],1,0};
        }
        p.nativeFrontGlassOpacity=item.value("native_front_glass_opacity",0.f);
        if(!std::isfinite(p.nativeFrontGlassOpacity)||p.nativeFrontGlassOpacity<0||p.nativeFrontGlassOpacity>1||
           (p.nativeFrontGlassOpacity>0&&!p.nativeGlassPrototype))
            throw std::runtime_error("Native front-glass opacity requires native glass and a value in [0,1]");
        // Keep implicit coverage for legacy translucent profiles unless the
        // family or the profile explicitly defines fixed liquid coverage.
        const bool fixedNativeCoverage=p.nativeGlassPrototype&&
            (p.authoredGlass||p.shieldWetParticles||name.starts_with("DBL_SSE_HPP_"));
        const auto coverage=dblconfig::ReadLiquidCoverage(item,fixedNativeCoverage);
        p.liquidAlphaOverride=coverage.alphaOverride;
        p.visual.surface.w=coverage.explicitCoverage?1.f:0.f;
        s.shakingBubbles=item.value("agitation",1.f);s.foamStrength=s.shakingBubbles;
        if(item.contains("carbonation")){
            float rate=item.at("carbonation").get<float>();
            if(!std::isfinite(rate)||rate<0||rate>8)throw std::runtime_error("Invalid carbonation rate");
            s.baseline=rate;s.movement=rate*.5f;
            s.radiusMin=s.radiusMax=nuka::CarbonationRadius(s.viscosity);s.rise=2.f;
        }
        if(!std::isfinite(p.color.w)||p.color.w<0||!std::isfinite(p.glassOpacity)||p.glassOpacity<0||p.glassOpacity>1||
           !std::isfinite(s.shakingBubbles)||s.shakingBubbles<0||s.shakingBubbles>1||!std::isfinite(s.fill)||s.fill<=0||s.fill>1)
            throw std::runtime_error("Invalid bottle appearance");
        p.designedHeight=FillHeightTuning::Height(s.base,p.designedFill);
        loaded.emplace(name,std::move(p));
        }catch(const std::exception& e){
            const auto& sourcePath=documents.source.at(name);
            if(sourcePath!=path&&name!="DBL_SSE_wine"){
                SKSE::log::warn("[DBL-config] Skipping incomplete or invalid layer profile [{}] from {}: {}",
                    name,dblconfig::PathToUtf8(sourcePath),e.what());
                continue;
            }
            throw std::runtime_error(dblconfig::PathToUtf8(sourcePath)+" ["+name+"]: "+e.what());
        }
    }
    if(previewTuning){auto wine=loaded.find("DBL_SSE_wine");if(wine==loaded.end())throw std::runtime_error("Alto Wine reference profile missing");
        auto reference=nuka::MeasureSurface(wine->second.settings,{0,0,1},.72f);
        for(auto& [name,p]:loaded)p.settings.referenceSurface=reference;
    }
    for(auto& [name,p]:loaded){nuka::Motion m{};m.lastUp={0,0,1};p.distant=nuka::Simulate(p.settings,m,{}, {0,0,1},0,false);}
    profiles.swap(loaded);
    SKSE::log::info("[DBL-config] {} profiles from {} files; {} named overrides; collapsed {} circular + {} elliptical polygons; startup-only load",
        profiles.size(),documents.files.size(),documents.overrides,collapsedCircles,collapsedEllipses);
    for(const auto& file:documents.files)SKSE::log::info("[DBL-config] loaded {}",dblconfig::PathToUtf8(file));
}
#include "VisualTuning.inc"
void initialize(ID3D11Device* device) {
    rippleTexture.Create(device);
    const auto v=LoadPrecompiledShader(vrStereo?L"BottleVertexVR.cso":L"BottleVertex.cso");
    const auto p=LoadPrecompiledShader(vrStereo?L"BottleImmediateVR.cso":L"BottleImmediate.cso");
    check(device->CreateVertexShader(v->GetBufferPointer(),v->GetBufferSize(),nullptr,&vs));
    check(device->CreatePixelShader(p->GetBufferPointer(),p->GetBufferSize(),nullptr,&ps));
    // Without these, a bottle that samples no scene uses the full shader. The
    // permutations have no per-eye version, so VR always does.
    if constexpr(!vrStereo){
        auto loadOptionalPS=[&](const wchar_t* name,ComPtr<ID3D11PixelShader>& out,ComPtr<ID3D11PixelShader>& fallback){
            try{
                const auto blob=LoadPrecompiledShader(name);
                check(device->CreatePixelShader(blob->GetBufferPointer(),blob->GetBufferSize(),nullptr,&out));
            }catch(const std::exception&){
                out=fallback;
            }
        };
        loadOptionalPS(L"BottleDirectLiquid.cso",directLiquidPS,ps);
        loadOptionalPS(L"BottleDirectLiquidOnlyCS.cso",directLiquidOnlyCSPS,directLiquidPS);
        loadOptionalPS(L"BottleDirectLiquidOnlyOpen.cso",directLiquidOnlyOpenPS,directLiquidPS);
        loadOptionalPS(L"BottleDirectLiquidOnlyVanilla.cso",directLiquidOnlyVanillaPS,directLiquidPS);
    }
    const auto nativeCode=LoadPrecompiledShader(vrStereo?L"BottleNativeLiquidVR.cso":L"BottleNativeLiquid.cso");
    check(device->CreatePixelShader(nativeCode->GetBufferPointer(),nativeCode->GetBufferSize(),nullptr,&nativeDepthPS));
    D3D11_INPUT_ELEMENT_DESC input[]={
        {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"NORMAL",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,20,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R16G16_FLOAT,0,16,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"TANGENT",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,24,D3D11_INPUT_PER_VERTEX_DATA,0}};
    check(device->CreateInputLayout(input,4,v->GetBufferPointer(),v->GetBufferSize(),&layout));
    D3D11_BUFFER_DESC bd{}; bd.ByteWidth=sizeof(GPU); bd.Usage=D3D11_USAGE_DYNAMIC; bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
    check(device->CreateBuffer(&bd,nullptr,&buffer));
    bottleArena.initialize(device);
    D3D11_BLEND_DESC b{}; auto& rt=b.RenderTarget[0]; rt.BlendEnable=true; rt.SrcBlend=D3D11_BLEND_SRC_ALPHA; rt.DestBlend=D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOp=D3D11_BLEND_OP_ADD; rt.SrcBlendAlpha=D3D11_BLEND_ONE; rt.DestBlendAlpha=D3D11_BLEND_INV_SRC_ALPHA; rt.BlendOpAlpha=D3D11_BLEND_OP_ADD; rt.RenderTargetWriteMask=15;
    // Only color is ours; preserve native motion vectors and normals.
    b.IndependentBlendEnable=true;
    for(int i=1;i<8;i++){b.RenderTarget[i]=rt;b.RenderTarget[i].BlendEnable=false;b.RenderTarget[i].RenderTargetWriteMask=0;}
    check(device->CreateBlendState(&b,&blend));
    D3D11_DEPTH_STENCIL_DESC d{}; d.DepthEnable=true; d.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO; d.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
    check(device->CreateDepthStencilState(&d,&depth));
    d.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;check(device->CreateDepthStencilState(&d,&liquidDepthWrite));
    D3D11_RASTERIZER_DESC r{}; r.FillMode=D3D11_FILL_SOLID; r.CullMode=D3D11_CULL_NONE; r.DepthClipEnable=true;
    check(device->CreateRasterizerState(&r,&raster));
    r.CullMode=D3D11_CULL_BACK; r.FrontCounterClockwise=FALSE;
    check(device->CreateRasterizerState(&r,&rasterCullBackCW));
    r.FrontCounterClockwise=TRUE;
    check(device->CreateRasterizerState(&r,&rasterCullBackCCW));
    r.CullMode=D3D11_CULL_FRONT; r.FrontCounterClockwise=FALSE;
    check(device->CreateRasterizerState(&r,&rasterCullFrontCW));
    r.FrontCounterClockwise=TRUE;
    check(device->CreateRasterizerState(&r,&rasterCullFrontCCW));
    auto shellCode=LoadPrecompiledShader(vrStereo?L"TmdShellOpticsVR.cso":L"TmdShellOptics.cso");
    check(device->CreatePixelShader(shellCode->GetBufferPointer(),shellCode->GetBufferSize(),nullptr,&shellOpticsPS));
    shellCode=LoadPrecompiledShader(L"TmdShellCoverage.cso");
    check(device->CreatePixelShader(shellCode->GetBufferPointer(),shellCode->GetBufferSize(),nullptr,&shellCoveragePS));
    try{
        bottleProjection.Initialize(device,root);
    }catch(const std::exception& e){
        SKSE::log::warn("[DBL-bottle-projection] Preview unavailable: {}",e.what());
    }
    D3D11_BUFFER_DESC shellDesc{};shellDesc.ByteWidth=sizeof(TmdShellConstants);shellDesc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    check(device->CreateBuffer(&shellDesc,nullptr,&shellOpticsBuffer));
    opticalBuffers.initialize(device);
}
bool IsMainSceneTarget(ID3D11RenderTargetView* view){
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(!renderer||!view)return false;
    ComPtr<ID3D11Resource> resource;view->GetResource(&resource);
    return resource&&resource.Get()==renderer->renderTargets[RE::RENDER_TARGET::kMAIN].texture;
}
bool IsHdrBottleWorldLayout(ID3D11RenderTargetView* const (&targets)[8]){
    if(!targets[0]||!targets[1]||!targets[2]||
       std::any_of(targets+3,targets+8,[](auto* target){return target!=nullptr;}))return false;
    const auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(!renderer)return false;
    constexpr RE::RENDER_TARGET slots[]={RE::RENDER_TARGET::kMAIN,RE::RENDER_TARGET::kTEMPORAL_AA_MASK,
        RE::RENDER_TARGET::kMAIN_ONLY_ALPHA};
    constexpr DXGI_FORMAT formats[]={DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_R8G8_UNORM,
        DXGI_FORMAT_R16G16B16A16_FLOAT};
    for(int i=0;i<3;++i){
        D3D11_RENDER_TARGET_VIEW_DESC desc{};
        targets[i]->GetDesc(&desc);
        if(desc.Format!=formats[i]||desc.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||desc.Texture2D.MipSlice)return false;
        ComPtr<ID3D11Resource> resource;
        targets[i]->GetResource(&resource);
        if(resource.Get()!=renderer->renderTargets[slots[i]].texture)return false;
    }
    return true;
}
#include "BottleGlassDepth.inc"
void DrawNativeBottleGlass(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base){
    BottleGlassDepthRequest depthRequest(ctx);
    if(profile&&profile->nativeGlassPrototype&&count==profile->indices&&
       IsNativeGlassColorPass(ctx)&&UsesBottledWorldGlassDepth(ctx))
        depthRequest.normalize();
    oldDraw(ctx,count,start,base);
}
bool IsBlendableColorFormat(DXGI_FORMAT format) noexcept {
    switch(format){
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return true;
    default:
        return false;
    }
}
struct TargetCheckCache {
    uint64_t cachedFrame=~0ull;
    ComPtr<ID3D11RenderTargetView> rts[3]{};
    D3D11_RENDER_TARGET_VIEW_DESC primaryDesc{};
    bool single=false,world=false,hdrWorld=false;
} targetCheckCache;
bool supportedTargets(ID3D11DeviceContext* ctx,D3D11_RENDER_TARGET_VIEW_DESC* primary=nullptr,
                      ID3D11RenderTargetView** primaryView=nullptr,bool retainPrimaryForDeferred=false,
                      bool* hdrWorldLayout=nullptr) {
    ID3D11RenderTargetView* targets[8]{}; ctx->OMGetRenderTargets(8,targets,nullptr);
    bool upperBound=false;for(int i=3;i<8;i++)if(targets[i]){upperBound=true;break;}
    bool single=false,world=false,hdrWorld=false;
    if(!upperBound&&targetCheckCache.cachedFrame==frame&&
       targetCheckCache.rts[0].Get()==targets[0]&&targetCheckCache.rts[1].Get()==targets[1]&&targetCheckCache.rts[2].Get()==targets[2]){
        if(primary&&targets[0])*primary=targetCheckCache.primaryDesc;
        single=targetCheckCache.single;world=targetCheckCache.world;hdrWorld=targetCheckCache.hdrWorld;
    }else{
        D3D11_RENDER_TARGET_VIEW_DESC pDesc{};
        if(targets[0])targets[0]->GetDesc(&pDesc);
        if(primary&&targets[0])*primary=pDesc;
        single=targets[0]!=nullptr&&!targets[1]&&!targets[2]&&!upperBound&&
            pDesc.ViewDimension==D3D11_RTV_DIMENSION_TEXTURE2D&&pDesc.Texture2D.MipSlice==0&&
            IsBlendableColorFormat(pDesc.Format);
        // Vanilla Skyrim VR binds only MAIN and the TAA mask for bottle draws; Community Shaders adds the third.
        world=!upperBound&&targets[0]&&targets[1]&&(targets[2]||vrStereo);
        const DXGI_FORMAT expected[]={DXGI_FORMAT_R11G11B10_FLOAT,DXGI_FORMAT_R8G8_UNORM,DXGI_FORMAT_R11G11B10_FLOAT};
        if(world){
            for(int i=0;i<3;i++){
                if(!targets[i])continue;
                D3D11_RENDER_TARGET_VIEW_DESC d=(i==0)?pDesc:D3D11_RENDER_TARGET_VIEW_DESC{};
                if(i>0)targets[i]->GetDesc(&d);
                const bool mainHdr=i==0&&d.Format==DXGI_FORMAT_R16G16B16A16_FLOAT&&IsMainSceneTarget(targets[0]);
                if((d.Format!=expected[i]&&!mainHdr)||d.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||d.Texture2D.MipSlice!=0){world=false;break;}
            }
        }
        hdrWorld=!single&&!world&&IsHdrBottleWorldLayout(targets);
        if(!upperBound){
            targetCheckCache.cachedFrame=frame;
            targetCheckCache.rts[0]=targets[0];targetCheckCache.rts[1]=targets[1];targetCheckCache.rts[2]=targets[2];
            targetCheckCache.primaryDesc=pDesc;
            targetCheckCache.single=single;targetCheckCache.world=world;targetCheckCache.hdrWorld=hdrWorld;
        }
    }
    if(hdrWorldLayout)*hdrWorldLayout=hdrWorld;
    if(primaryView&&(single||world||retainPrimaryForDeferred||hdrWorld)){*primaryView=targets[0];targets[0]=nullptr;}
    for(auto* t:targets)if(t)t->Release();
    return single||world;
}
GPU BuildLiquidGPU(Instance& inst,const Profile* profile,Vec bottleUp,bool outsideSimulation,bool resuming,float detailWeight,float effectWeight,const std::array<float,20>& effectWeights){
    GPU gpu{}; const auto& c=inst.constants;LiquidPose pose;pose.Capture(c,inst.motion.time);
    double renderClock=inst.motion.time;
    auto normalizePlane=[&](V4& plane){
        const float len=std::sqrt(plane.x*plane.x+plane.y*plane.y+plane.z*plane.z);
        if(len>1e-5f){const float inv=1.f/len;plane.x*=inv;plane.y*=inv;plane.z*=inv;}
        else{plane.x=bottleUp.x;plane.y=bottleUp.y;plane.z=bottleUp.z;}
    };
    if(!inst.distant&&!outsideSimulation&&!resuming&&inst.schedule.interval>0){
        float a=inst.schedule.Alpha();auto blend=[&](V4 x,V4 y){return V4{std::lerp(x.x,y.x,a),std::lerp(x.y,y.y,a),std::lerp(x.z,y.z,a),std::lerp(x.w,y.w,a)};};
        const float targetWaveZ=pose.wave.z;
        pose.plane=blend(inst.previous.plane,pose.plane);normalizePlane(pose.plane);
        pose.wave=blend(inst.previous.wave,pose.wave);
        pose.wave.z=SimulationSchedule::Phase(inst.previous.wave.z,targetWaveZ,a,20.943951f);
        pose.detail=blend(inst.previous.detail,pose.detail);
        for(int k=0;k<3;++k){auto target=pose.modes[k];pose.modes[k]=blend(inst.previous.modes[k],target);pose.modes[k].w=SimulationSchedule::Phase(inst.previous.modes[k].w,target.w,a);}
        renderClock=std::lerp(inst.previous.clock,inst.motion.time,double(a));
    }
    if(outsideSimulation||resuming){pose=inst.lastPose;renderClock=pose.clock;}
    else if(!inst.distant){pose.clock=renderClock;inst.lastPose=pose;inst.hasPose=true;}
    if(effectWeight<=1){
        const auto resting=effectWeights[5]<1?RestingPlane(inst,*profile,bottleUp):pose.plane;
        const float weight=1-effectWeights[5];
        pose.plane={std::lerp(pose.plane.x,resting.x,weight),std::lerp(pose.plane.y,resting.y,weight),
                    std::lerp(pose.plane.z,resting.z,weight),std::lerp(pose.plane.w,resting.w,weight)};
        normalizePlane(pose.plane);
        pose.wave.x*=effectWeights[6];pose.detail.x*=effectWeights[6];
    }
    pose.wave.w*=effectWeights[6];
    for(int k=0;k<5;++k)gpu.effectWeights[k]={effectWeights[k*4],effectWeights[k*4+1],effectWeights[k*4+2],effectWeights[k*4+3]};
    gpu.eye.x=detailWeight;gpu.eye.y=effectWeight;gpu.eye.z=-12345;
    std::copy_n(pose.modes,3,gpu.tunedModes);gpu.tunedInfo=c.tunedInfo;gpu.tunedInfo.w=effectWeight<=0.f?1.f:0.f;rippleGPU(gpu,renderClock,profile->settings.viscosity);
    gpu.viscousSurface=c.viscousSurface;gpu.viscousSurface.z=0;gpu.wetInfo=c.wetInfo;
    if(!profile->liquidOnly&&c.wetInfo.x>0)std::copy_n(c.wetFilm,64,gpu.wetFilm);
    // Reserved wet-film channel: water=0, 30x viscosity and above=1.
    gpu.wetInfo.w=std::clamp(std::log2(std::max(profile->settings.viscosity,1.f))/std::log2(30.f),0.f,1.f);
    const int foamCount=std::min({c.surfaceCount,int(inst.bubbleQuota.foam),64});
    gpu.bubbleInfo.y=float(foamCount);
    if(foamCount>0){
        std::copy_n(c.surfacePop,16,gpu.surfacePop);
        std::copy_n(c.bubbles+c.shakingCount,foamCount,gpu.surfaceBubbles);
    }
    const int shakeCount=std::min({c.shakingCount,int(inst.bubbleQuota.shaking),64});
    if(shakeCount>0)std::copy_n(c.bubbles,shakeCount,gpu.bubbles);
    const int carbonation=std::min({c.carbonationCount,int(inst.bubbleQuota.carbonation),64-shakeCount});
    if(carbonation>0)std::copy_n(c.bubbles+c.shakingCount+c.surfaceCount,carbonation,gpu.bubbles+shakeCount);
    gpu.bubbleInfo.x=float(shakeCount+carbonation);
    gpu.plane=pose.plane;gpu.wave=pose.wave;gpu.detail=pose.detail;gpu.color=profile->color;gpu.glass={.35f,.48f,.38f,0};
    const unsigned glassFlags=(profile->colorlessGlass?1u:0u)|(profile->neutralGlassTint?2u:0u)|(profile->clearGlassDiffuse?16u:0u);
    gpu.liquidMaterial={float(glassFlags),profile->liquidTexture,float(profile->designedHeight),float((profile->liquidNativeUV?1:0)|(profile->liquidTextureTint?2:0)|(profile->liquidTextureUnmirrored?4:0)|(profile->independentLiquidAnimation?8:0)|(profile->bulkLiquidTexture?16:0))};
    gpu.traceSettings.x=float(dblui::TraceSampleCap());
    gpu.emissionColor=profile->emissionColor;
    gpu.liquidEffects={profile->liquidEmission,profile->glassRefractionScale-1,0,1-profile->liquidPointLightScattering};
    gpu.liquidTextureRect=profile->liquidTextureRect;
    gpu.rusticMapping=profile->rusticMapping;
    gpu.rusticMapping.w=GlassSceneColor::layout.IsDefaultLayout()?0.f:float(GlassSceneColor::layout.packedWords);
    if(profile->colorlessGlass||profile->neutralGlassTint)gpu.glass={.40f,.40f,.40f,0};
    const float glassOpacity=profile->liquidOnly?profile->nativeFrontGlassOpacity:profile->glassOpacity;
    gpu.appearance={profile->shieldWetParticles?0.f:glassOpacity,profile->liquidOnly?1.f:0.f,profile->liquidAlphaOverride,profile->LiquidOpaque()?1.f:0.f};
    const auto& v=profile->visual;
    gpu.visualLight=v.light;gpu.visualSurface=v.surface;
    if(v.samples)gpu.traceSettings.x=float(v.samples);
    gpu.traceSettings.y=float(v.straight>=0?v.straight:profile->refractionMip);
    gpu.traceSettings.z=profile->LiquidOpaque()?0.f:float(v.bent?v.bent:(profile->refractionMip?profile->refractionMip+1:0));
    gpu.traceSettings.w=v.normalRefraction-1.f;
    if(!profile->DirectNativeLiquid()&&(gpu.traceSettings.y>0||gpu.traceSettings.z>0)){
        const UINT levels=std::clamp(UINT(std::lround(std::max(gpu.traceSettings.y,gpu.traceSettings.z))),1u,SharedBlur::levelCount);
        if(downsampleRequestedFrame!=frame){downsampleRequestedFrame=frame;downsampleRequestedLevels=levels;}
        else downsampleRequestedLevels=std::max(downsampleRequestedLevels,levels);
    }
    gpu.viscousSurface.w=(1+gpu.viscousSurface.w)*v.meniscus-1;
    gpu.effectWeights[1].x*=v.wet;gpu.effectWeights[1].w*=v.ripple;
    const int planeCount=std::clamp(int(c.cavityPlanes[0].w),0,16);
    if(planeCount>=2)std::copy_n(c.cavityPlanes,planeCount,gpu.cavityPlanes);
    else gpu.cavityPlanes[0]=c.cavityPlanes[0];
    const int ringCount=std::clamp(c.ringCount,0,16);
    if(ringCount>0)std::copy_n(c.rings,ringCount,gpu.rings);
    float radius=0; for(int i=0;i<ringCount;i++)radius=std::max(radius,c.rings[i].y);
    gpu.bounds=ringCount>0?V4{c.rings[0].x,c.rings[ringCount-1].x,radius,float(ringCount)}:V4{};
    return gpu;
}
bool UseNativeEnvironment(RE::BSShaderMaterial::Feature feature,bool cubeBound) {
    // Unused D3D slots retain earlier draws' resources. A bound cube alone
    // does not mean the current material authored environment reflections.
    using F=RE::BSShaderMaterial::Feature;
    return cubeBound&&(feature==F::kEnvironmentMap||feature==F::kMultilayerParallax||feature==F::kEye);
}
#include "BottleHookState.h"
#ifdef DBL_SKYRIM_VR
#include "VRReceiverGate.h"
#endif
#include "NativeGlassBinding.h"
#include "NativeGlassOrder.h"
#include "LiquidDrawDistance.h"
#include "LiveLightSet.h"
struct FittingSample {
    ComPtr<ID3D11Buffer> lighting;
    UINT first{},count{};
    ComPtr<ID3D11Buffer> pose;UINT poseFirst{},poseCount{};
    RE::NiTransform transform;
    bool local{};
    uint64_t seen=~0ull;
    uint64_t unpausedSeen=~0ull;
};
// Constant registers a borrowed fitting draw must provide. SE's lighting layout
// ends at c29 with one world matrix; Skyrim VR's ends at c48, with per-eye light
// positions and one world matrix per eye.
constexpr UINT fittingLightingRegisters=vrStereo?49:30;
constexpr UINT fittingPoseRegisters=vrStereo?6:3;
// Skyrim VR: log once per reason why a fitting's lighting wasn't borrowed.
void ReportFittingCapture(const char* reason){
    if constexpr(vrStereo){
        static std::unordered_set<std::string_view> reported;
        if(reported.emplace(reason).second)SKSE::log::info("[DBL-VR-fitting] Not borrowed: {}",reason);
    }
}
// Skyrim VR: log each screen shadow mask outcome once.
void ReportShadowMask(const char* outcome){
    if constexpr(vrStereo){
        static std::unordered_set<std::string_view> reported;
        if(reported.emplace(outcome).second)SKSE::log::info("[DBL-VR-shadow] {}",outcome);
    }
}
// Skyrim VR: log each shell refraction outcome once.
void ReportShellRefraction(const std::string& outcome){
    if constexpr(vrStereo){
        static std::unordered_set<std::string> reported;
        if(reported.emplace(outcome).second)SKSE::log::info("[DBL-VR-shell] {}",outcome);
    }
}
// Skyrim VR: log each reason a draw guard turned a tagged draw away once.
void ReportVRGuard(const char* reason){
    if constexpr(vrStereo){
        static std::unordered_set<std::string_view> reported;
        if(reported.emplace(reason).second)SKSE::log::info("[DBL-VR-guard] {}",reason);
    }
}
// The same, for a draw that failed Matches. Unrelated buffers mean a stale tag,
// as intended. The mesh's own buffers with another index count would mean that
// TriShapeIndexCount is wrong for it, so that is a warning of its own.
void ReportVRGuard(const char* reason,const ExpectedMeshBuffers& expected,ID3D11DeviceContext* ctx,UINT count){
    if constexpr(vrStereo){
        ReportVRGuard(reason);
        static bool reported=false;
        if(reported)return;
        auto anyCount=expected;
        anyCount.exactIndices=0;
        if(!anyCount.Matches(ctx,count))return;
        reported=true;
        SKSE::log::warn("[DBL-VR-guard] Same mesh, other index count: {} submitted, {} expected ({})",count,expected.exactIndices,reason);
    }
}
thread_local std::unordered_map<const RE::BSGeometry*,FittingSample> fittingSamples;
thread_local RE::BSGeometry* fittingBottle=nullptr;
thread_local RE::BSGeometry* fittingGeometry=nullptr;
thread_local ExpectedMeshBuffers activeBuffers{};
thread_local ExpectedMeshBuffers fittingBuffers{};
thread_local ExpectedMeshBuffers tmdReflectionBuffers{};
thread_local ExpectedMeshBuffers projectionReceiverBuffers{};
thread_local ExpectedMeshBuffers utilityBuffers{};
ExpectedMeshBuffers CaptureExpectedBuffers(RE::BSGeometry* g,bool requireTriShape) noexcept {
    if(!g)return {};
    const auto* mesh=g->GetGeometryRuntimeData().rendererData;
    if(!mesh||!mesh->vertexBuffer||!mesh->indexBuffer)return {};
    if(auto* tri=g->AsTriShape();tri&&g->GetType()==RE::BSGeometry::Type::kTriShape){
        const UINT indices=TriShapeIndexCount(*tri);
        if(!indices)return {};
        return {mesh->vertexBuffer,mesh->indexBuffer,indices,true};
    }
    if(requireTriShape)return {};
    return {mesh->vertexBuffer,mesh->indexBuffer,0u,true};
}
// Discover the fitting from the confirmed liquid owner. The opaque batch can
// submit its draw without leaving that owner in the shader setup hook.
struct ElSopaFitting {
    RE::NiPointer<RE::BSGeometry> bottle,geometry;
    UINT indices{};
    uint64_t visible{};
    uint64_t unpausedVisible{};
};
thread_local std::unordered_multimap<ID3D11Buffer*,ElSopaFitting> elSopaFittings;
thread_local std::unordered_set<UINT> fittingIndexCounts;
thread_local const RE::BSGeometry* setupGeometry=nullptr;
thread_local const RE::BSRenderPass* projectionReceiverPass=nullptr;
void RegisterElSopaFitting(RE::BSGeometry* bottle){
    const std::string_view tag=bottle->name.c_str();
    if(!bottle->parent||(!tag.starts_with("DBL_SSE_ElSopa_")&&!tag.starts_with("DBL_SSE_Mega_ElSopa")))return;
    for(const auto& child:bottle->parent->GetChildren()){
        auto* tri=child?child->AsTriShape():nullptr;
        if(!tri)continue;
        const std::string_view name=tri->name.c_str();
        if(name!="organic"&&name!="Organic")continue;
        auto* mesh=tri->GetGeometryRuntimeData().rendererData;
        if(!mesh||!mesh->indexBuffer||!mesh->vertexBuffer)continue;
        auto* key=reinterpret_cast<ID3D11Buffer*>(mesh->indexBuffer);
        auto [begin,end]=elSopaFittings.equal_range(key);
        for(auto it=begin;it!=end;++it)if(it->second.bottle.get()==bottle&&it->second.geometry.get()==tri){it->second.visible=frame;it->second.unpausedVisible=unpausedFrame;return;}
        const UINT n=TriShapeIndexCount(*tri);
        elSopaFittings.emplace(key,ElSopaFitting{RE::NiPointer<RE::BSGeometry>(bottle),RE::NiPointer<RE::BSGeometry>(tri),n,frame,unpausedFrame});
        fittingIndexCounts.insert(n);
        return;
    }
}
void ObserveBottleFitting(RE::BSRenderPass* pass){
    auto* g=pass->geometry;
    if(!g->parent)return;
    const char* raw=g->name.c_str();
    if(*raw!='C'&&*raw!='P'&&*raw!='o'&&*raw!='O')return;
    const std::string_view name(raw);
    if(name!="Cork"&&name!="organic"&&name!="Organic"&&!(name.starts_with("Potion ")&&name.ends_with(" Cork")))return;
    const auto buffers=CaptureExpectedBuffers(g,true);
    if(!buffers.valid)return;
    for(const auto& child:g->parent->GetChildren()){
        auto* bottle=child?child->AsGeometry():nullptr;
        if(!bottle)continue;
        const std::string_view tag=bottle->name.c_str();
        if(!tag.starts_with("DBL_SSE_Skyking_")&&!tag.starts_with("DBL_SSE_ElSopa_")&&!tag.starts_with("DBL_SSE_Mega_ElSopa"))continue;
        const auto* target=FindBottleProfile(profiles,bottle->name.c_str());
        if(target&&target->nativeGlassPrototype){fittingBottle=bottle;fittingGeometry=g;fittingBuffers=buffers;return;}
    }
}
RE::BSLightingShaderMaterialBase* AsLightingMaterial(RE::BSShaderProperty* shaderProperty){
    auto* prop=netimmerse_cast<RE::BSLightingShaderProperty*>(shaderProperty);
    if(!prop||!prop->material||prop->material->GetType()!=RE::BSShaderMaterial::Type::kLighting)return nullptr;
    return static_cast<RE::BSLightingShaderMaterialBase*>(prop->material);
}
RE::BSLightingShaderProperty* GeometryLightingProperty(RE::BSGeometry* geometry){
    if(!geometry||!geometry->AsGeometry())return nullptr;
    auto* prop=netimmerse_cast<RE::BSLightingShaderProperty*>(geometry->GetGeometryRuntimeData().properties[1].get());
    if(!prop||!prop->material||prop->material->GetType()!=RE::BSShaderMaterial::Type::kLighting)return nullptr;
    return prop;
}
ComPtr<ID3D11ShaderResourceView> NativeSunShadow(ID3D11DeviceContext*,bool);
void CaptureFitting(ID3D11DeviceContext* ctx,const RE::BSGeometry* bottle,RE::BSGeometry* geometry,bool verifyPose){
    auto& sample=fittingSamples[bottle];
    if(sample.seen==frame&&(!verifyPose||sample.pose))return;
    if(verifyPose&&!NativeSunShadow(ctx,false)){ReportFittingCapture("no screen shadow mask on the fitting's draw");return;}
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    ComPtr<ID3D11ShaderResourceView> shadow;
    ctx->PSGetShaderResources(14,1,&shadow);
    if(!renderer||!shadow||shadow.Get()!=reinterpret_cast<ID3D11ShaderResourceView*>(renderer->renderTargets[RE::RENDER_TARGET::kSHADOW_MASK].SRV)){
        ReportFittingCapture("the fitting's draw has no shadow mask at t14");return;
    }
    auto* prop=GeometryLightingProperty(geometry);
    if(!prop){ReportFittingCapture("the fitting has no lighting material");return;}
    auto* cx=ExtendedContext(ctx);
    ComPtr<ID3D11Buffer> src;
    UINT first=0,count=0;
    if(cx)cx->PSGetConstantBuffers1(2,1,&src,&first,&count);
    else ctx->PSGetConstantBuffers(2,1,&src);
    if(!src){ReportFittingCapture("no lighting constants");return;}
    D3D11_BUFFER_DESC desc{};src->GetDesc(&desc);
    constexpr UINT lightingBytes=16*fittingLightingRegisters;
    if(desc.ByteWidth<lightingBytes||first>(desc.ByteWidth-lightingBytes)/16||(cx&&count<fittingLightingRegisters)){
        ReportFittingCapture("lighting constants smaller than expected");return;
    }
    D3D11_BUFFER_DESC saved{};
    if(sample.lighting)sample.lighting->GetDesc(&saved);
    if(saved.ByteWidth!=desc.ByteWidth){
        ComPtr<ID3D11Device> dev;ctx->GetDevice(&dev);
        saved={};saved.ByteWidth=desc.ByteWidth;saved.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if(FAILED(dev->CreateBuffer(&saved,nullptr,sample.lighting.ReleaseAndGetAddressOf())))return;
    }
    ctx->CopyResource(sample.lighting.Get(),src.Get());
    if(verifyPose){
        ComPtr<ID3D11Buffer> pose;
        if(cx)cx->VSGetConstantBuffers1(2,1,&pose,&sample.poseFirst,&sample.poseCount);
        else ctx->VSGetConstantBuffers(2,1,&pose);
        if(!pose){ReportFittingCapture("no geometry constants");return;}
        D3D11_BUFFER_DESC srcDesc{},dstDesc{};pose->GetDesc(&srcDesc);
        constexpr UINT poseBytes=16*fittingPoseRegisters;
        if(srcDesc.ByteWidth<poseBytes||sample.poseFirst>(srcDesc.ByteWidth-poseBytes)/16||(cx&&sample.poseCount<fittingPoseRegisters)){
            ReportFittingCapture("geometry constants smaller than expected");return;
        }
        if(sample.pose)sample.pose->GetDesc(&dstDesc);
        if(dstDesc.ByteWidth!=srcDesc.ByteWidth){
            ComPtr<ID3D11Device> dev;ctx->GetDevice(&dev);
            dstDesc={};dstDesc.ByteWidth=srcDesc.ByteWidth;dstDesc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if(FAILED(dev->CreateBuffer(&dstDesc,nullptr,sample.pose.ReleaseAndGetAddressOf())))return;
        }
        ctx->CopyResource(sample.pose.Get(),pose.Get());
    }else sample.pose.Reset();
    sample.first=first;sample.count=count;sample.transform=geometry->world;
    sample.local=prop->material->GetFeature()==RE::BSShaderMaterial::Feature::kDefault;
    sample.seen=frame;
    sample.unpausedSeen=unpausedFrame;
}
bool CaptureSubmittedFitting(ID3D11DeviceContext* ctx,UINT indices){
    if(!fittingIndexCounts.contains(indices))return false;
    ComPtr<ID3D11Buffer> index,vertex;DXGI_FORMAT format;UINT offset,stride;
    ctx->IAGetIndexBuffer(&index,&format,&offset);
    auto [begin,end]=elSopaFittings.equal_range(index.Get());
    if(begin==end)return false;
    ctx->IAGetVertexBuffers(0,1,&vertex,&stride,&offset);
    ElSopaFitting* match=nullptr;bool ambiguous=false;
    for(auto it=begin;it!=end;++it){
        auto& reg=it->second;
        if(frame-reg.visible>1||indices!=reg.indices)continue;
        auto* mesh=reg.geometry->GetGeometryRuntimeData().rendererData;
        if(!mesh||reinterpret_cast<ID3D11Buffer*>(mesh->vertexBuffer)!=vertex.Get())continue;
        if(setupGeometry==reg.geometry.get()){match=&reg;ambiguous=false;break;}
        if(match)ambiguous=true;
        match=&reg;
    }
    if(!match||ambiguous)return false;
    CaptureFitting(ctx,match->bottle.get(),match->geometry.get(),true);
    return true;
}
thread_local bool inInventory3DRender=false;
bool IsInventoryPreview(const RE::BSGeometry* geometry){
#ifdef DBL_SKYRIM_VR
    // CommonLib reads VR's model list with the SE layout; see VRInventoryModels.h.
    const auto* inventory=reinterpret_cast<const std::uint8_t*>(RE::Inventory3DManager::GetSingleton());
    for(const auto* node=static_cast<const RE::NiAVObject*>(geometry);node;node=node->parent){
        if(vrinventory::IsModel(inventory,node))return true;
    }
    return false;
#else
    const auto* inventory=RE::Inventory3DManager::GetSingleton();
    if(!inventory)return false;
    for(const auto* node=static_cast<const RE::NiAVObject*>(geometry);node;node=node->parent){
        for(const auto& model:inventory->GetRuntimeData().loadedModels){
            if(node==model.spModel.get())return true;
        }
    }
    return false;
#endif
}

using InventoryRenderFn=std::uint32_t(*)(RE::Inventory3DManager*);
InventoryRenderFn originalInventoryRender{};
bool CanRefractInventory(const Profile& bottle){
    return !bottle.LiquidOpaque()&&(bottle.neutralGlassTint||(!bottle.liquidOnly&&bottle.refractionMip>0));
}
std::uint32_t RenderInventoryModel(RE::Inventory3DManager* inventory){
    auto* ui=RE::UI::GetSingleton();
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(inventory&&ui&&renderer&&renderer->context&&ui->IsItemMenuOpen()&&inventoryScene.capturedFrame!=frame){
        using Visit=RE::BSVisit::BSVisitControl;
        const auto& models=inventory->GetRuntimeData().loadedModels;
        const auto hasBottle=[](const auto& model){
            return model.spModel&&RE::BSVisit::TraverseScenegraphGeometries(model.spModel.get(),[](RE::BSGeometry* g){
                const auto* bottle=FindBottleProfile(profiles,g->name.c_str());
                return bottle&&CanRefractInventory(*bottle)?Visit::kStop:Visit::kContinue;
            })==Visit::kStop;
        };
        if(std::any_of(models.begin(),models.end(),hasBottle)){
            try{
                const auto& framebuffer=renderer->renderTargets[RE::RENDER_TARGET::kFRAMEBUFFER];
                inventoryScene.Capture(reinterpret_cast<ID3D11DeviceContext*>(renderer->context),
                    framebuffer.RTV,framebuffer.texture,frame);
            }catch(const std::exception& e){
                static bool reported=false;
                if(!reported){reported=true;SKSE::log::warn("Inventory refraction capture unavailable: {}",e.what());}
            }
        }
    }
    struct ScopedInventoryRender {
        bool previous;
        ScopedInventoryRender():previous(inInventory3DRender){inInventory3DRender=true;}
        ~ScopedInventoryRender(){inInventory3DRender=previous;}
    } scopedRender;
    return originalInventoryRender(inventory);
}

void InstallInventoryRefraction(){
    const auto id=REL::Module::get().version()>=REL::Version{1,6,0,0}?51755:50882;
    const auto offset=REL::IDDatabase::get().try_id2offset(id);
    if(!offset)return;
    auto* entry=reinterpret_cast<void*>(REL::Module::get().base()+*offset);
    auto status=MH_CreateHook(entry,reinterpret_cast<void*>(&RenderInventoryModel),
                              reinterpret_cast<void**>(&originalInventoryRender));
    if(status==MH_OK){
        status=MH_EnableHook(entry);
        if(status!=MH_OK)MH_RemoveHook(entry);
    }
    SKSE::log::info("[DBL-inventory] Refraction capture hook: {}",MH_StatusToString(status));
}

RE::BSLightingShaderProperty* NativeLiquidProperty(RE::BSGeometry* glass){
    if(!glass->parent)return {};
    for(const auto& child:glass->parent->GetChildren()){
        if(!child)continue;
        const std::string_view name=child->name.c_str();
        if(name!="PotionLiquidAnimated"&&name!="DBL_NativeLiquidSource")continue;
        auto* geometry=child->AsGeometry();
        auto* property=GeometryLightingProperty(geometry);
        if(!property)continue;
        return property;
    }
    return nullptr;
}
ComPtr<ID3D11ShaderResourceView> NativeTextureView(RE::NiSourceTexture* texture){
    if(!texture||!texture->rendererTexture)return {};
    auto* data=reinterpret_cast<RE::NiTexture::RendererData*>(texture->rendererTexture);
    return ComPtr<ID3D11ShaderResourceView>(reinterpret_cast<ID3D11ShaderResourceView*>(data->resourceView));
}
ComPtr<ID3D11ShaderResourceView> NativeSunShadow(ID3D11DeviceContext* ctx,bool fittingMask=false){
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(!renderer)return {};
    const auto& mask=renderer->renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];
    const auto& main=renderer->renderTargets[RE::RENDER_TARGET::kMAIN];
    if(!mask.texture||!mask.SRV||!main.texture)return {};

    // The native lighting draw uses t14 for its screen-space mask. Verify
    // its identity before borrowing it so other passes and wrappers can fall back.
    ComPtr<ID3D11ShaderResourceView> bound;
    if(fittingMask)bound=reinterpret_cast<ID3D11ShaderResourceView*>(mask.SRV);
    else{
        ctx->PSGetShaderResources(14,1,&bound);
        if(vrStereo&&!bound){
            // Skyrim VR leaves t14 empty for most bottle draws, and for every vanilla
            // bottle. Attach the frame's mask when the draw targets the main view;
            // other passes are rejected below.
            ReportShadowMask("Attaching the shadow mask to bottle draws that have none at t14");
            bound=reinterpret_cast<ID3D11ShaderResourceView*>(mask.SRV);
        }
        else if(bound.Get()!=reinterpret_cast<ID3D11ShaderResourceView*>(mask.SRV)){
            ReportShadowMask("Not used: the bottle's draw has another texture at t14");return {};
        }
    }
    ComPtr<ID3D11RenderTargetView> output;
    ctx->OMGetRenderTargets(1,&output,nullptr);
    if(!output)return {};
    ComPtr<ID3D11Resource> outputResource;
    output->GetResource(&outputResource);
    if(outputResource.Get()!=reinterpret_cast<ID3D11Texture2D*>(main.texture)){ReportShadowMask("Not used: the bottle isn't drawn to the main target");return {};}

    static thread_local const void* cachedMaskTex=nullptr,*cachedMainTex=nullptr;
    static thread_local bool cachedDimsMatch=false;
    if(cachedMaskTex!=mask.texture||cachedMainTex!=main.texture){
        D3D11_TEXTURE2D_DESC shadowDesc{},mainDesc{};
        reinterpret_cast<ID3D11Texture2D*>(mask.texture)->GetDesc(&shadowDesc);
        reinterpret_cast<ID3D11Texture2D*>(main.texture)->GetDesc(&mainDesc);
        cachedDimsMatch=shadowDesc.Width==mainDesc.Width&&shadowDesc.Height==mainDesc.Height&&shadowDesc.SampleDesc.Count==1;
        cachedMaskTex=mask.texture;cachedMainTex=main.texture;
    }
    if(!cachedDimsMatch){
        ReportShadowMask("Not used: the shadow mask's size or sampling differs from the main target");return {};
    }
    return bound;
}

struct NearbyProjection {
    RE::NiPointer<RE::BSGeometry> body;
    float distance{};
};
std::array<NearbyProjection,BottleProjection::maxPerFrame> nearbyProjections;

void SelectNearbyProjections(){
    nearbyProjections={};

    size_t size=0;
    for(const auto& [body,instance]:instances){
        if(instance.projectionSeen!=frame)continue;
        const NearbyProjection entry{instance.owner,instance.projectionDistance};
        auto slot=std::lower_bound(nearbyProjections.begin(),nearbyProjections.begin()+size,entry,
            [](const NearbyProjection& a,const NearbyProjection& b){
                if(a.distance!=b.distance)return a.distance<b.distance;
                return std::less<const RE::BSGeometry*>{}(a.body.get(),b.body.get());
            });
        if(slot==nearbyProjections.end())continue;
        size=std::min(size+1,nearbyProjections.size());
        auto end=nearbyProjections.begin()+size;
        std::move_backward(slot,end-1,end);
        *slot=entry;
    }
#ifdef DBL_SKYRIM_VR
    static bool reported=false;
    if(!reported&&nearbyProjections.front().body){
        reported=true;
        SKSE::log::info("[DBL-VR-shadow] First nearby shadow caster: {} at {:.0f} units",
            nearbyProjections.front().body->name.c_str(),nearbyProjections.front().distance);
    }
#endif
}

bool ProjectionTargets(const RE::BSGeometry* body){
    return std::any_of(nearbyProjections.begin(),nearbyProjections.end(),
        [body](const NearbyProjection& entry){return entry.body.get()==body;});
}

#ifdef DBL_SKYRIM_VR
// The game stops drawing a bottle that is out of view, so it leaves the nearby
// list and its glass shadow vanishes, also where the shadow itself is in view,
// and returns a frame late. Keep the last caster data of recently seen bottles
// while they stay in the world and the player stays near. The shadow uses the
// bottle's live pose; the liquid state is the last one drawn.
struct HeldCaster {
    RE::NiPointer<RE::BSGeometry> body;
    BottleProjection::Caster caster{};
    uint64_t seen=0;
    float distance{};
};
std::array<HeldCaster,BottleProjection::maxPerFrame*2> heldCasters;
float PlayerDistance(const RE::BSGeometry& g){
    auto* player=RE::PlayerCharacter::GetSingleton();
    return player?(player->GetPosition()-g.world.translate).Length():0.f;
}
void HoldCaster(const RE::BSGeometry* g,const BottleProjection::Constants& data){
    auto slot=std::find_if(heldCasters.begin(),heldCasters.end(),[&](const HeldCaster& h){return h.body.get()==g;});
    if(slot==heldCasters.end())slot=std::min_element(heldCasters.begin(),heldCasters.end(),
        [](const HeldCaster& a,const HeldCaster& b){return (a.body?a.seen+1:0)<(b.body?b.seen+1:0);});
    slot->body.reset(const_cast<RE::BSGeometry*>(g));
    slot->caster={g,data,nullptr};
    slot->seen=frame;
    slot->distance=PlayerDistance(*g);
}
void PruneHeldCasters(){
    for(auto& held:heldCasters){
        if(!held.body)continue;
        if(!held.body->parent||frame-held.seen>3600||PlayerDistance(*held.body)>held.distance*1.25f+100.f)held=HeldCaster{};
    }
}
bool HoldingCasters(){
    return std::any_of(heldCasters.begin(),heldCasters.end(),[](const HeldCaster& h){return bool(h.body);});
}
#endif

bool UsesNativeOpaqueShadow(const RE::BSGeometry* body){
    if(!body)return false;
    const auto* ownerProfile=FindBottleProfile(profiles,body->name.c_str());
    if(selectedVisual&&body==selectedGeometry.get())ownerProfile=&*selectedVisual;
    return ownerProfile&&(!ownerProfile->liquidOnly||ownerProfile->authoredGlass||NativeOpaqueShadow::VerifiedFittingBody(*body))&&
        ownerProfile->visual.surface.z>-1.f&&
        ownerProfile->glassOpacity>=1.f;
}

const RE::BSLight* SingleProjectionPointLight(const RE::BSRenderPass& pass);

#include "ProjectionLightChecks.inc"

#ifdef DBL_SKYRIM_VR
// Logs each step the first time an opaque bottle reaches it in VR: fitting
// checks, the point-light shadow atlas, the caster draw, the confirmed samples.
void ReportVRNativeShadow(ID3D11DeviceContext* ctx,const RE::BSGeometry& body,const RE::BSGeometry& fitting,UINT count){
    static int reached=-1;
    static bool atlasReported=false;
    const auto stats=nativeOpaqueShadow.GetStats(frame);
    const int stage=stats.confirmed?4:stats.draws?3:stats.atlas?2:stats.fits?1:0;
    if(stage>reached){
        reached=stage;
        SKSE::log::info("[DBL-VR-shadow] Opaque bottle {} beside {} ({} indices): fitting_checks={} atlas={} drawn={} confirmed={}",
            body.name.c_str(),fitting.name.c_str(),count,stats.fits,stats.atlas,stats.draws,stats.confirmed);
    }
    static int checksReported=0;
    if(!stats.fits&&checksReported<3){
        // The fitting checks NativeOpaqueShadow::Draw runs before counting a fit.
        ++checksReported;
        const auto& fittingData=fitting.GetGeometryRuntimeData();
        const bool shapes=fitting.GetType()==RE::BSGeometry::Type::kTriShape&&body.GetType()==RE::BSGeometry::Type::kTriShape;
        const unsigned expected=fitting.GetType()==RE::BSGeometry::Type::kTriShape?
            TriShapeIndexCount(static_cast<const RE::BSTriShape&>(fitting)):0u;
        SKSE::log::info("[DBL-VR-shadow] Fitting checks for {} beside {}: same_parent={} trishapes={} fitting_alpha={} fitting_skin={} body_skin={} indices={} expected={} immediate_context={}",
            body.name.c_str(),fitting.name.c_str(),body.parent&&body.parent==fitting.parent,shapes,
            bool(fittingData.properties[0]),bool(fittingData.skinInstance),bool(body.GetGeometryRuntimeData().skinInstance),
            count,expected,ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE);
    }
    if(stats.fits&&!stats.atlas&&!atlasReported){
        atlasReported=true;
        ComPtr<ID3D11RenderTargetView> color;ComPtr<ID3D11DepthStencilView> depth;
        ctx->OMGetRenderTargets(1,&color,&depth);
        D3D11_DEPTH_STENCIL_VIEW_DESC view{};if(depth)depth->GetDesc(&view);
        UINT viewports=1;D3D11_VIEWPORT viewport{};ctx->RSGetViewports(&viewports,&viewport);
        SKSE::log::info("[DBL-VR-shadow] Not the point-light shadow atlas: color={} depth_format={} dimension={} viewport={}x{} at {},{}",
            bool(color),int(view.Format),int(view.ViewDimension),viewport.Width,viewport.Height,viewport.TopLeftX,viewport.TopLeftY);
    }
}
#endif

void DrawNativeOpaqueShadow(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base){
#ifdef DBL_SKYRIM_VR
    // The atlas size is the same for every light; learn it from any shadow draw
    // while a bottle is near. This reads only the bound targets.
    if(observeSharedAtlas){
        observeSharedAtlas=false;
        if(!bottleProjection.HasSharedAtlas())bottleProjection.ObserveSharedAtlas(ctx);
    }
#endif
    if(!utilityPass)return;
    if(!runtimeCompat.AllowForeignPassProjection()||!nearbyProjections.front().body){
        utilityPass=nullptr;
        utilityBuffers={};
        return;
    }
    if(!utilityBuffers.Matches(ctx,count)){
        utilityPass=nullptr;
        utilityBuffers={};
        return;
    }
    const auto& fitting=*utilityPass->geometry;
    if(!fitting.parent)return;
    for(const auto& candidate:nearbyProjections){
        const auto* body=candidate.body.get();
        if(!body||body->parent!=fitting.parent)continue;
#ifdef DBL_SKYRIM_VR
        static bool siblingReported=false;
        if(!siblingReported){
            siblingReported=true;
            SKSE::log::info("[DBL-VR-shadow] First native draw beside a nearby bottle: {} beside {} ({} indices, start {}, base {}); opaque={}",
                body->name.c_str(),fitting.name.c_str(),count,start,base,UsesNativeOpaqueShadow(body));
        }
#endif
        const auto* light=SingleProjectionPointLight(*utilityPass);
        bottleProjection.ObserveAtlas(ctx,body,light,frame);
        if(!start&&!base&&body!=&fitting&&UsesNativeOpaqueShadow(body)){
            nativeOpaqueShadow.Draw(ctx,*body,fitting,light,count,frame);
#ifdef DBL_SKYRIM_VR
            ReportVRNativeShadow(ctx,*body,fitting,count);
#endif
        }
    }
}

#ifdef DBL_SKYRIM_VR
// The lights every scene holds this frame: the active, shadowed and queued
// arrays, under the lock ProjectionLightChecks reads them with, and its sun,
// cloud and directional shadow lights. A draw's own light list is only read
// through lights listed here.
LiveLightSet<RE::BSLight> liveSceneLights;
bool SceneHoldsLight(const RE::BSLight* light){
    liveSceneLights.Refresh(frame,[](auto&& add){
        static const auto& state=RE::BSShaderManager::State::GetSingleton();
        for(const auto* scene:state.shadowSceneNode){
            if(!scene)continue;
            const auto& runtime=scene->GetRuntimeData();
            RE::BSSpinLockGuard lock(runtime.unk1A8);
            for(const auto* lights:{&runtime.activeLights,&runtime.unk148,&runtime.unk160})
                for(const auto& entry:*lights)add(entry.get());
            // Draws list these directional lights too. Only the address is
            // compared, so the incomplete directional shadow type is enough.
            add(runtime.sunLight);
            add(runtime.cloudLight);
            add(reinterpret_cast<const RE::BSLight*>(runtime.shadowDirLight));
        }
    });
    if(liveSceneLights.Holds(light))return true;
    static bool reported=false;
    if(light&&!reported){
        reported=true;
        SKSE::log::warn("[DBL-light] Skipped a light a draw still listed after the scene released it ({} lights held)",liveSceneLights.Size());
    }
    return false;
}
#endif

const RE::BSLight* SingleProjectionPointLight(const RE::BSRenderPass& pass){
    const auto* live=FindSingleLivePointLight(
        livePointLights.Snapshot(frame),
        reinterpret_cast<const void* const*>(pass.sceneLights),
        pass.numLights);
    return live?static_cast<const RE::BSLight*>(live->light):nullptr;
}

#ifdef DBL_SKYRIM_VR
// The see-through shadow covers one light a frame. Taking whichever light the
// first receiver lists let a dim room-wide light replace the hearth. Prefer the
// shadowed light that lights the bottles most, from the previous frame's bottle
// draws, weighted by how far its shadow mask reaches each bottle (a window
// light's range covers the room, but walls keep it from most of it). Another
// light must stay clearly brighter, or the chosen one stay
// unseen, for hold frames before the choice changes, so brief changes such as
// lightning do not make the shadow pop.
struct PreferredReceiverLight {
    static constexpr int hold=45;
    uint64_t noteFrame=~0ull;
    const RE::BSLight* best{};const RE::BSLight* chosen{};const RE::BSLight* challenger{};
    float bestScore{},chosenScore{};
    int missing{},challengerFrames{};
    void Roll(){
        if(!chosen)chosen=best;
        else if(chosenScore<=0){
            if(++missing>=hold){chosen=best;missing=0;}
        }else{
            missing=0;
            if(best&&best!=chosen&&bestScore>chosenScore*1.25f){
                if(best==challenger)++challengerFrames;else{challenger=best;challengerFrames=1;}
                if(challengerFrames>=hold){chosen=best;challengerFrames=0;}
            }else challengerFrames=0;
        }
        best=nullptr;bestScore=chosenScore=0;
    }
    void Note(const RE::BSGeometry& g,uint64_t now){
        if(!active||!active->sceneLights||active->numLights<2)return;
        if(noteFrame!=now){
            if(noteFrame!=~0ull)Roll();
            noteFrame=now;
        }
        const UINT shadowCount=std::min<UINT>(static_cast<uint8_t>(active->unk20),active->numLights-1u);
        for(UINT i=1;i<=shadowCount;++i){
            const auto* candidate=active->sceneLights[i];
            if(!SceneHoldsLight(candidate)||!candidate->pointLight||!candidate->light)continue;
            const auto& runtime=candidate->light->GetLightRuntimeData();
            const float radius=runtime.radius.x;
            if(!(radius>0)||!std::isfinite(radius))continue;
            const float distance=(candidate->light->world.translate-g.world.translate).Length();
            if(!(distance<radius))continue;
            const float brightness=(.2126f*runtime.diffuse.red+.7152f*runtime.diffuse.green+.0722f*runtime.diffuse.blue)*
                                   runtime.fade*candidate->lodDimmer;
            const float q=distance/radius;
            float value=brightness*(1-q*q);
            // Count a light only as far as its shadow mask reaches the bottle,
            // as the engine lights it. Without a reading, keep the estimate.
            if(const auto reach=bottleProjection.LightReach(&g,candidate,now)){
                if(*reach<.05f)continue;
                value*=*reach;
            }
            if(!bottleProjection.EngineMaskHasPointShadows())value*=AtlasLightWeight(radius);
            if(value>bestScore){bestScore=value;best=candidate;}
            if(candidate==chosen)chosenScore=std::max(chosenScore,value);
        }
    }
    const RE::BSLight* For(uint64_t now,bool holding) const {
        return noteFrame!=~0ull&&(noteFrame+4>=now||holding)?chosen:nullptr;
    }
} preferredReceiver;

// The light on each shadow mask channel in a draw: the first numShadowLights
// point lights after scene light 0. The channel is the VR BSShadowLight's
// maskIndex (0x580).
std::array<const RE::BSLight*,4> ShadowMaskChannels(const RE::BSRenderPass& pass){
    std::array<const RE::BSLight*,4> channels{};
    if(!pass.sceneLights||pass.numLights<2)return channels;
    const UINT shadowCount=std::min<UINT>(static_cast<uint8_t>(pass.unk20),pass.numLights-1u);
    for(UINT i=1;i<=shadowCount;++i){
        const auto* light=pass.sceneLights[i];
        if(!SceneHoldsLight(light)||!light->pointLight)continue;
        const auto mask=*reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(light)+0x580);
        if(mask<4)channels[mask]=light;
    }
    return channels;
}

// Caustic slots for the bottles nearest the player, not the first to draw.
NearestSlots<RE::BSGeometry,BottleProjection::maxPerFrame> causticSlots;
#endif
const LivePointLightEntry* ProjectionReceiverLight(const RE::BSRenderPass& pass){
    // Validate pass.sceneLights entries strictly by pointer identity against
    // ShadowSceneNode's owning NiPointer<BSLight> arrays so freed or pooled
    // BSLight* pointers are never dereferenced.
    const auto live=livePointLights.Snapshot(frame);
    if(live.empty()||!pass.sceneLights||!pass.numLights)return nullptr;
    const auto count=std::min<std::size_t>(pass.numLights,kMaxProjectionPassLights);
    const auto onPass=[&](const RE::BSLight* light){
        return light&&std::find(pass.sceneLights,pass.sceneLights+count,light)!=pass.sceneLights+count;
    };
#ifdef DBL_SKYRIM_VR
    if(const auto* preferred=preferredReceiver.For(frame,HoldingCasters()))
        return onPass(preferred)?FindLivePointLight(live,preferred):nullptr;
#endif
    if(const auto* recent=bottleProjection.RecentReceiverLight(frame);onPass(recent)){
        if(const auto* entry=FindLivePointLight(live,recent))return entry;
    }
    if(bottleProjection.HasReceiverLight(frame))return nullptr;
    const LivePointLightEntry* casterLight=nullptr;
    for(const auto* light:bottleProjection.ReceiverCasterLights(frame)){
        if(!onPass(light))continue;
        const auto* entry=FindLivePointLight(live,light);
        if(!entry)continue;
        if(casterLight)return nullptr;
        casterLight=entry;
    }
    if(casterLight)return casterLight;
    if(!pass.geometry||!pass.geometry->AsGeometry())return nullptr;
    auto* mat=AsLightingMaterial(pass.shaderProperty);
    if(!mat||mat->GetFeature()!=RE::BSShaderMaterial::Feature::kDefault)return nullptr;
    // A single native point light gives a verified position, range and mask channel.
    return FindSingleLivePointLight(live,reinterpret_cast<const void* const*>(pass.sceneLights),count);
}

struct ProjectionReceiverCandidates {
    RE::NiPoint3 origin{};
    float radiusSquared{};
    std::array<const BottleProjection::Caster*,BottleProjection::maxPerFrame> casters{};
    size_t count{};
};

#ifdef DBL_SKYRIM_VR
// The bottles that got a glass shadow in a recent frame, to keep the choice steady.
std::array<const RE::BSGeometry*,BottleProjection::maxPerFrame> shadowedBodies{},previousShadowedBodies{};
uint64_t shadowedFrame=~0ull;
#endif

ProjectionReceiverCandidates FindProjectionReceiverCandidates(const LivePointLightEntry& point){
    ProjectionReceiverCandidates result;
#ifdef DBL_SKYRIM_VR
    // The mask shader finds this light in Light Limit Fix's list by position
    // (within half a unit) and radius (within a quarter). A flickering light's
    // radius changes after the frame's light snapshot is taken, so read the
    // light again now. The snapshot has confirmed that the scene holds it.
    const auto* live=static_cast<const RE::BSLight*>(point.light)->light.get();
    if(!live)return result;
    const float radius=live->GetLightRuntimeData().radius.x;
    const RE::NiPoint3 origin=live->world.translate;
#else
    const float radius=point.radius;
    const RE::NiPoint3 origin{point.x,point.y,point.z};
#endif
    if(!(radius>0.f))return result;
    result.origin=origin;
    result.radiusSquared=radius*radius;
#ifdef DBL_SKYRIM_VR
    // Only six glass shadows fit in a frame. Filling them with the drawn
    // bottles first, then the held ones, let a farther bottle take the slot of
    // a nearer one that had just left view, and the two swapped when it came
    // back, so shadows blinked. Rank drawn and held bottles together by
    // distance to the player instead, and give the bottles shadowed in the
    // previous frame a head start so the choice holds steady.
    if(shadowedFrame!=frame){
        if(shadowedFrame!=~0ull&&shadowedFrame+3>=frame)previousShadowedBodies=shadowedBodies;
        else previousShadowedBodies={};
        shadowedBodies={};
        shadowedFrame=frame;
    }
    struct Ranked { const BottleProjection::Caster* caster; float rank; };
    std::array<Ranked,BottleProjection::maxPerFrame*3> pool{};
    size_t pooled=0;
    const auto consider=[&](const BottleProjection::Caster* caster){
        if(pooled>=pool.size())return;
        const auto* body=caster->body;
        if((result.origin-body->world.translate).SqrLength()>=result.radiusSquared)return;
        if(std::any_of(pool.begin(),pool.begin()+pooled,[&](const Ranked& r){return r.caster->body==body;}))return;
        float rank=PlayerDistance(*body);
        if(std::find(previousShadowedBodies.begin(),previousShadowedBodies.end(),body)!=previousShadowedBodies.end())rank*=.8f;
        pool[pooled++]={caster,rank};
    };
    const auto fresh=bottleProjection.Casters(frame);
    for(const auto& caster:fresh){
        if((caster.light&&caster.light!=point.light)||!caster.body||!ProjectionTargets(caster.body))continue;
        consider(&caster);
    }
    // A bottle back in view is nearby a frame before its fresh caster data
    // exists; keep the held copy until the fresh one is there.
    for(const auto& held:heldCasters){
        if(!held.body)continue;
        const auto* body=held.body.get();
        if(ProjectionTargets(body)&&std::any_of(fresh.begin(),fresh.end(),[&](const auto& c){return c.body==body;}))continue;
        consider(&held.caster);
    }
    const size_t keep=std::min(pooled,result.casters.size());
    std::partial_sort(pool.begin(),pool.begin()+keep,pool.begin()+pooled,
        [](const Ranked& a,const Ranked& b){return a.rank<b.rank;});
    for(size_t i=0;i<keep;++i){
        result.casters[result.count++]=pool[i].caster;
        shadowedBodies[i]=pool[i].caster->body;
    }
#else
    for(const auto& caster:bottleProjection.Casters(frame)){
        if((caster.light&&caster.light!=point.light)||!caster.body||!ProjectionTargets(caster.body))continue;
        if((result.origin-caster.body->world.translate).SqrLength()<result.radiusSquared){
            result.casters[result.count++]=&caster;
        }
    }
#endif
    return result;
}

bool WaitForPreviousProjectionReceiver(const RE::BSLight* competing,size_t competingCoverage){
    const auto* previous=bottleProjection.PreviousMaskLight(frame);
    if(!previous||previous==competing)return false;
    size_t previousCoverage=0;
    for(const auto& caster:bottleProjection.Casters(frame)){
        if(!caster.body||(caster.light&&caster.light!=previous)||!ProjectionTargets(caster.body))continue;
        if(bottleProjection.PreviousMaskLightReaches(caster.body)&&
           (!UsesNativeOpaqueShadow(caster.body)||!nativeOpaqueShadow.Covers(caster.body,previous,frame)))
            ++previousCoverage;
    }
    // The first opaque draw for another light would otherwise claim the one mask for
    // the whole frame. Keep the previous light when it can serve as many live casters.
    // If its receiver never draws, the prior mask expires and other lights can take over.
    return PreferPreviousProjectionReceiver(previousCoverage,competingCoverage);
}

void PrepareProjectionReceiver(ID3D11DeviceContext* ctx,const RE::BSRenderPass& pass,
                               ID3D11ShaderResourceView* mask,const RE::BSLight* point,
                               const ProjectionReceiverCandidates& candidates,bool openReceiver){
    std::array<const BottleProjection::Caster*,BottleProjection::maxPerFrame> eligible{};
    size_t count=0;
    bool needsTileLight=false;
    for(size_t i=0;i<candidates.count;++i){
        const auto* caster=candidates.casters[i];
        if(caster->light==point)needsTileLight=true;
        if(!UsesNativeOpaqueShadow(caster->body)||!nativeOpaqueShadow.Covers(caster->body,point,frame))
            eligible[count++]=caster;
    }
    if(!count&&!needsTileLight)return;
    bottleProjection.CaptureReceiverLight(ctx,frame,point,candidates.origin,candidates.radiusSquared,pass.geometry->world.translate);
    auto end=std::remove_if(eligible.begin(),eligible.begin()+count,
        [&](const auto* caster){return !bottleProjection.ReceiverReaches(caster->body,frame);});
    bottleProjection.BuildReceiverMask(ctx,frame,mask,{eligible.data(),size_t(end-eligible.begin())},openReceiver);
}

std::optional<UINT> openReceiverAtlasSlot;
#ifdef DBL_SKYRIM_VR
OpenReceiverSlots vrOpenReceiverSlots=VROverlayReceiverSlots;
// Set when Shader Bridge adds DBL's receiver instead of the overlay.
const ShaderBridge::Interface* vrReceiverBridge{};
int vrReceiverBridgeStatus=-1;
constexpr const char* vrReceiverPack="DBLOpenReceiver";

// Shader Bridge adds DBL's receiver to Open Shaders' Lighting shader while it
// compiles (Data/Shaders/ShaderBridge/Packs/DBLOpenReceiver.json), so the
// patched code is never on disk: ask Shader Bridge for the pack's registers
// and find Open Shaders' shadow atlas in the unpatched shader.
void UseShaderBridgeReceiver(){
    HMODULE dll=::GetModuleHandleW(L"ShaderBridge.dll");
    if(!dll)return;
    // Shader Bridge also runs with other frameworks, where DBL's pack has no
    // place to go. Say nothing there.
    if(!dbl::ShadersUseOpenPointShadowAtlas(L"Data/Shaders"))return;
    using GetFn=const ShaderBridge::Interface*(*)(std::uint32_t);
    auto get=reinterpret_cast<GetFn>(::GetProcAddress(dll,"ShaderBridge_GetInterface"));
    const ShaderBridge::Interface* bridge=get?get(1):nullptr;
    if(!bridge){SKSE::log::info("[DBL-receiver] Shader Bridge is loaded but gave no interface");return;}
    const char* version=bridge->GetBridgeVersion?bridge->GetBridgeVersion():"?";
    const int transmission=bridge->GetRegister(vrReceiverPack,"Transmission",ShaderBridge::kLighting);
    const int point=bridge->GetRegister(vrReceiverPack,"Point",ShaderBridge::kLighting);
    const int status=bridge->GetStatus(vrReceiverPack,ShaderBridge::kLighting);
    if(!BridgeReceiverSlotsValid(transmission,point)){
        SKSE::log::info("[DBL-receiver] Shader Bridge {}: no registers for DBL's receiver pack (t{} t{}, status {}); is the pack installed?",
            version,transmission,point,status);
        return;
    }
    if(!BridgePackMayBeIn(status)){
        SKSE::log::warn("[DBL-receiver] Shader Bridge {} left DBL's receiver pack out (status {}); see ShaderBridge.log",version,status);
        return;
    }
    const auto atlas=ShaderCompatibility::ProbeOpenAtlas(L"Data/Shaders");
    if(!atlas){
        SKSE::log::info("[DBL-receiver] Shader Bridge {} has DBL's receiver pack, but Open Shaders' point-light shadow atlas was not found",version);
        return;
    }
    openReceiverAtlasSlot=atlas;
    vrOpenReceiverSlots={unsigned(transmission),unsigned(point)};
    vrReceiverBridge=bridge;vrReceiverBridgeStatus=status;
    SKSE::log::info("[DBL-receiver] Open point-light receiver through Shader Bridge {}: t{} and t{} (pack status {}); native atlas at t{}",
        version,transmission,point,status,*atlas);
}
// Shader Bridge knows whether the pack went in only once a Lighting shader
// compiles. Log a change, so a pack it later leaves out shows in DBL's log.
void PollShaderBridgeReceiver(){
    if(!vrReceiverBridge)return;
    const int status=vrReceiverBridge->GetStatus(vrReceiverPack,ShaderBridge::kLighting);
    if(status==vrReceiverBridgeStatus)return;
    vrReceiverBridgeStatus=status;
    if(BridgePackMayBeIn(status))SKSE::log::info("[DBL-receiver] Shader Bridge: DBL's receiver pack status {}",status);
    else SKSE::log::warn("[DBL-receiver] Shader Bridge left DBL's receiver pack out (status {}); see ShaderBridge.log",status);
}
#endif

bool OpenShadowAtlasBound(ID3D11DeviceContext* context){
    if(!openReceiverAtlasSlot)return false;
    ComPtr<ID3D11ShaderResourceView> atlas;
    context->PSGetShaderResources(*openReceiverAtlasSlot,1,&atlas);
    if(!atlas)return false;
    D3D11_SHADER_RESOURCE_VIEW_DESC desc{};atlas->GetDesc(&desc);
    return desc.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D;
}

struct BottleReceiverMaskBinding {
    ID3D11DeviceContext* context;
    ComPtr<ID3D11ShaderResourceView> original;
    bool openBound{};
#ifdef DBL_SKYRIM_VR
    ComPtr<ID3D11ShaderResourceView> openPrevious[2];
#endif
    BottleReceiverMaskBinding(ID3D11DeviceContext* ctx,const RE::BSRenderPass* pass):context(ctx){
        if(!pass)return;
        try{
            const bool openReceiver=OpenShadowAtlasBound(ctx);
            const auto validateMask=[&](){
                dblui::ReceiverTimer timing(dblui::ReceiverStage::MaskValidation);
                return NativeSunShadow(ctx,openReceiver);
            };
            const auto affectsDraw=[&](){
                dblui::ReceiverTimer timing(dblui::ReceiverStage::LightMatching);
                if(openReceiver)return true;
                const auto* light=bottleProjection.ReceiverLight(frame);
                const auto count=std::min<std::size_t>(pass->numLights,kMaxProjectionPassLights);
                return light&&pass->sceneLights&&count&&std::find(pass->sceneLights,pass->sceneLights+count,light)!=
                    pass->sceneLights+count;
            };
            const LivePointLightEntry* point=nullptr;
            std::optional<ProjectionReceiverCandidates> candidates;
            auto* modified=bottleProjection.ModifiedMask(frame);
            if(modified){
                if(openReceiver!=bottleProjection.IsOpenMask(frame)||!affectsDraw())return;
            }else{
                if(!pass->sceneLights||!pass->numLights)return;
                dblui::ReceiverTimer timing(dblui::ReceiverStage::LightMatching);
                point=ProjectionReceiverLight(*pass);
                if(!point)return;
                candidates=FindProjectionReceiverCandidates(*point);
                if(!candidates->count)return;
            }
#ifdef DBL_SKYRIM_VR
            // NativeSunShadow attaches the frame's mask to VR draws whose t14 is
            // empty. A receiver gets the modified mask only where the engine bound one.
            // Open Shaders' overlay reads DBL's own slots, so only the
            // Community Shaders Expanded path needs the engine's mask and light list.
            ComPtr<ID3D11ShaderResourceView> engineMask;
            if(!openReceiver)ctx->PSGetShaderResources(14,1,&engineMask);
            if(!VRReceiverMaskUsable(openReceiver,engineMask!=nullptr,openReceiver||!BottleProjection::UnreadableLightList(ctx)))return;
#endif
            auto mask=validateMask();
            if(!mask)return;
            ComPtr<ID3D11BlendState> blend;
            ctx->OMGetBlendState(&blend,nullptr,nullptr);
            if(blend){
                D3D11_BLEND_DESC desc{};
                blend->GetDesc(&desc);
                if(desc.RenderTarget[0].BlendEnable)return;
            }
            if(point){
                const auto* rawPoint=static_cast<const RE::BSLight*>(point->light);
                if(WaitForPreviousProjectionReceiver(rawPoint,candidates->count)){
                    return;
                }
                PrepareProjectionReceiver(ctx,*pass,mask.Get(),rawPoint,*candidates,openReceiver);
                modified=bottleProjection.ModifiedMask(frame);
                if(!modified||!affectsDraw())return;
            }
            if(openReceiver){
#ifdef DBL_SKYRIM_VR
                // Skyrim VR: Lighting shaders without the overlay don't declare
                // these slots, so a view there is left over from another shader.
                // Put it back after the draw instead of skipping the shadow.
                ctx->PSGetShaderResources(vrOpenReceiverSlots.transmission,1,&openPrevious[0]);
                ctx->PSGetShaderResources(vrOpenReceiverSlots.point,1,&openPrevious[1]);
                ID3D11ShaderResourceView* transmission=modified;
                ID3D11ShaderResourceView* receiverLight=bottleProjection.OpenReceiverLightView();
                context->PSSetShaderResources(vrOpenReceiverSlots.transmission,1,&transmission);
                context->PSSetShaderResources(vrOpenReceiverSlots.point,1,&receiverLight);
#else
                ID3D11ShaderResourceView* reserved[2]{};
                ctx->PSGetShaderResources(115,2,reserved);
                const bool busy=reserved[0]||reserved[1];
                if(reserved[0])reserved[0]->Release();
                if(reserved[1])reserved[1]->Release();
                if(busy)return;
                ID3D11ShaderResourceView* views[]{modified,bottleProjection.OpenReceiverLightView()};
                context->PSSetShaderResources(115,2,views);
#endif
                openBound=true;
                static bool reported=false;
                if(!reported){reported=true;SKSE::log::info("[DBL-open-shadow] Open Shaders 2.25 point-light receiver active");}
            }else{
                original=std::move(mask);
                context->PSSetShaderResources(14,1,&modified);
#ifdef DBL_SKYRIM_VR
                static bool reportedBound=false;
                if(!reportedBound){
                    reportedBound=true;
                    SKSE::log::info("[DBL-VR-receiver] See-through bottle shadow applied, first on {}",pass->geometry?pass->geometry->name.c_str():"?");
                }
#endif
            }
        }catch(const std::exception& e){
            static bool reported=false;
            if(!reported){
                reported=true;
                SKSE::log::warn("[DBL-bottle-projection] Native mask fallback: {}",e.what());
            }
        }
    }
    ~BottleReceiverMaskBinding(){
        if(openBound){
#ifdef DBL_SKYRIM_VR
            ID3D11ShaderResourceView* restore[2]{openPrevious[0].Get(),openPrevious[1].Get()};
            context->PSSetShaderResources(vrOpenReceiverSlots.transmission,1,&restore[0]);
            context->PSSetShaderResources(vrOpenReceiverSlots.point,1,&restore[1]);
#else
            ID3D11ShaderResourceView* clear[2]{};
            context->PSSetShaderResources(115,2,clear);
#endif
        }
        if(original){
            auto* view=original.Get();
            context->PSSetShaderResources(14,1,&view);
        }
    }
};

// The receiver pass this draw belongs to. The tag can outlive its draw, so it
// counts only while the pass's own buffers are bound.
const RE::BSRenderPass* LiveReceiverPass(ID3D11DeviceContext* ctx,UINT count){
    if(!projectionReceiverPass||active||tmdReflectionBody||!runtimeCompat.AllowForeignPassProjection())return nullptr;
    if(projectionReceiverBuffers.Matches(ctx,count))return projectionReceiverPass;
    ReportVRGuard("a shadow receiver's draw used other buffers; drawn unchanged",projectionReceiverBuffers,ctx,count);
    projectionReceiverPass=nullptr;
    projectionReceiverBuffers={};
    return nullptr;
}
#ifdef DBL_SKYRIM_VR
// Skyrim VR with Light Limit Fix (its light list bound at t35): the native light
// constants the caustic reads are empty, but the bottle's pass still lists its
// scene lights. Scene light 0 is the sun or ambient; the first numShadowLights
// point lights after it cast shadows. The shadow mask channel is the VR
// BSShadowLight's maskIndex (0x580; 0x520 in SE).
// With Open Shaders the mask holds no point-light shadows: hand over the one
// chosen light without a channel, and set ignoreMask.
std::optional<NativeConstantSlice> LightLimitFixCausticLights(ID3D11DeviceContext* ctx,const RE::BSGeometry& g,BottleProjection::Constants& data,bool& ignoreMask){
    ignoreMask=false;
    ComPtr<ID3D11ShaderResourceView> cluster;
    ctx->PSGetShaderResources(35,1,&cluster);
    if(!cluster||!active||!active->sceneLights||active->numLights<2)return std::nullopt;
    const auto& pose=g.world;
    const float scale=std::abs(pose.scale);
    if(!(scale>0))return std::nullopt;
    const UINT shadowCount=std::min<UINT>(static_cast<uint8_t>(active->unk20),active->numLights-1u);
    std::array<BottleProjection::LocalLight,7> lights{};
    std::array<AtlasLight,7> choices{};
    UINT count=0,shadowed=0;
    for(UINT i=1;i<active->numLights&&count<lights.size();++i){
        const auto* light=active->sceneLights[i];
        if(!SceneHoldsLight(light)||!light->pointLight||!light->light)continue;
        const auto& node=*light->light;
        const auto& runtime=node.GetLightRuntimeData();
        const float radius=runtime.radius.x;
        if(!(radius>0)||!std::isfinite(radius))continue;
        int channel=-1;
        if(i<=shadowCount){
            const auto mask=*reinterpret_cast<const uint32_t*>(reinterpret_cast<const uint8_t*>(light)+0x580);
            if(mask<4)channel=int(mask);
        }
        // Shadowed lights come first in the native arrays; keep that order.
        if(channel>=0&&count!=shadowed)continue;
        const auto offset=node.world.translate-pose.translate;
        const auto& m=pose.rotate.entry;
        auto& out=lights[count++];
        for(int k=0;k<3;++k)out.position[k]=(m[0][k]*offset.x+m[1][k]*offset.y+m[2][k]*offset.z)/scale;
        out.radius=radius/scale;
        const float fade=runtime.fade*light->lodDimmer;
        out.color[0]=runtime.diffuse.red*fade;out.color[1]=runtime.diffuse.green*fade;out.color[2]=runtime.diffuse.blue*fade;
        out.channel=channel;
        choices[count-1]={light,radius,offset.Length(),
            .2126f*out.color[0]+.7152f*out.color[1]+.0722f*out.color[2],i<=shadowCount};
        if(channel>=0)++shadowed;
    }
    if(!count)return std::nullopt;
    if(!bottleProjection.EngineMaskHasPointShadows()){
        const auto pick=PickAtlasCausticLight({choices.data(),count},preferredReceiver.chosen);
        if(pick<count){
            lights[0]=lights[pick];lights[0].channel=-1;
            count=1;shadowed=0;
            ignoreMask=true;
        }
    }
    auto slice=bottleProjection.LocalLightConstants(ctx,lights.data(),count,shadowed);
    if(!slice)return std::nullopt;
    data.lighting.x=1;
    static bool reported=false;
    if(!reported){
        reported=true;
        const auto& l=lights[0];
        SKSE::log::info("[DBL-VR-caustic] Light Limit Fix: caustic lights built from the scene lights of {}: {} lights, {} shadowed; first local=[{:.1f} {:.1f} {:.1f}] radius={:.1f} color=[{:.2f} {:.2f} {:.2f}] channel={}",
            g.name.c_str(),count,shadowed,l.position[0],l.position[1],l.position[2],l.radius,l.color[0],l.color[1],l.color[2],l.channel);
    }
    return slice;
}
#endif
void PrepareBottleProjection(ID3D11DeviceContext* ctx,const RE::BSGeometry* g,const Profile& profile,
                             const GPU& gpu,const NativeConstantSlice* reflection,bool reflectionShadowed,
                             const RE::BSLight* point,SceneSnapshot* freshCapture){
    if(!runtimeCompat.AllowForeignPassProjection()||!ProjectionTargets(g)||gpu.bounds.w<2)return;
    // Use the full cavity profile for the shadow, including the shoulder and
    // neck. Its wide section only determines where to focus the caustic.
    const float radius=gpu.bounds.z;
    if(radius<=0)return;
    const int activeRings=std::clamp(int(gpu.bounds.w),0,16);
    float low=gpu.bounds.y,high=gpu.bounds.x;
    for(int i=0;i<activeRings;++i){
        if(gpu.rings[i].y<radius*.55f)continue;
        low=std::min(low,gpu.rings[i].x);
        high=std::max(high,gpu.rings[i].x);
    }
    const float outerRadius=radius/.95f;
    const float wall=outerRadius-radius;
    const float center=(gpu.bounds.x+gpu.bounds.y)*.5f;
    const float halfHeight=(gpu.bounds.y-gpu.bounds.x)*.5f+wall;
    const float glassOpacity=profile.visual.surface.z<=-1.f?0.f:std::clamp(profile.glassOpacity,0.f,1.f);
    const float glassExtinction=-std::log(std::max(1-glassOpacity,.01f))/(.1f*outerRadius);
    const bool liquidVisible=profile.visual.surface.y>-1.f&&profile.settings.fill>0;
    const float liquidOpacity=gpu.appearance.z;
    const float extinction=liquidVisible?(liquidOpacity>0||profile.visual.surface.w>.5f?
        -std::log(std::max(1-liquidOpacity,.005f))/(2*radius):gpu.color.w*.45f):0.f;
    const float peak=std::max({gpu.color.x,gpu.color.y,gpu.color.z,.01f});
    auto spectralExtinction=[&](float channel){return extinction*(1+.75f*(1-std::clamp(channel/peak,0.f,1.f)));};
    BottleProjection::Constants data{
        gpu.plane,{outerRadius,outerRadius,halfHeight,center},
        {spectralExtinction(gpu.color.x),spectralExtinction(gpu.color.y),spectralExtinction(gpu.color.z),0},
        {glassExtinction,0.f,liquidVisible&&glassOpacity<1.f?.9f:0.f,8*outerRadius},
        {},{(unsigned(gpu.eye.w)&8u)?1.f:0.f,0,0,0},
        {gpu.bounds.w,wall,(low+high)*.5f,glassOpacity>=1.f?1.f:0.f},{}
    };
    std::copy_n(gpu.rings,16,data.rings);
    // Projection rays are in mesh space. Convert both world-unit limits.
    const float scale=std::abs(g->world.scale);
    if(scale>0.f){
        data.controls.w=std::min(data.controls.w,32.f/scale);
        data.absorption.w=std::min(data.controls.w,8.f/scale);
    }else data.controls.z=0;
    if(extinction<=0&&glassOpacity<=0&&data.controls.z<=0)return;
    bottleProjection.RememberCaster(g,frame,data,point);
#ifdef DBL_SKYRIM_VR
    preferredReceiver.Note(*g,frame);
    HoldCaster(g,data);
    if(active){
        // Read the mask around this bottle for later light choices. Bottles
        // that had a glass shadow lately are read every frame; others in turn.
        const bool priority=std::find(shadowedBodies.begin(),shadowedBodies.end(),g)!=shadowedBodies.end()||
            std::find(previousShadowedBodies.begin(),previousShadowedBodies.end(),g)!=previousShadowedBodies.end();
        const V4 base{0,0,data.body.w-data.body.z,std::max(data.body.x,data.body.y)*1.5f};
        bottleProjection.ProbeLightReach(ctx,g,frame,base,ShadowMaskChannels(*active),priority);
    }
#endif
    static bool loggedCaster=false;
    if(!loggedCaster){
        loggedCaster=true;
        SKSE::log::info("[DBL-shadow-caster] registered {} on main scene",g->name.c_str());
    }
    if(data.controls.z<=0)return;
    const bool useReceiver=!reflection&&bottleProjection.ReceiverReaches(g,frame)&&
        (!point||point==bottleProjection.ReceiverLight(frame));
    const bool mayHaveLight=CausticMayHaveLight(active,WorldProjectionLights(),g->world,data.body,reflectionShadowed||useReceiver);
    try{
        const auto* renderer=mayHaveLight?RE::BSGraphics::Renderer::GetRendererData():nullptr;
#ifdef DBL_SKYRIM_VR
        // NativeSunShadow attaches the frame's mask to VR bottle draws whose t14
        // is empty. A caustic keeps to shadowed lights only under a mask the
        // engine bound itself, as in SE.
        ComPtr<ID3D11ShaderResourceView> engineMask;
        ctx->PSGetShaderResources(14,1,&engineMask);
        const bool nativeMask=engineMask&&NativeSunShadow(ctx);
#else
        const bool nativeMask=bool(NativeSunShadow(ctx));
#endif
        const bool directLightMask=mayHaveLight&&(reflectionShadowed||nativeMask);
#ifdef DBL_SKYRIM_VR
        static bool reportedLights=false;
        if(!reportedLights&&active){
            reportedLights=true;
            unsigned points=0;
            for(unsigned i=0;active->sceneLights&&i<active->numLights;++i)
                if(SceneHoldsLight(active->sceneLights[i])&&active->sceneLights[i]->pointLight)++points;
            SKSE::log::info("[DBL-VR-caustic] First caustic attempt on {}: pass_lights={} point_lights={} may_have_light={} light_mask={} donor={} local_lights={}",
                g->name.c_str(),active->numLights,points,mayHaveLight,directLightMask,bool(reflection),data.lighting.x>0);
        }
#endif
        // Nearby targets are fixed for the frame.
        const bool multiple=bool(nearbyProjections[1].body);
#ifdef DBL_SKYRIM_VR
        if(mayHaveLight&&!causticSlots.Allow(g,PlayerDistance(*g),frame,bottleProjection.CausticCount(frame)))return;
        bool ignoreMask=false;
        const auto llfLights=renderer?LightLimitFixCausticLights(ctx,*g,data,ignoreMask):std::nullopt;
        ignoreMask=ignoreMask&&llfLights;
        bottleProjection.Prepare(ctx,renderer,g,frame,data,ignoreMask?nullptr:reflection,directLightMask,useReceiver&&!ignoreMask,multiple,
                                 freshCapture,mayHaveLight,llfLights?&*llfLights:nullptr,ignoreMask);
#else
        bottleProjection.Prepare(ctx,renderer,g,frame,data,reflection,directLightMask,useReceiver,multiple,freshCapture,mayHaveLight);
#endif
    }catch(const std::exception& e){
        static bool reported=false;
        if(!reported){
            reported=true;
            SKSE::log::warn("[DBL-bottle-projection] Projection skipped: {}",e.what());
        }
    }
}
// Skyrim VR draws bottles with DrawIndexedInstanced, one instance per eye. The
// renderer submits through oldDraw, so during an instanced bottle draw every
// native submission, including DBL's own liquid draw, keeps the same instancing.
using DrawInstancedFn=void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,UINT,UINT,INT,UINT);
struct InstancedCall{DrawInstancedFn original;UINT instances,startInstance;};
thread_local const InstancedCall* instancedCall=nullptr;
void DrawBottleInstanced(ID3D11DeviceContext* ctx,UINT count,UINT instances,UINT start,INT base,UINT startInstance,DrawInstancedFn original);
void CaptureVRFittingDraw(ID3D11DeviceContext* ctx,UINT count);
bool EnterVRDraw(ID3D11DeviceContext* ctx);
bool DrawTmdInstanced(ID3D11DeviceContext* ctx,UINT count,UINT instances,UINT start,INT base,UINT startInstance,DrawInstancedFn original);
bool render(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base,NativeGlassOrder& glassOrder) {
    if(!active||!profile)return false;
    auto* g=active->geometry;
    if(!vs||count!=profile->indices)return false;
    ForwardBindings native;bool captured=forwardDraws.enabled&&forwardDraws.optimized;
    ComPtr<ID3D11Buffer> vb,geometry,perFrame; UINT stride{},offset{};
    if(captured){native.read(ctx,true);stride=native.stride;geometry=native.vsCB[1];perFrame=native.vsCB[2];}
    else {ctx->IAGetVertexBuffers(0,1,&vb,&stride,&offset);
        ctx->VSGetConstantBuffers(2,1,&geometry);ctx->VSGetConstantBuffers(12,1,&perFrame);}
    if((stride!=32&&!(profile->nativeGlassPrototype&&stride==28))||!geometry||!perFrame)return false;
    D3D11_RENDER_TARGET_VIEW_DESC lodDesc{};ComPtr<ID3D11RenderTargetView> primaryView;
    bool immediateTargets=true,hdrWorldLayout=false;
    if(profile->nativeGlassPrototype){
        if(!NativeGlassBinding::Eligible(ctx,lodDesc,profile->authoredGlass,primaryView.GetAddressOf()))return false;
        if(!IsBlendableColorFormat(lodDesc.Format))return false;
    }else{
        immediateTargets=supportedTargets(ctx,&lodDesc,primaryView.GetAddressOf(),true,&hdrWorldLayout);
    }
    auto* ui=RE::UI::GetSingleton();
#ifdef DBL_SKYRIM_VR
    // VR has no separate inventory render: the preview model is drawn in the
    // world pass with the rest of the scene and keeps world refraction and
    // glass. Only its motion follows the menu, which pauses the game.
    const bool vrPreviewModel=ui&&ui->IsItemMenuOpen()&&IsInventoryPreview(g);
    const bool inventoryPreview=false;
#else
    const bool inventoryPreview=inInventory3DRender||
        (!originalInventoryRender&&ui&&ui->IsItemMenuOpen()&&IsInventoryPreview(g));
#endif
    const bool mainScene=!inventoryPreview&&IsMainSceneTarget(primaryView.Get());
    const bool beforeUpscaling=preUpscaleHookInstalled&&mainScene&&!profile->nativeGlassPrototype;
    const bool allowHdr16=mainScene&&!profile->nativeGlassPrototype&&
        (preUpscaleHookInstalled||nativePostProcessingHookInstalled||originalHDRRender!=nullptr);
    // Replay into MAIN only. Keep auxiliary deferred/TAA/alpha targets outside DBL's draw
    // consistently across all forward-rendered bottle profiles (Vanilla, Medieval Spirits, Vergi's, etc.).
    const bool reverseWorld=mainScene&&!profile->nativeGlassPrototype&&UsesBottledWorldGlassDepth(ctx);
    if(!profile->nativeGlassPrototype&&
       !CanEnterForwardBottleRender(immediateTargets,hdrWorldLayout,reverseWorld,mainScene,
                                    forwardDraws.enabled,opticalBuffers.failed,opticalBuffers.boundaryMissing)){
        return false;
    }
    const auto& t=g->world; if(t.scale<=.0001f)return false;
    
    BeginBubbleFrame(ctx); SelectHeld(g); if(selectedVisual && g==selectedGeometry.get())profile=&*selectedVisual;
    if(profile->shieldWetParticles&&profile->visual.nativeAlpha>=1.f&&profile->visual.surface.z==0){
        return true;
    }
    auto& inst=instances[g]; inst.owner.reset(g); inst.lastActiveUnpaused=unpausedClock;
    const bool clearInventoryGlass=inventoryPreview&&profile->neutralGlassTint;
    // Deduplicate native-glass liquid per pass domain so an ENB reflection or
    // auxiliary pass can never latch nativeGlassFrame and skip the kMAIN world draw.
    const bool sameNativePass=mainScene?(inst.nativeGlassFrame==frame)
        :(inventoryPreview?(inst.nativeGlassInventoryFrame==frame)
                          :(inst.nativeGlassAuxFrame==frame&&inst.nativeGlassAuxTarget==primaryView.Get()));
    if(profile->nativeGlassPrototype&&sameNativePass){
        glassOrder.previewReplaced=clearInventoryGlass&&inst.inventoryGlassFrame==frame&&IsNativeGlassColorPass(ctx);
        return glassOrder.previewReplaced;
    }
    bool previewNativeGlass=clearInventoryGlass&&profile->authoredGlass&&profile->nativeLiquidGlow&&
                            IsNativeGlassColorPass(ctx);
    auto* liquidProperty=profile->nativeGlassPrototype?NativeLiquidProperty(g):nullptr;
    auto* liquidMaterial=liquidProperty?static_cast<RE::BSLightingShaderMaterialBase*>(liquidProperty->material):nullptr;
    ComPtr<ID3D11ShaderResourceView> nativeLiquid,nativeGlow;
    // Authored bottle bodies can anchor plain-colored liquid without a donor mesh.
    if(profile->nativeGlassPrototype&&(!profile->authoredGlass||profile->liquidTexture>0)){
        if(liquidMaterial)nativeLiquid=NativeTextureView(liquidMaterial->diffuseTexture.get());
        if(!nativeLiquid)return false;
    }
    double time=now(); Vec pos{t.translate.x,t.translate.y,t.translate.z};
#ifdef DBL_SKYRIM_VR
    bool previewMotion=vrPreviewModel;
#else
    bool previewMotion=inventoryPreview;
#endif
    const bool simulationPaused=ui&&ui->GameIsPaused()&&!previewMotion;
    bool worldDistance=false;
    float detailWeight=1,effectWeight=1,lodDistance=0;std::array<float,20> effectWeights;effectWeights.fill(1);
    if(mainScene){
        auto* camera=RE::PlayerCamera::GetSingleton();
        if(camera&&camera->cameraRoot){
            worldDistance=true;
            auto eye=camera->cameraRoot->world.translate;
            float distance=nuka::Length(pos-Vec{eye.x,eye.y,eye.z});lodDistance=distance;
            auto fade=[](float x,float a,float b){float t=std::clamp((x-a)/(b-a),0.f,1.f);return 1-t*t*(3-2*t);};
            for(int k=0;k<20;++k)effectWeights[k]=distanceTuning.Weight(k,distance);
            detailWeight=effectWeights[1];effectWeight=DistanceTuning::LiquidActivity(effectWeights);
        }
    }
    bool preview=!worldDistance;
    const bool isHeld=preview||GrabbedBottle(g);
    if(worldDistance){
        const unsigned maxActive=dblui::MaxActiveBottles();
        if(maxActive>0){
            activeBottleBudget.Observe(g,lodDistance,isHeld);
            if(!activeBottleBudget.Allows(g,isHeld,maxActive))return false;
        }
    }
    float budgetRadius=std::max(g->worldBound.radius,profile->settings.base.rings[0].z*t.scale);
    float pixels=preview||lodDistance<=budgetRadius?1024:2*budgetRadius/std::max(lodDistance-budgetRadius,.001f)*bubblePixelScale;
    const auto& settings=profile->settings;
    bool bubbleActive=settings.fill>0&&settings.fill<1;
    inst.bubbleRequest={reinterpret_cast<std::uintptr_t>(g),pixels,lodDistance,isHeld,
        {bubbleActive&&effectWeights[2]>0&&settings.shakingBubbles>0?(settings.baseline>0?32u:64u):0u,
         bubbleActive&&effectWeights[3]>0&&settings.foamStrength>0&&settings.intensity>0?64u:0u,
         bubbleActive&&effectWeights[2]>0&&settings.baseline>0?32u:0u},{0,0,0}};
    inst.bubbleSeen=frame;
    Vec bottleUp=nuka::Normalize(localDirection(t,{0,0,1}));
    float simulationWeight=distanceTuning.Weight(20,lodDistance);
    effectWeights[5]*=simulationWeight;effectWeights[6]*=simulationWeight;effectWeight*=simulationWeight;
    bool outsideSimulation=lodDistance>512;
    bool resuming=inst.suspended&&!outsideSimulation;
    if(outsideSimulation){
        if(!inst.hasPose){inst.constants=profile->distant;inst.constants.plane=RestingPlane(inst,*profile,bottleUp);inst.lastPose.Capture(inst.constants,inst.motion.time);inst.hasPose=true;}
        inst.suspended=true;inst.schedule={};inst.time=time;inst.position=pos;inst.frame=frame;
    }
    else if(effectWeight==0){inst.suspended=false;inst.hasPose=false;inst.constants=profile->distant;inst.constants.plane=RestingPlane(inst,*profile,bottleUp);inst.time=time;inst.position=pos;inst.frame=frame;inst.distant=true;inst.schedule={};}
    else if(inst.frame!=frame) {
        if(resuming){
            // No catch-up for time spent outside the simulation range. Re-enter
            // from the displayed pose; new motion interpolates from this state.
            double clock;inst.lastPose.Apply(inst.constants,clock);inst.previous=inst.lastPose;
            inst.suspended=false;inst.distant=false;inst.time=time;inst.schedule={};inst.schedule.interval=SimulationSchedule::Interval(lodDistance);
            inst.translation={};inst.emission={};inst.motion.lastUp=bottleUp;
        }
        if(inst.distant){inst.motion={};inst.translation={};inst.emission={};inst.time=0;inst.distant=false;}

        const float rawDt=(inst.time>0&&std::isfinite(time-inst.time))?float(time-inst.time):0.f;
        float dt=rawDt; Vec acceleration{};
        Vec up=bottleUp;
        const float maxTravel=std::max(100.f,4500.f*std::max(rawDt,0.f));
        if(!(rawDt>0.f&&rawDt<.25f&&(previewMotion||nuka::Length(pos-inst.position)<maxTravel))){dt=0;inst.motion.lastUp=up;}
        else dt=std::min(rawDt,.05f);
        if(simulationPaused)dt=0;
        // The menu moves the model when zooming or recentering its preview. Only
        // the bottle's rotation should drive the liquid in this view.
        const Vec motionPosition=previewMotion?Vec{}:pos;
        acceleration=localDirection(t,inst.translation.Sample(motionPosition,dt,dt>0));
        Vec right=nuka::Normalize(localDirection(t,{1,0,0}));
        inst.emission.Sample(inst.motion,right,up,
            motionPosition,{0,0,1},1/t.scale,dt,isHeld,dt>0,g);
        bool moved=(!previewMotion&&nuka::Length(pos-inst.position)>TranslationMotion::movementThreshold)||
            nuka::Length(up-inst.observedUp)>.0001f||nuka::Length(right-inst.observedRight)>.0001f;
        inst.observedUp=up;inst.observedRight=right;
        bool tick=!resuming&&inst.schedule.Tick(dt,lodDistance,moved,dt==0);
        nuka::ApplyBubbleLimits(inst.motion,inst.bubbleQuota);
        if(tick){
        inst.motion.restWorldThreshold=.1f;inst.motion.worldScale=t.scale;
        float simulationDt=inst.schedule.Consume();
        inst.previous.Capture(inst.constants,inst.motion.time);
        nuka::SimulationTimings timings{};
        const bool detail=effectWeights[2]>0||effectWeights[3]>0||effectWeights[4]>0;
        int steps=simulationDt<=dt?1:std::max(1,int(std::ceil(simulationDt/.05f)));
        const Vec startUp=inst.motion.lastUp;
        for(int step=0;step<steps;++step){nuka::SimulationTimings part{};
            Vec stepUp=up;
            if(steps>1){
                const float subAlpha=float(step+1)/float(steps);
                const Vec lerped=startUp+(up-startUp)*subAlpha;
                stepUp=nuka::Dot(lerped,lerped)>1e-6f?nuka::Normalize(lerped):up;
            }
            inst.constants=nuka::Simulate(profile->settings,inst.motion,acceleration,stepUp,simulationDt/steps,detail,isHeld,1.f,dblui::Extensive()?&part:nullptr);
            if(dblui::Extensive())for(unsigned k=0;k<7;++k)timings[k]+=part[k];
        }
        if(inst.schedule.interval==0||dt==0)inst.previous.Capture(inst.constants,inst.motion.time);
        dblui::AddSimulation(timings,inst.constants.bubbleCount);
        } // simulation tick; input sampling above remains per frame
        inst.position=pos;inst.time=time;inst.frame=frame;
    }
    GPU gpu=BuildLiquidGPU(inst,profile,bottleUp,outsideSimulation,resuming,detailWeight,effectWeight,effectWeights);
    // View rays use the native draw matrix. The absolute anchor is used only
    // to sample framework shadow maps, which are stored in world coordinates.
    if(worldDistance&&communityLighting.layout)gpu.eye={t.translate.x,t.translate.y,t.translate.z,gpu.eye.w};
    if(profile->bulkLiquidTexture){
        auto n=inst.textureSlosh.Sample(frame,time,simulationPaused,{gpu.plane.x,gpu.plane.y,gpu.plane.z});
        const auto& shape=profile->settings.base;
        float pivot=float(shape.rings[0].x+profile->designedHeight*(shape.rings[shape.ringCount-1].x-shape.rings[0].x));
        gpu.liquidTexturePlane={n[0],n[1],n[2],pivot};
    }
    using MaterialFeature=RE::BSShaderMaterial::Feature;
    auto materialFeature=MaterialFeature::kNone;
    RE::NiSourceTexture* authoredEnvironment=nullptr;
    if(auto* prop=GeometryLightingProperty(g)){
        auto* mat=static_cast<RE::BSLightingShaderMaterialBase*>(prop->material);
        auto* body=mat;
        // Stock Skyrim's default technique supplies model-space constants.
        // A native liquid texture donor does not determine the active technique.
        if(mat->GetFeature()==MaterialFeature::kDefault)gpu.eye.w+=8.f;
        if(liquidMaterial)mat=liquidMaterial;
        if(profile->nativeLiquidGlow && liquidMaterial && liquidProperty->emissiveColor){
            const auto& color=*liquidProperty->emissiveColor;
            gpu.emissionColor={color.red,color.green,color.blue,1};
            gpu.liquidEffects.x=std::max(0.f,liquidProperty->emissiveMult);
            if(mat->GetFeature()==MaterialFeature::kGlowMap){
                auto* glow=static_cast<RE::BSLightingShaderMaterialGlowmap*>(mat);
                nativeGlow=NativeTextureView(glow->glowTexture.get());
                if(nativeGlow)gpu.emissionColor.w=2;
            }
        }
        auto* shell=previewNativeGlass?body:mat;
        materialFeature=shell->GetFeature();
        if(worldDistance&&GlassSceneColor::layout.flag==128&&materialFeature==MaterialFeature::kEnvironmentMap)
            authoredEnvironment=static_cast<RE::BSLightingShaderMaterialEnvmap*>(shell)->envTexture.get();
        if(profile->liquidNativeUV)gpu.liquidAnimation={mat->texCoordOffset[0].x,mat->texCoordOffset[0].y,mat->texCoordScale[0].x,mat->texCoordScale[0].y};
        gpu.authoredSpec={shell->specularColor.red*shell->specularColorScale,shell->specularColor.green*shell->specularColorScale,shell->specularColor.blue*shell->specularColorScale,std::clamp(shell->specularPower,1.f,1024.f)};
    }
    if(profile->independentLiquidAnimation){
        auto scrollOffset=inst.liquidScroll.Sample(frame,time,simulationPaused,reinterpret_cast<std::uintptr_t>(g),profile->liquidScrollRate);
        gpu.liquidIndependentAnimation=gpu.liquidAnimation;
        gpu.liquidIndependentAnimation.x=scrollOffset[0];gpu.liquidIndependentAnimation.y=scrollOffset[1];
    }
    const bool floatingMain=lodDesc.Format==DXGI_FORMAT_R11G11B10_FLOAT||
                            lodDesc.Format==DXGI_FORMAT_R16G16B16A16_FLOAT;
    const bool frameworkMainScene=worldDistance&&floatingMain&&GlassSceneColor::layout.flag;
    const bool frameworkMainGlass=frameworkMainScene&&!profile->liquidOnly;
    ComPtr<ID3D11SamplerState> baseSampler;
    for(UINT slot=0;slot<2;slot++){
        ComPtr<ID3D11ShaderResourceView> texture;ComPtr<ID3D11SamplerState> textureSampler;
        if(captured){texture=native.textures[slot];textureSampler=native.samplers[slot];}
        else {ctx->PSGetShaderResources(slot,1,&texture);ctx->PSGetSamplers(slot,1,&textureSampler);}
        if(slot==0)baseSampler=textureSampler;
        if(!texture)continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};texture->GetDesc(&d);
        if(d.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D)continue;
        if(slot==0&&frameworkMainGlass&&(profile->neutralGlassTint||profile->clearGlassDiffuse)&&GlassSceneColor::HardwareDecodesSRGB(d.Format))
            gpu.eye.w=float(unsigned(gpu.eye.w)|GlassSceneColor::linearWearTextureFlag);
        if(textureSampler)gpu.eye.w+=float(1u<<slot);
        else if(slot==1&&baseSampler){
            // CS-derived and UI lighting shaders can share the color sampler with the normal map.
            gpu.eye.w+=2.f+64.f;
        }
    }
    previewNativeGlass=previewNativeGlass&&(unsigned(gpu.eye.w)&1u);
    if(clearInventoryGlass)gpu.liquidMaterial.x=float(unsigned(gpu.liquidMaterial.x)|4u);
    if(previewNativeGlass){
        // The RUSTIC preview borrows the original glass alpha for wear.
        // Its animated liquid donor remains a separate input.
        gpu.liquidMaterial.x=float((unsigned(gpu.liquidMaterial.x)&~1u)|8u);
        gpu.appearance.x=profile->glassOpacity;
        gpu.appearance.y=0;
    }
    // Reuse the current native draw's pixel constants/resources without copying
    // or rebinding them. Missing inputs retain the approved Test5 appearance.
    NativeConstantSlice lightingSlice,materialSlice;
    if(captured){
        lightingSlice={native.psCB[1],native.psFirst[1],native.extended?native.psCount[1]:D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT};
        materialSlice={native.psCB[0],native.psFirst[0],native.extended?native.psCount[0]:D3D11_REQ_CONSTANT_BUFFER_ELEMENT_COUNT};
    }else{
        auto* ext=ExtendedContext(ctx);
        lightingSlice.Read(ctx,ext,false,2);
        materialSlice.Read(ctx,ext,false,1);
    }
    if(lightingSlice.Contains(30))gpu.glass.w=1;
    ComPtr<ID3D11ShaderResourceView> environment;ComPtr<ID3D11SamplerState> sampler;
    if(captured){environment=native.textures[2];sampler=native.samplers[2];}
    else {ctx->PSGetShaderResources(4,1,&environment);ctx->PSGetSamplers(4,1,&sampler);}
    if(gpu.glass.w&&environment&&sampler&&materialSlice.Contains(3)){
        D3D11_SHADER_RESOURCE_VIEW_DESC d{};environment->GetDesc(&d);
        if(UseNativeEnvironment(materialFeature,d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURECUBE)){
            gpu.glass.w=2;
            // A framework can bind its own cube in place of the material's texture.
            if(authoredEnvironment&&NativeTextureView(authoredEnvironment).Get()==environment.Get())
                gpu.eye.w=float(unsigned(gpu.eye.w)|GlassSceneColor::authoredEnvironmentFlag);
        }
    }
    auto& sceneSnapshot=profile->nativeGlassPrototype?nativeGlassSnapshot: ::sceneSnapshot;
    const auto capturesBefore=sceneSnapshot.captures;
    RefractionCamera refractionCamera;
    bool lateDraw=false;
    // The immediate shader cannot take the unfamiliar auxiliary layout.
    // While HDR is unavailable, use the same isolated MAIN forward replay
    // on this draw. Other bottles keep their existing fallback.
    const bool replayNow=!immediateTargets&&reverseWorld&&opticalBuffers.boundaryMissing;
    NativeConstantSlice glassColor;
    const NativeConstantSlice* pendingGlassColor=nullptr;
    bool bindLiveGlassColor=false;
    bool previewRefraction=false;
    const bool clusteredLighting=worldDistance&&gpu.glass.w>=1&&effectWeights[13]>0;
    { // GPU commands are timed at their submission sites, not around CPU setup.
    try{
        lateDraw=!vrStereo&&!profile->nativeGlassPrototype&&
            opticalBuffers.prepare(ctx,mainScene?primaryView.Get():nullptr,frame,gpu.refraction,gpu.viewport,
                                   reverseWorld,replayNow,beforeUpscaling,allowHdr16);
    }catch(const std::exception& e){opticalBuffers.failed=true;SKSE::log::error("Optical producer unavailable; immediate fallback: {}",e.what());}
    if(!immediateTargets&&!hdrWorldLayout&&!lateDraw){
        return false;
    }
    gpu.bubbleInfo.z=lateDraw?1.f:0.f;
    if constexpr(vrStereo)if(!lateDraw&&vrTraceBudget>0){
        // VR draws every bottle directly. Give it the screen-size trace budget
        // that late draws use; the shader scales the projected size by .w.
        UINT viewports=1;D3D11_VIEWPORT vp{};ctx->RSGetViewports(&viewports,&vp);
        if(viewports==1&&vp.Width>0&&vp.Height>0){gpu.bubbleInfo.z=1;gpu.bubbleInfo.w=vrTraceBudget;gpu.viewport={vp.TopLeftX,vp.TopLeftY,vp.Width,vp.Height};}
    }
    // VR draws world bottles directly; give them the same distance weights as
    // SE's late-drawn world bottles instead of full detail at every distance.
    ApplyLiquidDrawDistance(gpu,effectWeights,lateDraw,(profile->nativeGlassPrototype||vrStereo)&&worldDistance);
    // CS-family lighting uses world-space PerGeometry even when DBL cannot
    // consume its clustered lights. Verify the live framework binding before
    // changing the native fallback's space. Keep this independent of glass
    // opacity and the availability of a replay scene-color buffer.
    const bool checkWorldLighting=worldDistance&&gpu.glass.w>=1&&(unsigned(gpu.eye.w)&8u);
    const bool needGlassColor=frameworkMainScene;
    if(GlassSceneColor::layout.flag&&(checkWorldLighting||needGlassColor)){
        if(GlassSceneColor::Read(ctx,ExtendedContext(ctx),glassColor)){
            if(checkWorldLighting)gpu.eye.w=float(unsigned(gpu.eye.w)&~8u);
            if(needGlassColor){
                const bool replay=lateDraw&&forwardDraws.enabled;
                bindLiveGlassColor=!replay;
                if(replay&&forwardDraws.optimized&&forwardDraws.optimizeLightingCopies&&clusteredLighting&&
                   !forwardDraws.glassColor.buffer&&!communityLighting.ready&&communityLighting.canShareGlassColor())
                    pendingGlassColor=&glassColor;
                else if(!replay||forwardDraws.captureGlassColor(ctx,glassColor))
                    gpu.eye.w=float(unsigned(gpu.eye.w)|GlassSceneColor::layout.flag);
            }
        }
    }
    if(lateDraw)sceneSnapshot.status=forwardDraws.enabled?"pre-HDR forward resolve; shared final scene snapshot":"separate optical buffers";
    else if(inventoryPreview){
        gpu.refraction={};
        if(CanRefractInventory(*profile)&&gpu.appearance.y<=.5f){
            previewRefraction=inventoryScene.Bindable(ctx,primaryView.Get(),frame,gpu.refraction,gpu.viewport);
            if(!previewRefraction){
                // Some frameworks keep the world framebuffer separate while
                // the entire model is still waiting to composite from its UI target.
                if(auto* renderer=RE::BSGraphics::Renderer::GetRendererData()){
                    const auto& framebuffer=renderer->renderTargets[RE::RENDER_TARGET::kFRAMEBUFFER];
                    inventoryScene.Capture(ctx,framebuffer.RTV,framebuffer.texture,frame,primaryView.Get());
                    previewRefraction=inventoryScene.Bindable(ctx,primaryView.Get(),frame,gpu.refraction,gpu.viewport);
                }
            }
            if(previewRefraction){
                static bool reported=false;
                if(!reported){reported=true;SKSE::log::info("[DBL-inventory] Using a pre-model scene with {} mip levels",inventoryScene.mipLevels);}
            }
        }
        // The native UI pass expects display-encoded color. Keep it separate
        // from the world exposure flags and the verified refraction path.
        if(!previewRefraction&&gpu.glass.w>=1&&GlassSceneColor::layout.flag==128){
            bindLiveGlassColor=GlassSceneColor::Read(ctx,ExtendedContext(ctx),glassColor);
            if(bindLiveGlassColor)gpu.eye.w=float(unsigned(gpu.eye.w)|GlassSceneColor::inventoryOutputFlag);
        }
    }
    else if(profile->DirectNativeLiquid()){
        // Draw liquid on the native glass boundary, immediately before glass.
        // Empty pixels alpha-blend away. No captured glass/background is
        // sampled, so the native shell cannot be refracted or fogged twice.
        gpu.refraction={};
    }else try{
        if constexpr(vrStereo){
            // VR: one shared snapshot per frame. A per-bottle copy of the double-wide
            // stereo target is too costly; the shader clamps lookups to each eye's half.
            // The refraction camera reads one view's constants, so VR doesn't use it.
            sceneSnapshot.captureShared(ctx,frame,gpu.refraction,gpu.viewport);
        }else
        if(profile->nativeGlassPrototype){
            if(profile->nativeGlassPrototype&&worldDistance)refractionCamera.read(ctx);
            const bool refreshHeld=g->name=="DBL_SSE_TMDWinery_winebottle01jessica"||
                (mainScene&&g->name=="DBL_SSE_XMead_Ashfire");
            const bool refresh=refreshHeld&&GrabbedBottle(g);
            const auto* camera=refractionCamera.camera.buffer?&refractionCamera:nullptr;
            sceneSnapshot.captureShared(ctx,frame,gpu.refraction,gpu.viewport,refresh,camera);
        }else if(reverseWorld){
            refractionCamera.read(ctx);
            const auto* camera=refractionCamera.camera.buffer?&refractionCamera:nullptr;
            sceneSnapshot.capture(ctx,gpu.refraction,gpu.viewport,false,false,camera,true);
        }else sceneSnapshot.capture(ctx,gpu.refraction,gpu.viewport);
    }catch(const std::exception& e){gpu.refraction={};sceneSnapshot.status=e.what();}
    if(worldDistance&&!lateDraw){
        if(gpu.viewport.z<=0.f||gpu.viewport.w<=0.f){
            UINT vpCount=1;D3D11_VIEWPORT activeVp{};ctx->RSGetViewports(&vpCount,&activeVp);
            if(vpCount==1&&activeVp.Width>0.f&&activeVp.Height>0.f)gpu.viewport=ViewportArea(activeVp);
        }
        if(gpu.viewport.z>0.f&&gpu.viewport.w>0.f)gpu.bubbleInfo.z=1.f;
    }
    }
    auto* knownCtx1=native.extended?native.extended.Get():ExtendedContext(ctx);
    CSFrameLighting::Bindings liveCS;
    const bool useLiveCS=clusteredLighting&&(!lateDraw||!forwardDraws.enabled)&&
        communityLighting.live(ctx,knownCtx1,liveCS);
    if(useLiveCS)gpu.eye.w=float(unsigned(gpu.eye.w)|4u);
    const FittingSample* fitting=nullptr;
    bool reflectionShadowed=false;
    // VR: bottle projection assumes one view, so it stays off in the stereo build.
    // The screen shadow mask is double-wide like the main target, so each eye's
    // pixels already address their own half. TMD's reflection lighting is read at
    // VR's per-eye light layout (fittingLightingRegisters).
    const NativeConstantSlice* reflectionLighting=profile->authoredGlass?
        tmdReflections.Lighting(ctx,g,&reflectionShadowed,fittingLightingRegisters):nullptr;
    const NativeConstantSlice* borrowedLight=nullptr;
    if(worldDistance&&effectWeights[13]>0){
        auto* player=RE::PlayerCharacter::GetSingleton();
        auto* cell=player?player->GetParentCell():nullptr;
        if(cell&&cell->IsInteriorCell()){
            gpu.liquidEffects.w=1-profile->liquidInteriorPointLightScattering;
            if(profile->nativeGlassPrototype&&!(unsigned(gpu.eye.w)&4u)){
                RegisterElSopaFitting(g);
                const auto it=fittingSamples.find(g);
                if(it!=fittingSamples.end()&&it->second.seen==frame){
                    fitting=&it->second;
                    const auto relative=t.Invert()*fitting->transform;
                    for(int i=0;i<3;++i){
                        const auto& row=relative.rotate.entry[i];
                        gpu.fittingRows[i]={row[0]*relative.scale,row[1]*relative.scale,row[2]*relative.scale,relative.translate[i]};
                    }
                    gpu.fittingPosition.x=fitting->pose?1.f:0.f;
                    if(fitting->pose&&dblui::Extensive()){
                        static std::unordered_set<std::string> reported;
                        if(reported.emplace(g->name.c_str()).second)
                            SKSE::log::info("[DBL-fitting] Bound same-frame fitting lighting and pose for {}",g->name.c_str());
                    }
                    gpu.fittingColor.w=fitting->local?relative.scale:-1.f;
                    if constexpr(vrStereo){
                        static bool reportedVR=false;
                        if(!reportedVR){
                            reportedVR=true;
                            SKSE::log::info("[DBL-VR-fitting] Fitting lighting active, first on {}",g->name.c_str());
                        }
                    }
                }
            }
            if(reflectionLighting&&!(unsigned(gpu.eye.w)&4u)){
                borrowedLight=reflectionLighting;
                // TMD's environment-map reflection uses camera-relative world
                // positions. The existing donor path converts to body-local if needed.
                gpu.fittingPosition.y=1;
                gpu.fittingColor.w=-1;
            }
            if(!profile->authoredGlass&&(fitting||std::string_view(g->name.c_str()).starts_with("DBL_SSE_TMDWinery_"))){
                native.sunShadow=NativeSunShadow(ctx,fitting!=nullptr);
                if(native.sunShadow){gpu.eye.w=float(unsigned(gpu.eye.w)|32u);ReportShadowMask("Light shadow mask applied (interior)");}
            }
        }else if(cell){
            native.sunShadow=NativeSunShadow(ctx);
            if(native.sunShadow){gpu.eye.w=float(unsigned(gpu.eye.w)|16u);ReportShadowMask("Sun shadow mask applied (exterior)");}
        }
    }
    if(worldDistance&&gpu.bounds.w>=2&&gpu.bounds.z>0){
        inst.projectionSeen=frame;
        inst.projectionDistance=lodDistance;
        const auto* point=inst.projectionLightFrame==frame?inst.projectionLight:nullptr;
        PrepareBottleProjection(ctx,g,*profile,gpu,reflectionLighting,reflectionShadowed,point,
            gpu.refraction.x&&sceneSnapshot.captures!=capturesBefore?&sceneSnapshot:nullptr);
    }
    const auto& rot=t.rotate.entry;
    const float rotDet=rot[0][0]*(rot[1][1]*rot[2][2]-rot[1][2]*rot[2][1])-
                       rot[0][1]*(rot[1][0]*rot[2][2]-rot[1][2]*rot[2][0])+
                       rot[0][2]*(rot[1][0]*rot[2][1]-rot[1][1]*rot[2][0]);
    // One camera position does not cover both eyes, so VR keeps both faces.
    const bool cameraOutsideShell=!vrStereo&&worldDistance&&rotDet>0.f&&lodDistance>budgetRadius*1.25f;
    auto* selectedBottleRS=runtimeCompat.AllowFrontFaceCulling()?SelectBottleRasterState(ctx,cameraOutsideShell):raster.Get();
    if(lateDraw&&forwardDraws.enabled&&forwardDraws.optimized){
        // No temporary graphics-state substitution and no extra copy of our own
        // constant buffer. Capture native bindings before touching the pipeline.
        [[maybe_unused]] const bool queuedClustered=forwardDraws.capture(ctx,count,start,base,&gpu,captured?&native:nullptr,
            g->name.c_str(),reinterpret_cast<uintptr_t>(g),clusteredLighting,pendingGlassColor,lodDistance,selectedBottleRS);
        if(!replayNow)forwardDraws.recordScreenBounds(g->worldBound,opticalBuffers.producerViewport.Width,opticalBuffers.producerViewport.Height);
        ++opticalBuffers.draws;
        if(replayNow){
            try{opticalBuffers.replayPreparedForward(nullptr,runtimeCompat.AllowPartialColorCopy());}
            catch(...){opticalBuffers.reset();throw;}
            return true;
        }
        if(reverseWorld){
            static bool reported=false;
            if(!reported){
                reported=true;
                SKSE::log::info("[DBL-world] Reverse-Z forward draw queued for {}",g->name.c_str());
            }
        }
        return true;
    }
    ID3D11Buffer* boundBottleBuffer=buffer.Get();
    UINT bottleSliceFirst=0,bottleSliceCount=0;
#ifdef DBL_SKYRIM_VR
    boundBottleBuffer=bottleConstantPool.Next(ctx,frame,buffer.Get());
    D3D11_MAPPED_SUBRESOURCE map{}; if(FAILED(ctx->Map(boundBottleBuffer,0,D3D11_MAP_WRITE_DISCARD,0,&map)))return false;
    memcpy(map.pData,&gpu,sizeof(gpu));ctx->Unmap(boundBottleBuffer,0);
#else
    if(!runtimeCompat.AllowConstantArena()||
       !bottleArena.write(ctx,knownCtx1,frame,&gpu,sizeof(gpu),boundBottleBuffer,bottleSliceFirst,bottleSliceCount)){
        D3D11_MAPPED_SUBRESOURCE map{}; if(FAILED(ctx->Map(buffer.Get(),0,D3D11_MAP_WRITE_DISCARD,0,&map)))return false;
        memcpy(map.pData,&gpu,sizeof(gpu));ctx->Unmap(buffer.Get(),0);
    }
#endif
    struct ImmediatePipelineGuard {
        ID3D11DeviceContext* ctx;
        bool queryClasses;
        ComPtr<ID3D11VertexShader> ov;ComPtr<ID3D11PixelShader> op;ComPtr<ID3D11GeometryShader> og;
        ComPtr<ID3D11HullShader> oh;ComPtr<ID3D11DomainShader> ods;
        ID3D11ClassInstance* ovc[D3D11_SHADER_MAX_INTERFACES]{},*opc[D3D11_SHADER_MAX_INTERFACES]{},*ogc[D3D11_SHADER_MAX_INTERFACES]{};
        ID3D11ClassInstance* ohc[D3D11_SHADER_MAX_INTERFACES]{},*odsc[D3D11_SHADER_MAX_INTERFACES]{};
        UINT ovn=D3D11_SHADER_MAX_INTERFACES,opn=D3D11_SHADER_MAX_INTERFACES,ogn=D3D11_SHADER_MAX_INTERFACES;
        UINT ohn=D3D11_SHADER_MAX_INTERFACES,odsn=D3D11_SHADER_MAX_INTERFACES;
        ComPtr<ID3D11InputLayout> ol;D3D11_PRIMITIVE_TOPOLOGY ot=D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        ComPtr<ID3D11Predicate> opred;BOOL opredVal=FALSE;
        ComPtr<ID3D11BlendState> obl;ComPtr<ID3D11DepthStencilState> od;ComPtr<ID3D11RasterizerState> ors;
        FLOAT factors[4]{};UINT mask{},stencil{};
        explicit ImmediatePipelineGuard(ID3D11DeviceContext* c,bool allowClassQueries):ctx(c),queryClasses(allowClassQueries){
            auto sanitize=[](ID3D11ClassInstance* const* arr,UINT& n){
                if(n>D3D11_SHADER_MAX_INTERFACES||(n&&!arr[0]))n=0;
            };
            if(queryClasses){
                ctx->VSGetShader(&ov,ovc,&ovn);ctx->PSGetShader(&op,opc,&opn);ctx->GSGetShader(&og,ogc,&ogn);
                ctx->HSGetShader(&oh,ohc,&ohn);ctx->DSGetShader(&ods,odsc,&odsn);
                sanitize(ovc,ovn);sanitize(opc,opn);sanitize(ogc,ogn);sanitize(ohc,ohn);sanitize(odsc,odsn);
            }else{
                ovn=opn=ogn=ohn=odsn=0;
                ctx->VSGetShader(&ov,nullptr,nullptr);ctx->PSGetShader(&op,nullptr,nullptr);ctx->GSGetShader(&og,nullptr,nullptr);
                ctx->HSGetShader(&oh,nullptr,nullptr);ctx->DSGetShader(&ods,nullptr,nullptr);
            }
            ctx->IAGetInputLayout(&ol);ctx->IAGetPrimitiveTopology(&ot);ctx->GetPredication(&opred,&opredVal);
            ctx->OMGetBlendState(&obl,factors,&mask);ctx->OMGetDepthStencilState(&od,&stencil);ctx->RSGetState(&ors);
        }
        ~ImmediatePipelineGuard(){
            ctx->VSSetShader(ov.Get(),ovn?ovc:nullptr,ovn);ctx->PSSetShader(op.Get(),opn?opc:nullptr,opn);ctx->GSSetShader(og.Get(),ogn?ogc:nullptr,ogn);
            ctx->HSSetShader(oh.Get(),ohn?ohc:nullptr,ohn);ctx->DSSetShader(ods.Get(),odsn?odsc:nullptr,odsn);
            ctx->IASetInputLayout(ol.Get());
            if(ot!=D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED)ctx->IASetPrimitiveTopology(ot);
            ctx->SetPredication(opred.Get(),opredVal);
            ctx->OMSetBlendState(obl.Get(),factors,mask);ctx->OMSetDepthStencilState(od.Get(),stencil);ctx->RSSetState(ors.Get());
            for(UINT i=0;i<ovn;++i)if(ovc[i])ovc[i]->Release();
            for(UINT i=0;i<opn;++i)if(opc[i])opc[i]->Release();
            for(UINT i=0;i<ogn;++i)if(ogc[i])ogc[i]->Release();
            for(UINT i=0;i<ohn;++i)if(ohc[i])ohc[i]->Release();
            for(UINT i=0;i<odsn;++i)if(odsc[i])odsc[i]->Release();
        }
    } immediatePipelineGuard(ctx,runtimeCompat.AllowShaderClassInstanceQueries());
    // Split direct liquid draws in two-sided native glass.
    // Submit the rear shell with its untouched engine bindings before liquid.
    // TMD's translucent shell leaves depth open for particles drawn after wine.
    // Keep normal alpha blending, but occlude those draws at the solved wet entry.
    const bool shieldWetParticles=profile->shieldWetParticles && profile->liquidAlphaOverride>0 && profile->visual.surface.y>-1;
    const bool writeLiquidDepth=effectWeights[19]>0 &&
        (shieldWetParticles || (profile->DirectNativeLiquid() && profile->nativeLiquidDepth));
    if(profile->authoredGlass&&!previewNativeGlass)
        glassOrder.Begin(ctx,oldDraw,count,start,base,false);
    else if(!previewNativeGlass&&profile->nativeGlassPrototype&&profile->liquidAlphaOverride>0&&(!writeLiquidDepth||shieldWetParticles)&&effectWeights[19]>0)
        glassOrder.Begin(ctx,DrawNativeBottleGlass,count,start,base);
    struct ImmediateRefractionGuard {
        ID3D11DeviceContext* ctx;
        bool active;
        ComPtr<ID3D11ShaderResourceView> oldBlur,oldSceneDepth,oldScene;
        ComPtr<ID3D11SamplerState> oldSceneSampler;
        ImmediateRefractionGuard(ID3D11DeviceContext* c,bool enabled):ctx(c),active(enabled){
            if(active){ctx->PSGetShaderResources(12,1,&oldBlur);ctx->PSGetShaderResources(14,1,&oldSceneDepth);ctx->PSGetShaderResources(15,1,&oldScene);ctx->PSGetSamplers(15,1,&oldSceneSampler);}
        }
        ~ImmediateRefractionGuard(){
            if(active){auto* blur=oldBlur.Get();ctx->PSSetShaderResources(12,1,&blur);auto* d=oldSceneDepth.Get();auto* s=oldScene.Get();auto* sampler=oldSceneSampler.Get();ctx->PSSetShaderResources(14,1,&d);ctx->PSSetShaderResources(15,1,&s);ctx->PSSetSamplers(15,1,&sampler);}
        }
    } immediateRefractionGuard(ctx,gpu.refraction.x&&!lateDraw);
    if(gpu.refraction.x&&!lateDraw){
        auto* blur=previewRefraction?nullptr:sceneSnapshot.blur.view();
        auto* sceneDepth=previewRefraction?nullptr:sceneSnapshot.depthView.Get();
        auto* sceneColor=previewRefraction?inventoryScene.view.Get():sceneSnapshot.colorView.Get();
        auto* sceneSampler=previewRefraction?inventoryScene.sampler.Get():sceneSnapshot.sampler.Get();
        ctx->PSSetShaderResources(12,1,&blur);ctx->PSSetShaderResources(14,1,&sceneDepth);
        ctx->PSSetShaderResources(15,1,&sceneColor);ctx->PSSetSamplers(15,1,&sceneSampler);
    }
    auto* activePS=ps.Get();
    if(writeLiquidDepth){
        activePS=nativeDepthPS.Get();
    }else if(gpu.refraction.x==0){
        const bool fastSceneLayout=GlassSceneColor::layout.IsDefaultLayout();
        if(gpu.appearance.y>.5f){
            if(useLiveCS&&communityLighting.layout){
                const auto enc=communityLighting.layout->parameters.layout[2];
                if(fastSceneLayout&&GlassSceneColor::layout.flag==128&&bindLiveGlassColor&&
                   enc==unsigned(ShaderCompatibility::LightEncoding::PreExposed)&&directLiquidOnlyCSPS)activePS=directLiquidOnlyCSPS.Get();
                else if(fastSceneLayout&&enc==unsigned(ShaderCompatibility::LightEncoding::Open)&&directLiquidOnlyOpenPS)activePS=directLiquidOnlyOpenPS.Get();
                else activePS=directLiquidPS?directLiquidPS.Get():ps.Get();
            }else if(!useLiveCS&&fastSceneLayout){
                activePS=directLiquidOnlyVanillaPS?directLiquidOnlyVanillaPS.Get():(directLiquidPS?directLiquidPS.Get():ps.Get());
            }else{
                activePS=directLiquidPS?directLiquidPS.Get():ps.Get();
            }
        }else if(directLiquidPS){
            activePS=directLiquidPS.Get();
        }
    }
    if(immediatePipelineGuard.og)ctx->GSSetShader(nullptr,nullptr,0);
    if(immediatePipelineGuard.oh)ctx->HSSetShader(nullptr,nullptr,0);
    if(immediatePipelineGuard.ods)ctx->DSSetShader(nullptr,nullptr,0);
    if(immediatePipelineGuard.opred)ctx->SetPredication(nullptr,FALSE);
    if(immediatePipelineGuard.ot!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(),nullptr,0);ctx->PSSetShader(activePS,nullptr,0);ctx->IASetInputLayout(layout.Get());
    BottleConstantBinding bottleConstants(ctx,knownCtx1,boundBottleBuffer,bottleSliceFirst,bottleSliceCount);
    GlassSceneColor::Binding glassColorBinding(ctx,knownCtx1,bindLiveGlassColor?&glassColor:nullptr);
    RefractionCameraBinding cameraBinding(ctx,gpu.refraction.x>=3&&!previewRefraction?&refractionCamera:nullptr,false);
    ctx->OMSetBlendState(blend.Get(),nullptr,~0u);
    auto* liquidRS=selectedBottleRS;
    if(runtimeCompat.AllowFrontFaceCulling()&&cameraOutsideShell&&glassOrder.active&&profile->DirectNativeLiquid()&&glassOrder.front)
        liquidRS=glassOrder.front.Get();
    ctx->OMSetDepthStencilState(writeLiquidDepth?liquidDepthWrite.Get():depth.Get(),0);ctx->RSSetState(liquidRS);
    RippleTexture::Binding rippleBinding(ctx,rippleTexture);
    NativeGlassBinding nativeGlassBinding(ctx);
    if(profile->nativeGlassPrototype)nativeGlassBinding.Bind(nativeLiquid.Get(),nativeGlow.Get(),previewNativeGlass);
    struct RestoreSunShadow {
        ID3D11DeviceContext* context;
        ComPtr<ID3D11ShaderResourceView> previous;
        bool bound;
        RestoreSunShadow(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* mask):context(ctx),bound(mask!=nullptr){
            if(bound){
                context->PSGetShaderResources(sunShadowSlot,1,&previous);
                context->PSSetShaderResources(sunShadowSlot,1,&mask);
            }
        }
        ~RestoreSunShadow(){
            if(bound){auto* view=previous.Get();context->PSSetShaderResources(sunShadowSlot,1,&view);}
        }
    } restoreSunShadow(ctx,native.sunShadow.Get());
    CSLightingRestore restoreCS(ctx,useLiveCS);
    if(useLiveCS)communityLighting.bind(ctx,knownCtx1,liveCS);
    struct FittingGuard {
        ID3D11DeviceContext* ctx;
        ID3D11DeviceContext1* fittingContext=nullptr;
        NativeConstantSlice oldFitting;
        ComPtr<ID3D11Buffer> oldPose;UINT oldPoseFirst=0,oldPoseCount=0;
        bool active=false,poseBound=false;
        FittingGuard(ID3D11DeviceContext* c,const NativeConstantSlice* borrowed,const FittingSample* sample)
            :ctx(c),active(borrowed||sample){
            if(!active)return;
            fittingContext=ExtendedContext(ctx);
            oldFitting.Read(ctx,fittingContext,false,7);
            if(borrowed)borrowed->Bind(ctx,fittingContext,false,7);
            else NativeConstantSlice{sample->lighting,sample->first,sample->count}.Bind(ctx,fittingContext,false,7);
            if(!borrowed&&sample->pose){
                auto* pose=sample->pose.Get();
                if(fittingContext){
                    fittingContext->PSGetConstantBuffers1(8,1,&oldPose,&oldPoseFirst,&oldPoseCount);
                    fittingContext->PSSetConstantBuffers1(8,1,&pose,&sample->poseFirst,&sample->poseCount);
                }else{ctx->PSGetConstantBuffers(8,1,&oldPose);ctx->PSSetConstantBuffers(8,1,&pose);}
                poseBound=true;
            }
        }
        ~FittingGuard(){
            if(!active)return;
            if(poseBound){
                auto* pose=oldPose.Get();
                if(fittingContext)fittingContext->PSSetConstantBuffers1(8,1,&pose,&oldPoseFirst,&oldPoseCount);
                else ctx->PSSetConstantBuffers(8,1,&pose);
            }
            oldFitting.Bind(ctx,fittingContext,false,7);
        }
    } fittingGuard(ctx,borrowedLight,fitting);
    if(lateDraw)opticalBuffers.produce(ctx,oldDraw,count,start,base,nullptr,g->name.c_str(),reinterpret_cast<uintptr_t>(g));
    else {dblui::GPUCost timing(ctx,dblui::GPUStage::Draw);dblui::LabelDraw(timing.token,g->name.c_str(),reinterpret_cast<uintptr_t>(g));oldDraw(ctx,count,start,base);}
    if(profile->nativeGlassPrototype){
        if(mainScene)inst.nativeGlassFrame=frame;
        else if(inventoryPreview)inst.nativeGlassInventoryFrame=frame;
        else {inst.nativeGlassAuxFrame=frame;inst.nativeGlassAuxTarget=primaryView.Get();}
    }
    if(previewNativeGlass)inst.inventoryGlassFrame=frame;
    glassOrder.previewReplaced=previewNativeGlass;
    return true;
}
#include "VRDiagnostics.inc"
__declspec(noinline) bool TryRenderBottle(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base,NativeGlassOrder& glassOrder){
    try{return render(ctx,count,start,base,glassOrder);}catch(const std::exception& e){
        SKSE::log::error("Bottle render skipped: {}",e.what());
        return false;
    }
}
#include "TmdShellOptics.inc"
#define DBL_SHELL_OPTICS
#include "TmdShellDraw.inc"
#undef DBL_SHELL_OPTICS
void ClearLightingPassTags(){
    projectionReceiverPass=nullptr;
    projectionReceiverBuffers={};
    tmdReflectionPoint=nullptr;
    tmdReflectionBody=nullptr;
    tmdReflectionBuffers={};
    shellCoverage=-1;
    shellVertexBuffer=nullptr;
    shellIndexBuffer=nullptr;
    shellIndexCount=0;
    setupGeometry=nullptr;
    fittingBottle=nullptr;
    fittingGeometry=nullptr;
    fittingBuffers={};
    active=nullptr;
    activeBuffers={};
    profile=nullptr;
}
void ClearAllPassTags(){
    ClearLightingPassTags();
    utilityPass=nullptr;
    utilityBuffers={};
}
void DrainSceneReset();
void DrawAuthoredBottleGlass(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base){
    const auto& visual=profile->visual;
    if(visual.surface.z<=-1.f)return;
    float weight=1;
    if(auto* camera=RE::PlayerCamera::GetSingleton();camera&&camera->cameraRoot){
        auto delta=camera->cameraRoot->world.translate-active->geometry->world.translate;
        weight=distanceTuning.Weight(0,delta.Length());
    }
    if(profile->nativeLiquidGlow&&visual.nativeAlpha<0){
        // RUSTIC glass uses the source shader's per-pixel alpha until the user overrides opacity.
        DrawShellTransmission(ctx,count,start,base,weight*visual.shellRefraction,
                              weight>0?std::max(0,visual.straight):0,visual.normalRefraction);
        DrawNativeBottleGlass(ctx,count,start,base);
        return;
    }
    if(!DrawTmdShell(ctx,count,start,base,true,profile->glassOpacity,
                     weight*visual.shellRefraction,weight>0?std::max(0,visual.straight):0,visual.normalRefraction)){
        DrawNativeBottleGlass(ctx,count,start,base);
        return;
    }
}
bool QueueTmdReflection(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base){
    auto* body=tmdReflectionBody;
    if(!body)return false;
    auto* bodyProfile=FindBottleProfile(profiles,body->name.c_str());
    if(selectedVisual&&body==selectedGeometry.get())bodyProfile=&*selectedVisual;
    if(!bodyProfile||!bodyProfile->authoredGlass)return false;
    const bool visible=bodyProfile->visual.surface.z>-1.f;
    auto instance=instances.find(body);
    if(instance!=instances.end()&&instance->second.nativeGlassFrame==frame)return !visible;
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(!renderer)return false;
    auto* target=renderer->renderTargets[RE::RENDER_TARGET::kMAIN].texture;
    auto* shadowMask=renderer->renderTargets[RE::RENDER_TARGET::kSHADOW_MASK].SRV;
    const bool reverseDepth=IsNativeGlassColorPass(ctx)&&UsesBottledWorldGlassDepth(ctx);
    BottleGlassDepthRequest depthRequest(ctx);
    if(reverseDepth)depthRequest.normalize();
    const UINT replayInstances=instancedCall?instancedCall->instances:1,replayStart=instancedCall?instancedCall->startInstance:0;
    const auto capture=tmdReflections.Capture(ctx,body,target,oldDraw,count,start,base,
                                  reinterpret_cast<ID3D11ShaderResourceView*>(shadowMask),visible,reverseDepth,
                                  replayInstances,replayStart);
    const bool captured=capture==TmdReflectionReplay::CaptureResult::Recorded;
    if(capture==TmdReflectionReplay::CaptureResult::NativeDrawWithLighting){
        static bool reported=false;
        if(!reported){
            reported=true;
            SKSE::log::info("[DBL-TMD-reflection] Original reflection draw with an immediate-context lighting snapshot");
        }
    }
    if(capture!=TmdReflectionReplay::CaptureResult::NativeDraw&&tmdReflectionPoint){
        auto& bottle=instances[body];
        bottle.owner.reset(body);
        if(bottle.time<=0)bottle.time=now();
        bottle.lastActiveUnpaused=unpausedClock;
        bottle.projectionLight=tmdReflectionPoint;
        bottle.projectionLightFrame=frame;
    }
    return captured||!visible;
}
// Native-glass bottles: redraw the image seen through the glass, bent by the
// shell, before the native glass draws over it.
void DrawNativeShellRefraction(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base,const NativeGlassOrder& glassOrder){
    if(!profile->nativeGlassPrototype||profile->shieldWetParticles||
       (profile->visual.shellRefraction<=0&&profile->visual.straight<=0))return;
    float weight=1;
    if(auto* camera=RE::PlayerCamera::GetSingleton();camera&&camera->cameraRoot){
        auto delta=camera->cameraRoot->world.translate-active->geometry->world.translate;
        weight=distanceTuning.Weight(0,delta.Length());
    }
    if(glassOrder.active)ctx->RSSetState(glassOrder.front.Get());
    const bool drawn=DrawShellTransmission(ctx,count,start,base,weight*profile->visual.shellRefraction,
                                          weight>0?std::max(0,profile->visual.straight):0,profile->visual.normalRefraction);
    if constexpr(vrStereo)if(drawn)ReportShellRefraction(std::format("Applied, first on {}",active->geometry->name.c_str()));
}
// Read a cork or fitting draw's lighting for its bottle (ElSopa, Skyking).
__forceinline void CaptureFittingDraw(ID3D11DeviceContext* ctx,UINT count){
    const bool registered=setupGeometry&&!elSopaFittings.empty()&&CaptureSubmittedFitting(ctx,count);
    if(registered||!fittingBottle)return;
    auto* bottle=fittingBottle;
    auto* geometry=fittingGeometry;
    const auto expected=fittingBuffers;
    fittingBottle=nullptr;
    fittingGeometry=nullptr;
    fittingBuffers={};
    if(expected.Matches(ctx,count))CaptureFitting(ctx,bottle,geometry,false);
    else ReportVRGuard("a fitting's draw used other buffers; its lighting was not read",expected,ctx,count);
}
// Skyrim VR: the stereo hook only routes bottle draws to DBL, so a fitting's
// draw comes here to have its lighting read, then is submitted unchanged.
void CaptureVRFittingDraw(ID3D11DeviceContext* ctx,UINT count){
    if(!fittingBottle&&elSopaFittings.empty())return;
    dblui::CPUCost cpuCost(dblui::CPUStage::Bottles);
    CaptureFittingDraw(ctx,count);
}
// The bottle path shared by SE's DrawIndexed hook and Skyrim VR's instanced
// stereo draw (DrawBottleInstanced).
__forceinline void DrawBottle(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base){
    bool handled=false;NativeGlassOrder glassOrder;
    {
        // Keep every rejection timed, but avoid entering the large renderer
        // stack frame for unrelated engine draws. Native draw time stays out.
        dblui::CPUCost cpuCost(dblui::CPUStage::Bottles);
        CaptureFittingDraw(ctx,count);
        if(active&&profile){
            if(activeBuffers.Matches(ctx,count))handled=TryRenderBottle(ctx,count,start,base,glassOrder);
            else{
                ReportVRGuard("a bottle's draw used other buffers; drawn unchanged",activeBuffers,ctx,count);
                ClearLightingPassTags();
            }
        }
    }
    if(handled&&glassOrder.previewReplaced)return;
    if(handled&&profile&&profile->authoredGlass){
        if(glassOrder.active)glassOrder.Finish(DrawAuthoredBottleGlass,count,start,base);
        else DrawAuthoredBottleGlass(ctx,count,start,base);
        ComPtr<ID3D11RenderTargetView> view;
        ctx->OMGetRenderTargets(1,&view,nullptr);
        ComPtr<ID3D11Resource> target;
        if(view)view->GetResource(&target);
        tmdReflections.DrawPending(ctx,target.Get(),active->geometry,profile->visual.surface.z>-1.f);
        return;
    }
    if(handled&&profile)DrawNativeShellRefraction(ctx,count,start,base,glassOrder);
    if(glassOrder.active)glassOrder.Finish(DrawNativeBottleGlass,count,start,base);
    else if(!handled||(profile&&profile->nativeGlassPrototype)){
        // Fitting capture verifies the engine's original mask. Substitute the
        // projected mask only when the native receiver is about to draw.
        BottleReceiverMaskBinding receiverMask(ctx,LiveReceiverPass(ctx,count));
        DrawNativeBottleGlass(ctx,count,start,base);
    }
}
__declspec(noinline) void STDMETHODCALLTYPE draw(ID3D11DeviceContext* ctx,UINT count,UINT start,INT base) {
    if(!ctx||tmdReflections.IsRecording()||!IsRenderThread()||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE){
        if(ctx)PassThroughDraw(ctx,count,start,base);
        return;
    }
    DrainSceneReset();
    if(vrDiagnostics.enabled){
        // Skyrim VR: bottles arrive through DrawBottleInstanced; plain draws pass
        // through. Point-light shadow maps are drawn once, not per eye.
        vrDiagnostics.Observe(ctx,VRDiagnostics::kDrawIndexed,count,1,_ReturnAddress());
        DrawNativeOpaqueShadow(ctx,count,start,base);
        PassThroughDraw(ctx,count,start,base);
        return;
    }
    // Use the live D3D bindings. Lighting geometry tags can outlive their draw.
    opticalBuffers.replayBeforeSoftParticles(ctx,frame,
        runtimeCompat.AllowEarlySoftParticleReplay(),runtimeCompat.AllowPartialColorCopy());
    DrawNativeOpaqueShadow(ctx,count,start,base);
    if(tmdReflectionBody){
        bool handledReflection=false;
        if(tmdReflectionBuffers.Matches(ctx,count)){
            try{
                handledReflection=QueueTmdReflection(ctx,count,start,base);
            }catch(const std::exception& e){
                static bool reported=false;
                if(!reported){
                    reported=true;
                    SKSE::log::warn("[DBL-TMD-reflection] Native draw fallback: {}",e.what());
                }
            }
        }
        tmdReflectionBody=nullptr;
        tmdReflectionPoint=nullptr;
        tmdReflectionBuffers={};
        if(handledReflection)return;
    }
    if(shellCoverage>=0 && DrawTmdShell(ctx,count,start,base))return;
    DrawBottle(ctx,count,start,base);
}
// During an instanced bottle draw, oldDraw submits with the same instancing.
struct InstancedCallScope {
    const InstancedCall* previous=instancedCall;
    explicit InstancedCallScope(const InstancedCall& call){instancedCall=&call;}
    ~InstancedCallScope(){instancedCall=previous;}
};
// Skyrim VR: draw()'s checks for the instanced stereo hook. Most draws carry no
// DBL tag and leave at the first test.
bool EnterVRDraw(ID3D11DeviceContext* ctx){
    if(!active&&!tmdReflectionBody&&shellCoverage<0&&!projectionReceiverPass&&!fittingBottle&&elSopaFittings.empty())return false;
    if(!ctx||tmdReflections.IsRecording()||!IsRenderThread()||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
    DrainSceneReset();
    return true;
}
void DrawBottleInstanced(ID3D11DeviceContext* ctx,UINT count,UINT instances,UINT start,INT base,UINT startInstance,DrawInstancedFn original){
    const InstancedCall call{original,instances,startInstance};
    InstancedCallScope scope(call);
    DrawBottle(ctx,count,start,base);
}
// Skyrim VR: the draws SE's hook handles before DrawBottle, for meshes without a
// profile of their own. TMD's "Reflection" mesh is recorded and replayed after
// its body's authored glass; a shielded bottle's glass shell gets its coverage.
// Returns false when the draw should go to the engine unchanged.
bool DrawTmdInstanced(ID3D11DeviceContext* ctx,UINT count,UINT instances,UINT start,INT base,UINT startInstance,DrawInstancedFn original){
    if(!tmdReflectionBody&&shellCoverage<0)return false;
    dblui::CPUCost cpuCost(dblui::CPUStage::Bottles);
    const InstancedCall call{original,instances,startInstance};
    InstancedCallScope scope(call);
    bool drawn=false;
    if(tmdReflectionBody){
        if(tmdReflectionBuffers.Matches(ctx,count)){
            try{drawn=QueueTmdReflection(ctx,count,start,base);}
            catch(const std::exception& e){
                static bool reported=false;
                if(!reported){reported=true;SKSE::log::warn("[DBL-TMD-reflection] Native draw fallback: {}",e.what());}
            }
            static bool reportedVR=false;
            if(drawn&&!reportedVR){reportedVR=true;SKSE::log::info("[DBL-VR-tmd] Reflection replay active, first on {}",tmdReflectionBody->name.c_str());}
        }else ReportVRGuard("a reflection's draw used other buffers; drawn unchanged",tmdReflectionBuffers,ctx,count);
        tmdReflectionBody=nullptr;
        tmdReflectionPoint=nullptr;
        tmdReflectionBuffers={};
    }
    if(!drawn&&shellCoverage>=0)drawn=DrawTmdShell(ctx,count,start,base);
    return drawn;
}

void* IndexedDrawEntry(ID3D11DeviceContext* context){
    return (*reinterpret_cast<void***>(context))[12];
}

// An entry added at runtime may forward to an entry we hooked at startup.
// Only the outer hook runs DBL. Both entries keep their own original call.
struct IndexedDrawScope {
    DrawFn previous=indexedDrawOriginal;
    explicit IndexedDrawScope(DrawFn original){indexedDrawOriginal=original;}
    ~IndexedDrawScope(){indexedDrawOriginal=previous;}
};

template<size_t Index>
void STDMETHODCALLTYPE DispatchIndexedDraw(ID3D11DeviceContext* context,UINT count,UINT first,INT base){
    IndexedDrawScope scope(indexedDrawHooks[Index].original);
    if(scope.previous){
        indexedDrawOriginal(context,count,first,base);
        return;
    }
    draw(context,count,first,base);
}

void STDMETHODCALLTYPE oldDraw(ID3D11DeviceContext* context,UINT count,UINT first,INT base){
    if constexpr(vrStereo)if(instancedCall){
        instancedCall->original(context,count,instancedCall->instances,first,base,instancedCall->startInstance);
        return;
    }
    PassThroughDraw(context,count,first,base);
}
// The engine's own draw, without VR instancing: upstream's oldDraw.
void STDMETHODCALLTYPE PassThroughDraw(ID3D11DeviceContext* context,UINT count,UINT first,INT base){
    if(indexedDrawOriginal){
        indexedDrawOriginal(context,count,first,base);
        return;
    }
    // HDR replay runs outside the indexed draw hook.
    IndexedDrawScope scope(indexedDrawHooks[0].original);
    context->DrawIndexed(count,first,base);
}

MH_STATUS HookIndexedDraw(void* target){
    constexpr DrawFn dispatchers[]={DispatchIndexedDraw<0>,DispatchIndexedDraw<1>,
        DispatchIndexedDraw<2>,DispatchIndexedDraw<3>};
    static_assert(std::size(dispatchers)==std::tuple_size_v<decltype(indexedDrawHooks)>);
    if(!target)return MH_ERROR_NOT_EXECUTABLE;
    for(size_t i=0;i<indexedDrawHooks.size();++i){
        auto& hook=indexedDrawHooks[i];
        if(hook.target==target)return MH_OK;
        if(hook.target)continue;
        if(auto status=MH_CreateHook(target,reinterpret_cast<void*>(dispatchers[i]),
                reinterpret_cast<void**>(&hook.original));status!=MH_OK)return status;
        if(auto status=MH_EnableHook(target);status!=MH_OK){
            MH_RemoveHook(target);
            hook={};
            return status;
        }
        hook.target=target;
        return MH_OK;
    }
    return MH_ERROR_MEMORY_ALLOC;
}

void RefreshIndexedDraw(ID3D11DeviceContext* context){
    static void* observed=indexedDrawHooks[0].target;
    if(!context)return;
    auto* entry=IndexedDrawEntry(context);
    if(entry==observed)return;
    observed=entry;
    auto status=HookIndexedDraw(entry);
    if(status!=MH_OK)SKSE::log::warn("[DBL-draw-entry] DrawIndexed hook recovery failed: {}",MH_StatusToString(status));
}

void ReleaseExternalViewCaches(){
    bottledDepthCache.reset();
    targetCheckCache={};
    sceneSnapshot.releaseExternal();
    nativeGlassSnapshot.releaseExternal();
    shellOpticsSnapshot.releaseExternal();
    opticalBuffers.releaseExternal();
    communityLighting.releaseExternal();
    bottleProjection.ReleaseExternal();
    nativeOpaqueShadow.Reset();
    tmdReflections.Reset();
}

void ReleaseSwapChainResources(){
    ReleaseExternalViewCaches();
    sceneSnapshot.resetAll();
    nativeGlassSnapshot.resetAll();
    shellOpticsSnapshot.resetAll();
    inventoryScene.reset();
    opticalBuffers.releaseTargets();
    tmdShellCaches.reset();
    NativeGlassOrder::ResetCache();
    TmdShellCoverageCache::Reset();
}

bool MatchesGameSwapChain(IDXGISwapChain* s,const RE::BSGraphics::RendererData* renderer){
    if(!s||!renderer)return false;
    auto* primary=reinterpret_cast<IDXGISwapChain*>(renderer->renderWindows[0].swapChain);
    if(s==primary||(hookedSwapChain&&s==hookedSwapChain))return true;
    if(!renderer->forwarder)return false;
    ComPtr<IUnknown> swapDevice,gameDevice;
    if(FAILED(s->GetDevice(IID_PPV_ARGS(&swapDevice))))return false;
    if(FAILED(reinterpret_cast<ID3D11Device*>(renderer->forwarder)->QueryInterface(IID_PPV_ARGS(&gameDevice))))return false;
    return swapDevice.Get()==gameDevice.Get();
}

HRESULT STDMETHODCALLTYPE resizeBuffers(IDXGISwapChain* s,UINT bufferCount,UINT width,UINT height,DXGI_FORMAT newFormat,UINT swapChainFlags){
    if(auto* renderer=RE::BSGraphics::Renderer::GetRendererData();MatchesGameSwapChain(s,renderer)){
        ReleaseSwapChainResources();
    }
    return oldResizeBuffers(s,bufferCount,width,height,newFormat,swapChainFlags);
}

void DrainSceneReset(){
    const uint64_t targetEpoch=requestedSceneResetEpoch.load(std::memory_order_acquire);
    if(appliedThreadResetEpoch!=targetEpoch){
        appliedThreadResetEpoch=targetEpoch;
        elSopaFittings.clear();
        fittingSamples.clear();
        fittingIndexCounts.clear();
        ClearAllPassTags();
    }
    if(appliedGlobalResetEpoch.load(std::memory_order_acquire)!=targetEpoch){
        std::lock_guard lock(sceneResetMutex);
        if(appliedGlobalResetEpoch.load(std::memory_order_relaxed)!=targetEpoch){
            ResetVisualSelection();
            instances.clear();
            activeBottleBudget.Reset();
            nearbyProjections={};
#ifdef DBL_SKYRIM_VR
            heldCasters={};
#endif
            projectionLightFrame={};
            livePointLights.Reset();
            bubbleBudgetFrame=~0ull;
            grabbedBottleRoot=nullptr;
            ReleaseExternalViewCaches();
            appliedGlobalResetEpoch.store(targetEpoch,std::memory_order_release);
        }
    }
}

HRESULT STDMETHODCALLTYPE present(IDXGISwapChain* s,UINT interval,UINT flags) {
    auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
    if(!renderer||!IsGamePresentation(s,reinterpret_cast<IDXGISwapChain*>(renderer->renderWindows[0].swapChain),flags,hookedSwapChain)){
        if(vrDiagnostics.enabled)vrDiagnostics.Present(false);
        return oldPresent(s,interval,flags);
    }
    renderThreadId.store(::GetCurrentThreadId(),std::memory_order_relaxed);
#ifdef DBL_SKYRIM_VR
    if(frame%300==0)PollShaderBridgeReceiver();
#endif
    DrainSceneReset();
    ClearAllPassTags();
    if(vrDiagnostics.enabled)vrDiagnostics.Present(true);
    if(frame==1)SKSE::log::info("Present hook active");
    const double wallNow=now();
    auto* ui=RE::UI::GetSingleton();
    const bool gamePaused=ui&&ui->GameIsPaused();
    if(lastPresentWallTime>0.0&&!gamePaused)unpausedClock+=std::clamp(wallNow-lastPresentWallTime,0.0,.25);
    lastPresentWallTime=wallNow;
    if(!gamePaused)++unpausedFrame;
    {dblui::CPUCost housekeeping(dblui::CPUStage::Housekeeping);
    if(opticalBuffers.finishFrame(frame)){
        SKSE::log::warn("[DBL-HDR-fallback] No matching HDR pass; using visible immediate rendering until a verified MAIN HDR boundary returns. Crowded-scene performance may be reduced. attempts={} declared_MAIN={} bound_mismatch={}",opticalBuffers.hdrAttempts,opticalBuffers.hdrVerified,opticalBuffers.hdrBoundMismatch);
    }
    if(!gamePaused&&unpausedFrame>0&&(unpausedFrame%120==0)){
        std::erase_if(elSopaFittings,[&](const auto& p){return unpausedFrame-p.second.unpausedVisible>120;});
        std::erase_if(fittingSamples,[&](const auto& p){return p.second.unpausedSeen==~0ull||unpausedFrame-p.second.unpausedSeen>120;});
        std::erase_if(instances,[&](auto& v){return unpausedClock-v.second.lastActiveUnpaused>3.0;});
    }
    }
    const auto native=nativeOpaqueShadow.GetStats(frame);
    DrainVisualUpdates(bottleProjection.ShadowCount(frame),native.confirmed,bottleProjection.CausticCount(frame));
    try{dblui::Present(unsigned(instances.size()));}catch(const std::exception& e){SKSE::log::error("Performance UI skipped: {}",e.what());}
    static std::string_view lastStatus;
    static bool lastHasMask=false;
    const auto maskDraws=bottleProjection.ShadowCount(frame);
    const auto causticDraws=bottleProjection.CausticCount(frame);
    const auto status=native.confirmed?std::string_view("Native opaque shadow confirmed"):bottleProjection.Status(frame);
    if(status!=lastStatus||(maskDraws>0)!=lastHasMask){
        lastStatus=status;
        lastHasMask=maskDraws>0;
        SKSE::log::info("[DBL-bottle-projection] mode=automatic native_confirmed={} mask_draws={} caustic_draws={} status='{}'",
                        native.confirmed,maskDraws,causticDraws,status);
    }
    sceneSnapshot.depthLoaned=nativeGlassSnapshot.depthLoaned=false;
    targetCheckCache={};
    activeBottleBudget.CommitFrame(dblui::MaxActiveBottles());
    SelectNearbyProjections();
#ifdef DBL_SKYRIM_VR
    PruneHeldCasters();
#endif
    tmdReflections.Reset();
    RefreshIndexedDraw(reinterpret_cast<ID3D11DeviceContext*>(renderer->context));
    ++frame;
    return oldPresent(s,interval,flags);
}
#ifdef DBL_SKYRIM_VR
// Menu 3D views, such as an open book, hang under the UI scene root inside
// the VR world graph. Their passes can carry light lists that are unsafe to
// read, so they never become see-through shadow receivers.
bool InMenuScene(const RE::NiAVObject* geometry){
    static const RE::BSFixedString root("UI3DSceneManager Root");
    const RE::NiAVObject* object=geometry;
    for(int depth=0;object&&depth<8;object=object->parent,++depth){
        if(object->name!=root)continue;
        static bool reported=false;
        if(!reported){
            reported=true;
            SKSE::log::info("[DBL-VR-receiver] Skipping menu 3D scene draws, first {}",
                geometry->name.c_str());
        }
        return true;
    }
    return false;
}
#endif
void setup(RE::BSShader* shader,RE::BSRenderPass* pass,uint32_t flags) {
    if(!IsRenderThread()){
        if constexpr(vrStereo){
            static std::atomic<bool> reported{false};
            if(!reported.exchange(true))SKSE::log::info("[DBL-VR-guard] Lighting setup on thread {} left alone; the game presents on thread {}",
                ::GetCurrentThreadId(),renderThreadId.load(std::memory_order_relaxed));
        }
        oldSetup(shader,pass,flags);return;
    }
    DrainSceneReset();
    if(!postProcessingRechecked)recheckWorldPostProcessingHook();
    static const RE::BSFixedString kBottle("Bottle");
    static const RE::BSFixedString kBottle01("Bottle01");
    static const RE::BSFixedString kReflection("Reflection");
    ClearLightingPassTags();
    const bool validGeometry=pass&&pass->geometry&&pass->geometry->AsGeometry()!=nullptr;
    // Only touch the TMD shell paired with its tagged sibling.
    struct TunedMaterialRestore {
        RE::BSLightingShaderMaterialBase* material=nullptr;
        float alpha=0,power=0,spec=0;
        ~TunedMaterialRestore(){
            if(material){material->materialAlpha=alpha;material->refractionPower=power;material->specularColorScale=spec;}
        }
    } materialRestore;
    if(validGeometry&&pass->geometry->parent&&(pass->geometry->name==kBottle||pass->geometry->name==kBottle01)){
        auto* g=pass->geometry;auto* owner=g;
        Profile* tuned=nullptr;
        for(const auto& child:g->parent->GetChildren()){
            auto* sibling=child?child->AsGeometry():nullptr;if(!sibling)continue;
            auto* candidate=FindBottleProfile(profiles,sibling->name.c_str());
            if(candidate&&candidate->shieldWetParticles){tuned=candidate;owner=sibling;break;}
        }
        if(selectedVisual&&owner==selectedGeometry.get())tuned=&*selectedVisual;
        if(tuned&&tuned->shieldWetParticles&&owner!=g){
            auto* tri=g->AsTriShape();
            const auto* mesh=tri?tri->GetGeometryRuntimeData().rendererData:nullptr;
            auto* prop=GeometryLightingProperty(g);
            if(prop&&mesh&&mesh->vertexBuffer&&mesh->indexBuffer){
                auto* tunedMaterial=static_cast<RE::BSLightingShaderMaterialBase*>(prop->material);
                auto& mat=*tunedMaterial;
                materialRestore={tunedMaterial,mat.materialAlpha,mat.refractionPower,mat.specularColorScale};
                const auto& v=tuned->visual;
                shellCoverage=(v.nativeAlpha>=0?v.nativeAlpha:.85f)*(1+v.surface.z);
                shellVertexBuffer=reinterpret_cast<ID3D11Buffer*>(mesh->vertexBuffer);
                shellIndexBuffer=reinterpret_cast<ID3D11Buffer*>(mesh->indexBuffer);
                shellIndexCount=TriShapeIndexCount(*tri);
                shellBend=v.shellRefraction;shellMip=std::max(0,v.straight);shellNormalScale=v.normalRefraction;
                if(auto* camera=RE::PlayerCamera::GetSingleton();camera&&camera->cameraRoot){
                    auto delta=camera->cameraRoot->world.translate-g->world.translate;
                    auto weight=distanceTuning.Weight(0,delta.Length());shellBend*=weight;if(weight<=0)shellMip=0;
                }
                mat.materialAlpha=1.f;
                if(v.highlight>=0)mat.specularColorScale*=v.highlight;
            }
        }
    }
    oldSetup(shader,pass,flags);
    materialRestore={};
    dblui::CPUCost hooks(dblui::CPUStage::Hooks);
    if(!validGeometry)return;
    setupGeometry=pass->geometry;
#ifdef DBL_SKYRIM_VR
    const bool menuScene=InMenuScene(pass->geometry);
    const bool anyCaster=!vrGlassShadowsOffForENB&&!menuScene&&
        (!bottleProjection.Casters(frame).empty()||HoldingCasters());
#else
    constexpr bool menuScene=false;
    const bool anyCaster=!bottleProjection.Casters(frame).empty();
#endif
    if(runtimeCompat.AllowForeignPassProjection()&&anyCaster&&
       ((pass->numLights&&pass->sceneLights)||openReceiverAtlasSlot)&&
       !SkipProjectionForNoShadow(*pass,WorldProjectionLights())){
        bool lightMatches=openReceiverAtlasSlot.has_value();
        if(!lightMatches&&pass->numLights&&pass->sceneLights){
            const auto lightCount=std::min<std::size_t>(pass->numLights,kMaxProjectionPassLights);
            if(const auto* activeLight=bottleProjection.ReceiverLight(frame)){
                lightMatches=std::find(pass->sceneLights,pass->sceneLights+lightCount,activeLight)!=pass->sceneLights+lightCount;
            }else if(const auto* candidateLight=ProjectionReceiverLight(*pass)){
#ifdef DBL_SKYRIM_VR
                // VR ranks drawn and held bottles once per receiver, at its draw.
                (void)candidateLight;
                lightMatches=true;
#else
                lightMatches=FindProjectionReceiverCandidates(*candidateLight).count>0;
#endif
            }
        }
        if(lightMatches){
            projectionReceiverBuffers=CaptureExpectedBuffers(pass->geometry,false);
            if(projectionReceiverBuffers.valid)projectionReceiverPass=pass;
        }
    }
    if(pass->geometry->name==kReflection&&pass->geometry->parent&&!menuScene){
        const auto reflectionBuffers=CaptureExpectedBuffers(pass->geometry,true);
        if(reflectionBuffers.valid){
            for(const auto& child:pass->geometry->parent->GetChildren()){
                auto* sibling=child?child->AsGeometry():nullptr;
                if(!sibling)continue;
                auto* candidate=FindBottleProfile(profiles,sibling->name.c_str());
                if(candidate&&candidate->authoredGlass){
                    tmdReflectionBody=sibling;
                    tmdReflectionPoint=SingleProjectionPointLight(*pass);
                    tmdReflectionBuffers=reflectionBuffers;
                    break;
                }
            }
        }
    }
    profile=FindBottleProfile(profiles,pass->geometry->name.c_str());
    if(selectedVisual && pass->geometry==selectedGeometry.get())profile=&*selectedVisual;
    if(profile){
        activeBuffers=CaptureExpectedBuffers(pass->geometry,true);
        if(activeBuffers.valid){active=pass;if(vrDiagnostics.enabled)vrDiagnostics.Setup(pass);}
        else{
            ReportVRGuard("a bottle has no vertex or index buffer of its own; drawn without liquid");
            profile=nullptr;
        }
    }
    else ObserveBottleFitting(pass);
}
void restore(RE::BSShader* shader,RE::BSRenderPass* pass,uint32_t flags) {
    if(IsRenderThread()){
        if(vrDiagnostics.enabled&&active)vrDiagnostics.Restore(active);
        ClearLightingPassTags();
    }
    oldRestore(shader,pass,flags);
}
void setupUtility(RE::BSShader* shader,RE::BSRenderPass* pass,uint32_t flags){
    if(!IsRenderThread()){oldUtilitySetup(shader,pass,flags);return;}
    utilityPass=nullptr;
    utilityBuffers={};
#ifdef DBL_SKYRIM_VR
    observeSharedAtlas=runtimeCompat.AllowForeignPassProjection()&&nearbyProjections.front().body&&
        !bottleProjection.HasSharedAtlas();
#endif
    oldUtilitySetup(shader,pass,flags);
    if(!runtimeCompat.AllowForeignPassProjection()||!nearbyProjections.front().body||
       !pass||!pass->geometry||!pass->geometry->parent)return;
    std::array<const void*,std::tuple_size_v<decltype(nearbyProjections)>> parents{};
    size_t parentCount=0;
    for(const auto& candidate:nearbyProjections){
        if(candidate.body&&candidate.body->parent)parents[parentCount++]=candidate.body->parent;
    }
    if(!dbl::MatchesNearbyBottleParent(pass->geometry->parent,{parents.data(),parentCount}))return;
    if(pass->geometry->AsGeometry()){
        utilityBuffers=CaptureExpectedBuffers(pass->geometry,true);
        if(utilityBuffers.valid)utilityPass=pass;
    }
}
void restoreUtility(RE::BSShader* shader,RE::BSRenderPass* pass,uint32_t flags){
    if(IsRenderThread()){
        utilityPass=nullptr;
        utilityBuffers={};
#ifdef DBL_SKYRIM_VR
        observeSharedAtlas=false;
#endif
    }
    oldUtilityRestore(shader,pass,flags);
}
void (*previousShadowMaps)(){};

void CaptureEngineShadowMaps(){
    previousShadowMaps();
    if(const auto* data=RE::BSGraphics::Renderer::GetRendererData();data&&data->context)
        communityLighting.engineShadows.capture(reinterpret_cast<ID3D11DeviceContext*>(data->context),frame);
}

void InstallEngineShadowCapture(){
    const auto version=REL::Module::get().version();
    if(!communityLighting.layout||communityLighting.layout->parameters.layout[2]!=2||
        (version!=REL::Version{1,6,1170,0}&&version!=REL::Version{1,6,1179,0}))return;
    // Main_Render calls the shadow-map pass at this site on 1.6.1170 (Steam) / 1.6.1179 (GOG).
    // Chain the existing call, including the Community Shaders early prepass.
    const auto& game=REL::Module::get();
    const auto owner=REL::IDDatabase::get().try_id2offset(36559);
    if(!owner)return;
    const auto site=game.base()+*owner+0x2EC;
    std::array<std::uint8_t,5> call{};
    if(!::ReadProcessMemory(::GetCurrentProcess(),reinterpret_cast<const void*>(site),call.data(),call.size(),nullptr)||
       call[0]!=0xE8)return;
    std::int32_t displacement{};
    std::memcpy(&displacement,call.data()+1,sizeof(displacement));
    const auto entry=site+call.size()+displacement;
    const auto text=game.segment(REL::Segment::textx);
    if(entry>=text.address()&&entry-text.address()<text.size()&&!IsRegisteredEngineFunction(entry,*owner)){
        SKSE::log::warn("[DBL-CS-lighting] Skipping engine shadow capture hook: unverified in-module target 0x{:X}",entry-game.base());
        return;
    }
    previousShadowMaps=reinterpret_cast<decltype(previousShadowMaps)>(entry);
    SKSE::GetTrampoline().write_call<5>(site,&CaptureEngineShadowMaps);
}

void install() {
    dblui::LoadUserSettings();
    const bool legacyDllLoaded=::GetModuleHandleW(L"SkyrimBottlePrototype.dll")!=nullptr;
    std::error_code legacyFsEc;
    const bool legacyFolderExists=std::filesystem::exists(L"Data/SKSE/Plugins/SkyrimBottlePrototype",legacyFsEc);
    if(legacyFolderExists&&!legacyDllLoaded){
        SKSE::log::warn("[DBL-conflict] Leftover Data/SKSE/Plugins/SkyrimBottlePrototype folder detected. Remove it if you are no longer using the legacy prototype.");
    }
    if(legacyDllLoaded){
        legacyConflictDetected=true;
        SKSE::log::error("[DBL-conflict] Legacy SkyrimBottlePrototype.dll is loaded alongside DynamicBottleLiquidsSE.dll. Remove SkyrimBottlePrototype.dll (and any Data/SKSE/Plugins/SkyrimBottlePrototype folder) to prevent crashes and doubled bottle rendering. Skipping DynamicBottleLiquidsSE hook installation.");
        if(auto logger=spdlog::default_logger())logger->flush();
        return;
    }
    auto* data=RE::BSGraphics::Renderer::GetRendererData();
    if(!data||!data->context||!data->forwarder)throw std::runtime_error("Renderer unavailable");
    auto* immediateCtx=reinterpret_cast<ID3D11DeviceContext*>(data->context);
    const bool wrappedContext=dbl::native_d3d11::IsWrappedImmediateContext(immediateCtx);
    const auto requestedMode=dbl::ParseCompatibilityMode(dblui::RequestedCompatibilityMode());
    runtimeCompat.Resolve(requestedMode,wrappedContext);
    ComPtr<ID3D11DeviceContext1> rawCtx1;
    immediateCtx->QueryInterface(IID_PPV_ARGS(&rawCtx1));
    const std::string rawCtx1Owner=rawCtx1?dbl::native_d3d11::DescribeContextOwner(rawCtx1.Get()):std::string("none");
    const bool hasContext1=ExtendedContext(immediateCtx)!=nullptr;
    const auto frameworks=LoadedShaderFrameworks();
    const bool anyFramework=std::any_of(frameworks.begin(),frameworks.end(),[](HMODULE module){return module!=nullptr;});
    // Skyrim VR: the layout checks compile the framework's flat-screen shaders,
    // whose light data differs from the VR build's per-eye layout. Keep them
    // off until each one is verified in VR. The Open Shaders receiver check
    // only reads the overlay's bindings, which are the same in both builds.
    if constexpr(vrStereo)if(anyFramework){
        SKSE::log::info("[DBL-VR] Shader framework layout checks are off in VR, except the Open Shaders receiver");
        openReceiverAtlasSlot=ShaderCompatibility::ProbeOpenReceiver(L"Data/Shaders");
        if(openReceiverAtlasSlot)
            SKSE::log::info("[DBL-receiver] Verified Open point-light shader; native atlas at t{}",*openReceiverAtlasSlot);
#ifdef DBL_SKYRIM_VR
        else UseShaderBridgeReceiver();
#endif
    }
    if(!vrStereo&&anyFramework){
        const std::filesystem::path shaders=L"Data/Shaders";
        GlassSceneColor::layout=ShaderCompatibility::ProbeSceneColor(shaders);
        communityLighting.initialize(reinterpret_cast<ID3D11Device*>(data->forwarder),ShaderCompatibility::ProbeClusteredLighting(shaders));
        openReceiverAtlasSlot=ShaderCompatibility::ProbeOpenReceiver(shaders);
        const auto& scene=GlassSceneColor::layout;
        if(scene.flag)
            SKSE::log::info("[DBL-glass-color] Found {} at b{} starting c{}",scene.name,scene.slot,scene.firstRegister);
        else
            SKSE::log::info("[DBL-glass-color] Using default scene color: no compatible shader layout");
        if(const auto& layout=communityLighting.layout){
            SKSE::log::info("[DBL-CS-lighting] Clustered adapter verified encoding={} strict_registers={} light_bytes={} shadows={}",
                layout->parameters.layout[2],layout->strictRegisters,layout->parameters.layout[1]*16,layout->shadowStride);
        }else SKSE::log::info("[DBL-CS-lighting] Clustered-light adapter using native lighting fallback");
        if(openReceiverAtlasSlot)
            SKSE::log::info("[DBL-receiver] Verified Open point-light shader; native atlas at t{}",*openReceiverAtlasSlot);
    }
    initialize(reinterpret_cast<ID3D11Device*>(data->forwarder));
    forwardDraws.enabled=true;
    auto status=MH_Initialize();if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)throw std::runtime_error("MinHook initialization failed");
    if(!data->renderWindows[0].swapChain)throw std::runtime_error("SwapChain unavailable");
    hookedSwapChain=reinterpret_cast<IDXGISwapChain*>(data->renderWindows[0].swapChain);
    auto** swap=*reinterpret_cast<void***>(data->renderWindows[0].swapChain);
    void* drawTarget=IndexedDrawEntry(reinterpret_cast<ID3D11DeviceContext*>(data->context));
    void* presentTarget=swap[8];
    SKSE::log::info("[DBL-receiver] receiverSearch=on");
    if(MH_CreateHook(presentTarget,reinterpret_cast<void*>(&present),reinterpret_cast<void**>(&oldPresent))!=MH_OK)
        throw std::runtime_error("Present hook failed");
    auto drawStatus=HookIndexedDraw(drawTarget);
    auto presentStatus=drawStatus==MH_OK?MH_EnableHook(presentTarget):MH_UNKNOWN;
    SKSE::log::info("Hook activation: DrawIndexed={} Present={}",MH_StatusToString(drawStatus),MH_StatusToString(presentStatus));
    if(drawStatus!=MH_OK||presentStatus!=MH_OK){
        if(drawStatus==MH_OK)MH_RemoveHook(drawTarget);
        MH_RemoveHook(presentTarget);
        throw std::runtime_error("Hook activation failed; see individual statuses above");
    }
    void* resizeTarget=swap[13];
    if(resizeTarget){
        auto resizeStatus=MH_CreateHook(resizeTarget,reinterpret_cast<void*>(&resizeBuffers),reinterpret_cast<void**>(&oldResizeBuffers));
        if(resizeStatus==MH_OK){
            resizeStatus=MH_EnableHook(resizeTarget);
            if(resizeStatus!=MH_OK)MH_RemoveHook(resizeTarget);
        }
        if(resizeStatus!=MH_OK)SKSE::log::warn("[DBL-swapchain] ResizeBuffers hook skipped: {}",MH_StatusToString(resizeStatus));
    }
    SKSE::AllocTrampoline(64);
    if constexpr(vrStereo){
        // Immediate path only: the late optical composition assumes one view and
        // is not ported to stereo yet.
        forwardDraws.enabled=false;
        SKSE::log::info("[DBL-VR] Skyrim VR stereo rendering: immediate path with shared-snapshot refraction; late composition off");
        vrDiagnostics.Install(reinterpret_cast<ID3D11Device*>(data->forwarder),*reinterpret_cast<void***>(data->context));
        vrDiagnostics.enabled=true;
#ifdef DBL_SKYRIM_VR
        HMODULE module{};
        wchar_t path[MAX_PATH]{};
        if(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
               static_cast<LPCWSTR>(static_cast<void*>(*reinterpret_cast<void***>(data->context))),&module))
            GetModuleFileNameW(module,path,MAX_PATH);
        auto name=std::filesystem::path(path).filename().wstring();
        std::ranges::transform(name,name.begin(),[](wchar_t c){return static_cast<wchar_t>(std::towlower(c));});
        if(name.find(L"enb")!=std::wstring::npos||GetModuleHandleW(L"SkyrimVR_ENB.dll")){
            vrGlassShadowsOffForENB=!std::filesystem::exists(root/"VRGlassShadowsWithENB.enable");
            SKSE::log::info("[DBL-VR] ENB detected: see-through glass shadows {}",vrGlassShadowsOffForENB?
                "off (they show as a misplaced copy in each eye under ENB; VRGlassShadowsWithENB.enable keeps them on)":
                "kept on (VRGlassShadowsWithENB.enable)");
        }
#endif
    }
    installWorldPostProcessingHook();
    InstallEngineShadowCapture();
    communityLighting.reuseOnUpscaling=preUpscaleHookInstalled||nativePostProcessingHookInstalled;
    // Skyrim VR: the inventory capture hook has no verified VR target yet.
    if constexpr(!vrStereo)InstallInventoryRefraction();
    REL::Relocation<uintptr_t> vt{RE::VTABLE_BSLightingShader[0]};
    auto* lightingVtbl=reinterpret_cast<std::uintptr_t*>(vt.address());
    oldSetup=reinterpret_cast<GeometryFn>(lightingVtbl[6]);
    oldRestore=reinterpret_cast<GeometryFn>(lightingVtbl[7]);
    vt.write_vfunc(6,&setup);vt.write_vfunc(7,&restore);
    REL::Relocation<uintptr_t> utility{RE::VTABLE_BSUtilityShader[0]};
    auto* utilityVtbl=reinterpret_cast<std::uintptr_t*>(utility.address());
    oldUtilitySetup=reinterpret_cast<GeometryFn>(utilityVtbl[6]);
    oldUtilityRestore=reinterpret_cast<GeometryFn>(utilityVtbl[7]);
    utility.write_vfunc(6,&setupUtility);utility.write_vfunc(7,&restoreUtility);
    installHDRProbe();
    SKSE::log::info("[DBL-env] d3d11={} wrapped={} context1={} raw_ctx1={} compat_requested={} compat_effective={} projection={} arena={} om_uav_guard={} cull={} max_active_bottles={} legacy_conflict={}",
        dbl::native_d3d11::DescribeContextOwner(immediateCtx),
        wrappedContext,
        hasContext1,
        rawCtx1Owner,
        dbl::CompatibilityModeName(runtimeCompat.requested),
        runtimeCompat.safeMode?"safe":"full",
        runtimeCompat.AllowForeignPassProjection(),
        !vrStereo&&runtimeCompat.AllowConstantArena()&&bottleArena.supported,
        runtimeCompat.AllowOmUavQuery(),
        !vrStereo&&runtimeCompat.AllowFrontFaceCulling(),
        dblui::MaxActiveBottles(),
        legacyConflictDetected);
    SKSE::log::info("Bottle hooks ready. {} loaded shape/appearance profiles.",profiles.size());
    if(auto logger=spdlog::default_logger())logger->flush();
}

void ValidateBottleCoverage(){
    auto path=root/"assignments.json";
    if(!std::filesystem::exists(path))throw std::runtime_error("Missing assignments.json");
    std::ifstream input(path);nlohmann::json assignments;input>>assignments;
    if(assignments.size()!=303)throw std::runtime_error("Expected 303 base-game bottle assignments");
    auto* data=RE::TESDataHandler::GetSingleton();if(!data)throw std::runtime_error("Game data unavailable");
    std::vector<std::pair<RE::AlchemyItem*,std::string>> pending;
    std::unordered_set<RE::AlchemyItem*> seen;
    auto normalize=[](std::string s){for(auto& c:s){if(c=='/')c='\\';else c=char(std::tolower(static_cast<unsigned char>(c)));}return s;};
    unsigned missing=0,conflicts=0;std::string conflictNames;
    for(const auto& row:assignments){
        for(const auto& name:row.at("profiles"))if(!profiles.contains(name.get<std::string>()))throw std::runtime_error("Assignment references missing profile");
        std::string model=row.at("model");
        if(model!=row.at("original_model").get<std::string>())throw std::runtime_error("Base assignments must preserve vanilla model paths");
        std::error_code fsEc;
        const bool hasLoose=std::filesystem::exists(std::filesystem::path("Data/meshes")/model,fsEc);
        bool hasResource=hasLoose;
        if(!hasResource){
            std::string bsaPath="meshes\\"+model;
            for(auto& ch:bsaPath)if(ch=='/')ch='\\';
            RE::BSResourceNiBinaryStream stream(bsaPath.c_str());
            hasResource=stream.good();
        }
        if(!hasResource){
            ++missing;
            SKSE::log::warn("[DBL-coverage] Patched model not found in loose Data/meshes or BSA: {}",model);
            continue;
        }
        auto* item=data->LookupForm<RE::AlchemyItem>(row.at("form").get<uint32_t>(),row.at("plugin").get<std::string>());
        if(!item){++missing;SKSE::log::warn("[DBL-assignment] missing {}",row.at("editor_id").get<std::string>());continue;}
        if(!seen.insert(item).second)throw std::runtime_error("Duplicate base bottle assignment");
        const char* current=item->GetModel();
        if(normalize(current?current:"")!=normalize(row.at("original_model").get<std::string>())){
            // Expected with bottle replacers; reported once below.
            ++conflicts;conflictNames+=(conflictNames.empty()?"":", ")+row.at("editor_id").get<std::string>();continue;
        }
        pending.emplace_back(item,std::move(model));
    }
    if(conflicts)SKSE::log::info("[DBL-assignment] preserving {} non-vanilla models (replaced by another mod): {}",conflicts,conflictNames);
    // Validate coverage without redirecting vanilla model paths.
    SKSE::log::info("[DBL-coverage] validated={} missing={} model_conflicts={} expected=303; White Phial series excluded",pending.size(),missing,conflicts);
}
}
namespace {
class WideFileSink final : public spdlog::sinks::base_sink<std::mutex> {
    std::ofstream stream_;
public:
    explicit WideFileSink(const std::filesystem::path& path)
        : stream_(path,std::ios::binary|std::ios::trunc){}
protected:
    void sink_it_(const spdlog::details::log_msg& msg) override {
        if(!stream_.is_open())return;
        spdlog::memory_buf_t formatted;
        base_sink<std::mutex>::formatter_->format(msg,formatted);
        stream_.write(formatted.data(),static_cast<std::streamsize>(formatted.size()));
    }
    void flush_() override {
        if(stream_.is_open())stream_.flush();
    }
};
}
#ifdef DBL_SKYRIM_VR
// VR fork: upstream release plus the VR build number, both set in CMakeLists.txt.
constexpr REL::Version releaseVersion{DBL_VERSION_MAJOR,DBL_VERSION_MINOR,DBL_VERSION_PATCH,DBL_VERSION_BUILD};
// SKSE VR calls SKSEPlugin_Query and reports 1.4.15.1, so match the runtime family.
constexpr bool SkyrimVR(REL::Version runtime){return REL::Module::RuntimeFor(runtime)==REL::Module::Runtime::VR;}
extern "C" __declspec(dllexport) bool SKSEPlugin_Query(const SKSE::QueryInterface* skse, SKSE::PluginInfo* info) {
    info->infoVersion=SKSE::PluginInfo::kVersion;
    info->name="Dynamic Bottle Liquids SE";
    info->version=releaseVersion.pack();
    return !skse->IsEditor() && SkyrimVR(skse->RuntimeVersion());
}
#else
namespace {
constexpr REL::Version releaseVersion{DBL_VERSION_MAJOR,DBL_VERSION_MINOR,DBL_VERSION_PATCH,0};
constexpr REL::Version steam1597{1,5,97,0};
constexpr std::initializer_list<REL::Version> supportedRuntimes{
    steam1597,
    REL::Version{1,6,640,0}, REL::Version{1,6,659,0},
    REL::Version{1,6,1170,0}, REL::Version{1,6,1179,0},
    REL::Version{1,7,104,0}
};
}

extern "C" __declspec(dllexport) bool SKSEPlugin_Query(const SKSE::QueryInterface* skse, SKSE::PluginInfo* info) {
    if(!skse||!info)return false;
    info->infoVersion=SKSE::PluginInfo::kVersion;
    info->name="Dynamic Bottle Liquids SE";
    info->version=releaseVersion.pack();
    return !skse->IsEditor() && skse->RuntimeVersion()==steam1597;
}
extern "C" __declspec(dllexport) constinit SKSE::PluginVersionData SKSEPlugin_Version=[] {
    SKSE::PluginVersionData v;v.PluginVersion(releaseVersion);v.PluginName("Dynamic Bottle Liquids SE");v.AuthorName("DynamicBottleLiquids contributors");
    v.UsesAddressLibrary();v.UsesAddressLibraryV5();v.UsesStructsPost629();
    v.CompatibleVersions(supportedRuntimes);
    return v;
}();
#endif
extern "C" __declspec(dllexport) bool SKSEPlugin_Load(const SKSE::LoadInterface* skse) {
    try{
        if(!skse)return false;
        if(auto path=SKSE::log::log_directory()){
            std::error_code ec;
            std::filesystem::create_directories(*path,ec);
            auto sink=std::make_shared<WideFileSink>(*path/L"Dynamic Bottle Liquids SE.log");
            auto logger=std::make_shared<spdlog::logger>("Dynamic Bottle Liquids SE",std::move(sink));
            logger->set_level(spdlog::level::info);
            logger->flush_on(spdlog::level::info);
            spdlog::set_default_logger(std::move(logger));
        }
        auto flushLog=[](){if(auto logger=spdlog::default_logger())logger->flush();};
        if(skse->IsEditor()){
            spdlog::error("Dynamic Bottle Liquids SE does not run in the Creation Kit.");
            flushLog();
            return false;
        }
        const auto runtime=skse->RuntimeVersion();
#ifdef DBL_SKYRIM_VR
        spdlog::info("Dynamic Bottle Liquids SE VR {} | Skyrim {}",releaseVersion.string("."),runtime.string());
        if(!SkyrimVR(runtime)){
            spdlog::error("Unsupported Skyrim runtime {} (this build supports only Skyrim VR 1.4.15).",runtime.string());
            flushLog();
            return false;
        }
#else
        spdlog::info("Dynamic Bottle Liquids SE {}.{}.{} | Skyrim {}",
            releaseVersion.major(),releaseVersion.minor(),releaseVersion.patch(),runtime.string());
        if(std::find(supportedRuntimes.begin(),supportedRuntimes.end(),runtime)==supportedRuntimes.end()){
            spdlog::error("Unsupported Skyrim runtime {} (supported Steam/GOG runtimes: 1.5.97.0, 1.6.640.0, 1.6.659.0, 1.6.1170.0, 1.6.1179.0, 1.7.104.0).",
                runtime.string());
            flushLog();
            return false;
        }
#endif
        if(REL::Module::FindAddressLibrary().empty()){
            const auto execVersion=REL::Module::get().version();
            spdlog::error("Missing Address Library file Data/SKSE/Plugins/{} for Skyrim {}. Install Address Library for SKSE Plugins.",
                REL::Module::AddressLibraryFileName(execVersion),execVersion.string());
            flushLog();
            return false;
        }
        SKSE::Init(skse);
        // Collection starts only after the framework draws a DBL view.
#ifdef DBL_VR_TIMING
        dblui::EnableLogTiming(10);
#endif
        try{loadProfiles();LoadSavedVisual();}catch(const std::exception& e){SKSE::log::error("Profile load failed: {}",e.what());flushLog();return false;}
        flushLog();
        if(!SKSE::GetMessagingInterface()->RegisterListener([](SKSE::MessagingInterface::Message* m){
            if(m->type==SKSE::MessagingInterface::kDataLoaded){
                dblui::RegisterFramework();RegisterVisualMenu();
                try{install();}catch(const std::exception& e){SKSE::log::error("Bottle initialization failed: {}",e.what());}
                try{ValidateBottleCoverage();}catch(const std::exception& e){SKSE::log::warn("[DBL-coverage] Coverage validation skipped: {}",e.what());}
                if(auto logger=spdlog::default_logger())logger->flush();
            }
            if(m->type==SKSE::MessagingInterface::kPreLoadGame||m->type==SKSE::MessagingInterface::kNewGame){
                requestedSceneResetEpoch.fetch_add(1,std::memory_order_acq_rel);
            }
            if((m->type==SKSE::MessagingInterface::kPostLoadGame||m->type==SKSE::MessagingInterface::kNewGame)&&
               legacyConflictDetected&&!legacyConflictNotified){
                legacyConflictNotified=true;
                RE::DebugMessageBox("Dynamic Bottle Liquids SE detected legacy SkyrimBottlePrototype.dll loaded at the same time. Remove SkyrimBottlePrototype.dll (and any Data/SKSE/Plugins/SkyrimBottlePrototype folder) and restart Skyrim.");
            }
        })){
            SKSE::log::error("Could not register the SKSE message listener");
            flushLog();
            return false;
        }
        return true;
    }catch(...){
        if(auto logger=spdlog::default_logger())logger->flush();
        return false;
    }
}
