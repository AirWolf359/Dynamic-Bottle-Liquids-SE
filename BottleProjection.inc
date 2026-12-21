struct BottleProjection {
    static constexpr size_t maxPerFrame=6;
    // Native constant registers the caustic reads: the world matrix (cb2), the
    // camera (cb12) and the lights (PS cb2). Skyrim VR keeps two eyes of each.
    static constexpr UINT worldRegisters=vrStereo?6:3,frameRegisters=vrStereo?24:12,lightRegisters=vrStereo?49:30;
    struct Constants {
        V4 plane,body,absorption,controls,screen,lighting,shape;
        V4 rings[16];
    };
    static_assert(sizeof(Constants)==368);

#include "ProjectionTile.inc"

    bool HasReceiverLight(uint64_t frame) const { return receiverFrame==frame; }
    const RE::BSLight* ReceiverLight(uint64_t frame) const { return HasReceiverLight(frame)?receiverLight:nullptr; }
    const RE::BSLight* RecentReceiverLight(uint64_t frame) const {
        return (receiverFrame==frame||(frame>0&&receiverFrame==frame-1))?receiverLight:nullptr;
    }
    bool ReceiverReaches(const RE::BSGeometry* body,uint64_t frame) const {
        return HasReceiverLight(frame)&&(receiverOrigin-body->world.translate).SqrLength()<receiverRadiusSquared;
    }
    const RE::BSLight* PreviousMaskLight(uint64_t frame) const {
        return frame>0&&receiverFrame==frame-1&&ShadowCount(frame-1)?receiverLight:nullptr;
    }
    bool PreviousMaskLightReaches(const RE::BSGeometry* body) const {
        return (receiverOrigin-body->world.translate).SqrLength()<receiverRadiusSquared;
    }
    void CaptureReceiverLight(ID3D11DeviceContext* ctx,uint64_t frame,const RE::BSLight* light,
                              RE::NiPoint3 origin,float radiusSquared,RE::NiPoint3 anchor){
        if(HasReceiverLight(frame))return;
        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        auto* ranged=ExtendedContext(ctx);
        NativeConstantSlice geometry,lighting;
        geometry.Read(ctx,ranged,true,2);
        lighting.Read(ctx,ranged,false,2);
        if(geometry.Contains(worldRegisters)&&lighting.Contains(lightRegisters)&&
           receiverWorld.Copy(ctx,device.Get(),geometry)&&receiverLights.Copy(ctx,device.Get(),lighting)){
            receiverFrame=frame;
            receiverOrigin=origin;
            receiverRadiusSquared=radiusSquared;
            receiverAnchor=anchor;
            receiverLight=light;
        }
    }

    size_t Count(uint64_t frame) const {
        return std::max(CausticCount(frame),ShadowCount(frame));
    }
    size_t ShadowCount(uint64_t frame) const { return maskFrame==frame?maskCount:0; }
    size_t CausticCount(uint64_t frame) const { return submittedFrame==frame?submittedCount:0; }
    std::string_view Status(uint64_t frame) const {
        if(Count(frame))return "Projection drawn on the world scene";
        if(attemptedFrame==frame)return waiting;
        return "Waiting for a supported bottle's world draw";
    }

    void Reset(){
        for(auto& caster:casters)caster.size=0;
#ifdef DBL_SKYRIM_VR
        mergedFrame=~0ull;mergedCount=0;
        reach.Clear();
        probeFrame=~0ull;probeCount=0;
        for(auto& batch:probeBatches)batch.pending=false;
#endif
        receiverCasterLightFrame=~0ull;
        tiles={};atlasSizes={};tileBuilds=tileHits=0;
        submittedFrame=snapshotFrame=receiverFrame=maskFrame=~0ull;
    }
    void ReleaseExternal(){
        Reset();
        snapshot.Reset();snapshotView.Reset();
        currentDepthTexture.Reset();currentDepth.Reset();
        shadow.Reset();receiverDepth.Reset();maskSource.Reset();
        privateMask={};openMask=false;
        world={};camera={};lights={};donorLights={};localDonor={};receiverLights={};receiverWorld={};
    }

    void Initialize(ID3D11Device* device,const std::filesystem::path& directory){
        InitTiles(device,directory);
        ComPtr<ID3DBlob> code;
        check(D3DReadFileToBlob((directory/(vrStereo?"BottleProjectionVSVR.cso":"BottleProjectionVS.cso")).c_str(),&code));
        check(device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&vertex));
        check(D3DReadFileToBlob((directory/(vrStereo?"BottleProjectionPSVR.cso":"BottleProjectionPS.cso")).c_str(),code.ReleaseAndGetAddressOf()));
        check(device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&pixel));
        check(D3DReadFileToBlob((directory/(vrStereo?"BottleShadowMaskVSVR.cso":"BottleShadowMaskVS.cso")).c_str(),code.ReleaseAndGetAddressOf()));
        check(device->CreateVertexShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&maskVertex));
        check(D3DReadFileToBlob((directory/(vrStereo?"BottleShadowMaskPSVR.cso":"BottleShadowMaskPS.cso")).c_str(),code.ReleaseAndGetAddressOf()));
        check(device->CreatePixelShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&maskPixel));
#ifdef DBL_SKYRIM_VR
        // Without the probe the glass shadow keeps choosing by brightness and range.
        // Open Shaders draws point-light shadows in its own atlas, so the
        // engine mask's channels say nothing about where a light reaches.
        maskReach=!dbl::ShadersUseOpenPointShadowAtlas(L"Data/Shaders");
        if(!maskReach)SKSE::log::info("[DBL-VR-receiver] Light reach off: Open Shaders keeps point-light shadows outside the engine mask");
        else try{
            InitializeProbe(device,directory);
        }catch(const std::exception& e){
            probeShader.Reset();
            SKSE::log::warn("[DBL-VR-receiver] Light reach probe unavailable: {}",e.what());
        }
#endif

        D3D11_BUFFER_DESC bufferDesc{};
        bufferDesc.ByteWidth=sizeof(Constants);
        bufferDesc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        check(device->CreateBuffer(&bufferDesc,nullptr,&constants));
        bufferDesc.ByteWidth=sizeof(V4)*4;
        check(device->CreateBuffer(&bufferDesc,nullptr,&relativeCaster));
        if constexpr(vrStereo){
            bufferDesc.ByteWidth=sizeof(EyeConstants);
            check(device->CreateBuffer(&bufferDesc,nullptr,&eyeConstants));
        }
        D3D11_BLEND_DESC blendDesc{};
        auto& color=blendDesc.RenderTarget[0];
        color.BlendEnable=TRUE;
        color.SrcBlend=D3D11_BLEND_ONE;
        color.DestBlend=D3D11_BLEND_SRC1_COLOR;
        color.BlendOp=D3D11_BLEND_OP_ADD;
        color.SrcBlendAlpha=D3D11_BLEND_ZERO;
        color.DestBlendAlpha=D3D11_BLEND_ONE;
        color.BlendOpAlpha=D3D11_BLEND_OP_ADD;
        color.RenderTargetWriteMask=7;
        check(device->CreateBlendState(&blendDesc,&modulate));
        color.SrcBlend=D3D11_BLEND_ZERO;
        color.DestBlend=D3D11_BLEND_SRC_COLOR;
        color.DestBlendAlpha=D3D11_BLEND_SRC_ALPHA;
        color.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
        check(device->CreateBlendState(&blendDesc,&maskMultiply));

        D3D11_RASTERIZER_DESC rasterDesc{};
        rasterDesc.FillMode=D3D11_FILL_SOLID;
        rasterDesc.CullMode=D3D11_CULL_NONE;
        rasterDesc.DepthClipEnable=TRUE;
        check(device->CreateRasterizerState(&rasterDesc,&raster));
        D3D11_DEPTH_STENCIL_DESC depthDesc{};
        depthDesc.DepthEnable=FALSE;
        depthDesc.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;
        check(device->CreateDepthStencilState(&depthDesc,&noDepth));
    }

    struct Caster {
        const RE::BSGeometry* body{};
        Constants data{};
        const RE::BSLight* light{};
    };

    void RememberCaster(const RE::BSGeometry* body,uint64_t frame,const Constants& data,const RE::BSLight* light){
        if(attemptedFrame!=frame){
            attemptedFrame=frame;
            waiting="Waiting for a matching native fireplace light";
        }
        auto& batch=casters[frame%casters.size()];
        if(batch.frame!=frame){batch.frame=frame;batch.size=0;}
        const auto end=batch.entries.begin()+batch.size;
        const auto found=std::find_if(batch.entries.begin(),end,[&](const auto& e){return e.body==body;});
        if(found!=end)return;
        if(batch.size<maxPerFrame)batch.entries[batch.size++]={body,data,light};
    }

    std::span<const Caster> Casters(uint64_t frame) const {
        if(frame==0)return {};
#ifdef DBL_SKYRIM_VR
        // A bottle missing from one frame's draws made its glass shadow blink
        // off. Keep each bottle from the last few frames' draws.
        if(mergedFrame!=frame){
            mergedFrame=frame;mergedCount=0;
            for(uint64_t back=1;back<casters.size()&&back<=frame;++back){
                const auto& batch=casters[(frame-back)%casters.size()];
                if(batch.frame!=frame-back)continue;
                for(size_t i=0;i<batch.size&&mergedCount<maxPerFrame;++i){
                    const auto& entry=batch.entries[i];
                    if(std::none_of(merged.begin(),merged.begin()+mergedCount,[&](const Caster& m){return m.body==entry.body;}))
                        merged[mergedCount++]=entry;
                }
            }
        }
        return {merged.data(),mergedCount};
#else
        const auto& batch=casters[(frame-1)%casters.size()];
        return batch.frame==frame-1?std::span<const Caster>(batch.entries.data(),batch.size):std::span<const Caster>{};
#endif
    }

    std::span<const RE::BSLight* const> ReceiverCasterLights(uint64_t frame){
        // Rendered casters belong to the previous frame and stay fixed during
        // this frame. The caller still checks live light flags and membership.
        if(receiverCasterLightFrame!=frame){
            receiverCasterLightFrame=frame;
            receiverCasterLightCount=0;
            for(const auto& caster:Casters(frame)){
                auto end=receiverCasterLights.begin()+receiverCasterLightCount;
                if(caster.light&&std::find(receiverCasterLights.begin(),end,caster.light)==end)
                    receiverCasterLights[receiverCasterLightCount++]=caster.light;
            }
        }
        return {receiverCasterLights.data(),receiverCasterLightCount};
    }

    ID3D11ShaderResourceView* ModifiedMask(uint64_t frame) const {
        return maskFrame==frame&&maskCount?privateMask.srv.Get():nullptr;
    }

    bool IsOpenMask(uint64_t frame) const { return ModifiedMask(frame)&&openMask; }
    ID3D11ShaderResourceView* OpenReceiverLightView() const { return openReceiverView.Get(); }

    void BuildReceiverMask(ID3D11DeviceContext* ctx,uint64_t frame,ID3D11ShaderResourceView* original,
                           std::span<const Caster* const> batch,bool openReceiver){
        if(maskFrame==frame||!maskMultiply||batch.empty()||!HasReceiverLight(frame))return;
        attemptedFrame=frame;
        waiting="Waiting for the shadow receiver depth";
        ComPtr<ID3D11DepthStencilView> ds;
        ctx->OMGetRenderTargets(0,nullptr,&ds);
        if(!ds)return;
        ComPtr<ID3D11Resource> depthResource,maskResource;
        ds->GetResource(&depthResource);
        original->GetResource(&maskResource);
        ComPtr<ID3D11Texture2D> depth,source;
        if(FAILED(depthResource.As(&depth))||FAILED(maskResource.As(&source)))return;
        D3D11_TEXTURE2D_DESC depthDesc{},maskDesc{};
        depth->GetDesc(&depthDesc);
        source->GetDesc(&maskDesc);
        D3D11_SHADER_RESOURCE_VIEW_DESC maskView{};
        original->GetDesc(&maskView);
        if(!SingleTexture(depthDesc)||!SingleTexture(maskDesc)||maskDesc.Width!=depthDesc.Width||
           maskDesc.Height!=depthDesc.Height||maskView.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D||
           maskView.Format!=DXGI_FORMAT_R8G8B8A8_UNORM)return;
        const auto viewport=WorldViewport(ctx,depthDesc);
        if(!viewport)return;
        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        auto* ranged=ExtendedContext(ctx);
        NativeConstantSlice frameConstants;
        frameConstants.Read(ctx,ranged,true,12);
        if(!frameConstants.Contains(frameRegisters)||!SelectDepthView(device.Get(),depth.Get(),depthDesc))return;
        if(maskSource!=source){
            maskDesc.Format=maskView.Format;
            maskDesc.Usage=D3D11_USAGE_DEFAULT;
            maskDesc.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            maskDesc.CPUAccessFlags=maskDesc.MiscFlags=0;
            OpticalBuffers::Target replacement;
            check(device->CreateTexture2D(&maskDesc,nullptr,&replacement.texture));
            check(device->CreateRenderTargetView(replacement.texture.Get(),nullptr,&replacement.rt));
            check(device->CreateShaderResourceView(replacement.texture.Get(),nullptr,&replacement.srv));
            privateMask=std::move(replacement);
            maskSource=source;
        }
        if(openReceiver){
            if(!openReceiverView){
                D3D11_BUFFER_DESC info{};
                info.ByteWidth=sizeof(V4);
                info.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                info.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                info.StructureByteStride=sizeof(V4);
                check(device->CreateBuffer(&info,nullptr,openReceiverBuffer.ReleaseAndGetAddressOf()));
                D3D11_SHADER_RESOURCE_VIEW_DESC view{};
                view.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;
                view.Buffer.NumElements=1;
                check(device->CreateShaderResourceView(openReceiverBuffer.Get(),&view,&openReceiverView));
            }
            const V4 light{receiverOrigin.x,receiverOrigin.y,receiverOrigin.z,std::sqrt(receiverRadiusSquared)};
            ctx->UpdateSubresource(openReceiverBuffer.Get(),0,nullptr,&light,0,0);
            const float white[]={1,1,1,1};
            ctx->ClearRenderTargetView(privateMask.rt.Get(),white);
        }else{
            dblui::GPUCost timing(ctx,dblui::GPUStage::MaskTextureCopy);
            ctx->CopyResource(privateMask.texture.Get(),source.Get());
        }
        camera=std::move(frameConstants);
        world=receiverWorld;
        donorLights=receiverLights;
        localDonor=receiverWorld;
        lights={};
        maskFrame=frame;
        openMask=openReceiver;
        maskCount=0;
        for(const auto* caster:batch){
            values=caster->data;
            values.screen=*viewport;
            values.lighting={0,openReceiver?2.f:1.f,0,1};
            const auto& transform=caster->body->world;
            const auto offset=transform.translate-receiverAnchor;
            const float position[]{offset.x,offset.y,offset.z};
            V4 relative[4]{};
            const auto lightOffset=receiverOrigin-receiverAnchor;
            relative[3]={lightOffset.x,lightOffset.y,lightOffset.z,std::sqrt(receiverRadiusSquared)};
            for(size_t i=0;i<3;++i){
                const auto& row=transform.rotate.entry[i];
                relative[i]={row[0]*transform.scale,row[1]*transform.scale,row[2]*transform.scale,position[i]};
            }
            ctx->UpdateSubresource(relativeCaster.Get(),0,nullptr,relative,0,0);
            Submit(ctx,privateMask.rt.Get(),true,caster->body,frame);
            ++maskCount;
        }
    }

    // A bottle can project once per frame and only into the verified MAIN view.
    void Prepare(ID3D11DeviceContext* ctx,const RE::BSGraphics::RendererData* renderer,
                 const RE::BSGeometry* body,uint64_t frame,Constants data,const NativeConstantSlice* reflection,
                 bool nativeShadowed,bool useReceiver,bool multiple,SceneSnapshot* freshCapture,bool mayHaveLight,
                 const NativeConstantSlice* replacementLights=nullptr,bool ignoreMask=false){
        attemptedFrame=frame;
        if(!mayHaveLight){
            waiting="No eligible point light for caustics";
            return;
        }
        waiting="Projection shaders unavailable";
        if(submittedFrame!=frame){
            submittedFrame=frame;
            submittedCount=0;
        }
        const auto end=submitted.begin()+submittedCount;
        if(!modulate||submittedCount==maxPerFrame||std::find(submitted.begin(),end,body)!=end)return;
        waiting="Waiting for native scene depth";
        if(!renderer)return;
        const auto& scene=renderer->renderTargets[RE::RENDER_TARGET::kMAIN];
        const auto& mask=renderer->renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];

        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11DepthStencilView> depthView;
        ctx->OMGetRenderTargets(1,&target,&depthView);
        if(!target||!depthView)return;
        ComPtr<ID3D11Resource> colorResource,depthResource;
        target->GetResource(&colorResource);
        depthView->GetResource(&depthResource);
        if(colorResource.Get()!=scene.texture)return;
        ComPtr<ID3D11Texture2D> depth;
        if(FAILED(depthResource.As(&depth)))return;

        D3D11_TEXTURE2D_DESC depthDesc{};
        depth->GetDesc(&depthDesc);
        const auto viewDesc=DepthViewDescription(depthDesc);
        if(!viewDesc)return;
        waiting="Waiting for a matching world viewport";
        const auto viewport=WorldViewport(ctx,depthDesc);
        if(!viewport)return;
        data.screen=*viewport;

        auto* shadowSRV=reinterpret_cast<ID3D11ShaderResourceView*>(mask.SRV);
        ComPtr<ID3D11ShaderResourceView> receiverShadow;
        if(shadowSRV&&mask.texture){
            D3D11_TEXTURE2D_DESC shadowDesc{};
            D3D11_SHADER_RESOURCE_VIEW_DESC shadowView{};
            mask.texture->GetDesc(&shadowDesc);
            shadowSRV->GetDesc(&shadowView);
            if(shadowDesc.Width==depthDesc.Width&&shadowDesc.Height==depthDesc.Height&&
               shadowView.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D&&shadowView.Texture2D.MostDetailedMip==0)
                receiverShadow=shadowSRV;
        }
        waiting="Waiting for the fireplace light and its receiver mask";
        if(useReceiver&&(!ReceiverReaches(body,frame)||!receiverShadow))return;
        // ignoreMask: the light was already chosen, and the engine mask holds
        // no shadow for it (Open Shaders in VR).
        const bool readMask=receiverShadow&&!ignoreMask;
        data.lighting.y=readMask?1.f:0.f;
        data.lighting.z=(nativeShadowed||useReceiver)&&readMask?0.f:1.f;
        data.lighting.w=useReceiver?1.f:0.f;

        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        auto* ranged=ExtendedContext(ctx);
        NativeConstantSlice nativeWorld,nativeFrame,nativeLights;
        nativeWorld.Read(ctx,ranged,true,2);
        nativeFrame.Read(ctx,ranged,true,12);
        nativeLights.Read(ctx,ranged,false,2);
        if(replacementLights)nativeLights=*replacementLights;
        waiting="Waiting for native camera and light constants";
        if(!nativeWorld.Contains(worldRegisters)||!nativeFrame.Contains(frameRegisters)||
           (!nativeLights.Contains(lightRegisters)&&!reflection&&!useReceiver))return;
        waiting="Unable to copy the scene inputs";
        if(!SelectDepthView(device.Get(),depth.Get(),depthDesc))return;
        // Submit unbinds the world DSV before sampling. For a single receiver,
        // Test241's first depth copy and live view therefore contain identical pixels.
        if(!multiple){
            snapshotFrame=~0ull;
            receiverDepth=currentDepth;
        }else if(snapshotFrame!=frame||memcmp(&snapshotViewport,&data.screen,sizeof(V4))!=0){
            // freshCapture is supplied only for a successful copy on this exact
            // bottle draw. Older same-frame optical captures are ineligible.
            receiverDepth=freshCapture?freshCapture->LendDepth():nullptr;
            if(!receiverDepth){
                EnsureDepthSnapshot(device.Get(),depthDesc,*viewDesc);
                dblui::GPUCost timing(ctx,dblui::GPUStage::CausticDepthCopy);
                ctx->CopyResource(snapshot.Get(),depth.Get());
                receiverDepth=snapshotView;
            }
            snapshotFrame=frame;
            snapshotViewport=data.screen;
        }

        world=std::move(nativeWorld);
        camera=std::move(nativeFrame);
        lights=nativeLights.Contains(lightRegisters)?std::move(nativeLights):NativeConstantSlice{};
        shadow=std::move(receiverShadow);
        donorLights=useReceiver?receiverLights:(reflection?*reflection:NativeConstantSlice{});
        localDonor=useReceiver?receiverWorld:NativeConstantSlice{};
        values=data;
        Submit(ctx,target.Get(),false,body,frame);
        submitted[submittedCount++]=body;
    }

#ifdef DBL_SKYRIM_VR
    // Skyrim VR: with Light Limit Fix the per-object light arrays are empty.
    // Build the caustic's light constants from the bottle's scene lights, in
    // the native VR layout, with positions local to the bottle (the same for
    // both eyes): channels c14, positions c27 [eye*count+i], colours c41,
    // counts c48 (lights, shadowed lights).
    struct LocalLight { float position[3],radius,color[3]; int channel; };
    // Ranged binds (VSSetConstantBuffers1) take a multiple of 16 registers;
    // with 49 the bind is dropped and the shader reads no lights.
    static constexpr UINT llfRegisters=(lightRegisters+15)/16*16;
    std::optional<NativeConstantSlice> LocalLightConstants(ID3D11DeviceContext* ctx,const LocalLight* lights,UINT count,UINT shadowed){
        if(!llfLights){
            ComPtr<ID3D11Device> device;ctx->GetDevice(&device);
            D3D11_BUFFER_DESC desc{};desc.ByteWidth=16*llfRegisters;desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            if(FAILED(device->CreateBuffer(&desc,nullptr,&llfLights)))return std::nullopt;
        }
        V4 registers[llfRegisters]{};
        for(UINT i=0;i<count;++i){
            const auto& l=lights[i];
            if(i<4)(&registers[14].x)[i]=float(l.channel);
            for(UINT eye=0;eye<2;++eye)registers[27+eye*count+i]={l.position[0],l.position[1],l.position[2],l.radius};
            registers[41+i]={l.color[0],l.color[1],l.color[2],1};
        }
        registers[48]={float(count),float(shadowed),0,0};
        ctx->UpdateSubresource(llfLights.Get(),0,nullptr,registers,0,0);
        NativeConstantSlice slice;slice.buffer=llfLights;slice.first=0;slice.count=llfRegisters;
        return slice;
    }

    // Skyrim VR: the see-through glass shadow takes one light a frame, chosen
    // on the CPU. Brightness and range alone let a window light with a
    // room-wide range win at bottles its shadow never reaches. During a
    // bottle's draw, read the engine's shadow mask around its base for every
    // channel; the result comes back a few frames later.
    static constexpr UINT probeSlots=8,probeRing=4;
    using ReachTable=LightReachTable<RE::BSGeometry,RE::BSLight>;
    // False with Open Shaders, whose point-light shadows are not in the mask.
    bool EngineMaskHasPointShadows() const { return maskReach; }
    std::optional<float> LightReach(const RE::BSGeometry* body,const RE::BSLight* light,uint64_t frame) const {
        return reach.Reach(body,light,frame);
    }
    // base: the bottle's local base centre (xyz) and the ring radius around it (w).
    // channels: the light on each mask channel in this draw.
    void ProbeLightReach(ID3D11DeviceContext* ctx,const RE::BSGeometry* body,uint64_t frame,const V4& base,
                         const std::array<const RE::BSLight*,4>& channels,bool priority){
        if(!probeShader||!body)return;
        RollProbes(ctx,frame);
        if(probeCount==probeSlots||(!priority&&reach.ProbedWithin(body,frame,15)))return;
        if(std::none_of(channels.begin(),channels.end(),[](const RE::BSLight* l){return l!=nullptr;}))return;
        const auto* renderer=RE::BSGraphics::Renderer::GetRendererData();
        if(!renderer)return;
        const auto& mask=renderer->renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];
        auto* maskView=reinterpret_cast<ID3D11ShaderResourceView*>(mask.SRV);
        if(!maskView||!mask.texture)return;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11DepthStencilView> depthView;
        ctx->OMGetRenderTargets(1,&target,&depthView);
        if(!depthView)return;
        ComPtr<ID3D11Resource> depthResource;depthView->GetResource(&depthResource);
        ComPtr<ID3D11Texture2D> depth;
        if(FAILED(depthResource.As(&depth)))return;
        D3D11_TEXTURE2D_DESC depthDesc{},maskDesc{};
        depth->GetDesc(&depthDesc);mask.texture->GetDesc(&maskDesc);
        if(maskDesc.Width!=depthDesc.Width||maskDesc.Height!=depthDesc.Height)return;
        const auto viewport=WorldViewport(ctx,depthDesc);
        if(!viewport)return;
        auto* ranged=ExtendedContext(ctx);
        if(!ranged)return;
        NativeConstantSlice bodyWorld,camera;
        bodyWorld.Read(ctx,ranged,true,2);
        camera.Read(ctx,ranged,true,12);
        if(!bodyWorld.Contains(worldRegisters)||!camera.Contains(frameRegisters))return;

        const UINT slot=probeCount;
        const ProbeConstants data{base,{viewport->x,viewport->y,0,0},slot,{}};
        ctx->UpdateSubresource(probeConstants[slot].Get(),0,nullptr,&data,0,0);
        // Save the compute state the probe replaces.
        ComPtr<ID3D11ComputeShader> oldShader;
        ID3D11ClassInstance* classes[256]{};UINT classCount=256;
        ctx->CSGetShader(&oldShader,classes,&classCount);
        ComPtr<ID3D11ShaderResourceView> oldMask;ctx->CSGetShaderResources(2,1,&oldMask);
        ComPtr<ID3D11UnorderedAccessView> oldResult;ctx->CSGetUnorderedAccessViews(0,1,&oldResult);
        const UINT bufferSlots[]={2,6,12};
        ComPtr<ID3D11Buffer> oldBuffers[3];UINT oldFirst[3]{},oldCount[3]{};
        for(int i=0;i<3;++i)ranged->CSGetConstantBuffers1(bufferSlots[i],1,&oldBuffers[i],&oldFirst[i],&oldCount[i]);

        auto* worldBuffer=bodyWorld.buffer.Get();ranged->CSSetConstantBuffers1(2,1,&worldBuffer,&bodyWorld.first,&bodyWorld.count);
        auto* cameraBuffer=camera.buffer.Get();ranged->CSSetConstantBuffers1(12,1,&cameraBuffer,&camera.first,&camera.count);
        auto* probeBuffer=probeConstants[slot].Get();ctx->CSSetConstantBuffers(6,1,&probeBuffer);
        ctx->CSSetShaderResources(2,1,&maskView);
        auto* result=probeResultView.Get();ctx->CSSetUnorderedAccessViews(0,1,&result,nullptr);
        ctx->CSSetShader(probeShader.Get(),nullptr,0);
        {
            dblui::GPUCost timing(ctx,dblui::GPUStage::CausticReceiver);
            ctx->Dispatch(1,1,1);
        }
        auto* restoreResult=oldResult.Get();UINT keep=~0u;
        ctx->CSSetUnorderedAccessViews(0,1,&restoreResult,&keep);
        auto* restoreMask=oldMask.Get();ctx->CSSetShaderResources(2,1,&restoreMask);
        for(int i=0;i<3;++i){auto* b=oldBuffers[i].Get();ranged->CSSetConstantBuffers1(bufferSlots[i],1,&b,&oldFirst[i],&oldCount[i]);}
        ctx->CSSetShader(oldShader.Get(),classes,classCount);
        for(UINT i=0;i<classCount;++i)if(classes[i])classes[i]->Release();

        probeSamples[slot]={body,frame,channels,{}};
        ++probeCount;
        reach.MarkProbed(body,frame);
    }
#endif
    // Skyrim VR: Light Limit Fix empties the per-object light arrays, and the
    // mask then reads its light list (t35). The VR mask reads Community Shaders
    // Expanded's layout, 96 bytes per light with a position per eye; any other
    // layout leaves the mask without a light, so skip the copy and draws.
    static bool UnreadableLightList(ID3D11DeviceContext* ctx){
        ComPtr<ID3D11ShaderResourceView> cluster;
        ctx->PSGetShaderResources(35,1,&cluster);
        if(!cluster)return false;
        ComPtr<ID3D11Resource> resource;cluster->GetResource(&resource);
        ComPtr<ID3D11Buffer> buffer;
        if(FAILED(resource.As(&buffer)))return false;
        D3D11_BUFFER_DESC desc{};buffer->GetDesc(&desc);
        if(desc.StructureByteStride==96)return false;
        static bool reported=false;
        if(!reported){reported=true;SKSE::log::info("[DBL-VR-receiver] Light Limit Fix stores {} bytes per light; see-through bottle shadows need 96 and are skipped",desc.StructureByteStride);}
        return true;
    }

private:
#ifdef DBL_SKYRIM_VR
    struct ProbeConstants { V4 base,viewport; UINT slot,pad[3]; };
    static_assert(sizeof(ProbeConstants)==48);
    struct ProbeBatch {
        ComPtr<ID3D11Buffer> staging;
        uint64_t frame=~0ull;
        UINT count{};
        std::array<ReachTable::Sample,probeSlots> samples{};
        bool pending{};
    };
    ComPtr<ID3D11ComputeShader> probeShader;
    bool maskReach=true;
    std::array<ComPtr<ID3D11Buffer>,probeSlots> probeConstants;
    ComPtr<ID3D11Buffer> probeResult;
    ComPtr<ID3D11UnorderedAccessView> probeResultView;
    std::array<ProbeBatch,probeRing> probeBatches;
    std::array<ReachTable::Sample,probeSlots> probeSamples{};
    uint64_t probeFrame=~0ull;
    UINT probeCount=0,probeNext=0;
    ReachTable reach;

    void InitializeProbe(ID3D11Device* device,const std::filesystem::path& directory){
        ComPtr<ID3DBlob> code;
        check(D3DReadFileToBlob((directory/"BottleLightProbeCSVR.cso").c_str(),&code));
        check(device->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&probeShader));
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth=sizeof(ProbeConstants);desc.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        for(auto& buffer:probeConstants)check(device->CreateBuffer(&desc,nullptr,&buffer));
        desc.ByteWidth=16*probeSlots;desc.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
        check(device->CreateBuffer(&desc,nullptr,&probeResult));
        D3D11_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;view.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;
        view.Buffer.NumElements=probeSlots;
        check(device->CreateUnorderedAccessView(probeResult.Get(),&view,&probeResultView));
        desc.BindFlags=0;desc.Usage=D3D11_USAGE_STAGING;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        for(auto& batch:probeBatches)check(device->CreateBuffer(&desc,nullptr,&batch.staging));
    }

    // At a new frame: queue the last frame's results for readback and read
    // any that the GPU has finished, without waiting.
    void RollProbes(ID3D11DeviceContext* ctx,uint64_t frame){
        if(probeFrame==frame)return;
        if(probeFrame!=~0ull&&probeCount){
            auto& batch=probeBatches[probeNext];
            probeNext=(probeNext+1)%probeRing;
            ctx->CopyResource(batch.staging.Get(),probeResult.Get());
            batch.frame=probeFrame;batch.count=probeCount;batch.samples=probeSamples;batch.pending=true;
        }
        probeFrame=frame;probeCount=0;
        for(auto& batch:probeBatches){
            if(!batch.pending)continue;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            const HRESULT result=ctx->Map(batch.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&mapped);
            if(result==DXGI_ERROR_WAS_STILL_DRAWING)continue;
            batch.pending=false;
            if(FAILED(result))continue;
            const auto* values=static_cast<const float*>(mapped.pData);
            for(UINT i=0;i<batch.count;++i){
                auto sample=batch.samples[i];
                std::copy_n(values+4*i,4,sample.reach.begin());
                reach.Store(sample);
            }
            ctx->Unmap(batch.staging.Get(),0);
        }
    }
#endif
    void EnsureDepthSnapshot(ID3D11Device* device,D3D11_TEXTURE2D_DESC depthDesc,
                             const D3D11_SHADER_RESOURCE_VIEW_DESC& viewDesc){
        auto oldFormat=DXGI_FORMAT_UNKNOWN;
        if(snapshot){
            D3D11_TEXTURE2D_DESC old{};
            snapshot->GetDesc(&old);
            if(old.Width==depthDesc.Width&&old.Height==depthDesc.Height&&old.Format==depthDesc.Format)
                oldFormat=viewFormat;
        }
        if(oldFormat!=viewDesc.Format){
            depthDesc.Usage=D3D11_USAGE_DEFAULT;
            depthDesc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
            depthDesc.CPUAccessFlags=depthDesc.MiscFlags=0;
            ComPtr<ID3D11Texture2D> replacement;
            ComPtr<ID3D11ShaderResourceView> replacementView;
            check(device->CreateTexture2D(&depthDesc,nullptr,&replacement));
            check(device->CreateShaderResourceView(replacement.Get(),&viewDesc,&replacementView));
            snapshot=std::move(replacement);
            snapshotView=std::move(replacementView);
            viewFormat=viewDesc.Format;
        }
    }

    static bool SingleTexture(const D3D11_TEXTURE2D_DESC& desc){
        return desc.SampleDesc.Count==1&&desc.ArraySize==1&&desc.MipLevels==1;
    }

    static std::optional<D3D11_SHADER_RESOURCE_VIEW_DESC> DepthViewDescription(const D3D11_TEXTURE2D_DESC& desc){
        if(!SingleTexture(desc)||!(desc.BindFlags&D3D11_BIND_SHADER_RESOURCE))return std::nullopt;
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        switch(desc.Format){
            case DXGI_FORMAT_R24G8_TYPELESS: view.Format=DXGI_FORMAT_R24_UNORM_X8_TYPELESS;break;
            case DXGI_FORMAT_R32_TYPELESS: view.Format=DXGI_FORMAT_R32_FLOAT;break;
            case DXGI_FORMAT_R32G8X24_TYPELESS: view.Format=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;break;
            default:return std::nullopt;
        }
        view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;
        view.Texture2D.MipLevels=1;
        return view;
    }

    static std::optional<V4> WorldViewport(ID3D11DeviceContext* ctx,const D3D11_TEXTURE2D_DESC& depth){
        D3D11_VIEWPORT v{};
        UINT count=1;
        ctx->RSGetViewports(&count,&v);
        if(count!=1||v.TopLeftX!=0||v.TopLeftY!=0||v.Width<=0||v.Height<=0||v.Width>depth.Width||
           v.Height>depth.Height||v.MinDepth<0||v.MaxDepth>1||v.MaxDepth<=v.MinDepth)return std::nullopt;
        return V4{v.Width,v.Height,v.MinDepth,v.MaxDepth};
    }

    bool SelectDepthView(ID3D11Device* device,ID3D11Texture2D* depth,const D3D11_TEXTURE2D_DESC& desc){
        if(depth==currentDepthTexture.Get())return true;
        const auto descView=DepthViewDescription(desc);
        if(!descView)return false;
        ComPtr<ID3D11ShaderResourceView> view;
        check(device->CreateShaderResourceView(depth,&*descView,&view));
        currentDepthTexture=depth;
        currentDepth=std::move(view);
        snapshotFrame=~0ull;
        return true;
    }

    // Shade the verified MAIN target before this bottle draws its liquid and
    // glass. The world has depth and lighting already, and later draws cover
    // the projection in their original order even with a different HDR path.
    void Submit(ID3D11DeviceContext* ctx,ID3D11RenderTargetView* target,bool writingMask,const RE::BSGeometry* owner,uint64_t frame){
        OpticalState saved(ctx);
        auto* ranged=ExtendedContext(ctx);
#ifdef DBL_SKYRIM_VR
        // Slot 13 carries the eye of the VR caustic draw.
        const UINT vertexSlots[]={0,2,7,8,9,10,12,13}, pixelSlots[]={2,9,10,11,13};
#else
        const UINT vertexSlots[]={0,2,7,8,9,10,12}, pixelSlots[]={2,9,10,11};
#endif
        struct ProjectionBindingsGuard {
            ID3D11DeviceContext* ctx;
            ID3D11DeviceContext1* ranged;
            const UINT* vSlots;size_t vCount;
            const UINT* pSlots;size_t pCount;
            NativeConstantSlice oldVS[std::extent_v<decltype(vertexSlots)>],oldPS[std::extent_v<decltype(pixelSlots)>];
            ComPtr<ID3D11ShaderResourceView> previousCluster;
            NativeConstantSlice previousStrict;
            bool maskBound=false;
            ProjectionBindingsGuard(ID3D11DeviceContext* c,ID3D11DeviceContext1* r,const UINT* vs,size_t vc,const UINT* ps,size_t pc)
                :ctx(c),ranged(r),vSlots(vs),vCount(vc),pSlots(ps),pCount(pc){
                for(size_t i=0;i<vCount;++i)oldVS[i].Read(ctx,ranged,true,vSlots[i]);
                for(size_t i=0;i<pCount;++i)oldPS[i].Read(ctx,ranged,false,pSlots[i]);
            }
            ~ProjectionBindingsGuard(){
                if(maskBound){
                    auto* old=previousCluster.Get();ctx->VSSetShaderResources(35,1,&old);
                    previousStrict.Bind(ctx,ranged,true,3);
                }
                for(size_t i=0;i<vCount;++i)oldVS[i].Bind(ctx,ranged,true,vSlots[i]);
                for(size_t i=0;i<pCount;++i)oldPS[i].Bind(ctx,ranged,false,pSlots[i]);
            }
        } bindingsGuard(ctx,ranged,vertexSlots,std::size(vertexSlots),pixelSlots,std::size(pixelSlots));
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx->GSSetShader(nullptr,nullptr,0);
        ctx->RSSetState(raster.Get());
        auto* cb=constants.Get();ctx->PSSetConstantBuffers(10,1,&cb);
        cb=tileBuffer.Get();ctx->PSSetConstantBuffers(11,1,&cb);
        auto* tile=SelectTile(ctx,owner,frame,!writingMask);
        if(!tile)dblui::RecordTile(!writingMask,dblui::TileEvent::Fallback);
        if(tileBuffer){
            const TileView disabled{};
            ctx->UpdateSubresource(tileBuffer.Get(),0,nullptr,tile?&tile->view:&disabled,0,0);
        }
        auto* tileInput=tile?tile->target.srv.Get():nullptr;
        ctx->PSSetShaderResources(3,1,&tileInput);
        auto* focusInput=tile&&!writingMask?tile->focus.srv.Get():nullptr;
        ctx->PSSetShaderResources(4,1,&focusInput);
        if(tile){auto* filter=tileSampler.Get();ctx->PSSetSamplers(0,1,&filter);}
        ctx->OMSetRenderTargets(1,&target,nullptr);
        if(noDepth)ctx->OMSetDepthStencilState(noDepth.Get(),0);
        ctx->OMSetBlendState(writingMask?maskMultiply.Get():modulate.Get(),nullptr,~0u);
        const D3D11_VIEWPORT viewport{0,0,values.screen.x,values.screen.y,values.screen.z,values.screen.w};
        ctx->RSSetViewports(1,&viewport);
        ctx->VSSetShader(writingMask?maskVertex.Get():vertex.Get(),nullptr,0);
        ctx->PSSetShader(writingMask?maskPixel.Get():pixel.Get(),nullptr,0);
        auto* block=constants.Get();
        ctx->UpdateSubresource(block,0,nullptr,&values,0,0);
        ctx->VSSetConstantBuffers(10,1,&block);
        ctx->PSSetConstantBuffers(10,1,&block);
        lights.Bind(ctx,ranged,true,0);
        world.Bind(ctx,ranged,true,2);
        world.Bind(ctx,ranged,false,2);
        donorLights.Bind(ctx,ranged,true,7);
        localDonor.Bind(ctx,ranged,true,8);
        camera.Bind(ctx,ranged,true,12);

        if(writingMask){
            ComPtr<ID3D11ShaderResourceView> cluster;
            ctx->PSGetShaderResources(35,1,&cluster);
            ctx->VSGetShaderResources(35,1,&bindingsGuard.previousCluster);
            auto* clusterView=cluster.Get();ctx->VSSetShaderResources(35,1,&clusterView);
            bindingsGuard.previousStrict.Read(ctx,ranged,true,3);
            bindingsGuard.maskBound=true;
            NativeConstantSlice strict;strict.Read(ctx,ranged,false,3);
            strict.Bind(ctx,ranged,true,3);
            auto* relative=relativeCaster.Get();
            ctx->VSSetConstantBuffers(9,1,&relative);
            ctx->PSSetConstantBuffers(9,1,&relative);
        }
        ID3D11ShaderResourceView* inputs[]={writingMask?currentDepth.Get():receiverDepth.Get(),
                                          writingMask?nullptr:currentDepth.Get(),writingMask?nullptr:shadow.Get()};
        ctx->PSSetShaderResources(0,3,inputs);
#ifdef DBL_SKYRIM_VR
        // The VR caustic's vertex shader reads the mask at the bottle to skip
        // shadowed lights that do not reach it; with no mask bound it keeps
        // every light.
        ComPtr<ID3D11ShaderResourceView> oldVertexMask;
        if(!writingMask){
            ctx->VSGetShaderResources(2,1,&oldVertexMask);
            auto* vertexMask=maskReach?shadow.Get():nullptr;ctx->VSSetShaderResources(2,1,&vertexMask);
        }
#endif
        ComPtr<ID3DUserDefinedAnnotation> annotation;
        ctx->QueryInterface(IID_PPV_ARGS(&annotation));
        const bool marked=annotation&&annotation->GetStatus();
        if(marked)annotation->BeginEvent(writingMask?L"DBL fireplace shadow mask":L"DBL bottle caustic");
        {
            dblui::GPUCost timing(ctx,writingMask?dblui::GPUStage::Compose:dblui::GPUStage::CausticReceiver);
            if constexpr(vrStereo){
                // Skyrim VR: one draw per eye, each in its half of the double-wide
                // target, for the caustic and the receiver mask alike.
                if(eyeConstants){
                    auto* eyeBlock=eyeConstants.Get();
                    ctx->VSSetConstantBuffers(13,1,&eyeBlock);
                    ctx->PSSetConstantBuffers(13,1,&eyeBlock);
                    const float width=values.screen.x*.5f;
                    for(UINT eye=0;eye<2;++eye){
                        const EyeConstants data{{width*float(eye),0,width,values.screen.y},eye,{}};
                        ctx->UpdateSubresource(eyeBlock,0,nullptr,&data,0,0);
                        const D3D11_VIEWPORT half{width*float(eye),0,width,values.screen.y,values.screen.z,values.screen.w};
                        ctx->RSSetViewports(1,&half);
                        ctx->Draw(4,0);
                    }
                }
            }else ctx->Draw(4,0);
        }
        if(marked)annotation->EndEvent();
#ifdef DBL_SKYRIM_VR
        if(!writingMask){auto* old=oldVertexMask.Get();ctx->VSSetShaderResources(2,1,&old);}
#endif
    }

    NativeConstantSlice world,camera,lights,donorLights,localDonor,receiverLights,receiverWorld;
    struct EyeConstants { V4 area; UINT eye,pad[3]; };
    static_assert(sizeof(EyeConstants)==32);
    ComPtr<ID3D11Buffer> constants,relativeCaster,eyeConstants,llfLights;
    ComPtr<ID3D11VertexShader> vertex,maskVertex;
    ComPtr<ID3D11PixelShader> pixel,maskPixel;
    ComPtr<ID3D11BlendState> modulate,maskMultiply;
    ComPtr<ID3D11DepthStencilState> noDepth;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11Texture2D> snapshot,currentDepthTexture,maskSource;
    ComPtr<ID3D11ShaderResourceView> snapshotView,currentDepth,shadow,receiverDepth;
    OpticalBuffers::Target privateMask;
    bool openMask{};
    ComPtr<ID3D11Buffer> openReceiverBuffer;
    ComPtr<ID3D11ShaderResourceView> openReceiverView;
    struct CasterBatch {
        std::array<Caster,maxPerFrame> entries;
        uint64_t frame=~0ull;
        size_t size=0;
    };
#ifdef DBL_SKYRIM_VR
    std::array<CasterBatch,4> casters;
    mutable std::array<Caster,maxPerFrame> merged{};
    mutable uint64_t mergedFrame=~0ull;
    mutable size_t mergedCount=0;
#else
    std::array<CasterBatch,2> casters;
#endif
    std::array<const RE::BSLight*,maxPerFrame> receiverCasterLights{};
    size_t receiverCasterLightCount{};
    uint64_t receiverCasterLightFrame=~0ull;
    std::array<const RE::BSGeometry*,maxPerFrame> submitted{};
    size_t submittedCount=0,maskCount=0;
    RE::NiPoint3 receiverOrigin{},receiverAnchor{};
    const RE::BSLight* receiverLight{};
    float receiverRadiusSquared=0;
    Constants values{};
    V4 snapshotViewport{};
    DXGI_FORMAT viewFormat{};
    uint64_t submittedFrame=~0ull,attemptedFrame=~0ull,receiverFrame=~0ull,snapshotFrame=~0ull,maskFrame=~0ull;
    std::string_view waiting;
} bottleProjection;

