#include "scene_view.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>

#include "common/log.h"

namespace hw::render {

using namespace gfx;
namespace rec = gfx::scene;

namespace {

const float kTwoPi = 6.28318530718f;

// view = p.x*m[0..2] + p.y*m[3..5] + p.z*m[6..8] (+ pos): m's rows are where the model's own axes point
inline void Turn(const float* m, const float* p, float* out) {
    for (int i = 0; i < 3; ++i) out[i] = p[0] * m[i] + p[1] * m[3 + i] + p[2] * m[6 + i];
}
inline void Apply(const float* m, const float* pos, const float* p, float* out) {
    for (int i = 0; i < 3; ++i) out[i] = p[0] * m[i] + p[1] * m[3 + i] + p[2] * m[6 + i] + pos[i];
}
inline void Normalize(float* v) {
    float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l > 1e-12f) {
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    }
}
inline void Cross(const float* a, const float* b, float* out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

// Where the axes of one of the world's fixed things point in the world, as the game works it
// out (00495440): a turn about the upright axis, then a tilt. The game's sine table knows
// 4096 steps to the full turn.
void ObjectAxes(const rec::WorldObject& o, float r[9]) {
    static const float ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    memcpy(r, ident, sizeof(ident));
    if (o.flags & rec::kObjectSquare) return;
    const float a = (float)((uint16_t)o.yaw & ~15u) * kTwoPi / 65536.0f;
    const float s = std::sin(a), c = std::cos(a);
    r[0] = c;
    r[2] = -s;
    r[6] = s;
    r[8] = c;
    if (o.pitch) {
        const float b = (float)((uint16_t)o.pitch & ~15u) * kTwoPi / 65536.0f;
        const float sp = std::sin(b), cp = std::cos(b);
        float row1[3], row2[3];
        for (int i = 0; i < 3; ++i) {
            row1[i] = cp * r[3 + i] - sp * r[6 + i];
            row2[i] = sp * r[3 + i] + cp * r[6 + i];
        }
        memcpy(r + 3, row1, sizeof(row1));
        memcpy(r + 6, row2, sizeof(row2));
    }
}

// world placement (axes r, position t) seen through a camera: the placement in its view space
void ThroughCamera(const float* r, const double* t, const float* cam, const double* camAt, float* m, float* pos) {
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 3; ++i) m[k * 3 + i] = r[k * 3] * cam[i * 3] + r[k * 3 + 1] * cam[i * 3 + 1] + r[k * 3 + 2] * cam[i * 3 + 2];
    for (int i = 0; i < 3; ++i) pos[i] = (float)(cam[i * 3] * (t[0] - camAt[0]) + cam[i * 3 + 1] * (t[1] - camAt[1]) + cam[i * 3 + 2] * (t[2] - camAt[2]));
}

// Whether the game draws a triangle with these corners in view space: from its front only (004AE350).
inline bool ShowsFront(const float* a, const float* b, const float* c) {
    const float e[3] = {c[0] - b[0], c[1] - b[1], c[2] - b[2]}, s[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    float n[3];
    Cross(e, s, n);
    if (n[0] * a[0] + n[1] * a[1] + n[2] * a[2] <= 0.0f) return true;
    float bn[3] = {b[0], b[1], b[2]};
    Normalize(n);
    Normalize(bn);
    return n[0] * bn[0] + n[1] * bn[1] + n[2] * bn[2] < 0.01f;
}

// A placement that mirrors its model turns every triangle's corners the other way round.
inline bool Mirrors(const float* m) {
    return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]) < 0.0f;
}

inline float Depth(float z, float bias, float scale) { return std::min(std::sqrt(std::max(0.0f, (z - bias) * scale)), 0.9999f); }

const uint32_t kNone = 0xFFFFFFFFu;
const uint8_t kSelectArg2 = 3, kModulate = 4, kAlways = 8;

}  // namespace

bool SceneView::Record(uint16_t kind, const uint8_t* d, uint32_t bytes) {
    ++records_;
    switch (kind) {
    case rec::kView: {
        if (bytes < sizeof(rec::View)) return false;
        rec::View v;
        memcpy(&v, d, sizeof(v));
        views_.push_back(v);
        ++st_.views;
        if (!seen_.any) {
            seen_.any = true;
            seen_.first = v;
            seen_.minDaylight = seen_.maxDaylight = v.daylight;
            seen_.minNear = seen_.maxNear = v.nearZ;
            seen_.minFar = seen_.maxFar = v.farZ;
        }
        seen_.last = v;
        seen_.minDaylight = std::min(seen_.minDaylight, v.daylight);
        seen_.maxDaylight = std::max(seen_.maxDaylight, v.daylight);
        seen_.minNear = std::min(seen_.minNear, v.nearZ);
        seen_.maxNear = std::max(seen_.maxNear, v.nearZ);
        seen_.minFar = std::min(seen_.minFar, v.farZ);
        seen_.maxFar = std::max(seen_.maxFar, v.farZ);
        if (v.viewMode >= 0 && v.viewMode < 32) seen_.viewModes |= 1u << v.viewMode;
        return true;
    }
    case rec::kMaterials: {
        rec::Materials m;
        if (bytes < sizeof(m)) return false;
        memcpy(&m, d, sizeof(m));
        if (m.count > 65536 || bytes < sizeof(m) + (size_t)m.count * rec::kMaterialBytes) return false;
        // The game sends the table again when it changes (its lamps' colours do). What was
        // learned about a material from the game's draws stays with it.
        std::vector<Material> before;
        before.swap(materials_);
        materials_.assign(m.count, Material());
        for (uint32_t i = 0; i < m.count; ++i) {
            const uint8_t* r = d + sizeof(m) + (size_t)i * rec::kMaterialBytes;
            Material& out = materials_[i];
            memcpy(out.name, r, 16);
            for (int k = 15; k >= 0 && (out.name[k] == ' ' || out.name[k] == 0); --k) out.name[k] = 0;
            uint32_t red, green, blue, tex;
            int32_t emissive, clearness;
            memcpy(&emissive, r + 0x24, 4);
            memcpy(&clearness, r + 0x2C, 4);
            memcpy(&red, r + 0x38, 4);
            memcpy(&green, r + 0x3C, 4);
            memcpy(&blue, r + 0x40, 4);
            memcpy(&tex, r + 0x50, 4);
            out.rgb = (red & 0xFF) << 16 | (green & 0xFF) << 8 | (blue & 0xFF);
            out.texture = tex & 0xFFFF;
            // +48 bit 10h: two more textures (words at +54 and +56) of fine grain are laid under it
            uint32_t flags48;
            uint16_t grain[2];
            memcpy(&flags48, r + 0x48, 4);
            memcpy(grain, r + 0x54, 4);
            if (flags48 & 0x10) {
                out.detail[0] = grain[0];
                out.detail[1] = grain[1];
            }
            out.emissive = std::clamp(emissive / 16384.0f, 0.0f, 1.0f);
            out.clearness = std::clamp(clearness / 16384.0f, 0.0f, 1.0f);
            if (i < before.size() && !strcmp(before[i].name, out.name)) {
                out.drawnWith = before[i].drawnWith;
                out.cutout = before[i].cutout;
                out.seeThroughSeen = before[i].seeThroughSeen;
                out.detailRepeat = before[i].detailRepeat;
                out.lamp = before[i].lamp;
                out.seeThrough = before[i].seeThrough;
            }
        }
        ApplyMaterialRules();
        return true;
    }
    case rec::kModel: {
        ModelData m;
        if (bytes < sizeof(m.head)) return false;
        memcpy(&m.head, d, sizeof(m.head));
        if (m.head.pointCount > 1000000 || m.head.triCount > 1000000) return false;
        const size_t need = sizeof(m.head) + (size_t)m.head.pointCount * 12 + (size_t)m.head.triCount * sizeof(rec::Tri);
        if (bytes < need) return false;
        m.head.name[sizeof(m.head.name) - 1] = 0;
        m.points.resize((size_t)m.head.pointCount * 3);
        if (!m.points.empty()) memcpy(m.points.data(), d + sizeof(m.head), m.points.size() * 4);
        m.tris.resize(m.head.triCount);
        if (!m.tris.empty()) memcpy(m.tris.data(), d + sizeof(m.head) + m.points.size() * 4, m.tris.size() * sizeof(rec::Tri));
        m.faceTri.assign(m.head.faceCount, kNone);
        m.order.resize(m.tris.size());
        for (uint32_t i = 0; i < m.tris.size(); ++i) {
            const rec::Tri& t = m.tris[i];
            if (t.p[0] >= m.head.pointCount || t.p[1] >= m.head.pointCount || t.p[2] >= m.head.pointCount) return false;
            if (t.face < m.faceTri.size() && m.faceTri[t.face] == kNone) m.faceTri[t.face] = i;
            m.order[i] = i;
        }
        std::stable_sort(m.order.begin(), m.order.end(), [&](uint32_t a, uint32_t b) { return m.tris[a].material < m.tris[b].material; });
        ++st_.modelsSent;
        st_.modelPoints += m.head.pointCount;
        st_.modelTris += m.head.triCount;
        const uint32_t id = m.head.id;
        auto old = models_.find(id);
        if (old != models_.end()) {
            // sent again because the game changed it: what the ray tracer has of it follows at the next frame
            ModelData& o = old->second;
            if (o.tris.size() == m.tris.size() && o.faceTri.size() == m.faceTri.size()) {
                for (int i = 0; i < 4; ++i) m.ray[i] = std::move(o.ray[i]);
                m.rayStale = true;
                m.rayLook = o.rayLook;
                m.faceTexture = std::move(o.faceTexture);
            } else {
                for (RayVariant& v : o.ray)
                    if (v.mesh) deadMeshes_.push_back(v.mesh);
            }
        }
        models_[id] = std::move(m);
        return true;
    }
    case rec::kPlace: {
        rec::Place p;
        if (bytes < sizeof(p)) return false;
        memcpy(&p, d, sizeof(p));
        if (p.index > 1000000) return false;
        if (p.index >= places_.size()) places_.resize((size_t)p.index + 1);
        PlaceData& pl = places_[p.index];
        pl = PlaceData();
        pl.p = p;
        for (int i = (int)views_.size() - 1; i >= 0; --i) {
            if (views_[i].id == p.view) {
                pl.view = i;
                break;
            }
        }
        if (p.kind != rec::kPlaceShadow) {
            auto it = models_.find(p.model);
            pl.model = it != models_.end() ? &it->second : nullptr;
            if (!pl.model) ++st_.unknownModel;
        }
        ++st_.placed[std::min<int>(p.kind, 2)];
        return true;
    }
    case rec::kPoints: {
        rec::Points h;
        if (bytes < sizeof(h)) return false;
        memcpy(&h, d, sizeof(h));
        if (h.count > 1000000 || bytes < sizeof(h) + (size_t)h.count * sizeof(rec::GamePoint)) return false;
        if (h.place >= places_.size()) return true;
        PlaceData& pl = places_[h.place];
        pl.points.resize(h.count);
        if (h.count) memcpy(pl.points.data(), d + sizeof(h), (size_t)h.count * sizeof(rec::GamePoint));
        CheckPoints(pl);
        return true;
    }
    case rec::kWorld: {
        rec::World w;
        if (bytes < sizeof(w)) return false;
        memcpy(&w, d, sizeof(w));
        if (w.count > 1000000 || bytes < sizeof(w) + (size_t)w.count * sizeof(rec::WorldObject)) return false;
        world_ = w;
        worldList_.resize(w.count);
        if (w.count) memcpy(worldList_.data(), d + sizeof(w), (size_t)w.count * sizeof(rec::WorldObject));
        worldIndex_.clear();
        unsigned withModel = 0, hidden = 0, custom = 0;
        for (uint32_t i = 0; i < w.count; ++i) {
            const rec::WorldObject& o = worldList_[i];
            worldIndex_[o.object] = i;
            if (o.flags & rec::kObjectHidden) ++hidden;
            else if (models_.count(o.model)) ++withModel;
            if (o.custom) ++custom;
        }
        ++st_.worlds;
        st_.worldTotal = w.total;
        st_.worldAround += w.count;
        st_.worldWithModel += withModel;
        st_.worldHidden += hidden;
        st_.worldCustom += custom;
        return true;
    }
    case rec::kMark:
        if (bytes < rec::kMarkBytesWithoutTexture) return false;
        mark_ = {rec::kNoPlace, 0, 0};
        memcpy(&mark_, d, std::min<size_t>(bytes, sizeof(mark_)));
        return true;
    case rec::kSkin: {
        rec::Skin s;
        if (bytes < sizeof(s)) return false;
        memcpy(&s, d, sizeof(s));
        PlaceSkin(s);
        return true;
    }
    case rec::kLight: {
        rec::Light l;
        if (bytes < sizeof(l)) return false;
        memcpy(&l, d, sizeof(l));
        ++st_.lights;
        if (gameLights_.size() < 1024) {
            GameLight g;
            memcpy(g.pos, l.pos, sizeof(g.pos));
            memcpy(g.colour, l.colour, sizeof(g.colour));
            g.radius = l.radius;
            g.view = l.view;
            g.source = l.source;
            ++lightSources_[l.source];
            gameLights_.push_back(g);
        }
        return true;
    }
    case rec::kAir: {
        rec::Air a;
        if (bytes < sizeof(a)) return false;
        memcpy(&a, d, sizeof(a));
        gameClock_ = a.clock;
        haveGameClock_ = true;
        if (!clockNoted_ && seen_.any) {
            // (for the log: how the game's two clocks run against each other)
            firstClock_ = a.clock;
            firstClockAt_ = (double)seen_.last.day * 268435456.0 + (double)seen_.last.timeOfDay;
            clockNoted_ = true;
        }
        return true;
    }
    default:
        return true;   // something a newer runtime knows to send
    }
}

// The check the capture stands on: the model as sent, put where the placement says and
// projected with the view as sent, against what the game itself made of the same corners.
void SceneView::CheckPoints(PlaceData& pl) {
    if (!pl.model || pl.view < 0) return;
    const ModelData& m = *pl.model;
    if (pl.points.size() != m.head.pointCount) {
        pl.points.clear();
        ++st_.unknownModel;
        return;
    }
    const rec::View& v = views_[pl.view];
    ++st_.placesChecked;
    for (uint32_t i = 0; i < m.head.pointCount; ++i) {
        float q[3];
        Apply(pl.p.m, pl.p.pos, &m.points[(size_t)i * 3], q);
        const rec::GamePoint& g = pl.points[i];
        const double dv = std::max({std::fabs(q[0] - g.x), std::fabs(q[1] - g.y), std::fabs(q[2] - g.z)});
        ++st_.viewChecked;
        st_.worstView = std::max(st_.worstView, dv);
        if (dv > 0.51 + 0.001 * std::fabs(g.z)) ++st_.viewOff;
        if (!(g.flags & rec::kPointOnScreen) || q[2] <= 0.0f) continue;
        const double sx = v.centreX + v.scaleX * (double)q[0] / q[2], sy = v.centreY + v.scaleY * (double)q[1] / q[2];
        double dist = std::hypot(sx - g.sx, sy - g.sy);
        ++st_.corners;
        if (q[2] < v.nearZ) ++st_.cornersNear;
        if (dist > 1.0) {
            // The game does not let a corner's screen position leave the picture: it holds it at the edge.
            const double hx = std::clamp(sx, 0.0, 2.0 * v.centreX + 1.0), hy = std::clamp(sy, 0.0, 2.0 * v.centreY + 1.0);
            const double held = std::hypot(hx - g.sx, hy - g.sy);
            if (held <= 1.0) {
                ++st_.cornersHeld;
                dist = held;
            }
        }
        st_.worstCorner = std::max(st_.worstCorner, dist);
        if (dist > 1.0) {
            ++st_.cornersOff;
            if (offendersLogged_++ < 8)
                LOGI("scene check: corner %u of '%s' (%u): the game has it at %.2f,%.2f, the capture at %.2f,%.2f (depth %.1f, near plane %.1f, view point %.1f,%.1f)", i, m.head.name,
                     m.head.id, g.sx, g.sy, sx, sy, q[2], v.nearZ, q[0], q[1]);
        }
    }

    // The same by way of the world's own list: where the thing stands in the world, and the
    // camera. This is how a fixed thing gets placed when the game does not draw it at all.
    if (!pl.p.object) return;
    auto it = worldIndex_.find(pl.p.object);
    if (it == worldIndex_.end()) {
        ++st_.routeMissing;
        return;
    }
    const rec::WorldObject& o = worldList_[it->second];
    if (o.custom || o.model != pl.p.model) return;
    float r[9], pm[9], ppos[3];
    ObjectAxes(o, r);
    const double t[3] = {(double)o.pos[0], (double)o.pos[1], (double)o.pos[2]};
    const double camAt[3] = {(double)v.camPos[0], (double)v.camPos[1], (double)v.camPos[2]};
    ThroughCamera(r, t, v.cam, camAt, pm, ppos);
    ++st_.routePlaces;
    const bool turned = !(o.flags & rec::kObjectSquare);
    for (uint32_t i = 0; i < m.head.pointCount; ++i) {
        const rec::GamePoint& g = pl.points[i];
        if (!(g.flags & rec::kPointOnScreen)) continue;
        float q[3];
        Apply(pm, ppos, &m.points[(size_t)i * 3], q);
        if (q[2] <= 0.0f) continue;
        const double sx = v.centreX + v.scaleX * (double)q[0] / q[2], sy = v.centreY + v.scaleY * (double)q[1] / q[2];
        const double dist = std::hypot(sx - g.sx, sy - g.sy);
        ++st_.routeCorners;
        st_.worstRoute = std::max(st_.worstRoute, dist);
        if (dist > 1.0) ++st_.routeOff;
        if (turned) {
            ++st_.routeTurned;
            if (dist > 1.0) ++st_.routeTurnedOff;
        }
    }
}

// The game's own vertices for a face against the captured corners: where on the screen, and
// the depth the game gave them against the depth worked out here. The helper's own drawing
// has to give the same depth, or it cannot be mixed with what the game still draws itself.
void SceneView::CheckDepth(const PlaceData& pl, const Vertex* v, int count) {
    const ModelData& m = *pl.model;
    if (pl.view < 0 || mark_.face >= m.faceTri.size() || m.faceTri[mark_.face] == kNone) return;
    const rec::View& vw = views_[pl.view];
    uint32_t corners[8];
    int n = 0;
    for (uint32_t t = m.faceTri[mark_.face]; t < m.tris.size() && m.tris[t].face == mark_.face && n <= 5; ++t)
        for (int k = 0; k < 3; ++k) corners[n++] = m.tris[t].p[k];
    for (int i = 0; i < count; ++i) {
        ++st_.depthVerts;
        double best = 1e30;
        const rec::GamePoint* hit = nullptr;
        for (int k = 0; k < n; ++k) {
            const rec::GamePoint& g = pl.points[corners[k]];
            if (!(g.flags & rec::kPointOnScreen)) continue;
            const double dist = std::fabs(g.sx - v[i].x) + std::fabs(g.sy - v[i].y);
            if (dist < best) {
                best = dist;
                hit = &g;
            }
        }
        if (!hit || best > 1.5) continue;
        ++st_.depthMatched;
        st_.sumDx += v[i].x - hit->sx;
        st_.sumDy += v[i].y - hit->sy;
        const double err = std::fabs(v[i].z - Depth(hit->z, vw.depthBias, vw.depthScale));
        st_.worstDepth = std::max(st_.worstDepth, err);
        if (err > 1e-4) ++st_.depthOff;
        const double rz = (double)v[i].rhw * hit->z;
        st_.sumRhwZ += rz;
        st_.minRhwZ = std::min(st_.minRhwZ, rz);
        st_.maxRhwZ = std::max(st_.maxRhwZ, rz);
    }
}

// One of the game's draws. True when the caller is to draw it as it is.
bool SceneView::GameDraw(Backend* be, const DrawState& state, const Vertex* v, int count) {
    if (!GameDrawAsIs(be, state, v, count)) return false;
    if (!tracedThisFrame_ || tracedView_ < 0 || !state.zEnable) return true;
    // After the ray-traced picture: the depth of the game's corners goes onto the picture's
    // scale, 1 - near / distance (see relight_out_ps.hlsl), the distance being what the game
    // took its own depth from.
    const rec::View& view = views_[tracedView_];
    const float nearZ = std::max(view.nearZ, 1.0f);
    depthScratch_.assign(v, v + count);
    for (Vertex& p : depthScratch_) {
        const float z = p.z * p.z / view.depthScale + view.depthBias;
        p.z = 1.0f - nearZ / std::max(z, nearZ);
    }
    be->Draw(state, depthScratch_.data(), count);
    return false;
}

bool SceneView::GameDrawAsIs(Backend* be, const DrawState& state, const Vertex* v, int count) {
    const unsigned tris = state.topology == (uint8_t)Topology::Triangles ? (unsigned)count / 3 : 0;
    st_.tris += tris;
    PlaceData* pl = mark_.place != rec::kNoPlace && mark_.place < places_.size() ? &places_[mark_.place] : nullptr;
    if (!pl) {
        if (mark_.place == rec::kNoPlace && mark_.face == rec::kMarkClouds) {
            st_.trisCloud += tris;
            // the game's flat cloud layers: left out where the picture has the cloud volume, or no clouds are wanted
            if (light_.clouds == 2 || ((light_.clouds == 1 || light_.clouds == 3) && tracedThisFrame_ && cloudsDrawn_)) return false;
        } else {
            st_.trisNone += tris;
            if (!places_.empty()) {
                st_.trisNoneScene += tris;
                if (state.zEnable) st_.trisNoneDepth += tris;
            }
        }
        return mode_ != SceneViewMode::Outside;
    }
    if (pl->p.kind == rec::kPlaceShadow) st_.trisShadow += tris;
    else if (pl->p.kind == rec::kPlaceFixed) st_.trisFixed += tris;
    else st_.trisModel += tris;

    if (pl->p.kind != rec::kPlaceShadow && pl->model) {
        const ModelData& m = *pl->model;
        if (mark_.face < m.faceTri.size() && m.faceTri[mark_.face] != kNone) {
            Learned& l = learned_[m.tris[m.faceTri[mark_.face]].material];
            if (l.uses && l.state.texture != state.texture) {
                ++l.changes;
                if (st_.textureChanges++ < 10) {
                    const uint16_t mat = m.tris[m.faceTri[mark_.face]].material;
                    LOGI("scene: material %u '%s' (the game's texture %u) was drawn with texture %u and now with %u, in '%s' face %u, frame %llu", mat,
                         mat < materials_.size() ? materials_[mat].name : "?", mat < materials_.size() ? materials_[mat].texture : 0, l.state.texture, state.texture, m.head.name,
                         mark_.face, st_.frames);
                }
            }
            l.state = state;
            ++l.uses;
            if (state.blendEnable) {
                ++l.blended;
                l.srcBlend = state.srcBlend;
                l.dstBlend = state.dstBlend;
            }
            if (state.colorKeyEnable) ++l.keyed;
            if (state.alphaTestEnable) ++l.alphaTested;
            if (state.zBias) ++l.biased;
            if (!state.zWrite || !state.zEnable) ++l.noDepthWrite;
            if (state.fogEnable) ++l.fogged;
            l.maxBias = std::max(l.maxBias, state.zBias);
            if (state.zWrite) modelFog_ = state.fogEnable != 0;
            lastDrawMostUv_ = 0.0f;
            for (int i = 0; i < count; ++i) lastDrawMostUv_ = std::max({lastDrawMostUv_, std::fabs(v[i].u), std::fabs(v[i].v)});
            LearnFace(be, const_cast<ModelData&>(m), state);
        }
        if (!pl->points.empty()) CheckDepth(*pl, v, count);
        // the game drew this face: the rules the helper draws by must say the same
        if (pl->view >= 0 && mark_.face < m.faceTri.size() && m.faceTri[mark_.face] != kNone) {
            bool front = false;
            const bool mirrored = Mirrors(pl->p.m), whole = (pl->p.flags & rec::kPlaceWhole) != 0;
            if (mirrored) ++st_.frontMirrored;
            if (whole) ++st_.frontWhole;
            const uint32_t first = m.faceTri[mark_.face];
            for (uint32_t i = first; i < m.tris.size() && m.tris[i].face == mark_.face && !front; ++i) {
                float c[3][3];
                for (int k = 0; k < 3; ++k) Apply(pl->p.m, pl->p.pos, &m.points[(size_t)m.tris[i].p[k] * 3], c[k]);
                if (whole) {
                    float n[3];
                    Turn(pl->p.m, m.tris[i].faceNormal, n);
                    front = n[0] * c[0][0] + n[1] * c[0][1] + n[2] * c[0][2] <= 0.0f;
                } else {
                    front = mirrored ? ShowsFront(c[2], c[1], c[0]) : ShowsFront(c[0], c[1], c[2]);
                }
            }
            if (!front && whole) ++st_.frontWholeWrong;
            const rec::Tri& t = m.tris[first];
            ++st_.frontChecked;
            if (!front) ++st_.frontWrong;
            if (((t.faceFlags & 4) && !(pl->p.flags & rec::kPlaceShow4)) || ((t.faceFlags & 0x10) && !(pl->p.flags & rec::kPlaceShow10))) ++st_.switchedOff;
        }
    }

    if (mode_ == SceneViewMode::Off) {
        bool drop = false;
        return !(RelightDraw(be, *pl, state, &drop) && drop);
    }
    if (mode_ == SceneViewMode::Outside) return false;
    if (pl->p.kind == rec::kPlaceShadow) return false;   // the game's flat shadows: what ray tracing replaces
    if (!pl->model || pl->view < 0) return true;
    if (!pl->drawn) {
        pl->drawn = true;
        const rec::View& vw = views_[pl->view];
        Eye eye = {};
        memcpy(eye.cam, vw.cam, sizeof(eye.cam));
        for (int i = 0; i < 3; ++i) eye.at[i] = vw.camPos[i];
        eye.scaleX = vw.scaleX;
        eye.scaleY = vw.scaleY;
        eye.centreX = vw.centreX;
        eye.centreY = vw.centreY;
        eye.nearZ = std::max(vw.nearZ, 1.0f);
        eye.depthBias = vw.depthBias;
        eye.depthScale = vw.depthScale;
        Placement at;
        memcpy(at.m, pl->p.m, sizeof(at.m));
        memcpy(at.pos, pl->p.pos, sizeof(at.pos));
        DrawModel(be, *pl->model, at, eye, pl->p.flags, 0);
        Flush(be);
    }
    return false;
}

DrawState SceneView::StateFor(uint16_t material, bool* textured) const {
    DrawState s;
    s.texture = 0;
    s.colorOp = kSelectArg2;   // the corner colour alone
    s.alphaOp = kSelectArg2;
    *textured = false;
    if (mode_ == SceneViewMode::Textured) {
        auto it = learned_.find(material);
        if (it != learned_.end() && it->second.state.texture) {
            const DrawState& g = it->second.state;
            s.texture = g.texture;
            s.colorOp = kModulate;
            s.alphaOp = g.alphaOp;
            s.alphaArg1 = g.alphaArg1;
            s.alphaArg2 = g.alphaArg2;
            s.alphaTestEnable = g.alphaTestEnable;
            s.alphaFunc = g.alphaFunc;
            s.alphaRef = g.alphaRef;
            s.colorKeyEnable = g.colorKeyEnable;
            s.minFilter = g.minFilter;
            s.magFilter = g.magFilter;
            s.mipFilter = g.mipFilter;
            s.addressU = g.addressU;
            s.addressV = g.addressV;
            *textured = true;
        }
    }
    return s;
}

void SceneView::Flush(Backend* be) {
    if (batch_.empty()) return;
    be->Draw(batchState_, batch_.data(), (int)batch_.size());
    batch_.clear();
}

// Draws one model with the helper's own transform and projection, lit by one fixed light in
// the world so that the surface directions show. The game's shading is not used at all.
void SceneView::DrawModel(Backend* be, const ModelData& m, const Placement& at, const Eye& eye, unsigned placeFlags, uint32_t tint) {
    static const float light[3] = {-0.4479f, 0.7465f, -0.4927f};
    const bool mirrored = Mirrors(at.m);
    std::vector<float> view((size_t)m.head.pointCount * 3);
    for (uint32_t i = 0; i < m.head.pointCount; ++i) Apply(at.m, at.pos, &m.points[(size_t)i * 3], &view[(size_t)i * 3]);
    ++st_.ownModels;

    struct Corner {
        float p[3], rgb[3], uv[2];
    };
    for (uint32_t idx : m.order) {
        const rec::Tri& t = m.tris[idx];
        if (((t.faceFlags & 4) && !(placeFlags & rec::kPlaceShow4)) || ((t.faceFlags & 0x10) && !(placeFlags & rec::kPlaceShow10))) continue;
        // from its front only, as the game draws it
        if (placeFlags & rec::kPlaceWhole) {
            float n[3];
            Turn(at.m, t.faceNormal, n);
            const float* a = &view[(size_t)t.p[0] * 3];
            if (n[0] * a[0] + n[1] * a[1] + n[2] * a[2] > 0.0f) continue;
        } else if (!ShowsFront(&view[(size_t)t.p[mirrored ? 2 : 0] * 3], &view[(size_t)t.p[1] * 3], &view[(size_t)t.p[mirrored ? 0 : 2] * 3])) {
            continue;
        }
        bool textured = false;
        DrawState s = StateFor(t.material, &textured);
        if (!batch_.empty() && memcmp(&s, &batchState_, sizeof(s)) != 0) Flush(be);
        batchState_ = s;

        float base[3] = {0.78f, 0.78f, 0.78f};
        if (!textured && t.material < materials_.size() && materials_[t.material].rgb) {
            const uint32_t c = materials_[t.material].rgb;
            base[0] = ((c >> 16) & 0xFF) / 255.0f;
            base[1] = ((c >> 8) & 0xFF) / 255.0f;
            base[2] = (c & 0xFF) / 255.0f;
        }
        if (tint) {
            base[0] = 0.45f * base[0] + 0.55f * ((tint >> 16) & 0xFF) / 255.0f;
            base[1] = 0.45f * base[1] + 0.55f * ((tint >> 8) & 0xFF) / 255.0f;
            base[2] = 0.45f * base[2] + 0.55f * (tint & 0xFF) / 255.0f;
        }
        Corner in[3];
        for (int k = 0; k < 3; ++k) {
            memcpy(in[k].p, &view[(size_t)t.p[k] * 3], 12);
            float nv[3], nw[3];
            Turn(at.m, (t.flags & 2) ? t.normal[k] : t.faceNormal, nv);
            for (int j = 0; j < 3; ++j) nw[j] = eye.cam[j] * nv[0] + eye.cam[3 + j] * nv[1] + eye.cam[6 + j] * nv[2];
            Normalize(nw);
            const float lit = std::clamp(0.36f + 0.14f * nw[1] + 0.62f * std::max(0.0f, nw[0] * light[0] + nw[1] * light[1] + nw[2] * light[2]), 0.0f, 1.0f);
            for (int j = 0; j < 3; ++j) in[k].rgb[j] = base[j] * lit;
            in[k].uv[0] = textured ? t.uv[k][0] : 0.0f;
            in[k].uv[1] = textured ? t.uv[k][1] : 0.0f;
        }

        // cut off what is nearer than the near plane
        Corner poly[4];
        int n = 0;
        for (int k = 0; k < 3; ++k) {
            const Corner& a = in[k];
            const Corner& b = in[(k + 1) % 3];
            const bool ain = a.p[2] >= eye.nearZ, bin = b.p[2] >= eye.nearZ;
            if (ain) poly[n++] = a;
            if (ain != bin) {
                const float f = (eye.nearZ - a.p[2]) / (b.p[2] - a.p[2]);
                Corner c;
                for (int j = 0; j < 3; ++j) {
                    c.p[j] = a.p[j] + (b.p[j] - a.p[j]) * f;
                    c.rgb[j] = a.rgb[j] + (b.rgb[j] - a.rgb[j]) * f;
                }
                c.p[2] = eye.nearZ;
                for (int j = 0; j < 2; ++j) c.uv[j] = a.uv[j] + (b.uv[j] - a.uv[j]) * f;
                poly[n++] = c;
            }
        }
        if (n < 3) continue;
        Vertex out[4];
        for (int k = 0; k < n; ++k) {
            const Corner& c = poly[k];
            out[k].x = eye.centreX + eye.scaleX * c.p[0] / c.p[2];
            out[k].y = eye.centreY + eye.scaleY * c.p[1] / c.p[2];
            out[k].z = Depth(c.p[2], eye.depthBias, eye.depthScale);
            out[k].rhw = 1.0f / c.p[2];
            out[k].diffuse = 0xFF000000u | (uint32_t)(c.rgb[0] * 255.0f + 0.5f) << 16 | (uint32_t)(c.rgb[1] * 255.0f + 0.5f) << 8 | (uint32_t)(c.rgb[2] * 255.0f + 0.5f);
            out[k].specular = 0xFF000000u;
            out[k].u = c.uv[0];
            out[k].v = c.uv[1];
        }
        for (int k = 2; k < n; ++k) {
            batch_.push_back(out[0]);
            batch_.push_back(out[k - 1]);
            batch_.push_back(out[k]);
            ++st_.ownTris;
        }
    }
}

// The captured scene from a camera of the helper's own, above and behind the game's eye: the
// models the game placed in this frame as they are, and the world's fixed things the game did
// not draw (out of its view, or too far for it) tinted blue. The game's own view is drawn in as
// a yellow frame.
void SceneView::DrawOutside(Backend* be) {
    if (places_.empty() || views_.empty()) return;
    std::vector<int> perView(views_.size(), 0), fixedPerView(views_.size(), 0);
    for (const PlaceData& pl : places_) {
        if (pl.view < 0 || !pl.model || pl.p.kind == rec::kPlaceShadow) continue;
        ++perView[pl.view];
        if (pl.p.kind == rec::kPlaceFixed) ++fixedPerView[pl.view];
    }
    int main = 0;
    for (int i = 1; i < (int)views_.size(); ++i)
        if (fixedPerView[i] > fixedPerView[main] || (fixedPerView[i] == fixedPerView[main] && perView[i] > perView[main])) main = i;
    if (perView[main] == 0) return;
    const rec::View& gv = views_[main];
    const bool world = fixedPerView[main] > 0;

    // the helper's camera
    float reach = 0.0f;
    for (const PlaceData& pl : places_) {
        if (pl.view != main || !pl.model || pl.p.kind == rec::kPlaceShadow) continue;
        reach = std::max(reach, std::sqrt(pl.p.pos[0] * pl.p.pos[0] + pl.p.pos[1] * pl.p.pos[1] + pl.p.pos[2] * pl.p.pos[2]));
    }
    const float height = world ? 1.5e6f : reach * 0.9f, back = world ? 1.9e6f : reach * 1.1f, ahead = world ? 1.4e6f : reach * 0.4f;
    const float* gr = gv.cam;
    const float* gu = gv.cam + 3;
    const float* gf = gv.cam + 6;
    float flat[3] = {gf[0], 0.0f, gf[2]};
    if (std::fabs(flat[0]) + std::fabs(flat[2]) < 1e-3f) flat[2] = 1.0f;
    Normalize(flat);
    Eye eye = {};
    const double target[3] = {gv.camPos[0] + (double)flat[0] * ahead, (double)gv.camPos[1], gv.camPos[2] + (double)flat[2] * ahead};
    eye.at[0] = gv.camPos[0] - (double)flat[0] * back;
    eye.at[1] = gv.camPos[1] + (double)height;
    eye.at[2] = gv.camPos[2] - (double)flat[2] * back;
    float f[3] = {(float)(target[0] - eye.at[0]), (float)(target[1] - eye.at[1]), (float)(target[2] - eye.at[2])};
    Normalize(f);
    float c[3], r[3], u[3];
    Cross(gu, gf, c);
    const bool rightHanded = gr[0] * c[0] + gr[1] * c[1] + gr[2] * c[2] > 0.0f;
    const float up[3] = {0.0f, 1.0f, 0.0f};
    if (rightHanded) {
        Cross(up, f, r);
        Normalize(r);
        Cross(f, r, u);
    } else {
        Cross(f, up, r);
        Normalize(r);
        Cross(r, f, u);
    }
    memcpy(eye.cam, r, 12);
    memcpy(eye.cam + 3, u, 12);
    memcpy(eye.cam + 6, f, 12);
    eye.scaleX = gv.scaleX;
    eye.scaleY = gv.scaleY;
    eye.centreX = gv.centreX;
    eye.centreY = gv.centreY;
    eye.nearZ = world ? 4000.0f : std::max(reach * 0.01f, 1.0f);
    eye.depthBias = 0.0f;
    eye.depthScale = 1.0f / (world ? 6.0e7f : std::max(reach * 40.0f, 1000.0f));

    // backdrop
    {
        DrawState s;
        s.texture = 0;
        s.colorOp = kSelectArg2;
        s.alphaOp = kSelectArg2;
        s.zFunc = kAlways;
        const float w = gv.centreX * 2.0f + 2.0f, h = gv.centreY * 2.0f + 2.0f;
        const float xs[4] = {-1.0f, w, w, -1.0f}, ys[4] = {-1.0f, -1.0f, h, h};
        const uint32_t cols[4] = {0xFF1B2733u, 0xFF1B2733u, 0xFF0B0F14u, 0xFF0B0F14u};
        Vertex q[4];
        for (int i = 0; i < 4; ++i) q[i] = {xs[i], ys[i], 0.9999f, 1.0f, cols[i], 0xFF000000u, 0.0f, 0.0f};
        const Vertex tri[6] = {q[0], q[1], q[2], q[0], q[2], q[3]};
        be->Draw(s, tri, 6);
    }

    const double gameAt[3] = {(double)gv.camPos[0], (double)gv.camPos[1], (double)gv.camPos[2]};
    auto toWorld = [&](const float* m, const float* pos, float* rw, double* tw) {
        for (int k = 0; k < 3; ++k)
            for (int j = 0; j < 3; ++j) rw[k * 3 + j] = m[k * 3] * gv.cam[j] + m[k * 3 + 1] * gv.cam[3 + j] + m[k * 3 + 2] * gv.cam[6 + j];
        for (int j = 0; j < 3; ++j) tw[j] = gameAt[j] + gv.cam[j] * (double)pos[0] + gv.cam[3 + j] * (double)pos[1] + gv.cam[6 + j] * (double)pos[2];
    };

    std::unordered_set<uint32_t> drawn;
    for (const PlaceData& pl : places_) {
        if (pl.view != main || !pl.model || pl.p.kind == rec::kPlaceShadow) continue;
        float rw[9];
        double tw[3];
        toWorld(pl.p.m, pl.p.pos, rw, tw);
        Placement at;
        ThroughCamera(rw, tw, eye.cam, eye.at, at.m, at.pos);
        DrawModel(be, *pl.model, at, eye, pl.p.flags, 0);
        if (pl.p.object) drawn.insert(pl.p.object);
    }
    if (world) {
        for (const rec::WorldObject& o : worldList_) {
            if ((o.flags & rec::kObjectHidden) || drawn.count(o.object)) continue;
            auto it = models_.find(o.model);
            if (it == models_.end()) continue;
            float rw[9];
            ObjectAxes(o, rw);
            const double tw[3] = {(double)o.pos[0], (double)o.pos[1], (double)o.pos[2]};
            Placement at;
            ThroughCamera(rw, tw, eye.cam, eye.at, at.m, at.pos);
            DrawModel(be, it->second, at, eye, rec::kPlaceShow4 | rec::kPlaceShow10, 0x3C6CD8);
        }
    }
    Flush(be);

    // the game's own view, as a frame of lines
    {
        DrawState s;
        s.texture = 0;
        s.colorOp = kSelectArg2;
        s.alphaOp = kSelectArg2;
        s.zFunc = kAlways;
        s.zWrite = 0;
        s.topology = (uint8_t)Topology::Lines;
        const float farAt = world ? std::min(std::max(gv.farZ, 1.0e5f), 2.6e6f) : reach * 0.8f;
        const float w = gv.centreX * 2.0f + 1.0f, h = gv.centreY * 2.0f + 1.0f;
        const float sx[4] = {0.0f, w, w, 0.0f}, sy[4] = {0.0f, 0.0f, h, h};
        float corner[5][3];   // in the helper's view space; [4] is the game's eye
        const float ident[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        for (int i = 0; i < 5; ++i) {
            float p[3] = {0, 0, 0};
            if (i < 4) {
                p[0] = (sx[i] - gv.centreX) / gv.scaleX * farAt;
                p[1] = (sy[i] - gv.centreY) / gv.scaleY * farAt;
                p[2] = farAt;
            }
            float rw[9];
            double tw[3];
            toWorld(ident, p, rw, tw);
            float m[9], pos[3];
            ThroughCamera(ident, tw, eye.cam, eye.at, m, pos);
            memcpy(corner[i], pos, 12);
        }
        std::vector<Vertex> lines;
        auto line = [&](const float* a, const float* b) {
            float p[2][3];
            memcpy(p[0], a, 12);
            memcpy(p[1], b, 12);
            if (p[0][2] < eye.nearZ && p[1][2] < eye.nearZ) return;
            for (int k = 0; k < 2; ++k) {
                if (p[k][2] >= eye.nearZ) continue;
                const float t = (eye.nearZ - p[k][2]) / (p[1 - k][2] - p[k][2]);
                for (int j = 0; j < 3; ++j) p[k][j] += (p[1 - k][j] - p[k][j]) * t;
            }
            for (int k = 0; k < 2; ++k)
                lines.push_back({eye.centreX + eye.scaleX * p[k][0] / p[k][2], eye.centreY + eye.scaleY * p[k][1] / p[k][2], 0.0f, 1.0f / p[k][2], 0xFFFFD040u, 0xFF000000u, 0.0f, 0.0f});
        };
        for (int i = 0; i < 4; ++i) {
            line(corner[4], corner[i]);
            line(corner[i], corner[(i + 1) % 4]);
        }
        if (!lines.empty()) be->Draw(s, lines.data(), (int)lines.size());
    }
}

void SceneView::BeforePresent(Backend* be) {
    if (mode_ == SceneViewMode::Outside) DrawOutside(be);
}

void SceneView::FrameDone() {
    ++st_.frames;
    if (!places_.empty()) {
        ++st_.sceneFrames;
        bool fixedSeen = false;
        unsigned drawn = 0;
        for (const PlaceData& pl : places_) {
            if (pl.p.kind == rec::kPlaceFixed) fixedSeen = true;
            if (pl.p.object && worldIndex_.count(pl.p.object)) ++drawn;
        }
        if (fixedSeen && !worldList_.empty()) {
            ++st_.worldFrames;
            st_.worldDrawn += drawn;
        }
    }
    views_.clear();
    places_.clear();
    mark_ = {rec::kNoPlace, 0, 0};
    gameLights_.clear();
    tracedThisFrame_ = traceFailed_ = false;
    cloudsDrawn_ = false;
    tracedView_ = -1;
}

bool SceneView::WriteWorldList(const wchar_t* path) const {
    FILE* f = _wfopen(path, L"w");
    if (!f) return false;
    fprintf(f, "object\tmodel\tname\tx\ty\tz\tyaw\tpitch\tflags\tcustom\tcorners\ttriangles\tradius\tmaterials\n");
    for (const rec::WorldObject& o : worldList_) {
        auto it = models_.find(o.model);
        std::string mats;
        if (it != models_.end()) {
            std::vector<uint16_t> seen;
            for (const rec::Tri& t : it->second.tris)
                if (std::find(seen.begin(), seen.end(), t.material) == seen.end()) seen.push_back(t.material);
            for (uint16_t m : seen) {
                if (!mats.empty()) mats += ", ";
                mats += m < materials_.size() ? materials_[m].name : "?";
            }
        }
        fprintf(f, "%u\t%u\t%s\t%d\t%d\t%d\t%d\t%d\t%X\t%X\t%u\t%u\t%.0f\t%s\n", o.object, o.model, it != models_.end() ? it->second.head.name : "(not sent)", o.pos[0], o.pos[1],
                o.pos[2], o.yaw, o.pitch, o.flags, o.custom, it != models_.end() ? it->second.head.pointCount : 0, it != models_.end() ? it->second.head.triCount : 0,
                it != models_.end() ? it->second.head.radius : 0.0f, mats.c_str());
    }
    fclose(f);
    return true;
}

void SceneView::Report() {
    if (!any()) return;
    auto pct = [](unsigned long long part, unsigned long long whole) { return whole ? 100.0 * (double)part / (double)whole : 0.0; };
    LOGI("scene: %llu frames, %llu of them with a 3D scene; %llu views; placed: %llu models, %llu fixed models, %llu of the game's flat shadows", st_.frames, st_.sceneFrames, st_.views,
         st_.placed[0], st_.placed[1], st_.placed[2]);
    LOGI("scene: %llu models sent (%zu different; %llu corners, %llu triangles), %zu materials; %llu placements of a model that was not sent", st_.modelsSent, models_.size(),
         st_.modelPoints, st_.modelTris, materials_.size(), st_.unknownModel);
    LOGI("scene check, corners on the screen: %llu corners of %llu placements; %.4f%% within one pixel of the game's own (%llu are not), worst %.3f pixels; %llu of them lie outside the picture, where the game holds them at its edge; %llu nearer than the near plane",
         st_.corners, st_.placesChecked, pct(st_.corners - st_.cornersOff, st_.corners), st_.cornersOff, st_.worstCorner, st_.cornersHeld, st_.cornersNear);
    LOGI("scene check, corners in view space: %llu corners; %llu differ from the game's own by more than half a unit plus a thousandth of their depth; worst %.3f units", st_.viewChecked,
         st_.viewOff, st_.worstView);
    LOGI("scene check, by way of the world's list: %llu placements of fixed things, %llu corners; %.4f%% within one pixel (%llu are not), worst %.3f pixels; turned things: %llu corners, %llu not within one pixel; %llu placements of things not in the list",
         st_.routePlaces, st_.routeCorners, pct(st_.routeCorners - st_.routeOff, st_.routeCorners), st_.routeOff, st_.worstRoute, st_.routeTurned, st_.routeTurnedOff, st_.routeMissing);
    LOGI("scene check, depth: %llu of the game's vertices looked at, %llu found among the captured corners (on average %.3f, %.3f pixels from them); depth differs by more than 0.0001 for %llu, worst %.6f; 1/w times depth is %.1f on average (%.1f to %.1f)",
         st_.depthVerts, st_.depthMatched, st_.depthMatched ? st_.sumDx / st_.depthMatched : 0.0, st_.depthMatched ? st_.sumDy / st_.depthMatched : 0.0, st_.depthOff, st_.worstDepth,
         st_.depthMatched ? st_.sumRhwZ / st_.depthMatched : 0.0, st_.depthMatched ? st_.minRhwZ : 0.0, st_.maxRhwZ);
    LOGI("scene: the game's triangles: %llu in all; %llu (%.1f%%) belong to a placed model, %llu (%.1f%%) to a fixed model, %llu (%.1f%%) are its flat shadows, %llu (%.1f%%) its cloud layers, %llu (%.1f%%) belong to nothing captured (%llu of those in frames with a 3D scene, %llu of them drawn with depth)",
         st_.tris, st_.trisModel, pct(st_.trisModel, st_.tris), st_.trisFixed, pct(st_.trisFixed, st_.tris), st_.trisShadow, pct(st_.trisShadow, st_.tris), st_.trisCloud,
         pct(st_.trisCloud, st_.tris), st_.trisNone, pct(st_.trisNone, st_.tris), st_.trisNoneScene, st_.trisNoneDepth);
    LOGI("scene check, which faces show: of %llu faces the game drew (%llu of them on mirrored models, %llu on models drawn in whole faces), %llu would be taken for seen from behind by the capture's rules (%llu of them on models drawn in whole faces), %llu for switched off",
         st_.frontChecked, st_.frontMirrored, st_.frontWhole, st_.frontWrong, st_.frontWholeWrong, st_.switchedOff);
    unsigned withTexture = 0, changing = 0;
    for (const auto& l : learned_) {
        if (l.second.state.texture) ++withTexture;
        if (l.second.changes) ++changing;
    }
    LOGI("scene: materials seen in the game's draws: %zu, %u of them with a texture; %u were seen with more than one texture (%llu changes)", learned_.size(), withTexture, changing,
         st_.textureChanges);
    {
        // how the game draws its models' faces, by material: what a renderer that draws them itself has to take over
        std::string blended, keyed, biased, noDepth;
        unsigned nBlended = 0, nKeyed = 0, nBiased = 0, nNoDepth = 0, nFogged = 0;
        char text[96];
        for (const auto& l : learned_) {
            const char* name = l.first < materials_.size() ? materials_[l.first].name : "?";
            if (l.second.blended) {
                ++nBlended;
                snprintf(text, sizeof(text), " %s(%u/%u, %u:%u)", name, l.second.blended, l.second.uses, l.second.srcBlend, l.second.dstBlend);
                if (blended.size() < 900) blended += text;
            }
            if (l.second.keyed || l.second.alphaTested) {
                ++nKeyed;
                snprintf(text, sizeof(text), " %s(%u+%u/%u)", name, l.second.keyed, l.second.alphaTested, l.second.uses);
                if (keyed.size() < 900) keyed += text;
            }
            if (l.second.biased) {
                ++nBiased;
                snprintf(text, sizeof(text), " %s(%u/%u, to %d)", name, l.second.biased, l.second.uses, l.second.maxBias);
                if (biased.size() < 900) biased += text;
            }
            if (l.second.noDepthWrite) {
                ++nNoDepth;
                snprintf(text, sizeof(text), " %s(%u/%u)", name, l.second.noDepthWrite, l.second.uses);
                if (noDepth.size() < 600) noDepth += text;
            }
            if (l.second.fogged) ++nFogged;
        }
        LOGI("scene: of those materials the game draws %u blended with what is behind:%s", nBlended, blended.c_str());
        LOGI("scene: %u with texels left out (colour key + alpha test):%s", nKeyed, keyed.c_str());
        LOGI("scene: %u with a depth bias:%s", nBiased, biased.c_str());
        LOGI("scene: %u without writing depth:%s; %u with haze", nNoDepth, noDepth.c_str(), nFogged);
    }
    if (st_.worlds) {
        LOGI("scene: the world's list of fixed things: %u in the whole world, grid %d x %d x %d cells of %d units; on average %.0f within reach of the eye, %.0f of those with their model in memory, %.0f not shown by the game, %.0f with a drawing routine of their own",
             st_.worldTotal, world_.cells[0], world_.cells[1], world_.cells[2], 1 << world_.cellShift, (double)st_.worldAround / st_.worlds, (double)st_.worldWithModel / st_.worlds,
             (double)st_.worldHidden / st_.worlds, (double)st_.worldCustom / st_.worlds);
        if (st_.worldFrames) LOGI("scene: of those the game itself drew %.1f in an average frame; the rest is known only from the list", (double)st_.worldDrawn / st_.worldFrames);
    }
    if (seen_.any) {
        const rec::View& a = seen_.first;
        const rec::View& b = seen_.last;
        LOGI("scene: clock: day %u at %.2f h to day %u at %.2f h; daylight %d to %d (of 16383); view modes seen: %s%s%s", a.day, a.timeOfDay * 24.0 / 268435456.0, b.day,
             b.timeOfDay * 24.0 / 268435456.0, seen_.minDaylight, seen_.maxDaylight, (seen_.viewModes & 1) ? "normal " : "", (seen_.viewModes & 2) ? "1 " : "", (seen_.viewModes & ~3u) ? "others" : "");
        if (clockNoted_ && gameClock_ != firstClock_)
            LOGI("scene: the game's clock went from %d to %d, while its time of day moved on by %.0f: %.3f of the one for each of the other", firstClock_, gameClock_,
                 (double)b.day * 268435456.0 + (double)b.timeOfDay - firstClockAt_, ((double)b.day * 268435456.0 + (double)b.timeOfDay - firstClockAt_) / ((double)gameClock_ - (double)firstClock_));
        LOGI("scene: haze colour %d,%d,%d at first and %d,%d,%d at last (of 16384); haze from %d to %d units at last; near plane %.0f to %.0f, far plane %.0f to %.0f; clouds %s, layers at heights %d, %d, %d, %d",
             a.fogColour[0], a.fogColour[1], a.fogColour[2], b.fogColour[0], b.fogColour[1], b.fogColour[2], b.fogStart, b.fogEnd, seen_.minNear, seen_.maxNear, seen_.minFar, seen_.maxFar,
             b.cloudsOn ? "on" : "off", b.cloudHeight[0], b.cloudHeight[1], b.cloudHeight[2], b.cloudHeight[3]);
    }
    if (seen_.any)
        LOGI("scene: the eye was at %d, %d, %d in the first view and at %d, %d, %d in the last", seen_.first.camPos[0], seen_.first.camPos[1], seen_.first.camPos[2], seen_.last.camPos[0],
             seen_.last.camPos[1], seen_.last.camPos[2]);
    if (st_.ownModels) LOGI("scene: drawn by the helper itself: %llu models, %llu triangles", st_.ownModels, st_.ownTris);
    if (st_.lights) LOGI("scene: %llu of the game's own lights (%.1f in an average frame with a 3D scene)", st_.lights, st_.sceneFrames ? (double)st_.lights / st_.sceneFrames : 0.0);
    ReportRelight();
}

}  // namespace hw::render
