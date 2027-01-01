#pragma once
// Where things are in HardwarW.exe, build UIM.06: the routines and variables of its 3D pipeline
// that the scene capture reads. Addresses are of the running program (image base 00400000).
//
// The game keeps its world in whole numbers (positions int32, rotations int16 where 4000h is
// 1.0) and turns everything into view space itself. A floating-point pipeline then lights,
// clips and projects, and queues polygons that are drawn, sorted, at the end of the scene.
#include <windows.h>

namespace hw::scene::game {

const DWORD kCodeBegin = 0x00401000, kCodeEnd = 0x004D0000;   // the game's code

// ---- points --------------------------------------------------------------------------------
// 004AF900 (ecx = int32 position[3], edx = count; stack: float points[count][3], radius, flag;
// ret 0Ch) transforms a set of points with the matrix of the current transform context:
//   view[i] = p.x*M[i] + p.y*M[3+i] + p.z*M[6+i] + position[i]
// into records of 20h bytes: +00 view x,y,z (float); +0C screen x,y; +14 1/z; +18 flags
// (100h = the screen position has been worked out); +1C distance to the user plane.
const DWORD kTransformPoints = 0x004AF900;
const DWORD kAllocPoints = 0x004AA2F0;         // (ecx = count): makes room for a set of records; every set starts here
const DWORD kReleasePoints = 0x004AA4D0;       // gives the newest set of records back
const DWORD kPopPointMark = 0x004AA2D0;        // used by it
const DWORD kPointsTop = 0x0054778C;           // where the next set of records starts
const DWORD kPointsBase = 0x005476CC;          // float*: the records of the newest set
const DWORD kTransformContext = 0x0053FAC4;    // BYTE*: the current context; +18h its matrix, float[9]

// ---- shapes (models) -----------------------------------------------------------------------
// A shape handle is a word; its entry is [kShapeTable] + handle*54h: the file name at +0, the
// loaded shape at +40h.
const DWORD kShapeTable = 0x00534DA8;
const DWORD kShapeCount = 0x00534B74;          // word: the highest handle
const int kShapeEntryBytes = 0x54;
const int kShapeEntryData = 0x40;
const DWORD kDrawShape = 0x00481970;           // (cx = shape, edx = int16 matrix[9]; stack: int32 view position[3]); ret 4
const DWORD kDrawShapeCamera = 0x004819F0;     // (cx = shape, edx = view position): with the camera's own matrix
const DWORD kDrawShapePlain = 0x00481240;      // (cx = shape, edx = matrix; stack: position, shade); ret 8
// The shape itself: +00 "shpi", +04 points, +08 faces, +14 the faces, +20 points as int32[3],
// +24 points as float[3] (what the routines above transform), +2C radius, +30 box. A face is
// BCh bytes (three corners) or 168h (four: two blocks); +04 flags, +08 its direction as int16[3];
// a block, at +10 (and +BCh), is ACh bytes: +00 three point numbers, +18 material number,
// +1C flags (1 textured, 2 smooth), +20 a direction per corner (float[3] each), +44 texture
// coordinates per corner. The face loops of the first two routines hand each face to 00480E60.
const DWORD kDrawFace = 0x00480E60;            // (ecx = face)
// It leaves out faces flagged 4 while the first of these is 0, and faces flagged 10h while the
// second is; what is left is drawn from its front only (004AE350).
const DWORD kFaceSwitch4 = 0x0053EA54, kFaceSwitch10 = 0x0053EAA4;
// While this is not 0 it draws the face whole by another route (004A8DA0 / 004A99E0) and tells
// front from back by the face's own direction.
const DWORD kFaceWhole = 0x0053EAA8;
const DWORD kFaceCall = 0x004819C9;            // the call to it in 00481970
const DWORD kFaceCallFixed = 0x00481A4C;       // ... and in 004819F0

// Materials: records of 80h bytes: +00 name, +38/+3C/+40 red, green, blue, +50 texture number.
const DWORD kMaterialTable = 0x005090C8;       // BYTE*
const DWORD kMaterialCount = 0x005090CC;

// ---- the world's fixed things ---------------------------------------------------------------
// Terrain, buildings and other things that stand still are records of 54h bytes, numbered from
// 1: +00 a drawing routine of its own (or 0), +18 world position, +3C turn about the upright
// axis (10000h = once round), +40 tilt, +48 flags (4800h: not drawn; 200h: drawn without its
// turn), +50 shape, +52 the next one in the same cell of the world's grid. 00495440 (cx =
// number) draws one: shape 00481970 with its turn, or 004819F0 without.
const DWORD kWorldObjects = 0x005440B0;        // BYTE*
const DWORD kWorldObjectCount = 0x00542834;
const int kWorldObjectBytes = 0x54;
const DWORD kDrawWorldObject = 0x00495440;
const DWORD kWorldCellShift = 0x00542E7C;      // a cell is 1 << (14 + this) across
const DWORD kWorldCellsX = 0x00542EAC, kWorldCellsY = 0x00542EB0, kWorldCellsZ = 0x00542EB4;

// ---- polygons ------------------------------------------------------------------------------
// Polygons are records of 28h bytes, made by 004A58E0 and handed to a painter (which makes the
// Direct3D call) by 004A5870 (ecx = polygon): at once, or sorted at the end of the scene.
const DWORD kNewPolygon = 0x004A58E0;
const DWORD kPaintPolygon = 0x004A5870;

// A polygon holds the number of its texture (a word at +1Ch; +24h bit 1 = it has one). The
// textures are records of 54h bytes at [00534DA8], numbered from 1 up to the word [00534B74];
// +40h points to the loaded texture (0 until the game first needs it), which starts with
// 'PSPT' and holds where it lies in the sheet it was packed into: the painters hand Direct3D
// u * [+5Ch] + [+54h] and v * [+60h] + [+58h] (floats).
const DWORD kTextureTable = 0x00534DA8;        // BYTE*
const DWORD kTextureCount = 0x00534B74;        // WORD
const int kTextureBytes = 0x54;
const DWORD kLoadedTextureTag = 0x54505350;

// ---- the game's own lights -------------------------------------------------------------------
// The game lights its models by a list of point lights, built anew for every scene. 004A71F0
// adds one: ecx = its position in view space (3 ints), edx = where its light ends, on the
// stack red, green, blue (4000h = full); 12 bytes of arguments. 004851F0 does the same for a
// position in the world (ecx) and calls the first. The game has no sun: its daylight is such
// lights high over each crater (added from 00436807), which the ray-traced lighting replaces.
const DWORD kAddLight = 0x004A71F0;
const DWORD kAddWorldLight = 0x004851F0;
const DWORD kAddLightFromWorld = 0x004852EF;   // where 004851F0's call of 004A71F0 returns to

// ---- camera --------------------------------------------------------------------------------
// view = C * (world - position): C is 9 int16 (4000h = 1.0), rows right, up, forward.
const DWORD kCameraMatrix = 0x0053FE38;
const DWORD kCameraPosition = 0x0053FE70;      // int32[3]

// ---- projection ----------------------------------------------------------------------------
// screen x = centre x + scale x * X / Z,  screen y = centre y + (negated scale y) * Y / Z
const DWORD kScaleX = 0x00547C48, kScaleYNeg = 0x00547BF8;   // float
const DWORD kCentreX = 0x005476E0, kCentreY = 0x005476EC;    // float
const DWORD kNearPlane = 0x00547758, kFarPlane = 0x00547748; // float
// the depth handed to Direct3D is sqrt((Z - bias) * scale), at most 0.9999
const DWORD kDepthBias = 0x00540198, kDepthScale = 0x0054006C;   // float

// ---- haze, clock, sky ----------------------------------------------------------------------
const DWORD kFogRed = 0x0053FE6C, kFogGreen = 0x0053FE64, kFogBlue = 0x0053FE60;   // int, 4000h = full
const DWORD kFogStart = 0x0053EB44, kFogEnd = 0x0053FAB0;    // int, view distance
const DWORD kTimeOfDay = 0x0052DAA0;           // 0 .. 10000000h through a day
const DWORD kDay = 0x0052D424;
const DWORD kDaylight = 0x0052DA98;            // 0 (night) .. 3FFFh
const DWORD kViewMode = 0x0051BD6C;            // 0 normal
const DWORD kCloudsOn = 0x00514C04;
// The cloud layers: four flat sheets drawn by 00406DA0 (called from one place), from a table of
// 10h bytes each: +00 the sheet's height in the world.
const DWORD kDrawClouds = 0x00406DA0;
const DWORD kCloudCall = 0x004705C4;
const DWORD kCloudLayers = 0x004D6618;
// They drift by the game's clock (read through 004297A0): 00406C60 takes it modulo 40000 and
// slides the sheets' texture one tile, 976000 units, along x and z over that time.
const DWORD kGameClock = 0x0051BD94;           // int

}  // namespace hw::scene::game
