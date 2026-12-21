// JustCause2.exe (Steam 1.0.0.2) image offsets GO reads, calls or patches. Every value is an RVA: the virtual address
// minus the 0x400000 image base. tools/Check-Sites.py checks the bytes behind each one.
#pragma once

#include <windows.h>

// The global ID3D10Device pointer. On NVIDIA drivers JC2 creates its device through NvAPI instead of
// D3DX10CreateDevice; that call writes the device to kNvDevice and the game moves it to kGameDevice afterwards.
inline constexpr DWORD kGameDevice = 0xFD9C74;
inline constexpr DWORD kNvCreateDeviceCall = 0x538608, kNvDevice = 0xFD9C78;

// Geometric Detail sets two LOD scales at 0x612253 and 0x6A07B8: 1, 1.5, 2 and 3 for Low to Ultra, and their inverses.
// Model, terrain and streaming LOD distances grow with the scale. The Ultra branch loads them from shared constants at
// 0x612241 and 0x612249; these are the operands of those loads.
inline constexpr DWORD kUltraScaleLoad = 0x212245, kUltraInverseLoad = 0x21224B;

// Model LOD select (thiscall on the render list, 7 stack arguments, ret 0x1C): the LOD state, two list fields, the mesh
// set, the camera position, the squared distance and a flag. It culls and picks a LOD by the squared distance over the
// squared scale: the model's LOD factor times the camera zoom times the global LOD scale. The two calls are from the
// render list updates. The LOD state holds the model at +0xC4; every model keeps its object-space box at +4 (minimum)
// and +0x10 (maximum).
inline constexpr DWORD kLodSelect = 0x4C9100, kLodSelectCall = 0x4D8D49, kLodSelectOtherCall = 0x4E1DDA;
// Distance-cull cutoffs in squared metres before the per-model scale, indexed by the number of mesh levels (1-5).
inline constexpr DWORD kLodCullDistances = 0xB0EA0C;

// Terrain mesh levels 4 to 14 have nodes of 2^level m, 16 x 16 cells each, kept in an 8 x 8 ring per level around the
// node corner nearest the camera (update 0xA67610). Stock draws the 7 x 7 window around the camera's node (the byte at
// 0xA67820 clears the in-window flag outside it) and morphs each level onto the next coarser one from 2.25 to 2.75 node
// sizes, Chebyshev, before the window's nearest edge at 3. The constant writers 0xA57870 (near levels) and 0xA7D96C
// (far levels) set the morph for every terrain pass, shadows included; the loads are the morph start operands.
inline constexpr DWORD kOutsideWindowFlag = 0x667820, kNearMorphLoad = 0x6578B0, kFarMorphLoad = 0x67DA2A;

// CRenderEngine vtable 0xF22B84, slot 11. The frame function calls it only when a 3D scene renders.
inline constexpr DWORD kEngineScenePasses = 0xB22BB0;

// The camera update's call to the perspective projection builder (0x4D0870, thiscall: field of view, aspect, near,
// far; ret 0x10), which writes the camera's row-vector projection at camera+0x2A4.
inline constexpr DWORD kProjectionCall = 0x5678E4, kProjectionBuilder = 0xD0870;

// Cascade setup multiplies the shadow view-projection by a translation snapping it to the shadow texel grid.
// The cdecl matrix multiply takes (viewProjection, snapTranslation, result).
inline constexpr DWORD kShadowSnapCall = 0x56C4D4, kShadowMatrixMultiply = 0x91E50;

// The camera manager pointer. Its current camera getter (0x942830) returns the override camera at +0xC when set, else
// the active camera at +0x10.
inline constexpr DWORD kCameraWorld = 0xD919F4;
// The world pointer. Environment at +0x2C.
inline constexpr DWORD kGameWorld = 0xD91C48;

// The player manager. The local player is at +0x3570 and its character at +0x48.
inline constexpr DWORD kPlayerManager = 0xD8FB24;
// The spawn manager owns the list of live vehicles, a vector of pointers at +0x274.
inline constexpr DWORD kSpawnManager = 0xD91918;
// Class tables of characters and the two boat kinds.
inline constexpr DWORD kCharacterTable = 0xAB881C, kBoatTable = 0xAC00DC, kSeaTable = 0xABFC7C;
// Returns the vehicle a character sits in, or null. Called on the character.
inline constexpr DWORD kCharacterVehicle = 0x2962E0;
