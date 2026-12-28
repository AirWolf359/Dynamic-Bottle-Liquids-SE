// ShaderBridge - the interface for other SKSE plugins (the mods whose shader code the bridge puts in).
// Copyright (C) 2026 miyata0105
// SPDX-License-Identifier: MIT  (this header only: copy it into your plugin)
//
// Getting it (at kPostLoad or later; ShaderBridge.dll is an SKSE plugin, loaded by then):
//     using GetFn = const ShaderBridge::Interface* (*)(std::uint32_t);
//     HMODULE dll = GetModuleHandleW(L"ShaderBridge.dll");
//     auto get = dll ? reinterpret_cast<GetFn>(GetProcAddress(dll, "ShaderBridge_GetInterface")) : nullptr;
//     const ShaderBridge::Interface* sb = get ? get(ShaderBridge::kInterfaceVersion) : nullptr;   // nullptr: too old / missing
//
// The registers are handed out once, at kPostLoad (before the shaders are compiled); a pack sent with RegisterPack must come
// before that (at SKSEPlugin_Load, or from a kPostLoad listener of a plugin that loads before ShaderBridge: better use a file
// Data\Shaders\ShaderBridge\Packs\<id>.json). The numbers differ between the shader types and between Community Shaders
// versions: ask for each type the draw is for, every start; never write them as constants.
#pragma once

#include <cstdint>

namespace ShaderBridge
{
	// 2 (bridge 0.2.0): RegisterDraw, UnregisterDraw. A plugin that can do without them asks for 1 when 2 is not given, and
	// looks at Interface::version before it touches them
	inline constexpr std::uint32_t kInterfaceVersion = 2;

	enum ShaderFile : int
	{
		kLighting = 0,
		kUtility = 1,
		kEffect = 2,
		// since bridge 0.3.0 (an older one answers -1 / 0 for them, RegisterDraw too). RegisterDraw: the first four stages, not kAfterBones
		kWater = 3,
		kSky = 4,
		kRunGrass = 5,
		kDistantTree = 6,
		kParticle = 7,
		kBloodSplatter = 8,
		// the screen's effects: GetRegister, GetStatus and IsShared only, RegisterDraw answers 0 (they are not drawn by a geometry pass)
		kISHDR = 9,
		kISTemporalAA = 10,
		kISWaterBlend = 11,
		kISDepthOfField = 12,
		kISRefraction = 13,
		kISSAOComposite = 14,
		kISApplyVolumetricLighting = 15,
		kISCompositeLensFlareVolumetricLighting = 16,
		kISRadialBlur = 17,
		kISDoubleVision = 18,
		kISReflectionsRayTracing = 19,
	};

	enum PackStatus : int
	{
		kUnknown = 0,     // no such pack, or nothing of that type compiled yet this start (the shader cache was used)
		kInjected = 1,    // went into at least one compile of that type
		kLeftOut = 2,     // did not fit (a point not found, no register), or its code did not compile there
		kSkipped = 3,     // the source already had it (a whole-file copy of the shader)
		kNotInFile = 4,   // the pack has nothing for that type
	};

	// ---- 2: called at the draws, so that each plugin need not hook the same functions of the game
	enum DrawStage : int
	{
		kBeforeSetupGeometry = 0,    // before the game's (and Community Shaders') BSShader::SetupGeometry
		kAfterSetupGeometry = 1,     // after it: the place to bind constant buffers and textures for the draw
		kBeforeRestoreGeometry = 2,  // after the draw, before RestoreGeometry
		kAfterRestoreGeometry = 3,   // the place to give back what was borrowed (see IsShared)
		kAfterBones = 4,             // after the bones of one skin partition are set (once per partition of a skinned draw)
	};

	// what a draw is of. The pointers are the game's own objects (CommonLib types in brackets), good during the call only.
	// Read a field only when size says it is there
	struct DrawInfo
	{
		std::uint32_t size;       // sizeof(DrawInfo) of the bridge
		int           file;       // a ShaderFile
		int           stage;      // a DrawStage
		std::uint32_t flags;      // SetupGeometry's / RestoreGeometry's second argument (0 for kAfterBones)
		void*         context;    // ID3D11DeviceContext
		void*         shader;     // RE::BSShader
		void*         pass;       // RE::BSRenderPass (null for kAfterBones)
		void*         geometry;   // RE::BSGeometry (null for kAfterBones)
		void*         skin;       // RE::NiSkinInstance: kAfterBones only
		void*         partition;  // RE::NiSkinPartition::Partition: kAfterBones only
		const void*   world;      // RE::NiTransform: kAfterBones only
	};
	using DrawCallback = void (*)(const DrawInfo* a_info, void* a_user);

	struct Interface
	{
		std::uint32_t version;   // kInterfaceVersion of the bridge (>= the one asked for)
		// the bridge's own version, "0.1.0"
		const char* (*GetBridgeVersion)();
		// the register handed out to a resource of a pack ("SoakedThrough", "Game") in a shader type: the number of t / b / s
		// (the kind the pack declared), -1 if none (unknown, not in that type, the pack was left out)
		int (*GetRegister)(const char* a_pack, const char* a_resource, int a_file);
		// a PackStatus
		int (*GetStatus)(const char* a_pack, int a_file);
		// 1 if the pack's code is put in "#if !defined(X)" in that type because one of its registers is shared with code under X
		// (only when the pack allowed it with "off_with"): then do not bind those registers for draws with X. a_out (may be null)
		// receives the defines, comma-separated
		int (*IsShared)(const char* a_pack, int a_file, char* a_out, std::uint32_t a_size);
		// a pack as json text (the same as a file in Packs\): 1 if taken, 0 if too late or the bridge is off
		int (*RegisterPack)(const char* a_json);

		// ---- from version 2 on
		// a_fn is called at every draw of a shader type, at a stage, on the thread that draws. Call it on the main thread, at
		// kPostLoad or later (kDataLoaded is a good time). a_name: your plugin, for the log. a_order: the lower one is the outer
		// one (first at the "before" stages, last at the "after" ones; kAfterBones: first); the usual one is 100.
		// Returns a number for UnregisterDraw, 0 if the bridge is off (then hook the game yourself, or do without)
		int (*RegisterDraw)(const char* a_name, int a_file, int a_stage, DrawCallback a_fn, void* a_user, int a_order);
		// 1 if it was there. A draw going on at that moment may still call it once
		int (*UnregisterDraw)(int a_id);
	};
}
