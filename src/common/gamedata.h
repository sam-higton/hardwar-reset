// Reading the game's own data files: the .res archives and the models in them. Read only; used
// by the render helper, which needs the models' shapes to light them.
//
// A .res archive (DATA\Hardwar.res and others)
//   The files lie one after another from the start. The last 4 bytes give the offset of the
//   directory: a count (its top bit set), then for each file 28 bytes:
//     +0   u32   2
//     +4   16    the name, XORed byte by byte with "SOFTWAREREFINERY": 8 characters of name and
//                4 of extension (".SHP"), each padded with spaces, then zeros
//     +20  u32   offset of the file's bytes
//     +24  u32   their size
//
// A model (.SHP), versions 15 and 16 (all but 16 of the 217 models; the version is the low word
// of the first field). Every number is little-endian; coordinates are 16-bit integers in the
// model's own units, directions are 16-bit with 16384 = 1.0.
//   +00  u32   version (low word), flags (high word)
//   +08  u32   size of the file
//   +10  u32   offset of the points
//   +14  u32   offset of the faces
//   +18  u32   offset of the texture names
//   +1C  i32   radius of the sphere round the model
//   +20  6 i32 its box: least and greatest x, y, z
//   points:    u16 count, then 12 bytes each: i16 x, y, z and three more i16 (zero in the files
//              seen; 8 bytes each, with one more i16, in version 14)
//   faces:     u16 count, then for each face
//                u16   0
//                u16   texture number (as in the texture names below)
//                3 i16 the face's direction (its normal)
//                u8    number of corners
//                u8    what each corner carries: 0x40 a direction, 0x80 a texture position
//                per corner u16 index of its point            (all corners, then)
//                per corner 3 i16 direction at the corner     (if 0x40)
//                per corner 2 i16 texture position u, v       (if 0x80)
//   textures:  u16 count, then 18 bytes each: 16 characters of name, space padded, and the u16
//              number the faces use; the file ends with them
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hw::gamedata {

struct ResEntry {
    std::string name;   // "HANG_RAM.SHP"
    uint32_t offset = 0, size = 0;
};

class ResArchive {
public:
    // False, with the reason in `error`, when the file is not an archive of this kind.
    bool Open(const std::wstring& path, std::string* error);
    const std::vector<ResEntry>& Entries() const { return entries_; }
    const ResEntry* Find(const char* name) const;   // any letter case
    bool Read(const ResEntry& entry, std::vector<uint8_t>& out) const;

private:
    std::wstring path_;
    std::vector<ResEntry> entries_;
};

struct ShpPoint { int16_t x, y, z; };
struct ShpCorner {
    uint16_t point = 0;
    int16_t normal[3] = {};   // 16384 = 1.0; zero when the face carries none
    int16_t u = 0, v = 0;
};
struct ShpFace {
    uint16_t texture = 0;
    int16_t normal[3] = {};
    uint8_t flags = 0;        // 0x40: corners have directions, 0x80: corners have texture positions
    std::vector<ShpCorner> corners;
};
struct ShpTexture {
    std::string name;
    uint16_t number = 0;
};
struct ShpModel {
    int version = 0;
    int radius = 0;
    int box[6] = {};          // least x, greatest x, least y, greatest y, least z, greatest z
    std::vector<ShpPoint> points;
    std::vector<ShpFace> faces;
    std::vector<ShpTexture> textures;
};

// Reads a model. False, with the reason in `error`, when the bytes do not fit the layout above
// exactly (every section has to end where the next begins), so a layout that is not understood
// is refused rather than half read.
bool ParseShp(const uint8_t* data, size_t size, ShpModel& out, std::string* error);

}  // namespace hw::gamedata
