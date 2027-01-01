#include "common/gamedata.h"

#include <cstdio>
#include <cstring>

namespace hw::gamedata {
namespace {

bool Fail(std::string* error, const char* what) {
    if (error) *error = what;
    return false;
}

uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
int16_t I16(const uint8_t* p) { return (int16_t)U16(p); }
uint32_t U32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

}  // namespace

bool ResArchive::Open(const std::wstring& path, std::string* error) {
    entries_.clear();
    path_ = path;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return Fail(error, "the file cannot be opened");
    bool ok = false;
    const char* why = "the file is not a .res archive of the game's";
    do {
        if (_fseeki64(f, 0, SEEK_END) != 0) break;
        const long long size = _ftelli64(f);
        uint8_t four[4];
        if (size < 8 || _fseeki64(f, size - 4, SEEK_SET) != 0 || fread(four, 1, 4, f) != 4) break;
        const uint32_t dir = U32(four);
        if ((long long)dir + 4 > size - 4 || _fseeki64(f, dir, SEEK_SET) != 0 || fread(four, 1, 4, f) != 4) break;
        const uint32_t count = U32(four) & 0x7FFFFFFF;
        if ((long long)dir + 4 + (long long)count * 28 != size - 4) break;   // the directory fills the file's end exactly
        std::vector<uint8_t> raw((size_t)count * 28);
        if (count && fread(raw.data(), 1, raw.size(), f) != raw.size()) break;
        static const char kKey[] = "SOFTWAREREFINERY";
        entries_.reserve(count);
        bool inside = true;
        for (uint32_t i = 0; i < count && inside; ++i) {
            const uint8_t* r = raw.data() + (size_t)i * 28;
            char text[17] = {};
            for (int k = 0; k < 16; ++k) text[k] = (char)(r[4 + k] ^ kKey[k]);
            ResEntry e;
            // "HANG_RAM.SHP" from "HANG_RAM.SHP", "HANG1.WAV" from "HANG1   .WAV"
            for (int k = 0; k < 16 && text[k]; ++k)
                if (text[k] != ' ') e.name += text[k];
            e.offset = U32(r + 20);
            e.size = U32(r + 24);
            inside = (long long)e.offset + e.size <= dir;
            entries_.push_back(e);
        }
        if (!inside) {
            why = "the archive's directory points outside the file";
            break;
        }
        ok = true;
    } while (false);
    fclose(f);
    if (!ok) {
        entries_.clear();
        return Fail(error, why);
    }
    return true;
}

const ResEntry* ResArchive::Find(const char* name) const {
    for (const ResEntry& e : entries_)
        if (_stricmp(e.name.c_str(), name) == 0) return &e;
    return nullptr;
}

bool ResArchive::Read(const ResEntry& entry, std::vector<uint8_t>& out) const {
    out.assign(entry.size, 0);
    FILE* f = _wfopen(path_.c_str(), L"rb");
    if (!f) return false;
    bool ok = _fseeki64(f, entry.offset, SEEK_SET) == 0 && (entry.size == 0 || fread(out.data(), 1, entry.size, f) == entry.size);
    fclose(f);
    return ok;
}

bool ParseShp(const uint8_t* d, size_t size, ShpModel& out, std::string* error) {
    out = ShpModel();
    if (size < 0x52) return Fail(error, "too short for a model");
    out.version = (int)(U32(d) & 0xFFFF);
    if (out.version != 15 && out.version != 16) return Fail(error, "a version of the model layout that is not read yet");
    const uint32_t pointsAt = U32(d + 0x10), facesAt = U32(d + 0x14), texAt = U32(d + 0x18);
    if (U32(d + 8) != size) return Fail(error, "the size in the header is not the file's");
    if (facesAt < 0x38 || facesAt + 2 > size || pointsAt + 2 > size || texAt + 2 > size) return Fail(error, "a section lies outside the file");
    out.radius = (int)U32(d + 0x1C);
    for (int i = 0; i < 6; ++i) out.box[i] = (int)U32(d + 0x20 + 4 * i);

    // points
    const size_t pointCount = U16(d + pointsAt);
    if (pointsAt + 2 + pointCount * 12 != texAt) return Fail(error, "the points do not end where the texture names begin");
    out.points.resize(pointCount);
    for (size_t i = 0; i < pointCount; ++i) {
        const uint8_t* p = d + pointsAt + 2 + i * 12;
        out.points[i] = {I16(p), I16(p + 2), I16(p + 4)};
    }

    // faces
    const size_t faceCount = U16(d + facesAt);
    size_t o = facesAt + 2;
    out.faces.resize(faceCount);
    for (size_t i = 0; i < faceCount; ++i) {
        if (o + 12 > pointsAt) return Fail(error, "the faces run past the points");
        ShpFace& f = out.faces[i];
        f.texture = U16(d + o + 2);
        for (int k = 0; k < 3; ++k) f.normal[k] = I16(d + o + 4 + 2 * k);
        const size_t n = d[o + 10];
        f.flags = d[o + 11];
        const bool normals = (f.flags & 0x40) != 0, uvs = (f.flags & 0x80) != 0;
        const size_t bytes = n * (2 + (normals ? 6 : 0) + (uvs ? 4 : 0));
        if (n < 1 || (f.flags & 0x3F) || o + 12 + bytes > pointsAt) return Fail(error, "a face that does not fit the layout");
        f.corners.resize(n);
        const uint8_t* index = d + o + 12;
        const uint8_t* normal = index + n * 2;
        const uint8_t* uv = normal + (normals ? n * 6 : 0);
        for (size_t c = 0; c < n; ++c) {
            ShpCorner& corner = f.corners[c];
            corner.point = U16(index + c * 2);
            if (corner.point >= pointCount) return Fail(error, "a face names a point the model does not have");
            if (normals)
                for (int k = 0; k < 3; ++k) corner.normal[k] = I16(normal + c * 6 + 2 * k);
            if (uvs) {
                corner.u = I16(uv + c * 4);
                corner.v = I16(uv + c * 4 + 2);
            }
        }
        o += 12 + bytes;
    }
    if (o != pointsAt) return Fail(error, "the faces do not end where the points begin");

    // texture names
    const size_t texCount = U16(d + texAt);
    if (texAt + 2 + texCount * 18 != size) return Fail(error, "the texture names do not end with the file");
    out.textures.resize(texCount);
    for (size_t i = 0; i < texCount; ++i) {
        const uint8_t* t = d + texAt + 2 + i * 18;
        std::string name((const char*)t, 16);
        while (!name.empty() && (name.back() == ' ' || name.back() == 0)) name.pop_back();
        out.textures[i] = {name, U16(t + 16)};
    }
    return true;
}

}  // namespace hw::gamedata
