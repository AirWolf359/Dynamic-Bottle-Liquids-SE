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

#ifdef DBL_SKYRIM_VR
    const char* receiverName=""; // test build
#endif
    bool HasReceiverLight(uint64_t frame) const { return receiverFrame==frame; }
    const RE::BSLight* ReceiverLight(uint64_t frame) const { return HasReceiverLight(frame)?receiverLight:nullptr; }
    const RE::BSLight* RecentReceiverLight(uint64_t frame) const {
        return (receiverFrame==frame||(frame>0&&receiverFrame==frame-1))?receiverLight:nullptr;
    }
    bool ReceiverReaches(const RE::BSGeometry* body,uint64_t frame) const {
        return HasReceiverLight(frame)&&(receiverOrigin-body->world.translate).SqrLength()<receiverRadiusSquared;
    }
    void CaptureReceiverLight(ID3D11DeviceContext* ctx,uint64_t frame,const RE::BSLight* light,
                              RE::NiPoint3 origin,float radiusSquared,RE::NiPoint3 anchor){
        if(HasReceiverLight(frame))return;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext1> ranged;
        ctx->GetDevice(&device);
        ctx->QueryInterface(IID_PPV_ARGS(&ranged));
        NativeConstantSlice geometry,lighting;
        geometry.Read(ctx,ranged.Get(),true,2);
        lighting.Read(ctx,ranged.Get(),false,2);
        if(geometry.Contains(worldRegisters)&&lighting.Contains(lightRegisters)&&
           receiverWorld.Copy(ctx,device.Get(),geometry)&&receiverLights.Copy(ctx,device.Get(),lighting)){
            receiverFrame=frame;
            receiverOrigin=origin;
            receiverRadiusSquared=radiusSquared;
            receiverAnchor=anchor;
            receiverLight=light;
#ifdef DBL_SKYRIM_VR
            static int dumped=0;
            if(dumped<2){
                ++dumped;
                DumpSlice(ctx,"receiver",receiverName,geometry,false,anchor);
                DumpSlice(ctx,"receiver",receiverName,lighting,true,anchor);
                SKSE::log::info("[DBL-VR-enb] receiver above: light at [{:.1f} {:.1f} {:.1f}] radius {:.0f}",
                    origin.x,origin.y,origin.z,std::sqrt(radiusSquared));
            }
#endif
        }
    }

    size_t Count(uint64_t frame) const {
        return std::max(CausticCount(frame),ShadowCount(frame));
    }
    size_t ShadowCount(uint64_t frame) const { return maskFrame==frame?maskCount:0; }
#ifdef DBL_SKYRIM_VR
    // Test build: the bottles whose glass shadow went into this frame's mask.
    std::array<const RE::BSGeometry*,maxPerFrame> maskBodies{};
    bool InMask(const RE::BSGeometry* body,uint64_t frame) const {
        const auto count=ShadowCount(frame);
        return std::find(maskBodies.begin(),maskBodies.begin()+count,body)!=maskBodies.begin()+count;
    }
#endif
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
#endif
        receiverCasterLightFrame=~0ull;
        tiles={};atlasSizes={};tileBuilds=tileHits=0;
        submittedFrame=snapshotFrame=receiverFrame=maskFrame=~0ull;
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

    void BuildReceiverMask(ID3D11DeviceContext* ctx,uint64_t frame,ID3D11ShaderResourceView* original,
                           std::span<const Caster* const> batch){
#ifdef DBL_SKYRIM_VR
        ProbeReport(ctx,frame);
#endif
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
        ComPtr<ID3D11DeviceContext1> ranged;
        ctx->GetDevice(&device);
        ctx->QueryInterface(IID_PPV_ARGS(&ranged));
        NativeConstantSlice frameConstants;
        frameConstants.Read(ctx,ranged.Get(),true,12);
        if(!frameConstants.Contains(frameRegisters)||!SelectDepthView(device.Get(),depth.Get(),depthDesc))return;
#ifdef DBL_SKYRIM_VR
        ProbeMask(ctx,device.Get(),depth.Get(),frameConstants,frame);
#endif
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
        {
            dblui::GPUCost timing(ctx,dblui::GPUStage::MaskTextureCopy);
            ctx->CopyResource(privateMask.texture.Get(),source.Get());
        }
        camera=std::move(frameConstants);
        world=receiverWorld;
        donorLights=receiverLights;
        localDonor=receiverWorld;
        lights={};
        maskFrame=frame;
        maskCount=0;
        for(const auto* caster:batch){
            values=caster->data;
            values.screen=*viewport;
            values.lighting={0,1,0,1};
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
#ifdef DBL_SKYRIM_VR
            maskBodies[maskCount]=caster->body;
#endif
            ++maskCount;
        }
    }

    // A bottle can project once per frame and only into the verified MAIN view.
    void Prepare(ID3D11DeviceContext* ctx,const RE::BSGraphics::RendererData* renderer,
                 const RE::BSGeometry* body,uint64_t frame,Constants data,const NativeConstantSlice* reflection,
                 bool nativeShadowed,bool useReceiver,bool multiple,SceneSnapshot* freshCapture,bool mayHaveLight,
                 const NativeConstantSlice* replacementLights=nullptr){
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
        data.lighting.y=receiverShadow?1.f:0.f;
        data.lighting.z=(nativeShadowed||useReceiver)&&receiverShadow?0.f:1.f;
        data.lighting.w=useReceiver?1.f:0.f;

        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        ComPtr<ID3D11DeviceContext1> ranged;
        ctx->QueryInterface(IID_PPV_ARGS(&ranged));
        NativeConstantSlice nativeWorld,nativeFrame,nativeLights;
        nativeWorld.Read(ctx,ranged.Get(),true,2);
        nativeFrame.Read(ctx,ranged.Get(),true,12);
        nativeLights.Read(ctx,ranged.Get(),false,2);
        if(replacementLights)nativeLights=*replacementLights;
        waiting="Waiting for native camera and light constants";
        if(!nativeWorld.Contains(worldRegisters)||!nativeFrame.Contains(frameRegisters)||
           (!nativeLights.Contains(lightRegisters)&&!reflection&&!useReceiver))return;
        waiting="Unable to copy the scene inputs";
#ifdef DBL_SKYRIM_VR
        ProbeBottle(ctx,device.Get(),depth.Get(),nativeFrame,frame);
        static int bottleDumps=0;
        if(bottleDumps<2){
            ++bottleDumps;
            DumpSlice(ctx,"bottle",body->name.c_str(),nativeWorld,false,body->world.translate);
            DumpSlice(ctx,"bottle",body->name.c_str(),nativeLights,true,body->world.translate);
        }
#endif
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
        ComPtr<ID3D11DeviceContext1> ranged;
        ctx->QueryInterface(IID_PPV_ARGS(&ranged));
#ifdef DBL_SKYRIM_VR
        // Slot 13 carries the eye of the VR caustic draw.
        const UINT vertexSlots[]={0,2,7,8,9,10,12,13}, pixelSlots[]={2,9,10,11,13};
#else
        const UINT vertexSlots[]={0,2,7,8,9,10,12}, pixelSlots[]={2,9,10,11};
#endif
        NativeConstantSlice oldVS[std::size(vertexSlots)],oldPS[std::size(pixelSlots)];
        for(size_t i=0;i<std::size(vertexSlots);++i)oldVS[i].Read(ctx,ranged.Get(),true,vertexSlots[i]);
        for(size_t i=0;i<std::size(pixelSlots);++i)oldPS[i].Read(ctx,ranged.Get(),false,pixelSlots[i]);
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
        ctx->OMSetBlendState(writingMask?maskMultiply.Get():modulate.Get(),nullptr,~0u);
        const D3D11_VIEWPORT viewport{0,0,values.screen.x,values.screen.y,values.screen.z,values.screen.w};
        ctx->RSSetViewports(1,&viewport);
        ctx->VSSetShader(writingMask?maskVertex.Get():vertex.Get(),nullptr,0);
        ctx->PSSetShader(writingMask?maskPixel.Get():pixel.Get(),nullptr,0);
        auto* block=constants.Get();
        ctx->UpdateSubresource(block,0,nullptr,&values,0,0);
        ctx->VSSetConstantBuffers(10,1,&block);
        ctx->PSSetConstantBuffers(10,1,&block);
        lights.Bind(ctx,ranged.Get(),true,0);
        world.Bind(ctx,ranged.Get(),true,2);
        world.Bind(ctx,ranged.Get(),false,2);
        donorLights.Bind(ctx,ranged.Get(),true,7);
        localDonor.Bind(ctx,ranged.Get(),true,8);
        camera.Bind(ctx,ranged.Get(),true,12);

        ComPtr<ID3D11ShaderResourceView> previousCluster;
        NativeConstantSlice previousStrict;
        if(writingMask){
            ComPtr<ID3D11ShaderResourceView> cluster;
            ctx->PSGetShaderResources(35,1,&cluster);
            ctx->VSGetShaderResources(35,1,&previousCluster);
            auto* clusterView=cluster.Get();ctx->VSSetShaderResources(35,1,&clusterView);
            previousStrict.Read(ctx,ranged.Get(),true,3);
            NativeConstantSlice strict;strict.Read(ctx,ranged.Get(),false,3);
            strict.Bind(ctx,ranged.Get(),true,3);
            auto* relative=relativeCaster.Get();
            ctx->VSSetConstantBuffers(9,1,&relative);
            ctx->PSSetConstantBuffers(9,1,&relative);
        }
        ID3D11ShaderResourceView* inputs[]={writingMask?currentDepth.Get():receiverDepth.Get(),
                                          writingMask?nullptr:currentDepth.Get(),writingMask?nullptr:shadow.Get()};
        ctx->PSSetShaderResources(0,3,inputs);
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
        if(writingMask){
            auto* old=previousCluster.Get();ctx->VSSetShaderResources(35,1,&old);
            previousStrict.Bind(ctx,ranged.Get(),true,3);
        }
        for(size_t i=0;i<std::size(vertexSlots);++i)oldVS[i].Bind(ctx,ranged.Get(),true,vertexSlots[i]);
        for(size_t i=0;i<std::size(pixelSlots);++i)oldPS[i].Bind(ctx,ranged.Get(),false,pixelSlots[i]);
    }

#ifdef DBL_SKYRIM_VR
    // Test build (ENB report): compare the depth and camera the mask reads with
    // the ones the bottle draw sees later in the same frame.
    struct DepthProbe {
        int state=0; uint64_t frame=~0ull; int attempts=0;
        ComPtr<ID3D11Texture2D> depthA,depthB; ComPtr<ID3D11Buffer> cameraA,cameraB;
        UINT firstA{},firstB{}; const void* textureA{}; const void* textureB{}; const void* bufferA{}; const void* bufferB{};
        DXGI_FORMAT format{}; UINT width{},height{};
    } probe;
    static ComPtr<ID3D11Texture2D> ProbeTexture(ID3D11Device* device,ID3D11DeviceContext* ctx,ID3D11Texture2D* source){
        D3D11_TEXTURE2D_DESC d{};source->GetDesc(&d);
        d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;
        ComPtr<ID3D11Texture2D> copy;
        if(FAILED(device->CreateTexture2D(&d,nullptr,&copy)))return nullptr;
        ctx->CopyResource(copy.Get(),source);
        return copy;
    }
    static ComPtr<ID3D11Buffer> ProbeBuffer(ID3D11Device* device,ID3D11DeviceContext* ctx,ID3D11Buffer* source){
        if(!source)return nullptr;
        D3D11_BUFFER_DESC d{};source->GetDesc(&d);
        d.Usage=D3D11_USAGE_STAGING;d.BindFlags=0;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;d.MiscFlags=0;d.StructureByteStride=0;
        ComPtr<ID3D11Buffer> copy;
        if(FAILED(device->CreateBuffer(&d,nullptr,&copy)))return nullptr;
        ctx->CopyResource(copy.Get(),source);
        return copy;
    }
    // Test build (ENB report): dump a slice's per-eye world rows and first light registers once.
    static void DumpSlice(ID3D11DeviceContext* ctx,const char* what,const char* name,const NativeConstantSlice& slice,bool lights,RE::NiPoint3 anchor){
        if(!slice.buffer)return;
        ComPtr<ID3D11Device> device;ctx->GetDevice(&device);
        D3D11_BUFFER_DESC d{};slice.buffer->GetDesc(&d);
        auto copy=ProbeBuffer(device.Get(),ctx,slice.buffer.Get());
        if(!copy)return;
        D3D11_MAPPED_SUBRESOURCE m{};
        if(FAILED(ctx->Map(copy.Get(),0,D3D11_MAP_READ,0,&m)))return;
        const float* f=reinterpret_cast<const float*>(static_cast<const uint8_t*>(m.pData)+slice.first*16);
        const UINT available=d.ByteWidth/16>slice.first?d.ByteWidth/16-slice.first:0;
        const auto reg=[&](UINT r){return r<available?std::format("[{:.3f} {:.3f} {:.3f} {:.3f}]",f[r*4],f[r*4+1],f[r*4+2],f[r*4+3]):std::string("[n/a]");};
        std::string text;
        if(!lights){
            text=std::format("eye0 rows {} {} {}; eye1 rows {} {} {}; eye0 translation [{:.2f} {:.2f} {:.2f}] eye1 translation [{:.2f} {:.2f} {:.2f}]",
                reg(0),reg(1),reg(2),reg(3),reg(4),reg(5),
                available>2?f[3]:0.f,available>2?f[7]:0.f,available>2?f[11]:0.f,available>5?f[15]:0.f,available>5?f[19]:0.f,available>5?f[23]:0.f);
        }else{
            for(UINT r=0;r<std::min<UINT>(available,49);++r)
                if(f[r*4]||f[r*4+1]||f[r*4+2]||f[r*4+3])text+=std::format(" c{}={}",r,reg(r));
        }
        ctx->Unmap(copy.Get(),0);
        SKSE::log::info("[DBL-VR-enb] {} {} on {}: buffer {} bytes, first {} count {}, anchor [{:.1f} {:.1f} {:.1f}]: {}",
            what,lights?"PS cb2":"VS cb2",name,d.ByteWidth,slice.first,slice.count,anchor.x,anchor.y,anchor.z,text);
    }
    void ProbeMask(ID3D11DeviceContext* ctx,ID3D11Device* device,ID3D11Texture2D* depth,const NativeConstantSlice& cam,uint64_t now){
        if(probe.state!=0||probe.attempts>=20)return;
        D3D11_TEXTURE2D_DESC d{};depth->GetDesc(&d);
        probe.depthA=ProbeTexture(device,ctx,depth);probe.cameraA=ProbeBuffer(device,ctx,cam.buffer.Get());
        if(!probe.depthA||!probe.cameraA)return;
        ++probe.attempts;
        probe.firstA=cam.first;probe.textureA=depth;probe.bufferA=cam.buffer.Get();
        probe.format=d.Format;probe.width=d.Width;probe.height=d.Height;probe.frame=now;probe.state=1;
    }
    void ProbeBottle(ID3D11DeviceContext* ctx,ID3D11Device* device,ID3D11Texture2D* depth,const NativeConstantSlice& cam,uint64_t now){
        if(probe.state!=1)return;
        if(now!=probe.frame){probe.state=0;return;}
        D3D11_TEXTURE2D_DESC d{};depth->GetDesc(&d);
        if(d.Width!=probe.width||d.Height!=probe.height||d.Format!=probe.format){
            SKSE::log::info("[DBL-VR-enb] depth at the bottle differs from the mask's: {}x{} format {} vs {}x{} format {}",
                d.Width,d.Height,int(d.Format),probe.width,probe.height,int(probe.format));
            probe.state=3;return;
        }
        probe.depthB=ProbeTexture(device,ctx,depth);probe.cameraB=ProbeBuffer(device,ctx,cam.buffer.Get());
        if(!probe.depthB||!probe.cameraB){probe.state=0;return;}
        probe.firstB=cam.first;probe.textureB=depth;probe.bufferB=cam.buffer.Get();probe.state=2;
    }
    void ProbeReport(ID3D11DeviceContext* ctx,uint64_t now){
        if(probe.state!=2||now<probe.frame+2)return;
        probe.state=3;
        UINT bytes=0;uint32_t keep=~0u;
        switch(probe.format){
        case DXGI_FORMAT_R24G8_TYPELESS:case DXGI_FORMAT_D24_UNORM_S8_UINT:bytes=4;keep=0x00FFFFFFu;break;
        case DXGI_FORMAT_R32_TYPELESS:case DXGI_FORMAT_D32_FLOAT:case DXGI_FORMAT_R32_FLOAT:bytes=4;break;
        case DXGI_FORMAT_R32G8X24_TYPELESS:case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:bytes=8;break;
        default:break;
        }
        std::string depthText="unsupported format";
        if(bytes){
            D3D11_MAPPED_SUBRESOURCE a{},b{};
            if(SUCCEEDED(ctx->Map(probe.depthA.Get(),0,D3D11_MAP_READ,0,&a))){
                if(SUCCEEDED(ctx->Map(probe.depthB.Get(),0,D3D11_MAP_READ,0,&b))){
                    const auto value=[&](const D3D11_MAPPED_SUBRESOURCE& m,UINT x,UINT y){
                        uint32_t v;memcpy(&v,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch+size_t(x)*bytes,4);return v&keep;
                    };
                    // The most common value in each copy is the clear value.
                    std::unordered_map<uint32_t,uint32_t> histA,histB;
                    for(UINT y=0;y<probe.height;y+=8)for(UINT x=0;x<probe.width;x+=8){++histA[value(a,x,y)];++histB[value(b,x,y)];}
                    const auto mode=[](const auto& h){return std::max_element(h.begin(),h.end(),[](auto& p,auto& q){return p.second<q.second;})->first;};
                    const uint32_t clearA=mode(histA),clearB=mode(histB);
                    uint64_t total[2]{},same[2]{},emptyAtMask[2]{},emptyAtBottle[2]{},nearerAtMask[2]{},fartherAtMask[2]{};
                    for(UINT y=0;y<probe.height;y+=4)for(UINT x=0;x<probe.width;x+=4){
                        const int eye=x>=probe.width/2;
                        const uint32_t va=value(a,x,y),vb=value(b,x,y);
                        ++total[eye];
                        if(va==vb){++same[eye];continue;}
                        if(va==clearA)++emptyAtMask[eye];
                        else if(vb==clearB)++emptyAtBottle[eye];
                        else if(keep!=~0u?va<vb:std::bit_cast<float>(va)<std::bit_cast<float>(vb))++nearerAtMask[eye];
                        else ++fartherAtMask[eye];
                    }
                    const auto pct=[](uint64_t n,uint64_t t){return t?100.0*double(n)/double(t):0.0;};
                    depthText.clear();
                    for(int eye=0;eye<2;++eye)
                        depthText+=std::format(" {} eye: same {:.1f}%, empty at mask {:.1f}%, empty at bottle {:.1f}%, smaller at mask {:.1f}%, larger at mask {:.1f}%;",
                            eye?"right":"left",pct(same[eye],total[eye]),pct(emptyAtMask[eye],total[eye]),pct(emptyAtBottle[eye],total[eye]),
                            pct(nearerAtMask[eye],total[eye]),pct(fartherAtMask[eye],total[eye]));
                    depthText+=std::format(" clear values 0x{:X} / 0x{:X}",clearA,clearB);
                    ctx->Unmap(probe.depthB.Get(),0);
                }
                ctx->Unmap(probe.depthA.Get(),0);
            }
        }
        std::string cameraText="unreadable";
        D3D11_MAPPED_SUBRESOURCE a{},b{};
        if(SUCCEEDED(ctx->Map(probe.cameraA.Get(),0,D3D11_MAP_READ,0,&a))){
            if(SUCCEEDED(ctx->Map(probe.cameraB.Get(),0,D3D11_MAP_READ,0,&b))){
                const float* fa=reinterpret_cast<const float*>(static_cast<const uint8_t*>(a.pData)+probe.firstA*16);
                const float* fb=reinterpret_cast<const float*>(static_cast<const uint8_t*>(b.pData)+probe.firstB*16);
                int differing=0;std::string first;
                for(UINT i=0;i<frameRegisters*4;++i)if(std::abs(fa[i]-fb[i])>1e-4f*std::max(1.f,std::abs(fb[i]))){
                    if(++differing<=6)first+=std::format(" c{}.{}={:.4g}/{:.4g}",i/4,"xyzw"[i%4],fa[i],fb[i]);
                }
                cameraText=std::format("{} of {} values differ (mask/bottle):{}",differing,frameRegisters*4,first.empty()?" none":first);
                const auto row=[&](const float* f,UINT reg){return std::format("[{:.3f} {:.3f} {:.3f} {:.3f}]",f[reg*4],f[reg*4+1],f[reg*4+2],f[reg*4+3]);};
                cameraText+=std::format("; mask ViewProj eye0 row0 {} eye1 row0 {}; bottle eye0 row0 {} eye1 row0 {}",
                    row(fa,16),row(fa,20),row(fb,16),row(fb,20));
                ctx->Unmap(probe.cameraB.Get(),0);
            }
            ctx->Unmap(probe.cameraA.Get(),0);
        }
        SKSE::log::info("[DBL-VR-enb] depth probe: {}x{} format {}, same texture {}; same camera buffer {} (first {}/{});{}",
            probe.width,probe.height,int(probe.format),probe.textureA==probe.textureB,probe.bufferA==probe.bufferB,probe.firstA,probe.firstB,depthText);
        SKSE::log::info("[DBL-VR-enb] camera probe: {}",cameraText);
        probe.depthA.Reset();probe.depthB.Reset();probe.cameraA.Reset();probe.cameraB.Reset();
    }
#endif
    NativeConstantSlice world,camera,lights,donorLights,localDonor,receiverLights,receiverWorld;
    struct EyeConstants { V4 area; UINT eye,pad[3]; };
    static_assert(sizeof(EyeConstants)==32);
    ComPtr<ID3D11Buffer> constants,relativeCaster,eyeConstants,llfLights;
    ComPtr<ID3D11VertexShader> vertex,maskVertex;
    ComPtr<ID3D11PixelShader> pixel,maskPixel;
    ComPtr<ID3D11BlendState> modulate,maskMultiply;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11Texture2D> snapshot,currentDepthTexture,maskSource;
    ComPtr<ID3D11ShaderResourceView> snapshotView,currentDepth,shadow,receiverDepth;
    OpticalBuffers::Target privateMask;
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

