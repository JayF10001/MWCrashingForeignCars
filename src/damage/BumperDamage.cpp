#include "pch.h"
#include "BumperDamage.h"
#include "debug/Telemetry.h"

#include <atomic>
#include <cwchar>

namespace {
std::atomic<telemetry::Mode> telemetryMode{telemetry::Mode::Disabled};
}

bool damage::GameHasFocus() {
    const HWND foreground = GetForegroundWindow();
    DWORD process = 0;
    GetWindowThreadProcessId(foreground, &process);
    if (process != GetCurrentProcessId()) return false;
    if (telemetryMode.load(std::memory_order_relaxed) != telemetry::Mode::Inspector) return true;
    wchar_t className[std::size(telemetry::InspectorWindowClass)]{};
    GetClassNameW(GetAncestor(foreground, GA_ROOTOWNER), className, std::size(className));
    return std::wcscmp(className, telemetry::InspectorWindowClass) != 0;
}

#if defined(_M_IX86)
#include "MinHook/include/MinHook.h"
#include "Dent.h"
#include "Tessellate.h"
#include "VehicleEffects.h"

#include <NFSPluginSDK/Game.MW05/MW05.h>
#include <NFSPluginSDK/Game.MW05/Extensions.h>
#include <d3d9.h>
#include <intrin.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace {
namespace mw = NFSPluginSDK::MW05;
using damage::Dent;
using damage::Vec3;
using Microsoft::WRL::ComPtr;
using CollisionInfo = mw::Sim::Collision::Info;
using CollisionType = mw::Sim::Collision::CollisionType;
struct alignas(4) CollisionPayload { unsigned char bytes[0x80]; };
static_assert(sizeof(CollisionInfo) == sizeof(CollisionPayload) && std::is_trivially_copyable_v<CollisionPayload>);

constexpr uintptr_t GameBase = 0x400000;
constexpr uintptr_t FindRenderConnection = 0x744D40;
constexpr uintptr_t QueuedDrawCount = 0x982CDC;
constexpr uintptr_t PlateMarkerReturn = 0x74ED70;
constexpr float DentThreshold = 4.0f;
constexpr float MaxTestStrength = 100.0f;
constexpr auto BodySlot = mw::CarSlotId::Body;
constexpr auto BumperSlot = mw::CarSlotId::DamageModel_FrontBumper;
constexpr size_t FrontBumperJoint = 0;
constexpr size_t RearBumperJoint = 1;
constexpr size_t TrunkJoint = 5;
constexpr int CloseLod = static_cast<int>(NFSPluginSDK::CARPART_LOD::A);
constexpr std::array GlassSlots{
    mw::CarSlotId::FrontWindow, mw::CarSlotId::RearWindow, mw::CarSlotId::FrontLeftWindow,
    mw::CarSlotId::RearLeftWindow, mw::CarSlotId::FrontRightWindow, mw::CarSlotId::RearRightWindow
};
using Slot = mw::CarSlotId;
constexpr std::array ShellSlots{BodySlot, Slot::DamageModel_Body, Slot::Base};
constexpr std::array LampSlots{
    Slot::LeftHeadlight, Slot::RightHeadlight, Slot::LeftBrakelight, Slot::RightBrakelight,
    Slot::LeftHeadlightGlass, Slot::RightHeadlightGlass, Slot::LeftBrakelightGlass, Slot::RightBrakelightGlass
};
using JointKind = damage::JointKind;
using Push = damage::Push;

struct PartBinding {
    Slot slot;
    Slot alternate;
    damage::JointSpec joint;
    int parent = -1;
};

constexpr PartBinding HangingParts[]{
    {BumperSlot, BumperSlot, {JointKind::Droop, Push::Any, 0, 60, 0, 0}},
    {Slot::DamageModel_RearBumper, Slot::DamageModel_RearBumper, {JointKind::Droop, Push::Any, 0, 60, 0, 0}},
    {Slot::LeftSideMirror, Slot::LeftSideMirror, {JointKind::Droop, Push::Any, 1, 50, 0, 1, true}, 6},
    {Slot::RightSideMirror, Slot::RightSideMirror, {JointKind::Droop, Push::Any, -1, 50, 0, 1, true}, 7},
    {Slot::Hood, Slot::DamageModel_Hood, {JointKind::Lid, Push::Frontal, -1, 70, 1, 0}},
    {Slot::DamageModel_Trunk, Slot::DamageModel_Trunk, {JointKind::Lid, Push::Rear, 1, 70, -1, 1.4f}},
    {Slot::DamageModel_LeftDoor, Slot::DamageModel_LeftDoor, {JointKind::Door, Push::FromLeft, 1, 70, -1, 0}},
    {Slot::DamageModel_RightDoor, Slot::DamageModel_RightDoor, {JointKind::Door, Push::FromRight, -1, 70, -1, 0}},
    {Slot::Spoiler, Slot::DamageModel_CopSpoiler, {JointKind::Droop, Push::Any, 0, 25, 0, 0.5f, false, true}, 5},
};
constexpr std::array<damage::GeometryPart, std::size(HangingParts)> JointGeometry{
    damage::FrontBumper, damage::RearBumper, damage::LeftMirror, damage::RightMirror, damage::Hood,
    damage::Trunk, damage::LeftDoor, damage::RightDoor, damage::Spoiler
};
constexpr std::array DamageSlots{
    BodySlot, BumperSlot, mw::CarSlotId::DamageModel_Body, mw::CarSlotId::DamageModel_Hood,
    mw::CarSlotId::DamageModel_RearBumper, mw::CarSlotId::DamageModel_Trunk,
    mw::CarSlotId::DamageModel_LeftDoor, mw::CarSlotId::DamageModel_RightDoor,
    mw::CarSlotId::DamageModel_LeftRearDoor, mw::CarSlotId::DamageModel_RightRearDoor,
    mw::CarSlotId::Hood, mw::CarSlotId::FrontWindow, mw::CarSlotId::RearWindow,
    mw::CarSlotId::FrontLeftWindow, mw::CarSlotId::FrontRightWindow, mw::CarSlotId::RearLeftWindow,
    mw::CarSlotId::RearRightWindow, mw::CarSlotId::LeftHeadlight, mw::CarSlotId::RightHeadlight,
    mw::CarSlotId::LeftHeadlightGlass, mw::CarSlotId::RightHeadlightGlass, mw::CarSlotId::LeftBrakelight,
    mw::CarSlotId::RightBrakelight, mw::CarSlotId::LeftBrakelightGlass, mw::CarSlotId::RightBrakelightGlass,
    mw::CarSlotId::LeftSideMirror, mw::CarSlotId::RightSideMirror, mw::CarSlotId::Spoiler, mw::CarSlotId::RoofScoop,
    mw::CarSlotId::Attachment0, mw::CarSlotId::Attachment1, mw::CarSlotId::Attachment2, mw::CarSlotId::Attachment3,
    mw::CarSlotId::Attachment4, mw::CarSlotId::Attachment5, mw::CarSlotId::Attachment6, mw::CarSlotId::Attachment7,
    mw::CarSlotId::Attachment8, mw::CarSlotId::Attachment9, mw::CarSlotId::DamageModel_CopSpoiler, Slot::Base
};

template <class T>
T Field(const void* object, size_t offset) {
    return *reinterpret_cast<const T*>(static_cast<const unsigned char*>(object) + offset);
}

template <class T>
T& MutableField(void* object, size_t offset) {
    return *reinterpret_cast<T*>(static_cast<unsigned char*>(object) + offset);
}

struct Vertex {
    Vec3 position;
    Vec3 normal;
    uint32_t color;
    float uv[2];
};
static_assert(sizeof(Vertex) == 36);

struct MeshGroup {
    unsigned char material[0x34];
    const void* shader;
    uint32_t flags;
    uint32_t vertexContribution;
    uint32_t triangles;
    uint32_t firstIndex;
    uint32_t drawInfo;
    const Vertex* source;
    uint32_t sourceBytes;
    IDirect3DVertexBuffer9* buffer;
    uint32_t vertexCount;
    uint32_t indexCount;
    unsigned char tail[8];
};
static_assert(sizeof(MeshGroup) == 0x68 && offsetof(MeshGroup, buffer) == 0x54 &&
              offsetof(MeshGroup, firstIndex) == 0x44);

struct Mesh {
    unsigned char header[0x10];
    uint32_t count;
    const MeshGroup* groups;
    unsigned char indexHeader[0xC];
    const uint16_t* indices;
    IDirect3DIndexBuffer9* indexBuffer;
    uint32_t indexCount;
};
static_assert(sizeof(Mesh) == 0x30 && offsetof(Mesh, indices) == 0x24);

struct Solid {
    const Mesh* mesh;
};

const void* PartModel(const void* car, mw::CarSlotId slot, int lod) {
    constexpr size_t PartModels = 0xB84;
    constexpr size_t LodCount = 5;
    size_t index = static_cast<size_t>(slot) * LodCount + lod;
    return reinterpret_cast<const void*>(Field<uintptr_t>(car, PartModels + index * sizeof(void*)) & ~uintptr_t{3});
}

const Solid* PartSolid(const void* car, mw::CarSlotId slot, int lod) {
    const void* model = PartModel(car, slot, lod);
    return model ? Field<const Solid*>(model, 0xC) : nullptr;
}

const void* BoundModel(const void* car, const PartBinding& binding) {
    const void* model = PartModel(car, binding.slot, CloseLod);
    return model ? model : PartModel(car, binding.alternate, CloseLod);
}

std::FILE* logFile = nullptr;
HMODULE pluginModule = nullptr;

bool TelemetryEnabled() {
    return telemetryMode.load(std::memory_order_relaxed) != telemetry::Mode::Disabled;
}

void Log(const char* format, ...) {
    if (!logFile) return;
    char line[512];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    std::fputs(line, logFile);
    std::fflush(logFile);
}

bool Finite(Vec3 value) {
    return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

struct Bounds {
    Vec3 low{100.0f, 100.0f, 100.0f};
    Vec3 high{-100.0f, -100.0f, -100.0f};

    void Add(Vec3 p) {
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }

    float Distance(Vec3 point) const {
        return damage::Length(point - Vec3{std::clamp(point.x, low.x, high.x),
            std::clamp(point.y, low.y, high.y), std::clamp(point.z, low.z, high.z)});
    }
};

Vec3 InBounds(Vec3 point, const Bounds& box) {
    const Vec3 span = box.high - box.low;
    return {(point.x - box.low.x) / std::max(span.x, 0.001f),
            (point.y - box.low.y) / std::max(span.y, 0.001f),
            (point.z - box.low.z) / std::max(span.z, 0.001f)};
}

damage::GeometryPart BodyRegion(Vec3 normalized) {
    using namespace damage;
    const float side = std::fabs(normalized.y - 0.5f) * 2.0f;
    const bool left = normalized.y > 0.5f;
    if (normalized.x >= 0.88f && normalized.z < 0.46f) return FrontBumper;
    if (normalized.x <= 0.12f && normalized.z < 0.52f) return RearBumper;
    if (normalized.x > 0.63f && side > 0.67f && normalized.z < 0.76f) return left ? LeftFender : RightFender;
    if (normalized.x > 0.68f && side < 0.77f && normalized.z >= 0.44f && normalized.z < 0.78f) return Hood;
    if (normalized.x < 0.23f && side < 0.80f && normalized.z >= 0.47f && normalized.z < 0.83f) return Trunk;
    if (normalized.x >= 0.43f && normalized.x <= 0.65f && side > 0.70f && normalized.z < 0.75f)
        return left ? LeftDoor : RightDoor;
    return GeometryCount;
}

struct MeshPlacement {
    damage::Rotation rotation{1,0,0,0,1,0,0,0,1};
    Vec3 origin{};
    bool placed = false;
    bool sampled = false;

    Vec3 Point(Vec3 local) const { return placed ? damage::Transform(local, rotation) + origin : local; }
    Vec3 Direction(Vec3 local) const { return placed ? damage::Transform(local, rotation) : local; }
};

struct Stream {
    const Vertex* key;
    std::vector<Vertex> rest;
    std::vector<Vertex> current;
    ComPtr<IDirect3DVertexBuffer9> buffer;
    ComPtr<IDirect3DVertexBuffer9> original;
    std::vector<float> scratches;
};

struct Impact {
    Dent dent;
    float strength;
    bool fixed;
    Vec3 slide{};
    Vec3 outward{};
    float scratchPlane = -std::numeric_limits<float>::infinity();
    float mirrorPlane = -std::numeric_limits<float>::infinity();
    unsigned scrapeSkipJoints = 0;
    uint64_t tick = 0;
    float speedKph = 0;
    bool object = false;
    size_t part = damage::TotalParts;
    bool repairPart = false;
    bool solvedImpulse = false;
    float normalStrength = 0;
};

struct Overlay {
    std::vector<std::array<MeshGroup, 4>> groups;
    std::vector<ComPtr<IDirect3DVertexBuffer9>> buffers;
    std::vector<std::vector<Vertex>> vertices;
    std::vector<uint16_t> indices;
    ComPtr<IDirect3DIndexBuffer9> indexBuffer;
    Mesh mesh{};
    Solid solid{&mesh};
};
std::vector<std::unique_ptr<Overlay>> retiredOverlays;

struct Refinement {
    struct Work {
        damage::TessMesh mesh;
        std::vector<size_t> groups;
    };
    std::vector<Work> streams;
    std::unique_ptr<damage::Tessellator> tessellator;
    size_t next = 0;
    const MeshGroup* sourceGroups = nullptr;
    const uint16_t* sourceIndices = nullptr;
    uint32_t sourceIndexCount = 0;

    bool Advance() {
        if (next == streams.size()) return true;
        auto& work = streams[next];
        if (!tessellator) {
            tessellator = std::make_unique<damage::Tessellator>();
            tessellator->Begin(work.mesh, 0.07f, 32000);
        }
        if (tessellator->Step(work.mesh, 16)) {
            tessellator.reset();
            ++next;
        }
        return next == streams.size();
    }

    bool Ready() const { return next == streams.size(); }
};

std::deque<std::weak_ptr<Refinement>> refinementQueue;
std::unordered_map<const Mesh*, std::weak_ptr<Refinement>> refinementCache;

void AdvanceRefinement() {
    static uint32_t previous = UINT32_MAX;
    const auto frame = *reinterpret_cast<const uint32_t*>(0x982B78);
    if (frame == previous) return;
    previous = frame;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3);
    while (!refinementQueue.empty() && std::chrono::steady_clock::now() < deadline) {
        auto job = refinementQueue.front().lock();
        if (!job || job->Advance()) refinementQueue.pop_front();
    }
}

const std::array<void*, 4>& ScratchTextures() {
    static std::array<void*, 4> textures{};
    static bool attempted = false;
    static std::vector<unsigned char> storage;
    if (attempted) return textures;
    attempted = true;
    const auto resource = FindResourceW(pluginModule, MAKEINTRESOURCEW(101), RT_RCDATA);
    if (!resource) return textures;
    const auto bytes = SizeofResource(pluginModule, resource);
    const auto* source = static_cast<const unsigned char*>(LockResource(LoadResource(pluginModule, resource)));
    if (!source || !bytes) return textures;
    storage.resize(bytes + 127);
    auto* aligned = reinterpret_cast<void*>((reinterpret_cast<uintptr_t>(storage.data()) + 127) & ~uintptr_t{127});
    std::memcpy(aligned, source, bytes);
    reinterpret_cast<void (__cdecl*)(void*, int, const char*)>(0x6589A0)(aligned, bytes, "CrashingForeignCars");
    const auto hash = reinterpret_cast<uint32_t (__cdecl*)(const char*)>(0x460BF0);
    const auto lookup = reinterpret_cast<void* (__cdecl*)(uint32_t, int, int)>(0x503400);
    constexpr const char* names[]{"DAMAGE_SCRATCH1", "DAMAGE_SCRATCH2", "DAMAGE_SCRATCH3", "DAMAGE_SCRATCH4"};
    for (size_t i = 0; i < textures.size(); ++i) textures[i] = lookup(hash(names[i]), 0, 0);
    Log("scratch textures loaded=%zu\n", std::count_if(textures.begin(), textures.end(), [](void* t) { return t; }));
    return textures;
}

class DamageMesh {
public:
    DamageMesh(const Solid* solid, int lod, bool lamp = false, bool body = false) : solid_(solid), lod_(lod), lamp_(lamp), body_(body) {}

    bool Read(bool schedule = true);
    bool Apply(const Dent& dent, const damage::CrushLimits& limits, float* maxStepSquared = nullptr,
        size_t sampledHit = 0, bool divideBody = false, size_t region = damage::TotalParts);
    void MeasureParts(std::array<telemetry::PartDamage, damage::GeometryCount>& parts,
        damage::GeometryPart wholePart, size_t sampledHit) const;
    float SurfaceDistance(const Dent& dent, float width) const;
    float OuterProjection(Vec3 direction) const;
    void LimitDroop(damage::Joint& joint) const;
    void Scratch(const Impact& impact, Vec3 outward, float outer, size_t region = damage::TotalParts);
    void Repair(size_t region);
    bool IsBody() const { return body_; }
    const Overlay* Overlays();
    size_t GroupIndex(const MeshGroup* group) const;
    bool SamplePlacement(const float* part, const float* body);
    const MeshGroup* Substitute(const MeshGroup* group, const Solid*& solid) const;
    const Bounds& Box() const { return bounds_; }
    void UseRegionBounds(const std::optional<Bounds>& bounds) { regionBounds_ = bounds; }
    Bounds BodyBox() const;
    const MeshPlacement& Placement() const { return placement_; }
    int Lod() const { return lod_; }
    bool RefinedReady() const { return !refinedBuffer_ && refinement_ && refinement_->Ready(); }
    std::unique_ptr<DamageMesh> RefinedCopy();
    bool IsCurrent(const Solid* solid) const {
        return solid == solid_ && solid->mesh == mesh_ && mesh_->groups == originalGroups_;
    }

private:
    Vec3 RegionCoordinates(Vec3 original) const {
        return InBounds(original, regionBounds_ ? *regionBounds_ : bounds_);
    }
    bool Includes(Vec3 original, size_t region) const {
        return region == damage::TotalParts || BodyRegion(RegionCoordinates(original)) == region;
    }
    void RequestRefinement();
    bool InstallRefinement(const Refinement& refinement);
    static bool Upload(Stream& stream);

    const Solid* solid_;
    int lod_;
    bool lamp_;
    bool body_;
    const Mesh* mesh_ = nullptr;
    const MeshGroup* originalGroups_ = nullptr;
    Bounds bounds_;
    std::optional<Bounds> regionBounds_;
    MeshPlacement placement_;
    std::vector<MeshGroup> groups_;
    std::vector<IDirect3DVertexBuffer9*> originalBuffers_;
    std::vector<size_t> streamIndices_;
    std::vector<Stream> streams_;
    std::vector<uint16_t> refinedIndices_;
    ComPtr<IDirect3DIndexBuffer9> refinedBuffer_;
    Mesh refinedMesh_{};
    Solid refinedSolid_{&refinedMesh_};
    std::shared_ptr<Refinement> refinement_;
    std::unique_ptr<telemetry::MeshSteps> measuredSteps_;
    bool overlayDirty_ = false;
    bool hasScratches_ = false;
    std::unique_ptr<Overlay> overlay_;
};

bool DamageMesh::Read(bool schedule) {
    mesh_ = solid_->mesh;
    if (!mesh_ || !mesh_->groups || !mesh_->count || mesh_->count > 256) return false;
    originalGroups_ = mesh_->groups;
    groups_.assign(originalGroups_, originalGroups_ + mesh_->count);
    originalBuffers_.resize(groups_.size());
    streamIndices_.assign(groups_.size(), SIZE_MAX);
    for (size_t i = 0; i < groups_.size(); ++i) {
        const MeshGroup& group = groups_[i];
        originalBuffers_[i] = group.buffer;
        if (!group.shader || Field<uint32_t>(group.shader, 8) != sizeof(Vertex) || !group.buffer) continue;
        auto found = std::find_if(streams_.begin(), streams_.end(), [&](const Stream& stream) {
            return stream.rest.size() == group.vertexCount &&
                (stream.original.Get() == group.buffer || stream.key == group.source);
        });
        if (found != streams_.end()) {
            streamIndices_[i] = static_cast<size_t>(found - streams_.begin());
            continue;
        }

        if (!group.source || group.sourceBytes % sizeof(Vertex) != 0) continue;
        const size_t count = group.sourceBytes / sizeof(Vertex);
        if (!count || count > 65536 || group.vertexCount != count) continue;
        Stream stream{group.source, {}, {}, {}, ComPtr<IDirect3DVertexBuffer9>(group.buffer)};
        stream.rest.assign(group.source, group.source + count);
        if (!std::all_of(stream.rest.begin(), stream.rest.end(), [](const Vertex& vertex) {
            return Finite(vertex.position) && Finite(vertex.normal);
        })) continue;
        for (const Vertex& vertex : stream.rest) bounds_.Add(vertex.position);
        stream.current = stream.rest;
        streamIndices_[i] = streams_.size();
        streams_.push_back(std::move(stream));
    }
    if (streams_.empty()) return false;
    if (schedule && lod_ == CloseLod) RequestRefinement();
    for (auto& stream : streams_) stream.scratches.resize(stream.current.size());
    return true;
}

float DamageMesh::SurfaceDistance(const Dent& dent, float width) const {
    float nearest = std::numeric_limits<float>::infinity();
    for (const Stream& stream : streams_) {
        for (const Vertex& vertex : stream.current) {
            const Vec3 offset = placement_.Point(vertex.position) - dent.point;
            const float along = damage::Dot(offset, dent.direction);
            const Vec3 across = offset - dent.direction * along;
            if (along < nearest && damage::Dot(across, across) < width * width) nearest = along;
        }
    }
    return nearest;
}

bool DamageMesh::SamplePlacement(const float* part, const float* body) {
    if (placement_.sampled || !part || !body) return false;
    const auto inverse = damage::Transpose(damage::Basis(body));
    const auto rotation = damage::Compose(damage::Basis(part), inverse);
    const Vec3 origin = damage::Transform({part[12]-body[12],part[13]-body[13],part[14]-body[14]}, inverse);
    if (!Finite(origin) || damage::Length(origin) > 10.0f ||
        !std::all_of(rotation.begin(), rotation.end(), [](float value) { return std::isfinite(value); })) return false;
    placement_.sampled = true;
    placement_.rotation = rotation;
    placement_.origin = origin;
    placement_.placed = damage::Length(origin) > 0.0001f ||
        std::fabs(rotation[0] - 1.0f) + std::fabs(rotation[4] - 1.0f) + std::fabs(rotation[8] - 1.0f) > 0.0001f;
    return true;
}

Bounds DamageMesh::BodyBox() const {
    if (!placement_.placed) return bounds_;
    Bounds out;
    for (unsigned corner = 0; corner < 8; ++corner) {
        out.Add(placement_.Point({corner & 1 ? bounds_.low.x : bounds_.high.x,
            corner & 2 ? bounds_.low.y : bounds_.high.y, corner & 4 ? bounds_.low.z : bounds_.high.z}));
    }
    return out;
}

void DamageMesh::RequestRefinement() {
    if (!mesh_->indices || !mesh_->indexBuffer || !mesh_->indexCount ||
        mesh_->indexCount > (1u << 22) ||
        std::find(streamIndices_.begin(), streamIndices_.end(), SIZE_MAX) != streamIndices_.end()) return;
    if (const auto found = refinementCache.find(mesh_); found != refinementCache.end()) {
        auto shared = found->second.lock();
        if (shared && shared->sourceGroups == mesh_->groups && shared->sourceIndices == mesh_->indices &&
            shared->sourceIndexCount == mesh_->indexCount) {
            refinement_ = std::move(shared);
            return;
        }
    }

    auto job = std::make_shared<Refinement>();
    job->sourceGroups = mesh_->groups;
    job->sourceIndices = mesh_->indices;
    job->sourceIndexCount = mesh_->indexCount;
    job->streams.resize(streams_.size());
    for (size_t s = 0; s < streams_.size(); ++s) {
        const Stream& stream = streams_[s];
        if (stream.rest.size() > 32000) return;
        auto& work = job->streams[s];
        work.mesh.verts.resize(stream.rest.size());
        std::memcpy(work.mesh.verts.data(), stream.rest.data(), stream.rest.size() * sizeof(Vertex));
        for (size_t i = 0; i < groups_.size(); ++i) {
            if (streamIndices_[i] != s) continue;
            const MeshGroup& group = groups_[i];
            if (group.firstIndex > mesh_->indexCount ||
                group.triangles > (mesh_->indexCount - group.firstIndex) / 3) return;
            const uint16_t* first = mesh_->indices + group.firstIndex;
            const uint16_t* end = first + group.triangles * 3;
            if (std::any_of(first, end, [&](uint16_t index) { return index >= stream.rest.size(); })) return;
            work.mesh.strips.emplace_back(first, end);
            work.groups.push_back(i);
        }
    }
    refinement_ = std::move(job);
    refinementQueue.emplace_back(refinement_);
    if (refinementCache.size() > 256)
        std::erase_if(refinementCache, [](const auto& item) { return item.second.expired(); });
    refinementCache[mesh_] = refinement_;
}

std::unique_ptr<DamageMesh> DamageMesh::RefinedCopy() {
    if (!RefinedReady()) return nullptr;
    auto refined = std::make_unique<DamageMesh>(solid_, lod_, lamp_, body_);
    if (!refined->Read(false) || !refined->InstallRefinement(*refinement_)) {
        refinement_.reset();
        return nullptr;
    }
    refined->refinement_ = refinement_;
    refined->placement_ = placement_;
    refined->regionBounds_ = regionBounds_;
    if (measuredSteps_) refined->measuredSteps_ = std::make_unique<telemetry::MeshSteps>(*measuredSteps_);
    return refined;
}

bool DamageMesh::InstallRefinement(const Refinement& refinement) {
    if (refinement.streams.size() != streams_.size()) return false;
    std::vector<uint16_t> indices;
    for (size_t s = 0; s < refinement.streams.size(); ++s) {
        const auto& work = refinement.streams[s];
        const auto& tess = work.mesh;
        if (tess.verts.size() > 32000 || tess.strips.size() != work.groups.size()) return false;
        auto& stream = streams_[s];
        stream.rest.resize(tess.verts.size());
        std::memcpy(stream.rest.data(), tess.verts.data(), stream.rest.size() * sizeof(Vertex));
        stream.current = stream.rest;
        stream.scratches.assign(stream.rest.size(), 0);
        for (size_t i = 0; i < work.groups.size(); ++i) {
            const size_t groupIndex = work.groups[i];
            if (groupIndex >= groups_.size() || streamIndices_[groupIndex] != s) return false;
            MeshGroup& group = groups_[groupIndex];
            const auto& strip = tess.strips[i];
            group.firstIndex = static_cast<uint32_t>(indices.size());
            group.triangles = static_cast<uint32_t>(strip.size() / 3);
            group.indexCount = static_cast<uint32_t>(strip.size());
            group.vertexContribution = group.vertexCount = static_cast<uint32_t>(stream.rest.size());
            group.sourceBytes = static_cast<uint32_t>(stream.rest.size() * sizeof(Vertex));
            indices.insert(indices.end(), strip.begin(), strip.end());
        }
    }
    if (indices.empty()) return false;
    const auto bytes = static_cast<UINT>(indices.size() * sizeof(uint16_t));
    ComPtr<IDirect3DDevice9> device;
    if (FAILED(mesh_->indexBuffer->GetDevice(device.GetAddressOf())) ||
        FAILED(device->CreateIndexBuffer(bytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, refinedBuffer_.GetAddressOf(), nullptr)))
        return false;
    void* mapped = nullptr;
    if (FAILED(refinedBuffer_->Lock(0, bytes, &mapped, 0))) return false;
    std::memcpy(mapped, indices.data(), bytes);
    if (FAILED(refinedBuffer_->Unlock())) return false;
    refinedIndices_.swap(indices);
    refinedMesh_ = *mesh_;
    refinedMesh_.groups = groups_.data();
    refinedMesh_.indices = refinedIndices_.data();
    refinedMesh_.indexBuffer = refinedBuffer_.Get();
    refinedMesh_.indexCount = static_cast<uint32_t>(refinedIndices_.size());
    return true;
}
bool DamageMesh::Upload(Stream& stream) {
    const auto bytes = static_cast<UINT>(stream.current.size() * sizeof(Vertex));
    if (!stream.buffer) {
        D3DVERTEXBUFFER_DESC desc{};
        ComPtr<IDirect3DDevice9> device;
        if (FAILED(stream.original->GetDesc(&desc)) || FAILED(stream.original->GetDevice(device.GetAddressOf()))) {
            return false;
        }
        if (FAILED(device->CreateVertexBuffer(bytes, 0, desc.FVF, desc.Pool, stream.buffer.GetAddressOf(), nullptr))) {
            return false;
        }
    }
    void* mapped = nullptr;
    if (FAILED(stream.buffer->Lock(0, bytes, &mapped, 0))) return false;
    std::memcpy(mapped, stream.current.data(), bytes);
    return SUCCEEDED(stream.buffer->Unlock());
}

damage::DentSettings dentSettings;

bool DamageMesh::Apply(const Dent& dent, const damage::CrushLimits& limits, float* maxStepSquared,
    size_t sampledHit, bool divideBody, size_t region) {
    bool changed = false;
    telemetry::MeshSteps* steps = nullptr;
    if (sampledHit) {
        if (!measuredSteps_) measuredSteps_ = std::make_unique<telemetry::MeshSteps>();
        steps = measuredSteps_.get();
        *steps = {.hit = sampledHit};
    }
    for (size_t s = 0; s < streams_.size(); ++s) {
        Stream& stream = streams_[s];
        auto next = stream.current;
        const auto place = [this](std::vector<Vertex>& vertices) {
            for (auto& vertex : vertices) {
                vertex.position = placement_.Point(vertex.position);
                vertex.normal = placement_.Direction(vertex.normal);
            }
        };
        std::vector<Vertex> mountedRest;
        if (placement_.placed) {
            mountedRest = stream.rest;
            place(mountedRest);
            place(next);
        }
        const auto& rest = placement_.placed ? mountedRest : stream.rest;
        if (!damage::ApplyDent(dent, dentSettings, limits, static_cast<int>(next.size()),
            reinterpret_cast<const uint8_t*>(&rest.front().position), sizeof(Vertex),
            reinterpret_cast<uint8_t*>(&next.front().position), sizeof(Vertex),
            reinterpret_cast<uint8_t*>(&next.front().normal), sizeof(Vertex))) continue;
        if (placement_.placed) {
            const auto inverse = damage::Transpose(placement_.rotation);
            for (auto& vertex : next) {
                vertex.position = damage::Transform(vertex.position - placement_.origin, inverse);
                vertex.normal = damage::Transform(vertex.normal, inverse);
            }
        }
        if (region != damage::TotalParts) {
            for (size_t i = 0; i < next.size(); ++i)
                if (!Includes(stream.rest[i].position, region)) next[i] = stream.current[i];
        }
        stream.current.swap(next);
        if (!Upload(stream)) {
            stream.current.swap(next);
            Log("vertex buffer upload failed\n");
            continue;
        }
        if (maxStepSquared) {
            for (size_t i = 0; i < next.size(); ++i) {
                const Vec3 step = stream.current[i].position - next[i].position;
                const float squared = damage::Dot(step, step);
                *maxStepSquared = std::max(*maxStepSquared, squared);
                if (!steps) continue;
                steps->maximumSquared = std::max(steps->maximumSquared, squared);
                constexpr float threshold = telemetry::MovementThresholdMm / 1000.0f;
                if (divideBody && squared >= threshold * threshold) {
                    const auto part = BodyRegion(RegionCoordinates(stream.rest[i].position));
                    if (part < damage::GeometryCount) steps->byRegion[part] = std::max(steps->byRegion[part], squared);
                }
            }
        }
        changed = true;
        for (size_t i = 0; i < groups_.size(); ++i) {
            if (streamIndices_[i] != s) continue;
            groups_[i].source = stream.current.data();
            groups_[i].buffer = stream.buffer.Get();
        }
    }
    overlayDirty_ = overlayDirty_ || (hasScratches_ && changed);
    return changed;
}

void DamageMesh::MeasureParts(std::array<telemetry::PartDamage, damage::GeometryCount>& parts,
    damage::GeometryPart wholePart, size_t sampledHit) const {
    using namespace damage;
    const bool divideBody = wholePart == GeometryCount;
    if (!divideBody) parts[wholePart] = {};
    for (const auto& stream : streams_) {
        for (size_t i = 0; i < stream.rest.size(); ++i) {
            const Vec3 position = RegionCoordinates(stream.rest[i].position);
            const auto index = divideBody ? BodyRegion(position) : wholePart;
            if (index == GeometryCount) continue;
            auto& part = parts[index];
            part.estimated = divideBody;
            ++part.points;
            const float displacement = damage::Length(stream.current[i].position - stream.rest[i].position) * 1000.0f;
            part.maximumMm = std::max(part.maximumMm, displacement);
            if (displacement >= telemetry::MovementThresholdMm) {
                ++part.moved;
                part.movedSumMm += displacement;
            }
            const bool side = index == LeftDoor || index == RightDoor || index == LeftFender || index == RightFender;
            const float u = side ? 1.0f - position.x : 1.0f - position.y;
            const float v = side ? 1.0f - position.z : 1.0f - position.x;
            const size_t x = std::min(static_cast<size_t>(std::clamp(u, 0.0f, 1.0f) * telemetry::HeatColumns), telemetry::HeatColumns - 1);
            const size_t y = std::min(static_cast<size_t>(std::clamp(v, 0.0f, 1.0f) * telemetry::HeatRows), telemetry::HeatRows - 1);
            auto& cell = part.heat[y * telemetry::HeatColumns + x];
            cell = std::max(cell, static_cast<uint16_t>(1.0f + std::min(displacement * 10.0f, 65534.0f)));
        }
    }
    if (!measuredSteps_ || measuredSteps_->hit != sampledHit) return;
    if (divideBody) {
        for (size_t i = 0; i < parts.size(); ++i)
            parts[i].lastMm = std::max(parts[i].lastMm, 1000.0f * std::sqrt(measuredSteps_->byRegion[i]));
    } else {
        parts[wholePart].lastMm = 1000.0f * std::sqrt(measuredSteps_->maximumSquared);
    }
}

float DamageMesh::OuterProjection(Vec3 outward) const {
    float extent = -std::numeric_limits<float>::infinity();
    for (const auto& stream : streams_)
        for (const auto& vertex : stream.current)
            extent = std::max(extent, damage::Dot(placement_.Point(vertex.position), outward));
    return extent;
}

void DamageMesh::LimitDroop(damage::Joint& joint) const {
    for (float angle = 0; angle < joint.maxAngle; angle += 0.02f) {
        const auto rotation = damage::Rotate(joint.axis, angle);
        for (const auto& stream : streams_) {
            for (size_t i = 0; i < stream.current.size(); i += 3) {
                const Vec3 point = placement_.Point(stream.current[i].position);
                if ((joint.hinge + damage::Transform(point - joint.hinge, rotation)).z < 0.03f) {
                    joint.maxAngle = angle;
                    return;
                }
            }
        }
    }
}

void DamageMesh::Scratch(const Impact& impact, Vec3 outward, float outer, size_t region) {
    if (lamp_) return;
    const float amount = std::clamp((impact.strength - 0.5f) * 0.4f, 0.0f, 1.0f);
    if (amount <= 0) return;
    const float radius = 0.45f + 0.015f * impact.strength;
    for (auto& stream : streams_) {
        for (size_t i = 0; i < stream.current.size(); ++i) {
            if (!Includes(stream.rest[i].position, region)) continue;
            float& old = stream.scratches[i];
            if (old >= 1.0f) continue;
            const Vec3 position = placement_.Point(stream.current[i].position);
            Vec3 relative = position - impact.dent.point;
            relative.z *= 0.5f;
            float wear = 0;
            if (impact.dent.depth > 0) {
                const float strength = std::max(0.0f, 1.0f - damage::Length(relative) / radius);
                wear = amount * strength * strength;
            }
            const float gap = outer - damage::Dot(position, outward);
            if (std::isfinite(gap) && gap < 0.08f) wear += amount * (1.0f - gap / 0.08f);
            if (wear <= 0) continue;
            old = std::min(1.0f, old + wear);
            overlayDirty_ = hasScratches_ = true;
        }
    }
}

void DamageMesh::Repair(size_t region) {
    measuredSteps_.reset();
    for (auto& stream : streams_) {
        auto repaired = stream.current;
        for (size_t i = 0; i < stream.rest.size(); ++i) {
            if (!Includes(stream.rest[i].position, region)) continue;
            repaired[i] = stream.rest[i];
            stream.scratches[i] = 0;
        }
        if (!stream.buffer) continue;
        stream.current.swap(repaired);
        if (!Upload(stream)) stream.current.swap(repaired);
    }
    overlayDirty_ = true;
}

size_t DamageMesh::GroupIndex(const MeshGroup* group) const {
    const uintptr_t base = reinterpret_cast<uintptr_t>(originalGroups_);
    const uintptr_t address = reinterpret_cast<uintptr_t>(group);
    if (address < base) return SIZE_MAX;
    const uintptr_t offset = address - base;
    if (offset % sizeof(MeshGroup) != 0 || offset / sizeof(MeshGroup) >= groups_.size()) return SIZE_MAX;
    return offset / sizeof(MeshGroup);
}

const Overlay* DamageMesh::Overlays() {
    if (!overlayDirty_ || !mesh_->indices || !mesh_->indexBuffer) return overlay_.get();
    overlayDirty_ = false;
    const auto& textures = ScratchTextures();
    if (std::none_of(textures.begin(), textures.end(), [](void* t) { return t; })) return nullptr;
    auto overlay = std::make_unique<Overlay>();
    overlay->groups.resize(groups_.size());
    overlay->buffers.resize(streams_.size());
    overlay->vertices.resize(streams_.size());
    std::vector<bool> used(streams_.size());
    const auto* native = refinedBuffer_ ? &refinedMesh_ : mesh_;
    for (size_t i = 0; i < groups_.size(); ++i) {
        const auto streamIndex = streamIndices_[i];
        if (streamIndex == SIZE_MAX) continue;
        const auto& wear = streams_[streamIndex].scratches;
        const auto& base = groups_[i];
        if (base.firstIndex > native->indexCount || base.triangles > (native->indexCount - base.firstIndex) / 3) continue;
        std::array<std::vector<uint16_t>, 4> lists;
        const auto* index = native->indices + base.firstIndex;
        for (uint32_t triangle = 0; triangle < base.triangles; ++triangle, index += 3) {
            if (index[0] >= wear.size() || index[1] >= wear.size() || index[2] >= wear.size()) continue;
            const float a = wear[index[0]], b = wear[index[1]], c = wear[index[2]];
            if (a <= 0 || b <= 0 || c <= 0) continue;
            const int level = std::clamp(static_cast<int>((a + b + c) * (4.0f / 3.0f) - 0.001f), 0, 3);
            if (textures[level]) lists[level].insert(lists[level].end(), index, index + 3);
        }
        for (size_t k = 0; k < lists.size(); ++k) {
            if (lists[k].empty()) continue;
            auto& group = overlay->groups[i][k];
            group = base;
            group.firstIndex = static_cast<uint32_t>(overlay->indices.size());
            group.indexCount = static_cast<uint32_t>(lists[k].size());
            group.triangles = group.indexCount / 3;
            overlay->indices.insert(overlay->indices.end(), lists[k].begin(), lists[k].end());
            used[streamIndex] = true;
        }
    }
    if (overlay->indices.empty()) {
        if (overlay_) retiredOverlays.push_back(std::move(overlay_));
        return nullptr;
    }
    ComPtr<IDirect3DDevice9> device;
    if (FAILED(mesh_->indexBuffer->GetDevice(device.GetAddressOf()))) return overlay_.get();
    const auto bytes = static_cast<UINT>(overlay->indices.size() * sizeof(uint16_t));
    if (FAILED(device->CreateIndexBuffer(bytes, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED,
        overlay->indexBuffer.GetAddressOf(), nullptr))) return overlay_.get();
    void* buffer = nullptr;
    if (FAILED(overlay->indexBuffer->Lock(0, bytes, &buffer, 0))) return overlay_.get();
    std::memcpy(buffer, overlay->indices.data(), bytes);
    if (FAILED(overlay->indexBuffer->Unlock())) return overlay_.get();
    for (size_t s = 0; s < streams_.size(); ++s) {
        if (!used[s]) continue;
        const auto& stream = streams_[s];
        auto& vertices = overlay->vertices[s];
        vertices = stream.current;
        for (size_t i = 0; i < vertices.size(); ++i) {
            Vertex& v = vertices[i];
            const auto& rest = stream.rest[i];
            const Vec3 p = placement_.Point(rest.position), n = placement_.Direction(rest.normal);
            v.position = v.position + v.normal * 0.003f;
            const Vec3 abs{std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
            v.uv[0] = 0.5f + (abs.x >= abs.y && abs.x >= abs.z ? p.y : p.x) * 0.5f;
            v.uv[1] = 0.5f - (abs.z > abs.x && abs.z > abs.y ? p.y : p.z) * 0.5f;
        }
        const auto vertexBytes = static_cast<UINT>(vertices.size() * sizeof(Vertex));
        if (FAILED(device->CreateVertexBuffer(vertexBytes, 0, 0, D3DPOOL_MANAGED,
            overlay->buffers[s].GetAddressOf(), nullptr))) return overlay_.get();
        if (FAILED(overlay->buffers[s]->Lock(0, vertexBytes, &buffer, 0))) return overlay_.get();
        std::memcpy(buffer, vertices.data(), vertexBytes);
        if (FAILED(overlay->buffers[s]->Unlock())) return overlay_.get();
    }
    for (size_t i = 0; i < overlay->groups.size(); ++i) {
        for (auto& group : overlay->groups[i]) {
            if (!group.triangles) continue;
            const auto s = streamIndices_[i];
            group.buffer = overlay->buffers[s].Get();
            group.source = overlay->vertices[s].data();
        }
    }
    overlay->mesh = *native;
    overlay->mesh.indices = overlay->indices.data();
    overlay->mesh.indexBuffer = overlay->indexBuffer.Get();
    overlay->mesh.indexCount = static_cast<uint32_t>(overlay->indices.size());
    if (overlay_) retiredOverlays.push_back(std::move(overlay_));
    overlay_ = std::move(overlay);
    return overlay_.get();
}

const MeshGroup* DamageMesh::Substitute(const MeshGroup* group, const Solid*& solid) const {
    if (solid != solid_ || !IsCurrent(solid)) return group;
    const size_t i = GroupIndex(group);
    if (i == SIZE_MAX) return group;
    const size_t streamIndex = streamIndices_[i];
    if (streamIndex == SIZE_MAX) return group;
    const Stream& stream = streams_[streamIndex];
    if (!stream.buffer || group->buffer != originalBuffers_[i]) return group;
    const auto& replacement = groups_[i];
    if (replacement.buffer != stream.buffer.Get()) return group;
    if (refinedBuffer_) solid = &refinedSolid_;
    return &replacement;
}

struct PendingCar {
    uint32_t worldId = 0;
    mw::HSIMABLE__* sim = nullptr;
    std::deque<Impact> impacts;
    struct Measurements {
        std::array<Vec3, 4> wheels{};
        unsigned wheelMask = 0;
        float frontRadius = 0;
        damage::CrushLimits limits;
    } measurements;
};

std::mutex impactsMutex;
std::unordered_map<const void*, PendingCar> pendingCars;
uint32_t restartVersion = 0;

struct DetachedPart {
    void* model = nullptr;
    MeshPlacement mounting;
    Vec3 position{};
    Vec3 center{};
    Vec3 half{};
    Vec3 velocity{};
    Vec3 angular{};
    damage::Rotation rotation{};
    std::array<uint32_t, 73 * 3> textures{};
    float drag = 0.025f;
    float age = 0;
    float still = 0;
    bool asleep = false;
    bool leftCar = false;
};

struct MountedPlate {
    std::unique_ptr<DamageMesh> mesh;
    size_t parent = SIZE_MAX;
};

struct CarDamageState {
    uint32_t worldId = 0;
    unsigned reportedPasses = 0;
    std::vector<Impact> history;
    std::deque<Impact> frameImpacts;
    PendingCar::Measurements measurements;
    std::array<float, 4> wheelDamage{};
    uint32_t brokenLamps = 0;
    uint32_t appliedLamps = 0;
    unsigned crackedGlass = 0;
    unsigned reportedLooseParts = 0;
    mw::HSIMABLE__* sim = nullptr;
    Vec3 lastVelocity{};
    Vec3 lastLocalVelocity{};
    damage::Matrix lastBody{};
    float lastTime = 0;
    float flutter = 0;
    bool velocityKnown = false;
    std::array<damage::Joint, std::size(HangingParts)> joints{};
    std::array<float, std::size(HangingParts)> doorCooldown{};
    std::array<DetachedPart, std::size(HangingParts)> debris{};
    std::unordered_map<const Solid*, size_t> jointForSolid;
    std::unordered_map<const Solid*, std::unique_ptr<DamageMesh>> parts;
    std::vector<MountedPlate> plates;
    std::unique_ptr<telemetry::CollisionStats> collisionStats;
};

struct DamageRecord {
    std::optional<std::vector<Impact>> history;
    size_t historyLength = 0;
    std::array<float, 4> wheels{};
    uint32_t lamps = 0;
    unsigned glass = 0;
    std::array<damage::Joint, std::size(HangingParts)> joints{};
    std::array<float, std::size(HangingParts)> doorCooldown{};
    float flutter = 0;
};

enum TestControl : size_t {
    Save, Restore, Freeze, Hit, Compare, Fix, Previous, Next,
    Front, FrontLeft, Left, RearLeft, Rear, RearRight, Right, FrontRight, NumHit, Weaker, Stronger, TestControlCount
};

struct Hotkey {
    const wchar_t* name;
    int key;
};

std::array<Hotkey, TestControlCount> hotkeys{{
    {L"SaveSnapshot", '5'}, {L"RestoreSnapshot", '6'}, {L"FreezeDamage", '7'}, {L"SimulateImpact", '8'},
    {L"ToggleAppearance", '9'}, {L"RepairCar", '0'}, {L"PreviousPreset", VK_OEM_MINUS}, {L"NextPreset", VK_OEM_PLUS},
    {L"Front", VK_NUMPAD8}, {L"FrontLeft", VK_NUMPAD7}, {L"Left", VK_NUMPAD4}, {L"RearLeft", VK_NUMPAD1},
    {L"Rear", VK_NUMPAD2}, {L"RearRight", VK_NUMPAD3}, {L"Right", VK_NUMPAD6}, {L"FrontRight", VK_NUMPAD9},
    {L"NumpadSimulate", VK_NUMPAD5}, {L"DecreaseStrength", VK_SUBTRACT}, {L"IncreaseStrength", VK_ADD}
}};

void LoadHotkeys(const wchar_t* path) {
    std::array<bool, 256> used{};
    for (auto& binding : hotkeys) {
        wchar_t value[32]{};
        if (GetPrivateProfileStringW(L"Hotkeys", binding.name, nullptr, value, std::size(value), path)) {
            wchar_t* end = nullptr;
            const auto key = std::wcstol(value, &end, 0);
            if (end != value && *end == L'\0' && key >= 0 && key <= 0xFE && !(key >= VK_F1 && key <= VK_F12))
                binding.key = static_cast<int>(key);
            else Log("invalid hotkey %ls\n", binding.name);
        }
        if (!binding.key) continue;
        if (used[binding.key]) {
            Log("duplicate hotkey %ls disabled\n", binding.name);
            binding.key = 0;
        } else used[binding.key] = true;
    }
}

damage::SimulatorSettings impactSettings;
float configuredImpactDepth = damage::DefaultImpactDepth;

float LoadDamageLimit(const wchar_t* path, const wchar_t* name, float fallback, float maximum) {
    wchar_t value[64];
    const DWORD count = GetPrivateProfileStringW(L"Damage", name, nullptr, value, std::size(value), path);
    if (!count) return fallback;
    wchar_t* end = nullptr;
    const double millimetres = std::wcstod(value, &end);
    if (count == std::size(value) - 1 || end == value || *end || !std::isfinite(millimetres) || millimetres <= 0) {
        Log("invalid damage limit %ls\n", name);
        return fallback;
    }
    const float metres = static_cast<float>(std::min(millimetres / 1000.0, static_cast<double>(maximum)));
    return metres > 0 ? metres : fallback;
}

void LoadDamageLimits(const wchar_t* path) {
    configuredImpactDepth = LoadDamageLimit(path, L"MaxImpactDepthMm", damage::DefaultImpactDepth, damage::MaxImpactDepth);
    impactSettings.maxDepth = configuredImpactDepth;
    dentSettings.maxOffset = LoadDamageLimit(path, L"MaxVertexDisplacementMm", damage::DefaultVertexDisplacement,
        damage::MaxVertexDisplacement);
}

float UncappedDepthForStrength(float strength, const damage::SimulatorSettings& settings) {
    return (strength - settings.threshold) * settings.depthPerStrength;
}

struct PlayerControls {
    uint32_t worldId = 0;
    const void* renderInfo = nullptr;
    std::array<bool, TestControlCount> keysDown{};
    bool showStock = false;
    damage::SimulatorControls simulator;
    std::unique_ptr<telemetry::ControlStats> panelStats;
    std::optional<DamageRecord> snapshot;
    std::optional<DamageRecord> undo;
    uint64_t nextRepeat = 0;
    unsigned remainingRepeats = 0;
} controls;

std::unordered_map<const void*, std::unique_ptr<CarDamageState>> cars;
std::unordered_map<const void*, std::pair<CarDamageState*, size_t>> debrisOwners;
std::vector<std::unique_ptr<CarDamageState>> retiredCars;
std::vector<std::unique_ptr<DamageMesh>> retiredParts;
uint32_t renderRestartVersion = 0;

struct RenderPass {
    CarDamageState* car;
    const float* body;
    int reflection;
    int lod;
    bool detachedPart = false;
    bool showStock = false;
    size_t plateDraws = 0;
    DamageMesh* plateMesh = nullptr;
    const void* renderInfo = nullptr;
};
thread_local RenderPass submittingPass{};
void RemoveDebris(DetachedPart& debris);

void RetireCar(const void* car) {
    const auto found = cars.find(car);
    if (found == cars.end()) return;
    for (auto& debris : found->second->debris) RemoveDebris(debris);
    retiredCars.push_back(std::move(found->second));
    cars.erase(found);
}

Vec3 ToArtLocal(const mw::UMath::Vector3& vector, const mw::UMath::Vector3& right,
    const mw::UMath::Vector3& up, const mw::UMath::Vector3& forward) {
    const Vec3 v{vector.x, vector.y, vector.z};
    return {damage::Dot(v, {forward.x, forward.y, forward.z}),
        -damage::Dot(v, {right.x, right.y, right.z}), damage::Dot(v, {up.x, up.y, up.z})};
}

float SpeedKph(const mw::UMath::Vector3& velocity) {
    const Vec3 vector{velocity.x, velocity.y, velocity.z};
    return Finite(vector) ? damage::Length(vector) * 3.6f : 0.0f;
}

void* FindCarRenderInfo(uint32_t worldId) {
    if (!worldId) return nullptr;
    const auto find = reinterpret_cast<void* (__cdecl*)(uint32_t)>(FindRenderConnection);
    const auto* connection = find(worldId);
    return connection ? Field<void*>(connection, 0x44) : nullptr;
}

mw::ISimable* FindSimable(mw::HSIMABLE__* handle) {
    if (!handle) return nullptr;
    return reinterpret_cast<mw::ISimable* (__cdecl*)(mw::HSIMABLE__*)>(0x41AD40)(handle);
}

PendingCar::Measurements MeasureVehicle(mw::PVehicle* vehicle) {
    PendingCar::Measurements measured;
    auto* suspension = vehicle->mSuspension;
    if (!suspension || suspension->GetNumWheels() < 4) return measured;
    std::array<float, 4> radii{};
    for (unsigned i = 0; i < 4; ++i) {
        const auto& center = suspension->GetWheelLocalPos(i);
        // Static suspension mounts use forward, right and up. The damage mesh uses left-positive Y.
        const Vec3 local{center.x, -center.y, center.z};
        const float radius = suspension->GetWheelRadius(i);
        if (!Finite(local) || !std::isfinite(radius) || radius <= 0 || radius > 1) continue;
        measured.wheels[i] = local;
        measured.wheelMask |= 1u << i;
        radii[i] = radius;
    }
    if (measured.wheelMask == 0xF) {
        const float frontAxle = (measured.wheels[0].x + measured.wheels[1].x) * 0.5f;
        const float rearAxle = (measured.wheels[2].x + measured.wheels[3].x) * 0.5f;
        if (frontAxle > rearAxle) {
            measured.frontRadius = (radii[0] + radii[1]) * 0.5f;
            measured.limits.enabled = true;
            measured.limits.frontX = frontAxle + measured.frontRadius;
            measured.limits.rearX = rearAxle - measured.frontRadius;
        }
    }
    return measured;
}

struct CollisionInput {
    mw::UMath::Vector3 direction;
    float strength;
    bool solved;
};

CollisionInput ReadCollisionInput(const CollisionInfo& collision, bool first, Vec3 velocityChange) {
    const auto& normal = collision.normal;
    const Vec3 inward = Vec3{normal.x, normal.y, normal.z} * (first ? 1.0f : -1.0f);
    const float strength = damage::Length(velocityChange);
    // The solver applies impulse times inverse collision mass. Its full change in speed keeps the
    // plugin's existing strength units, while the vector supplies both normal and friction directions.
    if (std::isfinite(strength) && strength > 0 && damage::Dot(velocityChange, inward) > 0) {
        const Vec3 direction = velocityChange * (1.0f / strength);
        return {{direction.x, direction.y, direction.z}, strength, true};
    }
    return {{inward.x, inward.y, inward.z}, first ? collision.impulseA : collision.impulseB, false};
}

void CaptureImpactFor(mw::HSIMABLE__* handle, const CollisionInfo& collision, bool first, Vec3 velocityChange) {
    const auto input = ReadCollisionInput(collision, first, velocityChange);
    const float impulse = input.strength;
    if (!handle || !std::isfinite(impulse) || impulse <= 0.5f) return;
    auto* sim = FindSimable(handle);
    if (!sim || !sim->_mCOMObject) return;
    auto* vehicle = sim->_mCOMObject->_mInterfaces.Find<mw::IVehicle>();
    if (!vehicle) return;
    const auto driver = vehicle->GetDriverClass();
    if (driver != mw::DriverClass::Human && driver != mw::DriverClass::Racer) return;

    auto* body = sim->GetRigidBody();
    const auto worldId = sim->GetWorldID();
    const auto* car = FindCarRenderInfo(worldId);
    if (!body || !car) return;
    mw::UMath::Vector3 right{}, up{}, forward{};
    body->GetRightVector(right);
    body->GetUpVector(up);
    body->GetForwardVector(forward);
    const auto& origin = sim->GetPosition();
    const mw::UMath::Vector3 relative{collision.position.x - origin.x,
        collision.position.y - origin.y, collision.position.z - origin.z};
    const Vec3 point = ToArtLocal(relative, right, up, forward);
    const Vec3 direction = damage::Normalize(ToArtLocal(input.direction, right, up, forward));
    if (!Finite(point) || !Finite(direction) || damage::Dot(direction, direction) < 0.5f) return;

    const auto velocity = body->GetLinearVelocity();
    const Vec3 slide = damage::Normalize(ToArtLocal(velocity, right, up, forward));
    Impact hit{{point, direction, 0}, impulse, false, slide};
    hit.solvedImpulse = input.solved;
    hit.normalStrength = first ? collision.impulseA : collision.impulseB;
    if (driver == mw::DriverClass::Human && TelemetryEnabled()) {
        hit.tick = GetTickCount64();
        hit.speedKph = SpeedKph(velocity);
        hit.object = collision.type == CollisionType::Object;
    }
    const auto measured = MeasureVehicle(static_cast<mw::PVehicle*>(vehicle));
    const std::scoped_lock lock(impactsMutex);
    auto& pending = pendingCars[car];
    if (pending.worldId != worldId) pending = {worldId};
    pending.sim = handle;
    if (measured.wheelMask && !pending.measurements.limits.enabled) pending.measurements = measured;
    pending.impacts.push_back(hit);
}

void CaptureImpact(const CollisionInfo& collision, const std::array<Vec3, 2>& velocityChanges) {
    if (collision.type != CollisionType::Object && collision.type != CollisionType::World) return;
    CaptureImpactFor(collision.objA, collision, true, velocityChanges[0]);
    if (collision.type == CollisionType::Object) CaptureImpactFor(collision.objB, collision, false, velocityChanges[1]);
}

struct PlayerAction {
    damage::PanelCommand command;
    int key = 0;
};

telemetry::ControlStats& PanelStats() {
    if (!controls.panelStats) controls.panelStats = std::make_unique<telemetry::ControlStats>();
    return *controls.panelStats;
}

void RecordOperation(int key, const wchar_t* message) {
    if (!TelemetryEnabled()) return;
    auto& records = PanelStats().operations;
    std::move_backward(records.begin(), records.end() - 1, records.end());
    auto& record = records.front();
    record.tick = GetTickCount64();
    SYSTEMTIME local{};
    GetLocalTime(&local);
    wchar_t control[20] = L"面板";
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) swprintf_s(control, L"Num %d", key - VK_NUMPAD0);
    else if (key == VK_ADD || key == VK_SUBTRACT) swprintf_s(control, L"Num %lc", key == VK_ADD ? L'+' : L'-');
    else if (key == VK_OEM_PLUS || key == VK_OEM_MINUS) swprintf_s(control, L"%lc", key == VK_OEM_PLUS ? L'=' : L'-');
    else if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z')) swprintf_s(control, L"%lc", key);
    else if (key) swprintf_s(control, L"0x%02X", key);
    swprintf_s(record.text.data(), record.text.size(), L"%02u:%02u:%02u  [%ls] %ls",
        local.wHour, local.wMinute, local.wSecond, control, message);
}

size_t ReadPlayerActions(uint32_t worldId, std::array<PlayerAction, 40>& actions) {
    if (controls.worldId != worldId) return 0;
    using namespace damage;
    const bool focused = damage::GameHasFocus();
    const bool report = TelemetryEnabled();
    const auto select = [report](int key, ImpactLocation location) {
        controls.simulator.location = location;
        if (!report) return;
        wchar_t message[48];
        swprintf_s(message, L"选择%ls", telemetry::DescribeHitLocation(location));
        RecordOperation(key, message);
    };
    constexpr PanelAction mainActions[]{SaveDamage, RestoreDamage, FreezeDamage, TestHit, CompareView, RepairDamage};
    size_t count = 0;
    for (size_t i = 0; i < hotkeys.size(); ++i) {
        const auto key = hotkeys[i].key;
        const bool down = key && (GetAsyncKeyState(key) & 0x8000);
        const bool pressed = down && !controls.keysDown[i];
        controls.keysDown[i] = down;
        if (!focused || !pressed) continue;
        if (i < std::size(mainActions)) actions[count++] = {{mainActions[i]}, key};
        else if (i == NumHit) actions[count++] = {{TestHit}, key};
        else if (i == Weaker || i == Stronger) {
            auto& strength = controls.simulator.strength;
            const float before = strength;
            strength = std::clamp(strength + (i == Stronger ? 1.0f : -1.0f), 0.5f, MaxTestStrength);
            if (report) {
                wchar_t message[64];
                swprintf_s(message, L"强度 %.2f → %.2f", before, strength);
                RecordOperation(key, message);
            }
        } else if (i == Previous || i == Next) {
            const auto position = static_cast<unsigned>(controls.simulator.location);
            const unsigned next = position >= 8 ? (i == Next ? 0u : 7u) : (position + (i == Next ? 1u : 7u)) % 8u;
            select(key, static_cast<ImpactLocation>(next));
        } else {
            select(key, static_cast<ImpactLocation>(i - Front));
        }
    }
    if (report) {
        std::array<PanelCommand, 32> commands;
        const size_t received = telemetry::TakeActions(commands);
        for (size_t i = 0; i < received; ++i) actions[count++] = {commands[i]};
    }
    return count;
}

bool ScrapeAllowed(const Impact& impact, size_t joint) {
    return joint == SIZE_MAX || !(impact.scrapeSkipJoints & (1u << joint));
}

void ApplyWear(DamageMesh& mesh, const Impact& impact, size_t joint, size_t region = damage::TotalParts) {
    const bool mirror = joint != SIZE_MAX && HangingParts[joint].joint.mirror;
    const float plane = ScrapeAllowed(impact, joint) ? (mirror ? impact.mirrorPlane : impact.scratchPlane) :
        -std::numeric_limits<float>::infinity();
    mesh.Scratch(impact, impact.outward, plane, region);
}

size_t JointForMesh(const CarDamageState& car, const Solid* solid) {
    const auto joint = car.jointForSolid.find(solid);
    return joint == car.jointForSolid.end() ? SIZE_MAX : joint->second;
}

bool ImpactRegion(const CarDamageState& car, const DamageMesh& mesh, size_t joint, size_t part, size_t& region) {
    using namespace damage;
    region = TotalParts;
    if (part == TotalParts) return true;
    if (joint != SIZE_MAX) return JointGeometry[joint] == part;
    if (part >= LeftMirror || !mesh.IsBody()) return false;
    for (const auto& [_, index] : car.jointForSolid) if (JointGeometry[index] == part) return false;
    region = part;
    return true;
}

void ReplayImpacts(const CarDamageState& car, DamageMesh& mesh, size_t joint = SIZE_MAX, bool plate = false) {
    for (const Impact& past : car.history) {
        size_t region;
        if (plate && past.part != damage::TotalParts) continue;
        if (!ImpactRegion(car, mesh, joint, past.part, region)) continue;
        if (past.repairPart) mesh.Repair(region);
        else {
            if (past.dent.depth > 0) mesh.Apply(past.dent, car.measurements.limits, nullptr, 0, false, region);
            ApplyWear(mesh, past, joint, region);
        }
    }
}

void PlaceMesh(const CarDamageState& car, const Solid* solid, DamageMesh& mesh, const float* matrix, const float* body) {
    if (mesh.SamplePlacement(matrix, body)) ReplayImpacts(car, mesh, JointForMesh(car, solid));
}

const DamageMesh* FindShellMesh(const void* renderInfo, const CarDamageState& car, bool requirePlacement) {
    for (auto slot : ShellSlots) {
        const auto found = car.parts.find(PartSolid(renderInfo, slot, CloseLod));
        if (found != car.parts.end() && (!requirePlacement || found->second->Placement().sampled))
            return found->second.get();
    }
    return nullptr;
}

void UpdateMeshes(void* renderInfo, CarDamageState& car) {
    struct VisibleMesh { int lod; bool lamp; bool shell; bool base; };
    std::unordered_map<const Solid*, VisibleMesh> visible;
    for (int lod = CloseLod; lod < 5; ++lod) {
        for (auto slot : DamageSlots) {
            const auto* solid = PartSolid(renderInfo, slot, lod);
            if (!solid) continue;
            const bool lamp = std::find(LampSlots.begin(), LampSlots.end(), slot) != LampSlots.end();
            const bool shell = std::find(ShellSlots.begin(), ShellSlots.end(), slot) != ShellSlots.end();
            const bool base = slot == Slot::Base;
            auto [found, inserted] = visible.try_emplace(solid, VisibleMesh{lod, lamp, shell, base});
            if (!inserted && shell) {
                auto& original = found->second;
                original.base = base && (!original.shell || original.base);
                original.shell = true;
                original.lamp = false;
            }
        }
    }
    for (auto i = car.parts.begin(); i != car.parts.end();) {
        const auto found = visible.find(i->first);
        if (found != visible.end() && i->second->IsBody() == found->second.shell && i->second->IsCurrent(i->first)) {
            ++i;
            continue;
        }
        retiredParts.push_back(std::move(i->second));
        i = car.parts.erase(i);
    }
    car.jointForSolid.clear();
    for (size_t i = 0; i < std::size(HangingParts); ++i) {
        const auto& binding = HangingParts[i];
        for (int lod = CloseLod; lod < 5; ++lod) {
            for (const auto slot : {binding.slot, binding.alternate}) {
                const auto* solid = PartSolid(renderInfo, slot, lod);
                const auto mesh = visible.find(solid);
                if (mesh != visible.end() && !mesh->second.shell) car.jointForSolid.try_emplace(solid, i);
            }
        }
    }
    const auto load = [&](const Solid* solid, const VisibleMesh& info, const std::optional<Bounds>& regionBounds) {
        auto found = car.parts.find(solid);
        std::unique_ptr<DamageMesh> mesh;
        if (found == car.parts.end()) {
            mesh = std::make_unique<DamageMesh>(solid, info.lod, info.lamp, info.shell);
            if (!mesh->Read()) return;
            mesh->UseRegionBounds(regionBounds);
        } else {
            found->second->UseRegionBounds(regionBounds);
            mesh = found->second->RefinedCopy();
            if (!mesh) return;
        }
        if (mesh->Placement().sampled) ReplayImpacts(car, *mesh, JointForMesh(car, solid));
        if (found == car.parts.end()) {
            car.parts.emplace(solid, std::move(mesh));
        } else {
            retiredParts.push_back(std::move(found->second));
            found->second = std::move(mesh);
        }
    };
    for (const auto& [solid, info] : visible) if (!info.base) load(solid, info, std::nullopt);

    // Base and Body use the same car-local coordinates. Use the full Body bounds for the
    // regional controls, so Base's shorter, higher mesh puts its deck in the trunk region.
    std::optional<Bounds> regionBounds;
    for (auto slot : {BodySlot, Slot::DamageModel_Body}) {
        const auto body = car.parts.find(PartSolid(renderInfo, slot, CloseLod));
        if (body == car.parts.end()) continue;
        regionBounds = body->second->Box();
        break;
    }
    for (const auto& [solid, info] : visible) if (info.base) load(solid, info, regionBounds);
}

bool ProjectToBody(const CarDamageState& car, Dent& dent) {
    for (float width : {0.15f, 0.4f}) {
        float distance = std::numeric_limits<float>::infinity();
        for (const auto& [_, mesh] : car.parts) {
            if (mesh->Lod() != CloseLod || !mesh->Placement().sampled) continue;
            distance = std::min(distance, mesh->SurfaceDistance(dent, width));
        }
        if (std::isfinite(distance)) {
            dent.point = dent.point + dent.direction * distance;
            return true;
        }
    }
    return false;
}

void DamageLightsAndGlass(void* renderInfo, CarDamageState& car, const Dent& dent) {
    if (dent.depth < 0.03f) return;
    constexpr std::array<std::pair<uint32_t, uint32_t>, 4> lamps{{
        {0x9DB90133, 1}, {0xD09091C6, 2}, {0x31A66786, 8}, {0xBF700A79, 16}
    }};
    const auto* list = static_cast<const unsigned char*>(renderInfo) + 0x104;
    auto* flare = Field<const unsigned char*>(list, 0);
    for (unsigned i = 0; flare && flare != list && i < 64; ++i, flare = Field<const unsigned char*>(flare, 0)) {
        const uint32_t hash = Field<uint32_t>(flare, 8);
        for (auto [name, mask] : lamps) {
            if (name == hash && damage::Length(Field<Vec3>(flare, 0x10) - dent.point) < 0.45f)
                car.brokenLamps |= mask;
        }
    }
    for (size_t i = 0; i < GlassSlots.size(); ++i) {
        const auto mesh = car.parts.find(PartSolid(renderInfo, GlassSlots[i], CloseLod));
        if (mesh != car.parts.end() && mesh->second->Placement().sampled && mesh->second->BodyBox().Distance(dent.point) < 0.45f)
            car.crackedGlass |= 1u << i;
    }
}

Vec3 ArtWorld(const mw::UMath::Vector3& position) { return {position.z, -position.x, position.y}; }
mw::UMath::Vector3 PhysicsWorld(Vec3 position) { return {-position.y, position.z, position.x}; }

Vec3 ArtVelocity(mw::ISimable* sim) {
    mw::UMath::Vector3 velocity{};
    if (sim) sim->GetLinearVelocity(velocity);
    return ArtWorld(velocity);
}

Vec3 ToWorld(Vec3 local, const float* matrix) {
    return damage::Transform(local, damage::Basis(matrix)) + Vec3{matrix[12],matrix[13],matrix[14]};
}

damage::Matrix ComposePose(const damage::Matrix& first, const damage::Matrix& second) {
    auto matrix = first;
    damage::SetBasis(matrix.data(), damage::Compose(damage::Basis(first.data()), damage::Basis(second.data())));
    const auto origin = ToWorld({first[12], first[13], first[14]}, second.data());
    matrix[12] = origin.x;
    matrix[13] = origin.y;
    matrix[14] = origin.z;
    return matrix;
}

damage::Matrix AttachedJointPose(const CarDamageState& car, size_t index) {
    auto pose = damage::JointMatrix(car.joints[index]);
    const int parent = HangingParts[index].parent;
    if (parent >= 0 && car.joints[parent].loose)
        pose = ComposePose(pose, damage::JointMatrix(car.joints[parent]));
    return pose;
}

bool SceneWall(Vec3 start, Vec3 end, Vec3& point, Vec3& normal) {
    if (!*reinterpret_cast<void* const*>(0x9B38A8)) return false;
    const Vec3 delta = end - start;
    const float distance = damage::Length(delta);
    if (distance < 1.0e-4f) return false;
    const auto a = PhysicsWorld(start), b = PhysicsWorld(end);
    alignas(16) const float segment[]{a.x,a.y,a.z,1,b.x,b.y,b.z,1};
    alignas(16) uint32_t context[]{0,3,0,0};
    alignas(16) unsigned char result[0x58]{};
    reinterpret_cast<void (__thiscall*)(void*)>(0x4048C0)(result);
    const auto ray = reinterpret_cast<bool (__thiscall*)(void*, const float*, void*, uint32_t)>(0x7854B0);
    if (!ray(context, segment, result, 2)) return false;
    point = ArtWorld(Field<mw::UMath::Vector3>(result, 0));
    normal = damage::Normalize(ArtWorld(Field<mw::UMath::Vector3>(result, 0x10)));
    const float along = damage::Dot(point - start, delta) / distance;
    if (!Finite(point) || !Finite(normal) || along < -1.0e-3f || along > distance + 1.0e-3f) return false;
    if (damage::Dot(normal, delta) > 0) normal = normal * -1.0f;
    return damage::Length(normal) > 0.5f;
}

struct CarBox {
    mw::ISimable* sim;
    Vec3 origin;
    Vec3 half;
    damage::Rotation axes;

    Vec3 Local(Vec3 world) const {
        return damage::Transform(world - origin, damage::Transpose(axes));
    }

    bool Includes(Vec3 point, float margin) const {
        return std::fabs(point.x) <= half.x + margin && std::fabs(point.y) <= half.y + margin &&
            std::fabs(point.z) <= half.z + margin;
    }
};

template <class F>
void ForEachCarBox(F visit) {
    struct Entry { mw::PVehicle* vehicle; bool enabled; };
    static_assert(sizeof(Entry) == 8);
    const auto* entries = *reinterpret_cast<const Entry* const*>(0x9352A4);
    const auto capacity = *reinterpret_cast<const uint32_t*>(0x9352A8);
    const auto count = *reinterpret_cast<const uint32_t*>(0x9352AC);
    if (!entries || count > capacity) return;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& entry = entries[i];
        if (!entry.enabled || !entry.vehicle) continue;
        auto* sim = entry.vehicle->GetSimable();
        auto* body = sim ? sim->GetRigidBody() : nullptr;
        if (!body) continue;
        mw::UMath::Vector3 dimensions{}, forward{}, right{}, up{};
        body->GetDimension(dimensions);
        const Vec3 half{dimensions.z, dimensions.x, dimensions.y};
        if (!Finite(half) || half.x <= 0 || half.y <= 0 || half.z <= 0) continue;
        body->GetForwardVector(forward);
        body->GetRightVector(right);
        body->GetUpVector(up);
        const Vec3 x = ArtWorld(forward), y = ArtWorld(right) * -1.0f, z = ArtWorld(up);
        visit(CarBox{sim, ArtWorld(body->GetPosition()), half, {x.x,x.y,x.z,y.x,y.y,y.z,z.x,z.y,z.z}});
    }
}

damage::Matrix WorldPose(const DetachedPart& piece) {
    damage::Matrix pose{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    damage::SetBasis(pose.data(), piece.rotation);
    const Vec3 origin = piece.position - damage::Transform(piece.center, piece.rotation);
    pose[12] = origin.x;
    pose[13] = origin.y;
    pose[14] = origin.z;
    return pose;
}

void RemoveDebris(DetachedPart& debris) {
    if (!debris.model) return;
    void* object = debris.model;
    debris.model = nullptr;
    debrisOwners.erase(object);
    void* pool = *reinterpret_cast<void**>(0x9B0A2C);
    if (!pool) return;
    reinterpret_cast<void (__thiscall*)(void*)>(0x753650)(object);
    reinterpret_cast<void (__cdecl*)(void*, void*)>(0x463CA0)(pool, object);
}

bool SpawnDebris(const void* renderInfo, CarDamageState& car, size_t index, const void* model) {
    if (!model) return false;
    const auto hash = Field<uint32_t>(model, 8);
    const auto* solid = Field<const Solid*>(model, 0xC);
    void* pool = *reinterpret_cast<void**>(0x9B0A2C);
    if (!hash || !solid || !pool) return false;
    void* object = reinterpret_cast<void* (__cdecl*)(void*)>(0x466340)(pool);
    if (!object) return false;

    auto& debris = car.debris[index];
    alignas(16) auto pose = WorldPose(debris);
    reinterpret_cast<void* (__thiscall*)(void*, uint32_t, float*, bool)>(0x75A130)(object, hash, pose.data(), true);
    debris.model = object;
    auto* renderModel = Field<void*>(object, 8);
    if (renderModel && Field<const Solid*>(renderModel, 0xC) != solid)
        reinterpret_cast<void (__thiscall*)(void*, const Solid*)>(0x5014C0)(renderModel, solid);
    if (!renderModel || Field<const Solid*>(renderModel, 0xC) != solid) {
        Log("debris model unavailable world=%u part=%zu hash=%08lX\n", car.worldId, index, static_cast<unsigned long>(hash));
        RemoveDebris(debris);
        return false;
    }
    std::memcpy(debris.textures.data(), static_cast<const unsigned char*>(renderInfo) + 0x23C, sizeof(debris.textures));
    reinterpret_cast<void (__thiscall*)(void*, void*, int)>(0x73B8A0)(object, debris.textures.data(), 73);
    MutableField<void*>(object, 0x80) = Field<void*>(renderInfo, 0xD8);
    MutableField<uint32_t>(object, 0x84) = 0xD6D6080A;
    debrisOwners.emplace(object, std::pair{&car, index});
    return true;
}

bool DropPart(void* renderInfo, CarDamageState& car, size_t index, const float* body,
    Vec3 velocity, Vec3 kick, Vec3 spin) {
    const auto& binding = HangingParts[index];
    if (binding.slot == Slot::Hood || !body || !car.sim || !FindSimable(car.sim)) return false;
    const void* model = BoundModel(renderInfo, binding);
    if (!model) return false;
    const auto* solid = Field<const Solid*>(model, 0xC);
    const auto mesh = car.parts.find(solid);
    if (mesh == car.parts.end() || car.jointForSolid.count(solid) == 0) return false;
    const auto& placement = mesh->second->Placement();
    if (!placement.sampled) return false;
    auto& debris = car.debris[index];
    const auto box = mesh->second->Box();
    const auto basis = damage::Basis(body);
    const auto local = AttachedJointPose(car, index);
    debris.mounting = placement;
    const auto hingeRotation = damage::Basis(local.data());
    debris.rotation = damage::Compose(placement.rotation, damage::Compose(hingeRotation, basis));
    debris.center = (box.low + box.high) * 0.5f;
    debris.half = (box.high - box.low) * 0.5f;
    debris.half = {std::max(debris.half.x, 0.03f), std::max(debris.half.y, 0.03f), std::max(debris.half.z, 0.03f)};
    debris.position = damage::Transform(debris.center, debris.rotation) +
        ToWorld(damage::Transform(placement.origin, hingeRotation) + Vec3{local[12],local[13],local[14]}, body);
    debris.velocity = velocity + kick;
    debris.angular = spin;
    debris.age = 0;
    debris.drag = binding.joint.kind == JointKind::Droop ? 0.01f : 0.025f;
    debris.still = 0;
    debris.asleep = debris.leftCar = false;
    if (!SpawnDebris(renderInfo, car, index, model)) return false;
    car.joints[index].detached = true;
    return true;
}

void DamageJoints(void* renderInfo, CarDamageState& car, const Dent& dent, const float* body, bool doorShock) {
    if (!body) return;
    auto* sim = FindSimable(car.sim);
    const Vec3 velocity = ArtVelocity(sim);
    for (size_t i = 0; i < std::size(HangingParts); ++i) {
        auto& joint = car.joints[i];
        if (joint.detached) continue;
        const void* model = BoundModel(renderInfo, HangingParts[i]);
        if (!model) continue;
        const auto* solid = Field<const Solid*>(model, 0xC);
        if (car.jointForSolid.count(solid) == 0) continue;
        const auto part = car.parts.find(solid);
        if (part == car.parts.end() || !part->second->Placement().sampled) continue;
        const auto box = part->second->BodyBox();
        const auto& spec = HangingParts[i].joint;
        const bool alreadyLoose = joint.loose;
        damage::HitJoint(joint, spec, dent, box.low, box.high, doorShock);
        if (joint.loose && !alreadyLoose && spec.kind == JointKind::Droop) part->second->LimitDroop(joint);
        if (joint.detached) {
            const Vec3 kick = damage::Transform(dent.direction * -1.5f, damage::Basis(body)) + Vec3{0,0,1.5f};
            const Vec3 spin{(std::rand() % 200 - 100) * 0.04f, (std::rand() % 200 - 100) * 0.04f, 0};
            if (!DropPart(renderInfo, car, i, body, velocity, kick, spin)) joint.detached = false;
        }
    }
}

void StepDebris(DetachedPart& piece, mw::ISimable* owner, float dt) {
    piece.age += dt;
    const float reach = std::max({piece.half.x,piece.half.y,piece.half.z});
    ForEachCarBox([&](const CarBox& box) {
        const Vec3 local = box.Local(piece.position);
        if (box.sim == owner && !piece.leftCar) {
            piece.leftCar = !box.Includes(local, reach + 0.3f);
            return;
        }
        if (!box.Includes(local, reach * 0.5f)) return;
        const std::array<float, 4> sides{local.x + box.half.x, box.half.x - local.x,
            local.y + box.half.y, box.half.y - local.y};
        constexpr std::array<Vec3, 4> normals{{{-1,0,0},{1,0,0},{0,-1,0},{0,1,0}}};
        const auto closest = std::min_element(sides.begin(), sides.end());
        const Vec3 outward = damage::Transform(normals[closest-sides.begin()], box.axes);
        const Vec3 velocity = ArtVelocity(box.sim);
        if (damage::Dot(piece.velocity - velocity, outward) >= 1.0f) return;
        const float speed = damage::Length(velocity);
        piece.velocity = velocity + outward * (1.5f + speed * 0.15f) + Vec3{0,0,1.0f + speed * 0.08f};
        piece.angular = piece.angular + damage::Cross(outward, {0.6f,0.8f,1.0f}) * 6.0f;
        piece.position = piece.position + outward * (*closest + reach * 0.5f);
        piece.asleep = false;
        piece.still = 0;
    });
    if (piece.asleep) return;
    const Vec3 before = piece.position;
    const auto terrain = reinterpret_cast<bool (__stdcall*)(const mw::UMath::Vector3&, float&, mw::UMath::Vector3*)>(0x7897C0);
    float height = 0;
    mw::UMath::Vector3 normal{};
    const bool haveGround = terrain(PhysicsWorld(piece.position), height, &normal) && height < piece.position.z + 1.0f;
    const Vec3 groundNormal = damage::Normalize(ArtWorld(normal));
    const bool grounded = haveGround && groundNormal.z > 0.05f;
    const Vec3 ground{before.x,before.y,height};
    const auto [hx,hy,hz] = piece.half;
    const Vec3 inverseInertia{3.0f/(hy*hy+hz*hz),3.0f/(hx*hx+hz*hz),3.0f/(hx*hx+hy*hy)};
    for (float remain = dt; remain > 1.0e-5f; remain -= 1.0f / 120.0f) {
        const float step = std::min(remain, 1.0f / 120.0f);
        piece.velocity.z -= 9.8f * step;
        piece.velocity = piece.velocity * std::max(0.0f, 1.0f - damage::Length(piece.velocity) * piece.drag * step);
        piece.angular = piece.angular * std::exp(-0.3f * step);
        piece.position = piece.position + piece.velocity * step;
        const float spin = damage::Length(piece.angular);
        if (spin > 1.0e-5f) piece.rotation = damage::Orthonormalize(damage::Compose(piece.rotation,
            damage::Rotate(piece.angular * (1.0f / spin), spin * step)));
        if (!grounded) continue;
        const auto rotateInertia = [&](Vec3 torque) {
            const Vec3 axis = damage::Transform(torque, damage::Transpose(piece.rotation));
            return damage::Transform({axis.x*inverseInertia.x,axis.y*inverseInertia.y,axis.z*inverseInertia.z}, piece.rotation);
        };
        float deepest = 0;
        for (unsigned corner = 0; corner < 8; ++corner) {
            const Vec3 arm = damage::Transform({corner & 1 ? hx : -hx, corner & 2 ? hy : -hy,
                corner & 4 ? hz : -hz}, piece.rotation);
            const float depth = damage::Dot(ground - piece.position - arm, groundNormal);
            if (depth <= 0) continue;
            deepest = std::max(deepest, depth);
            const Vec3 velocity = piece.velocity + damage::Cross(piece.angular, arm);
            const float vn = damage::Dot(velocity, groundNormal);
            if (vn >= 0) continue;
            const auto mass = [&](Vec3 direction) {
                return 1.0f + damage::Dot(direction, damage::Cross(rotateInertia(damage::Cross(arm, direction)), arm));
            };
            const float impulseNormal = -1.2f * vn / mass(groundNormal);
            Vec3 impulse = groundNormal * impulseNormal;
            const Vec3 tangent = velocity - groundNormal * vn;
            const float tangential = damage::Length(tangent);
            if (tangential > 1.0e-4f) {
                const Vec3 direction = tangent * (1.0f / tangential);
                impulse = impulse - direction * std::min(tangential / mass(direction), 0.6f * impulseNormal);
            }
            piece.velocity = piece.velocity + impulse;
            piece.angular = piece.angular + rotateInertia(damage::Cross(arm, impulse));
        }
        if (deepest > 0) {
            piece.position = piece.position + groundNormal * deepest;
            piece.angular = piece.angular * std::exp(-2.0f * step);
        }
    }
    Vec3 hit{}, wall{};
    const Vec3 movement = piece.position - before;
    if (damage::Length(movement) > 1.0e-3f &&
        SceneWall(before, piece.position + damage::Normalize(movement) * (reach * 0.5f), hit, wall)) {
        piece.position = hit + wall * (reach * 0.5f + 0.02f);
        const float incoming = damage::Dot(piece.velocity, wall);
        if (incoming < 0) piece.velocity = piece.velocity - wall * (1.4f * incoming);
        piece.velocity = piece.velocity * 0.7f;
        piece.angular = piece.angular * 0.7f;
    }
    const bool resting = grounded && piece.position.z - height < reach + 0.05f &&
        damage::Length(piece.velocity) < 0.15f && damage::Length(piece.angular) < 0.4f;
    piece.still = resting ? piece.still + dt : 0;
    if (piece.still > 0.6f) {
        piece.asleep = true;
        piece.velocity = piece.angular = {};
    }
    alignas(16) auto pose = WorldPose(piece);
    reinterpret_cast<void (__thiscall*)(void*, float*)>(0x5E29F0)(piece.model, pose.data());
}

void CollideDoor(void* renderInfo, CarDamageState& car, size_t i, mw::ISimable* owner, const float* body, float dt) {
    auto& cooldown = car.doorCooldown[i];
    if (cooldown > 0) {
        cooldown -= dt;
        return;
    }
    auto& joint = car.joints[i];
    if (joint.angle < 0.08f || joint.lever < 0.3f || dt <= 1.0e-5f || !car.velocityKnown) return;
    const auto turn = damage::Rotate(joint.axis, joint.angle);
    const Vec3 freeEdge = damage::Transform({-joint.lever,0,0}, turn);
    const Vec3 tip = joint.hinge + freeEdge;
    const Vec3 tipWorld = ToWorld(tip, body);
    const Vec3 middle = ToWorld(joint.hinge + freeEdge * 0.5f, body);
    const Vec3 from = ToWorld(joint.hinge + freeEdge * 0.2f, body);
    Vec3 point{}, normal{}, obstacleVelocity{};
    bool contact = SceneWall(from, tipWorld, point, normal);
    if (!contact) ForEachCarBox([&](const CarBox& box) {
        if (contact || box.sim == owner) return;
        if (box.Includes(box.Local(tipWorld), 0.02f) || box.Includes(box.Local(middle), 0.02f)) {
            contact = true;
            obstacleVelocity = ArtVelocity(box.sim);
        }
    });
    if (!contact) return;
    const Vec3 relative = (tipWorld - ToWorld(tip, car.lastBody.data())) * (1.0f / dt) - obstacleVelocity;
    const auto basis = damage::Basis(body);
    const Vec3 opening = damage::Normalize(damage::Transform(damage::Cross(joint.axis, freeEdge), basis));
    const float push = -damage::Dot(relative, opening);
    if (push > 3.0f) {
        const Vec3 kick = relative * -0.35f + Vec3{0,0,1.2f};
        const Vec3 spin = damage::Transform({(std::rand() % 200 - 100) * 0.02f, 0,
            HangingParts[i].joint.side * -3.0f}, basis);
        if (DropPart(renderInfo, car, i, body, ArtVelocity(owner), kick, spin)) return;
    }
    if (push > 0) joint.rate = std::max(joint.rate, 1.2f * push / joint.lever);
    else joint.rate = std::min(joint.rate, 1.2f * push / joint.lever - 0.5f);
    cooldown = 0.12f;
}

void AnimateJoints(void* renderInfo, CarDamageState& car, const float* body) {
    if (!body) return;
    const float time = reinterpret_cast<float (__cdecl*)()>(0x6E8DE0)();
    const float dt = std::clamp(time - car.lastTime, 0.0f, 0.1f);
    if (time == car.lastTime || !std::isfinite(time)) return;
    car.lastTime = time;
    auto* sim = FindSimable(car.sim);
    if (!sim) return;
    const Vec3 velocity = ArtVelocity(sim);
    const auto inverse = damage::Transpose(damage::Basis(body));
    const Vec3 localVelocity = damage::Transform(velocity, inverse);
    Vec3 acceleration{}, worldAcceleration{};
    if (car.velocityKnown && dt > 1.0e-5f) {
        const auto cap = [](Vec3 a) {
            return Vec3{std::clamp(a.x,-40.0f,40.0f), std::clamp(a.y,-40.0f,40.0f), std::clamp(a.z,-40.0f,40.0f)};
        };
        acceleration = cap((localVelocity - car.lastLocalVelocity) * (1 / dt));
        worldAcceleration = cap(damage::Transform((velocity - car.lastVelocity) * (1 / dt), inverse));
    }
    const float speed = damage::Length(velocity);
    car.flutter += dt * (6.0f + speed * 0.4f);
    const float gust = std::sin(car.flutter) * std::sin(car.flutter * 2.3f + 1);
    for (size_t i = 0; i < std::size(HangingParts); ++i) {
        auto& joint = car.joints[i];
        const auto& spec = HangingParts[i].joint;
        if (spec.kind == JointKind::Door && joint.loose && !joint.detached &&
            (car.worldId != controls.worldId || !controls.simulator.frozen)) CollideDoor(renderInfo, car, i, sim, body, dt);
        damage::SwingJoint(joint, spec, acceleration, worldAcceleration, speed, gust, dt);
    }
    car.velocityKnown = true;
    car.lastVelocity = velocity;
    car.lastLocalVelocity = localVelocity;
    std::copy_n(body, car.lastBody.size(), car.lastBody.begin());
}

void ProcessImpact(void* renderInfo, CarDamageState& car, Impact impact, const float* body) {
    impact.dent.depth = std::min(impact.dent.depth, configuredImpactDepth);
    const Vec3 contact = impact.dent.point;
    const bool targeted = impact.part != damage::TotalParts;
    const bool snapped = !targeted && ProjectToBody(car, impact.dent);
    size_t meshes = 0;
    size_t plates = 0;
    float maxStepSquared = 0;
    telemetry::CollisionStats* stats = nullptr;
    if (TelemetryEnabled() && car.worldId && car.worldId == controls.worldId) {
        if (!car.collisionStats) car.collisionStats = std::make_unique<telemetry::CollisionStats>();
        stats = car.collisionStats.get();
    }
    auto* measured = stats ? &maxStepSquared : nullptr;
    const size_t sampledHit = stats ? ++stats->contactCount : 0;
    if (impact.dent.depth > 0) {
        for (auto& [solid, mesh] : car.parts) {
            size_t region;
            const auto joint = JointForMesh(car, solid);
            if (!mesh->Placement().sampled || !ImpactRegion(car, *mesh, joint, impact.part, region)) continue;
            const bool measureRegions = sampledHit && mesh->IsBody() && mesh->Lod() == CloseLod;
            meshes += mesh->Apply(impact.dent, car.measurements.limits, measured, sampledHit, measureRegions, region);
            if (targeted) ApplyWear(*mesh, impact, joint, region);
        }
        if (!targeted) {
            for (auto& plate : car.plates)
                if (plate.mesh) plates += plate.mesh->Apply(impact.dent, car.measurements.limits, measured);
            for (unsigned i = 0; i < car.wheelDamage.size(); ++i) {
                if (car.measurements.wheelMask & (1u << i))
                    car.wheelDamage[i] = damage::WheelHit(car.wheelDamage[i], car.measurements.wheels[i], impact.dent);
            }
            DamageLightsAndGlass(renderInfo, car, impact.dent);
            // The door shock uses impact strength so the dent cap does not disable it.
            const bool doorShock = UncappedDepthForStrength(impact.strength, impactSettings) >= damage::DoorShockDepth;
            DamageJoints(renderInfo, car, impact.dent, body, doorShock);
        }
    }
    if (!targeted && impact.strength > 0.5f && !car.parts.empty()) {
        ScratchTextures();
        const Vec3 push = impact.dent.direction;
        const Vec3 scraping = damage::Normalize(push - impact.slide * damage::Dot(push, impact.slide));
        impact.outward = (damage::Length(scraping) >= 0.5f ? scraping : push) * -1.0f;
        for (size_t i = 0; i < car.joints.size(); ++i)
            if (car.joints[i].loose || car.joints[i].detached) impact.scrapeSkipJoints |= 1u << i;
        for (const auto& [solid, mesh] : car.parts) {
            if (mesh->Lod() != CloseLod || !mesh->Placement().sampled) continue;
            const size_t joint = JointForMesh(car, solid);
            if (!ScrapeAllowed(impact, joint)) continue;
            const float outer = mesh->OuterProjection(impact.outward);
            impact.mirrorPlane = std::max(impact.mirrorPlane, outer);
            if (joint == SIZE_MAX || !HangingParts[joint].joint.mirror)
                impact.scratchPlane = std::max(impact.scratchPlane, outer);
        }
        for (const auto& plate : car.plates) {
            if (!plate.mesh || !ScrapeAllowed(impact, plate.parent)) continue;
            const float outer = plate.mesh->OuterProjection(impact.outward);
            impact.mirrorPlane = std::max(impact.mirrorPlane, outer);
            impact.scratchPlane = std::max(impact.scratchPlane, outer);
        }
        for (auto& plate : car.plates)
            if (plate.mesh) ApplyWear(*plate.mesh, impact, plate.parent);
        std::array<bool, std::size(HangingParts)> touched{};
        for (auto& [solid, mesh] : car.parts) {
            if (!mesh->Placement().sampled) continue;
            const size_t joint = JointForMesh(car, solid);
            ApplyWear(*mesh, impact, joint);
            const bool mirror = joint != SIZE_MAX && HangingParts[joint].joint.mirror;
            if (mirror && ScrapeAllowed(impact, joint) && mesh->Lod() == CloseLod &&
                std::isfinite(impact.scratchPlane) && impact.mirrorPlane - mesh->OuterProjection(impact.outward) < 0.08f)
                touched[joint] = true;
        }
        for (size_t i = 0; i < touched.size(); ++i) {
            if (!touched[i]) continue;
            auto& joint = car.joints[i];
            joint.wear[0] += impact.strength * 0.004f;
            if (joint.wear[0] > 0.70f) {
                const Vec3 spin{(std::rand() % 200 - 100) * 0.05f, 0, (std::rand() % 200 - 100) * 0.05f};
                if (DropPart(renderInfo, car, i, body, ArtVelocity(FindSimable(car.sim)), {0,0,0.8f}, spin)) continue;
            }
            if (joint.wear[0] <= 0.04f || joint.loose) continue;
            const auto* model = BoundModel(renderInfo, HangingParts[i]);
            if (!model) continue;
            const auto mesh = car.parts.find(Field<const Solid*>(model, 0xC));
            if (mesh == car.parts.end()) continue;
            const auto bounds = mesh->second->BodyBox();
            damage::Loosen(joint, HangingParts[i].joint, bounds.low, bounds.high, false);
            mesh->second->LimitDroop(joint);
        }
    }
    car.history.push_back(impact);
    if (stats) {
        auto& hits = stats->hits;
        const telemetry::Hit hit{impact.tick ? impact.tick : GetTickCount64(), impact.strength,
            impact.speedKph, impact.dent.depth, impact.dent.point, maxStepSquared, impact.object, impact.dent.direction};
        stats->contacts[(sampledHit - 1) % stats->contacts.size()] = {hit, impact.fixed};
        if (impact.fixed) {
            ++hits.fixed;
            hits.lastFixed = hit;
        } else {
            ++hits.contacts;
            hits.lastContact = hit;
            if (impact.dent.depth > 0) {
                ++hits.dents;
                hits.lastDent = hit;
            }
        }
    }
    if (impact.dent.depth > 0) {
        Log("%s world=%u impulse=%.2f depth=%.3f contact=(%.2f %.2f %.2f) snapped=%d "
            "point=(%.2f %.2f %.2f) dir=(%.3f %.3f %.3f) meshes=%zu plates=%zu crush=%d step=%.3f source=%s normal=%.2f\n",
            impact.fixed ? "fixed" : "collision", car.worldId, impact.strength, impact.dent.depth,
            contact.x, contact.y, contact.z, snapped, impact.dent.point.x, impact.dent.point.y, impact.dent.point.z,
            impact.dent.direction.x, impact.dent.direction.y, impact.dent.direction.z, meshes, plates,
            car.measurements.limits.enabled, stats ? std::sqrt(maxStepSquared) : -1.0f,
            impact.fixed ? "simulated" : (impact.solvedImpulse ? "solver" : "normal"), impact.normalStrength);
    }
}

DamageRecord CaptureDamage(const CarDamageState& car, bool copyHistory) {
    DamageRecord record;
    record.historyLength = car.history.size();
    if (copyHistory) record.history = car.history;
    record.wheels = car.wheelDamage;
    record.lamps = car.brokenLamps;
    record.glass = car.crackedGlass;
    record.joints = car.joints;
    record.doorCooldown = car.doorCooldown;
    record.flutter = car.flutter;
    return record;
}

std::optional<DamageRecord> CaptureUndo(const CarDamageState& car, bool copyHistory = false) {
    if (!TelemetryEnabled()) return std::nullopt;
    return CaptureDamage(car, copyHistory);
}

void ApplyLampMask(void* renderInfo, CarDamageState& car, uint32_t mask) {
    auto& native = MutableField<uint32_t>(renderInfo, 0x1624);
    const auto base = native & ~car.appliedLamps;
    const auto next = base | mask;
    car.appliedLamps = next & ~base;
    if (next == native) return;
    native = next;
    reinterpret_cast<void (__thiscall*)(void*)>(0x737E30)(renderInfo);
}

void RestoreDamageRecord(void* renderInfo, CarDamageState& car, const DamageRecord& record) {
    if (record.history) car.history = *record.history;
    else car.history.resize(std::min(record.historyLength, car.history.size()));
    car.wheelDamage = record.wheels;
    car.brokenLamps = record.lamps;
    car.crackedGlass = record.glass;
    car.joints = record.joints;
    car.doorCooldown = record.doorCooldown;
    car.flutter = record.flutter;
    // World models borrow the outgoing car's meshes. Retire them before replacing those meshes.
    for (auto& debris : car.debris) RemoveDebris(debris);
    car.debris = {};
    for (auto& [_, mesh] : car.parts) retiredParts.push_back(std::move(mesh));
    for (auto& plate : car.plates) if (plate.mesh) retiredParts.push_back(std::move(plate.mesh));
    car.parts.clear();
    car.plates.clear();
    UpdateMeshes(renderInfo, car);
    ApplyLampMask(renderInfo, car, controls.showStock ? 0 : car.brokenLamps);
}

float DepthForStrength(float strength, const damage::SimulatorSettings& settings) {
    return std::clamp(UncappedDepthForStrength(strength, settings), 0.0f, settings.maxDepth);
}

std::optional<Impact> SimulatedImpact(const void* renderInfo, const CarDamageState& car,
    damage::ImpactLocation location, float strength, bool maximum = false) {
    using namespace damage;
    const auto* shell = FindShellMesh(renderInfo, car, true);
    if (!shell) return std::nullopt;
    const auto bounds = shell->BodyBox();
    const auto center = (bounds.high + bounds.low) * 0.5f;
    const auto span = bounds.high - bounds.low;
    constexpr Vec3 locations[]{{1,0,0},{1,1,0},{0,1,0},{-1,1,0},{-1,0,0},{-1,-1,0},{0,-1,0},{1,-1,0}};
    Vec3 point = controls.simulator.customPoint;
    Vec3 direction = controls.simulator.customDirection;
    if (location != ImpactLocation::Custom) {
        const auto side = locations[static_cast<size_t>(location)];
        direction = damage::Normalize(side * -1.0f);
        point = {center.x + side.x * span.x * 0.46f, center.y + side.y * span.y * 0.36f, bounds.low.z + span.z * 0.30f};
    }
    const float depth = maximum ? impactSettings.maxDepth : DepthForStrength(strength, impactSettings);
    return Impact{{point, direction, depth}, strength, true};
}

bool ChangePart(void* renderInfo, CarDamageState& car, const float* body, const damage::PanelCommand& command) {
    using namespace damage;
    const size_t part = command.part;
    if (part >= TotalParts) return false;
    const bool repair = command.action == RepairPart;
    if (part >= FirstWheel) {
        if (command.action != DamagePart && !repair) return false;
        if (part < FirstLamp) {
            const size_t i = part - FirstWheel;
            if (!(car.measurements.wheelMask & (1u << i))) return false;
            car.wheelDamage[i] = repair ? 0.0f : 1.0f;
        } else {
            const bool lamp = part < FirstGlass;
            constexpr std::array lampSlots{Slot::LeftHeadlight, Slot::RightHeadlight, Slot::LeftBrakelight, Slot::RightBrakelight};
            const auto slot = lamp ? lampSlots[part - FirstLamp] : GlassSlots[part - FirstGlass];
            if (!PartSolid(renderInfo, slot, CloseLod)) return false;
            const unsigned bit = lamp ? LampBits[part - FirstLamp] : 1u << (part - FirstGlass);
            auto& mask = lamp ? car.brokenLamps : car.crackedGlass;
            mask = repair ? mask & ~bit : mask | bit;
        }
        return true;
    }

    const auto binding = std::find(JointGeometry.begin(), JointGeometry.end(), part);
    const size_t joint = binding == JointGeometry.end() ? SIZE_MAX : binding - JointGeometry.begin();
    const auto* model = joint != SIZE_MAX ? BoundModel(renderInfo, HangingParts[joint]) : nullptr;
    const auto* solid = model ? Field<const Solid*>(model, 0xC) : nullptr;
    const bool independent = JointForMesh(car, solid) == joint && joint != SIZE_MAX;
    const DamageMesh* selected = nullptr;
    if (independent) {
        const auto found = car.parts.find(solid);
        if (found != car.parts.end()) selected = found->second.get();
    } else if (part < LeftMirror) {
        selected = FindShellMesh(renderInfo, car, true);
    }
    if (!selected || !selected->Placement().sampled) return false;
    const auto box = selected->BodyBox();
    if (command.action == DropSelected) {
        if (!independent || part == Hood || car.joints[joint].detached) return false;
        return DropPart(renderInfo, car, joint, body, ArtVelocity(FindSimable(car.sim)), {0,0,0.8f}, {});
    }
    if (command.action == LoosenPart) {
        if (!independent || car.joints[joint].detached) return false;
        auto& state = car.joints[joint];
        if (!state.loose) {
            damage::Loosen(state, HangingParts[joint].joint, box.low, box.high, false);
            if (HangingParts[joint].joint.kind == JointKind::Droop) selected->LimitDroop(state);
        }
        return true;
    }
    if (repair) {
        if (independent) {
            RemoveDebris(car.debris[joint]);
            car.joints[joint] = {};
        }
        for (auto& [meshSolid, mesh] : car.parts) {
            size_t region;
            if (ImpactRegion(car, *mesh, JointForMesh(car, meshSolid), part, region)) mesh->Repair(region);
        }
        Impact event{};
        event.part = part;
        event.repairPart = true;
        car.history.push_back(event);
        return true;
    }
    constexpr Vec3 points[]{{0.97f,.50f,.29f},{.82f,.50f,.65f},{.73f,.08f,.44f},{.73f,.92f,.44f},
        {.55f,.94f,.47f},{.55f,.06f,.47f},{.16f,.50f,.64f},{.03f,.50f,.32f}};
    constexpr Vec3 directions[]{{-1,0,0},{0,0,-1},{0,1,0},{0,-1,0},{0,-1,0},{0,1,0},{0,0,-1},{1,0,0},
        {0,-1,0},{0,1,0},{0,0,-1}};
    const Vec3 span = box.high - box.low;
    const auto offset = independent ? Vec3{0.5f,0.5f,0.5f} : points[part];
    const Vec3 point = box.low + Vec3{span.x * offset.x, span.y * offset.y, span.z * offset.z};
    Impact event{{point, directions[part], impactSettings.maxDepth}, MaxTestStrength, true};
    event.part = part;
    ProcessImpact(renderInfo, car, event, body);
    return true;
}

bool RunPlayerActions(void* renderInfo, CarDamageState& car, const float* body,
    const std::array<PlayerAction, 40>& actions, size_t count) {
    using namespace damage;
    bool discardPending = false;
    auto& simulator = controls.simulator;
    const auto hit = [&](ImpactLocation location, float strength, bool maximum = false) {
        if (auto impact = SimulatedImpact(renderInfo, car, location, strength, maximum)) {
            ProcessImpact(renderInfo, car, *impact, body);
            controls.showStock = false;
            return true;
        }
        return false;
    };
    for (size_t i = 0; i < count; ++i) {
        const auto& [command, key] = actions[i];
        const wchar_t* message = L"";
        switch (command.action) {
        case CompareView:
            controls.showStock = !controls.showStock;
            if (TelemetryEnabled()) ++PanelStats().compareToggles;
            message = controls.showStock ? L"显示原车外观" : L"显示受损外观";
            break;
        case FreezeDamage:
            simulator.frozen = !simulator.frozen;
            message = simulator.frozen ? L"已冻结车损" : L"已恢复车损计算";
            discardPending = true;
            break;
        case SaveDamage:
            controls.snapshot = CaptureDamage(car, true);
            message = L"已保存车损快照";
            break;
        case RestoreDamage:
        case RepairDamage:
        case UndoDamage: {
            const bool repair = command.action == RepairDamage;
            const bool restore = command.action == RestoreDamage;
            const auto* saved = restore ? &controls.snapshot : &controls.undo;
            if (!repair && !*saved) { message = restore ? L"还没有快照" : L"没有可撤销的损伤"; break; }
            auto previous = repair || restore ? CaptureUndo(car, true) : std::nullopt;
            if (repair) RestoreDamageRecord(renderInfo, car, {});
            else RestoreDamageRecord(renderInfo, car, **saved);
            if (repair || restore) controls.undo = std::move(previous);
            else controls.undo.reset();
            discardPending = true;
            controls.remainingRepeats = 0;
            controls.showStock = false;
            message = repair ? L"已修复车损" : restore ? L"已恢复车损快照" : L"已撤销上次损伤";
            break;
        }
        case TestHit:
        case ExtremeDamage: {
            if (simulator.frozen) { message = L"车损冻结中，撞击未执行"; break; }
            auto previous = CaptureUndo(car);
            bool executed = false;
            if (command.action == TestHit) executed = hit(simulator.location, simulator.strength);
            else for (unsigned round = 0; round < 3; ++round)
                for (unsigned direction = 0; direction < 8; ++direction)
                    executed |= hit(static_cast<ImpactLocation>(direction), MaxTestStrength, true);
            if (executed) controls.undo = std::move(previous);
            message = !executed ? L"等待游戏载入车型" : command.action == TestHit ? L"执行模拟撞击" : L"已执行 24 次极限撞击";
            break;
        }
        case RepeatDamage:
            if (controls.remainingRepeats) {
                controls.remainingRepeats = 0;
                message = L"已停止重复撞击";
            } else if (simulator.frozen) message = L"车损冻结中，无法开始重复撞击";
            else {
                controls.remainingRepeats = 8;
                controls.nextRepeat = GetTickCount64();
                message = L"开始重复撞击，共 8 次";
            }
            break;
        case CustomHit: {
            const Vec3 direction = damage::Normalize(command.direction);
            if (!Finite(command.point) || !Finite(direction) || damage::Length(direction) < 0.5f) {
                message = L"撞击方向必须是有效的非零向量";
                break;
            }
            simulator.customPoint = command.point;
            simulator.customDirection = direction;
            simulator.location = ImpactLocation::Custom;
            message = L"已选择自定义撞击";
            break;
        }
        case SelectLocation:
            simulator.location = command.location;
            message = telemetry::DescribeHitLocation(command.location);
            break;
        case AdjustStrength:
            simulator.strength = std::clamp(simulator.strength + command.strengthDelta, 0.5f, MaxTestStrength);
            message = command.strengthDelta < 0 ? L"已降低撞击强度" : L"已增加撞击强度";
            break;
        case UpdateSettings: {
            const auto& settings = command.settings;
            if (!(settings.threshold >= 0.5f && settings.threshold <= 50.0f &&
                settings.depthPerStrength >= 0.0001f && settings.depthPerStrength <= 0.1f &&
                settings.maxDepth > 0 && settings.maxDepth <= damage::MaxImpactDepth)) {
                message = L"设置超出允许范围";
                break;
            }
            impactSettings = settings;
            impactSettings.maxDepth = std::min(settings.maxDepth, configuredImpactDepth);
            message = settings.maxDepth > configuredImpactDepth ? L"单次凹陷已限制在 INI 设定的上限" : L"已更新碰撞算法参数";
            break;
        }
        case DamagePart: case RepairPart: case LoosenPart: case DropSelected: {
            if (simulator.frozen && command.action != RepairPart) { message = L"车损冻结中，部件操作未执行"; break; }
            auto previous = CaptureUndo(car);
            if (!ChangePart(renderInfo, car, body, command)) { message = L"当前部件不支持这项操作"; break; }
            controls.undo = std::move(previous);
            controls.showStock = false;
            message = command.action == RepairPart ? L"已修复选中部件" : command.action == DamagePart ? L"已损坏选中部件" :
                command.action == LoosenPart ? L"已松动选中部件" : L"已让选中部件脱落";
            break;
        }
        }
        RecordOperation(key, message);
    }
    if (controls.remainingRepeats && !simulator.frozen && GetTickCount64() >= controls.nextRepeat) {
        auto previous = CaptureUndo(car);
        if (hit(simulator.location, simulator.strength)) {
            controls.undo = std::move(previous);
            --controls.remainingRepeats;
            RecordOperation(0, controls.remainingRepeats ? L"执行重复撞击" : L"重复撞击完成");
        }
        controls.nextRepeat = GetTickCount64() + 500;
    }
    ApplyLampMask(renderInfo, car, controls.showStock ? 0 : car.brokenLamps);
    return discardPending;
}

CarDamageState* UpdateCarDamage(void* renderInfo, bool isPlayer, mw::PVehicle* player, uint32_t playerId) {
    PendingCar pending;
    uint32_t version;
    {
        const std::scoped_lock lock(impactsMutex);
        version = restartVersion;
        auto found = pendingCars.find(renderInfo);
        if (found != pendingCars.end()) {
            pending = std::move(found->second);
            pendingCars.erase(found);
        }
    }
    if (renderRestartVersion != version) {
        while (!cars.empty()) RetireCar(cars.begin()->first);
        controls = {};
        renderRestartVersion = version;
    }
    if (isPlayer && (controls.worldId != playerId || controls.renderInfo != renderInfo)) controls = {playerId, renderInfo};
    auto state = cars.find(renderInfo);
    if (state != cars.end() && pending.worldId && state->second->worldId != pending.worldId) {
        RetireCar(renderInfo);
        state = cars.end();
    }
    if (state == cars.end()) {
        if (!isPlayer && pending.impacts.empty()) return nullptr;
        auto created = std::make_unique<CarDamageState>();
        created->worldId = pending.worldId ? pending.worldId : playerId;
        state = cars.emplace(renderInfo, std::move(created)).first;
    }

    auto& car = *state->second;
    if (pending.sim) car.sim = pending.sim;
    if (!car.sim && isPlayer && player)
        if (auto* sim = player->GetSimable()) car.sim = reinterpret_cast<mw::HSIMABLE__*>(sim->_mHandle);
    if (!car.measurements.limits.enabled) {
        auto measured = pending.measurements;
        if (!measured.limits.enabled && isPlayer && player) measured = MeasureVehicle(player);
        if (measured.wheelMask) car.measurements = measured;
        if (measured.limits.enabled)
            Log("crush limits world=%u front=%.3f rear=%.3f front_radius=%.3f side=%.3f roof=%.3f\n", car.worldId,
                measured.limits.frontX, measured.limits.rearX, measured.frontRadius, measured.limits.side, measured.limits.roof);
    }
    UpdateMeshes(renderInfo, car);
    for (const Impact& impact : pending.impacts) car.frameImpacts.push_back(impact);
    return &car;
}
using Render = bool (__thiscall*)(void*, void*, const void*, const void*, void*, void*, void*,
    uint32_t, int, int, float, int, int);
using Queue = int (__cdecl*)(const MeshGroup*, const Solid*, uint32_t, void*, void**, const float*,
    void*, void*, uint32_t);
using Flush = int (__cdecl*)();
using Collision = uintptr_t (__cdecl*)(const CollisionInfo&);
using WorldCollisionSolver = bool (__thiscall*)(void*, const void*, int);
using PairCollisionSolver = bool (__thiscall*)(void*, void*, const void*, int);
using CollisionEvent = void* (__thiscall*)(void*, CollisionPayload);
using CollisionDispatch = void (__thiscall*)(void*);
using Restart = void* (__thiscall*)(void*);
using Destroy = void* (__thiscall*)(void*);
using RenderPart = uintptr_t (__thiscall*)(void*, void*, void*, const float*, void*, uint32_t);
using ConnUpdate = void (__thiscall*)(void*, const void*, float);
using WorldModelRender = int (__thiscall*)(void*, void*, int);
using WorldModelDestroy = void (__thiscall*)(void*);
using ViewRender = char (__thiscall*)(void*, void*, const float*, void*, uint32_t, uint32_t);
Render renderOriginal;
Queue queueOriginal;
Flush flushOriginal;
Collision collisionOriginal;
WorldCollisionSolver worldCollisionSolverOriginal;
PairCollisionSolver pairCollisionSolverOriginal;
CollisionEvent collisionEventOriginal;
CollisionDispatch collisionDispatchOriginal;
Restart restartOriginal;
Destroy destroyOriginal;
RenderPart renderPartOriginal;
ConnUpdate connUpdateOriginal;
WorldModelRender worldModelRenderOriginal;
WorldModelDestroy worldModelDestroyOriginal;
ViewRender viewRenderOriginal;

class GlassTextures {
public:
    GlassTextures(void* car, unsigned broken) : car_(car) {
        using SetGlass = void (__thiscall*)(void*, bool, uint32_t, uint32_t, uint32_t);
        const auto set = reinterpret_cast<SetGlass>(0x737C80);
        mask_ = broken | ((broken & 2u) ? 1u << 6 : 0);
        for (unsigned i = 0; i < textures_.size(); ++i) {
            if (!(mask_ & (1u << i))) continue;
            textures_[i] = Slot(i);
            set(car, true, 13 + i, textures_[i][1], 0x0A155545);
        }
    }
    ~GlassTextures() {
        for (unsigned i = 0; i < textures_.size(); ++i) {
            if (mask_ & (1u << i)) Slot(i) = textures_[i];
        }
    }

private:
    using Replacement = std::array<uint32_t, 3>;
    Replacement& Slot(unsigned i) { return MutableField<Replacement>(car_, 0x23C + (13 + i) * 12); }
    void* car_;
    unsigned mask_ = 0;
    std::array<Replacement, 7> textures_{};
};

damage::Matrix CarFrame(const float* position, const float* orientation) {
    damage::Matrix frame;
    std::copy_n(orientation, frame.size(), frame.begin());
    std::copy_n(position, 3, frame.begin() + 12);
    frame[15] = 1.0f;
    return frame;
}

bool __fastcall RenderHook(void* car, void*, void* view, const float* position, const float* carMatrix,
    void* wheelMatrices, void* tires, void* brakes, uint32_t flags, int unknown, int reflection,
    float shadowScale, int tireLod, int carLod) {
    const RenderPass previous = submittingPass;
    auto* player = mw::PVehicleEx::GetPlayerInstance();
    const uint32_t playerId = player ? player->GetWorldID() : 0;
    const bool isPlayer = playerId && car == FindCarRenderInfo(playerId);
    auto* state = UpdateCarDamage(car, isPlayer, player, playerId);
    alignas(16) damage::Matrix frame;
    const float* body = nullptr;
    if (state && position && carMatrix) {
        frame = CarFrame(position, carMatrix);
        body = frame.data();
    }
    const bool showStock = state && state->worldId == controls.worldId && controls.showStock;
    submittingPass = {state, body, reflection, carLod, false, showStock};
    submittingPass.renderInfo = car;
    bool result;
    {
        const GlassTextures glass(car, state && !showStock ? state->crackedGlass : 0);
        result = renderOriginal(car, view, position, carMatrix, wheelMatrices, tires, brakes,
            flags, unknown, reflection, shadowScale, tireLod, carLod);
    }
    submittingPass = previous;
    if (state && cars.count(car)) {
        bool discardPending = false;
        if (isPlayer && body) {
            std::array<PlayerAction, 40> actions;
            const auto count = ReadPlayerActions(playerId, actions);
            discardPending = RunPlayerActions(car, *state, body, actions, count) || controls.simulator.frozen;
        }
        if (discardPending) state->frameImpacts.clear();
        while (!state->frameImpacts.empty()) {
            auto impact = state->frameImpacts.front();
            state->frameImpacts.pop_front();
            impact.dent.depth = DepthForStrength(impact.strength, impactSettings);
            if (isPlayer && TelemetryEnabled()) controls.undo = CaptureDamage(*state, false);
            ProcessImpact(car, *state, impact, body);
        }
        AnimateJoints(car, *state, body);
    }
    return result;
}

void __fastcall ConnUpdateHook(void* connection, void*, const void* update, float dt) {
    connUpdateOriginal(connection, update, dt);
    if (Field<int>(connection, 0x28) < 2) return;
    void* renderInfo = Field<void*>(connection, 0x44);
    const auto found = cars.find(renderInfo);
    if (found == cars.end()) return;
    auto& car = *found->second;
    // The native connection update replaces the mask from its current physics packet.
    car.appliedLamps = 0;
    ApplyLampMask(renderInfo, car, car.worldId == controls.worldId && controls.showStock ? 0 : car.brokenLamps);
}

struct WheelDraw {
    unsigned index;
    bool spins;
};

WheelDraw DrawnWheel(uintptr_t caller) {
    switch (caller) {
    case 0x74F665: return {0, true};
    case 0x74F80C: return {1, true};
    case 0x74F9FD:
    case 0x74FA4E: return {2, true};
    case 0x74FC58:
    case 0x74FCA7: return {3, true};
    case 0x74FFD6: return {0, false};
    case 0x750186: return {1, false};
    case 0x750340: return {2, false};
    case 0x7504B1:
    case 0x75051F: return {3, false};
    default: return {4, false};
    }
}

float* AllocateFrameMatrix() {
    return reinterpret_cast<float* (__cdecl*)(int)>(0x405ED0)(1);
}

void ApplyPartPose(float* destination, const float* source, const float* body, const damage::Matrix& local) {
    std::copy_n(source, 16, destination);
    const auto basis = damage::Basis(body);
    const auto inverse = damage::Transpose(basis);
    const auto change = damage::Basis(local.data());
    const auto worldChange = damage::Compose(inverse, damage::Compose(change, basis));
    damage::SetBasis(destination, damage::Compose(damage::Basis(source), worldChange));
    const Vec3 relative = damage::Transform({source[12]-body[12],source[13]-body[13],source[14]-body[14]}, inverse);
    const Vec3 origin = ToWorld(damage::Transform(relative, change) + Vec3{local[12],local[13],local[14]}, body);
    destination[12] = origin.x;
    destination[13] = origin.y;
    destination[14] = origin.z;
}

const float* MovedPartMatrix(const float* source, size_t index, const CarDamageState& car) {
    const float* body = submittingPass.body;
    if (!source || !body) return source;
    const int parent = HangingParts[index].parent;
    const auto& child = car.joints[index];
    if (!child.loose && (parent < 0 || !car.joints[parent].loose)) return source;
    float* destination = AllocateFrameMatrix();
    if (!destination) return source;
    ApplyPartPose(destination, source, body, AttachedJointPose(car, index));
    return destination;
}

const float* BendWheelMatrix(const float* matrix, uintptr_t caller) {
    if (submittingPass.car && !submittingPass.showStock && submittingPass.body && matrix) {
        const auto wheel = DrawnWheel(caller);
        if (wheel.index < 4 && submittingPass.car->wheelDamage[wheel.index] > 0) {
            if (float* changed = AllocateFrameMatrix()) {
                std::copy_n(matrix, 16, changed);
                const float side = wheel.index % 2 == 0 ? 1.0f : -1.0f;
                damage::BendWheel(changed, submittingPass.body, submittingPass.car->wheelDamage[wheel.index],
                    side, wheel.spins);
                matrix = changed;
            }
        }
    }
    return matrix;
}

uintptr_t __fastcall RenderPartHook(void* car, void*, void* view, void* part,
    const float* matrix, void* lights, uint32_t flags) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    return renderPartOriginal(car, view, part, BendWheelMatrix(matrix, caller), lights, flags);
}

bool HasPositionMarker(const Solid* solid, const void* marker) {
    const auto base = Field<uintptr_t>(solid, 0x80);
    const auto address = reinterpret_cast<uintptr_t>(marker);
    const int count = Field<int8_t>(solid, 0x1B);
    constexpr size_t MarkerBytes = 0x50;
    return base && count > 0 && address >= base && address - base < static_cast<size_t>(count) * MarkerBytes &&
        (address - base) % MarkerBytes == 0;
}

size_t PlateParent(const void* renderInfo, const CarDamageState& car, size_t ordinal) {
    if (!renderInfo) return SIZE_MAX;
    const auto* end = static_cast<const unsigned char*>(renderInfo) + 0x234;
    const void* node = Field<const void*>(end, 0);
    for (size_t i = 0; node && node != end && i < ordinal; ++i) node = Field<const void*>(node, 0);
    if (!node || node == end) return SIZE_MAX;
    const auto* marker = Field<const void*>(node, 0x10);
    const int lod = Field<int>(renderInfo, 0x1628);
    if (!marker || lod < 0 || lod >= 5) return SIZE_MAX;
    for (size_t index : {FrontBumperJoint, RearBumperJoint, TrunkJoint}) {
        const auto& parent = HangingParts[index];
        for (const auto slot : {parent.slot, parent.alternate}) {
            const auto* solid = PartSolid(renderInfo, slot, lod);
            if (solid && JointForMesh(car, solid) == index && HasPositionMarker(solid, marker)) return index;
        }
    }
    return SIZE_MAX;
}

MountedPlate* PlateMesh(RenderPass& pass, const void* model, const float* matrix) {
    // CarRenderInfo draws the same plate model once for each marker, in list order.
    const size_t index = pass.plateDraws++;
    if (!model || !matrix) return nullptr;
    auto& car = *pass.car;
    auto& plates = car.plates;
    if (index >= plates.size()) plates.resize(index + 1);
    auto& mount = plates[index];
    auto& plate = mount.mesh;
    const auto* solid = Field<const Solid*>(model, 0xC);
    const size_t parent = PlateParent(pass.renderInfo, car, index);
    if (plate && (!solid || !plate->IsCurrent(solid) || mount.parent != parent)) retiredParts.push_back(std::move(plate));
    mount.parent = parent;
    if (!solid) return nullptr;

    if (plate) {
        if (auto refined = plate->RefinedCopy()) {
            ReplayImpacts(car, *refined, mount.parent, true);
            retiredParts.push_back(std::move(plate));
            plate = std::move(refined);
        }
    } else {
        auto mesh = std::make_unique<DamageMesh>(solid, CloseLod);
        mesh->SamplePlacement(matrix, pass.body);
        if (!mesh->Placement().sampled || !mesh->Read()) return nullptr;
        ReplayImpacts(car, *mesh, mount.parent, true);
        const Vec3 p = mesh->Placement().origin;
        Log("plate marker world=%u index=%zu parent=%d origin=(%.2f %.2f %.2f)\n", car.worldId, index,
            parent == SIZE_MAX ? -1 : static_cast<int>(parent), p.x, p.y, p.z);
        plate = std::move(mesh);
    }
    return &mount;
}

char __fastcall ViewRenderHook(void* view, void*, void* model, const float* matrix,
    void* lights, uint32_t flags, uint32_t aux) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    if (caller == PlateMarkerReturn && submittingPass.car && submittingPass.body && !submittingPass.detachedPart) {
        auto* previous = submittingPass.plateMesh;
        auto* plate = PlateMesh(submittingPass, model, matrix);
        if (plate && plate->parent != SIZE_MAX && !submittingPass.showStock) {
            const auto& car = *submittingPass.car;
            if (car.joints[plate->parent].detached) return 0;
            matrix = MovedPartMatrix(matrix, plate->parent, car);
        }
        submittingPass.plateMesh = plate ? plate->mesh.get() : nullptr;
        const auto result = viewRenderOriginal(view, model, matrix, lights, flags, aux);
        submittingPass.plateMesh = previous;
        return result;
    }
    if (model && matrix && submittingPass.car && !submittingPass.detachedPart) {
        auto& car = *submittingPass.car;
        const auto* solid = Field<const Solid*>(model, 0xC);
        const auto mesh = car.parts.find(solid);
        if (mesh != car.parts.end()) PlaceMesh(car, solid, *mesh->second, matrix, submittingPass.body);
        const auto binding = car.jointForSolid.find(solid);
        if (!submittingPass.showStock && binding != car.jointForSolid.end()) {
            const size_t index = binding->second;
            const auto* moved = MovedPartMatrix(matrix, index, car);
            if (moved != matrix && !(car.reportedLooseParts & (1u << index))) {
                car.reportedLooseParts |= 1u << index;
                Log("loose part pose world=%u part=%zu reflection=%d lod=%d angle=%.2f\n",
                    car.worldId, index, submittingPass.reflection, submittingPass.lod, car.joints[index].angle);
            }
            matrix = moved;
        }
    }
    return viewRenderOriginal(view, model, BendWheelMatrix(matrix, caller), lights, flags, aux);
}

int __cdecl QueueHook(const MeshGroup* group, const Solid* solid, uint32_t flags, void* shader,
    void** textures, const float* localToWorld, void* lights, void* material, uint32_t aux) {
    const Overlay* overlay = nullptr;
    size_t groupIndex = SIZE_MAX;
    if (submittingPass.car) {
        auto& car = *submittingPass.car;
        auto* mesh = submittingPass.plateMesh;
        if (!mesh || !mesh->IsCurrent(solid)) {
            const auto found = car.parts.find(solid);
            mesh = found == car.parts.end() ? nullptr : found->second.get();
            if (mesh && !submittingPass.detachedPart) PlaceMesh(car, solid, *mesh, localToWorld, submittingPass.body);
        }
        if (submittingPass.showStock) return queueOriginal(group, solid, flags, shader, textures, localToWorld, lights, material, aux);
        const auto binding = car.jointForSolid.find(solid);
        if (binding != car.jointForSolid.end() && !submittingPass.detachedPart) {
            const size_t index = binding->second;
            const int parent = HangingParts[index].parent;
            if (car.joints[index].detached || (parent >= 0 && car.joints[parent].detached)) return 0;
        }
        if (mesh) {
            groupIndex = mesh->GroupIndex(group);
            if (groupIndex != SIZE_MAX && textures && textures[0] && !Field<uint8_t>(textures[0], 0x56))
                overlay = mesh->Overlays();
            const MeshGroup* replacement = mesh->Substitute(group, solid);
            const unsigned pass = submittingPass.reflection ? 2 : 1;
            if (replacement != group && !(car.reportedPasses & pass)) {
                Log("private mesh queue world=%u reflection=%d lod=%d\n",
                    car.worldId, submittingPass.reflection, submittingPass.lod);
                car.reportedPasses |= pass;
            }
            group = replacement;
        }
    }
    const int result = queueOriginal(group, solid, flags, shader, textures, localToWorld, lights, material, aux);
    if (overlay) {
        const auto& scratches = ScratchTextures();
        std::array<void*, 5> scratchSlots;
        std::copy_n(textures, scratchSlots.size(), scratchSlots.begin());
        const auto hash = reinterpret_cast<uint32_t (__cdecl*)(const char*)>(0x460BF0);
        using Material = void* (__cdecl*)(uint32_t);
        void* scratchMaterial = reinterpret_cast<Material>(0x502820)(hash("MAGGUNMETAL"));
        for (size_t i = 0; i < scratches.size(); ++i) {
            const auto& decal = overlay->groups[groupIndex][i];
            if (!decal.triangles) continue;
            scratchSlots[0] = scratches[i];
            queueOriginal(&decal, &overlay->solid, flags, shader, scratchSlots.data(), localToWorld, lights,
                scratchMaterial ? scratchMaterial : material, aux);
        }
    }
    return result;
}

damage::Matrix MountPose(const damage::Rotation& rotation, Vec3 origin) {
    damage::Matrix pose{1,0,0,0, 0,1,0,0, 0,0,1,0, origin.x,origin.y,origin.z,1};
    damage::SetBasis(pose.data(), rotation);
    return pose;
}

damage::Matrix CarriedPose(const MeshPlacement& child, const DetachedPart& carrier, const damage::Joint* hinge = nullptr) {
    auto childPose = MountPose(child.rotation, child.origin);
    if (hinge && hinge->loose) childPose = ComposePose(childPose, damage::JointMatrix(*hinge));
    const auto inverse = damage::Transpose(carrier.mounting.rotation);
    const auto carToCarrier = MountPose(inverse, damage::Transform(carrier.mounting.origin * -1.0f, inverse));
    return ComposePose(ComposePose(childPose, carToCarrier), WorldPose(carrier));
}

void DrawCarriedParts(CarDamageState& car, size_t parent, void* view, int flags) {
    const auto* renderInfo = FindCarRenderInfo(car.worldId);
    const auto found = cars.find(renderInfo);
    if (found == cars.end() || found->second.get() != &car) return;
    const auto& carrier = car.debris[parent];
    using RenderModel = int (__thiscall*)(void*, const void*, void*, int, void*, const float*);
    const auto draw = reinterpret_cast<RenderModel>(0x73B9C0);
    for (size_t i = 0; i < std::size(HangingParts); ++i) {
        if (HangingParts[i].parent != static_cast<int>(parent) || car.joints[i].detached) continue;
        const auto* model = BoundModel(renderInfo, HangingParts[i]);
        if (!model) continue;
        const auto mesh = car.parts.find(Field<const Solid*>(model, 0xC));
        if (mesh == car.parts.end() || !mesh->second->Placement().sampled) continue;
        alignas(16) const auto pose = CarriedPose(mesh->second->Placement(), carrier, &car.joints[i]);
        draw(carrier.model, model, view, flags, nullptr, pose.data());
    }
    const int lod = Field<int>(renderInfo, 0x1628);
    if (car.plates.empty() || lod < 0 || lod >= 5) return;
    const auto* plateModel = PartModel(renderInfo, Slot::LicensePlate, lod);
    if (!plateModel) return;
    const auto* plateSolid = Field<const Solid*>(plateModel, 0xC);
    for (size_t i = 0; i < car.plates.size(); ++i) {
        const auto& plate = car.plates[i];
        if (!plate.mesh || !plate.mesh->IsCurrent(plateSolid) || plate.parent != parent ||
            PlateParent(renderInfo, car, i) != parent) continue;
        alignas(16) const auto pose = CarriedPose(plate.mesh->Placement(), carrier);
        submittingPass.plateMesh = plate.mesh.get();
        draw(carrier.model, plateModel, view, flags, nullptr, pose.data());
        submittingPass.plateMesh = nullptr;
    }
}

int __fastcall WorldModelRenderHook(void* model, void*, void* view, int flags) {
    const auto found = debrisOwners.find(model);
    if (found == debrisOwners.end()) return worldModelRenderOriginal(model, view, flags);
    const auto [car, index] = found->second;
    if (car->worldId == controls.worldId && controls.showStock) return 0;
    const RenderPass previous = submittingPass;
    submittingPass = {car, nullptr, 0, CloseLod, true};
    const int result = worldModelRenderOriginal(model, view, flags);
    if (!flags) DrawCarriedParts(*car, index, view, flags);
    submittingPass = previous;
    return result;
}

void __fastcall WorldModelDestroyHook(void* model, void*) {
    const auto found = debrisOwners.find(model);
    if (found != debrisOwners.end()) {
        auto& [car, i] = found->second;
        car->debris[i].model = nullptr;
        debrisOwners.erase(found);
    }
    worldModelDestroyOriginal(model);
}

void AdvanceDebris() {
    static float previous = 0;
    const float time = reinterpret_cast<float (__cdecl*)()>(0x6E8DE0)();
    const float dt = std::clamp(time - previous, 0.0f, 0.1f);
    previous = time;
    if (dt <= 0) return;
    for (auto i = debrisOwners.begin(); i != debrisOwners.end();) {
        const auto [car, index] = (i++)->second;
        auto& debris = car->debris[index];
        auto* sim = FindSimable(car->sim);
        if (!sim || debris.age >= 120.0f || damage::Length(debris.position - ArtWorld(sim->GetPosition())) > 80.0f) {
            RemoveDebris(debris);
        } else {
            StepDebris(debris, sim, dt);
        }
    }
}

void MeasurePlayerParts(void* renderInfo, const CarDamageState& car, telemetry::Snapshot& frame) {
    using namespace damage;
    const auto sampledHit = frame.collisions.contactCount;
    const auto* shell = FindShellMesh(renderInfo, car, false);
    if (shell) shell->MeasureParts(frame.parts, GeometryCount, sampledHit);
    const auto base = car.parts.find(PartSolid(renderInfo, Slot::Base, CloseLod));
    if (base != car.parts.end() && base->second.get() != shell && base->second->Placement().sampled)
        base->second->MeasureParts(frame.parts, GeometryCount, sampledHit);
    constexpr std::array<int, GeometryCount> bindings{0, 4, -1, -1, 6, 7, 5, 1, 2, 3, 8};
    for (size_t i = 0; i < bindings.size(); ++i) {
        const int joint = bindings[i];
        if (joint < 0) continue;
        const auto* model = BoundModel(renderInfo, HangingParts[joint]);
        const auto* solid = model ? Field<const Solid*>(model, 0xC) : nullptr;
        if (!solid || JointForMesh(car, solid) != static_cast<size_t>(joint)) continue;
        const auto mesh = car.parts.find(solid);
        if (mesh != car.parts.end()) mesh->second->MeasureParts(frame.parts, static_cast<GeometryPart>(i), sampledHit);
        auto& part = frame.parts[i];
        part.hasJoint = true;
        part.loose = car.joints[joint].loose && !car.joints[joint].detached;
        part.detached = car.joints[joint].detached;
    }
}

void UpdateTelemetry() {
    if (!TelemetryEnabled()) return;
    static uint64_t previous = 0;
    const uint64_t now = GetTickCount64();
    if (now - previous < telemetry::RefreshMs) return;
    previous = now;

    telemetry::Snapshot frame;
    frame.tick = now;
    frame.restarts = renderRestartVersion;
    frame.dentThreshold = impactSettings.threshold;
    frame.simulator.settings = impactSettings;
    frame.simulator.maxDepthLimit = configuredImpactDepth;
    if (auto* player = mw::PVehicleEx::GetPlayerInstance()) {
        frame.worldId = player->GetWorldID();
        mw::IVehicle* vehicle = player;
        if (const char* name = vehicle->GetVehicleName())
            strncpy_s(frame.carName.data(), frame.carName.size(), name, _TRUNCATE);
        if (auto* sim = player->GetSimable())
            if (auto* body = sim->GetRigidBody()) frame.speedKph = SpeedKph(body->GetLinearVelocity());
        if (frame.worldId == controls.worldId) {
            frame.showStock = controls.showStock;
            if (controls.panelStats) frame.controls = *controls.panelStats;
            frame.simulator.input = controls.simulator;
            frame.simulator.hasSnapshot = controls.snapshot.has_value();
            frame.simulator.canUndo = controls.undo.has_value();
            frame.simulator.repeating = controls.remainingRepeats != 0;
        }
        auto* renderInfo = FindCarRenderInfo(frame.worldId);
        if (renderInfo) {
            constexpr std::array<std::pair<Slot, unsigned>, 4> lamps{{
                {Slot::LeftHeadlight, 1}, {Slot::RightHeadlight, 2}, {Slot::LeftBrakelight, 8}, {Slot::RightBrakelight, 16}
            }};
            for (auto [slot, mask] : lamps) if (PartSolid(renderInfo, slot, CloseLod)) frame.visibleLamps |= mask;
            for (size_t i = 0; i < GlassSlots.size(); ++i)
                if (PartSolid(renderInfo, GlassSlots[i], CloseLod)) frame.visibleGlass |= 1u << i;
        }
        const auto state = cars.find(renderInfo);
        if (state != cars.end() && state->second->worldId == frame.worldId) {
            const auto& car = *state->second;
            frame.lampMask = car.brokenLamps;
            frame.glassMask = car.crackedGlass;
            frame.wheels = car.wheelDamage;
            frame.wheelMask = car.measurements.wheelMask;
            if (car.collisionStats) frame.collisions = *car.collisionStats;
            MeasurePlayerParts(renderInfo, car, frame);
            for (const auto& joint : car.joints) {
                frame.loose += joint.loose && !joint.detached;
                frame.detached += joint.detached;
            }
        }
    }
    telemetry::Publish(frame);
}

int __cdecl FlushHook() {
    const int result = flushOriginal();
    if (!submittingPass.car && !*reinterpret_cast<const uint32_t*>(QueuedDrawCount)) {
        retiredCars.clear();
        retiredParts.clear();
        retiredOverlays.clear();
        AdvanceRefinement();
        AdvanceDebris();
        UpdateTelemetry();
    }
    return result;
}

enum class SolvePath { None, World, Object, StaticObject };

struct SolvedCollision {
    SolvePath path = SolvePath::None;
    std::array<Vec3, 2> velocityChanges{};
    float normalImpulse = 0;
};

thread_local SolvedCollision pendingSolve;
std::mutex solvedEventsMutex;
std::unordered_map<const void*, std::array<Vec3, 2>> solvedEvents;
thread_local const std::array<Vec3, 2>* dispatchVelocityChanges = nullptr;

constexpr size_t SolverVelocity = 0x98;
constexpr size_t SolverImmobile = 0xC8;
constexpr size_t SolverInverseMass = 0xD4;
constexpr size_t SolverNormalImpulse = 0xF0;

Vec3 SolverVelocityChange(const void* body, Vec3 before) {
    const float inverseMass = Field<float>(body, SolverInverseMass);
    if (Field<uint8_t>(body, SolverImmobile) || !std::isfinite(inverseMass) || inverseMass <= 0) return {};
    return Field<Vec3>(body, SolverVelocity) - before;
}

bool __fastcall WorldCollisionSolverHook(void* body, void*, const void* contact, int iterations) {
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != 0x69968C)
        return worldCollisionSolverOriginal(body, contact, iterations);

    pendingSolve = {};
    const Vec3 before = Field<Vec3>(body, SolverVelocity);
    const bool solved = worldCollisionSolverOriginal(body, contact, iterations);
    if (solved) pendingSolve = {SolvePath::World, {SolverVelocityChange(body, before), {}},
        damage::Length(Field<Vec3>(body, SolverNormalImpulse))};
    return solved;
}

bool __fastcall PairCollisionSolverHook(void* bodyA, void*, void* bodyB, const void* contact, int iterations) {
    const auto caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
    SolvePath path;
    switch (caller) {
    case 0x698AAE: path = SolvePath::Object; break;
    case 0x6991EB: path = SolvePath::StaticObject; break;
    default: return pairCollisionSolverOriginal(bodyA, bodyB, contact, iterations);
    }

    pendingSolve = {};
    const Vec3 beforeA = Field<Vec3>(bodyA, SolverVelocity);
    const Vec3 beforeB = Field<Vec3>(bodyB, SolverVelocity);
    const bool solved = pairCollisionSolverOriginal(bodyA, bodyB, contact, iterations);
    if (solved) pendingSolve = {path, {SolverVelocityChange(bodyA, beforeA), SolverVelocityChange(bodyB, beforeB)},
        damage::Length(Field<Vec3>(bodyA, SolverNormalImpulse))};
    return solved;
}

bool MatchesSolve(const CollisionInfo& collision, SolvePath path, const SolvedCollision& solve) {
    const auto eventType = path == SolvePath::Object ? CollisionType::Object : CollisionType::World;
    return solve.path == path && collision.type == eventType && std::isfinite(collision.force) && collision.force > 0 &&
        std::fabs(solve.normalImpulse - collision.force) <= std::max(0.001f, 0.002f * collision.force);
}

// ECollision takes the entire Info by value. Use the event itself to associate the constructor's
// solver result with the fresh Info copy the game makes while destroying and dispatching it.
void* __fastcall CollisionEventHook(void* event, void*, CollisionPayload payload) {
    SolvePath path;
    switch (reinterpret_cast<uintptr_t>(_ReturnAddress())) {
    case 0x698E42: path = SolvePath::Object; break;
    case 0x699C8B: path = SolvePath::World; break;
    case 0x6A74DD: path = SolvePath::StaticObject; break;
    default: return collisionEventOriginal(event, payload);
    }

    const auto solve = pendingSolve;
    pendingSolve = {};
    void* const result = collisionEventOriginal(event, payload);
    if (MatchesSolve(Field<CollisionInfo>(event, 8), path, solve)) {
        const std::scoped_lock lock(solvedEventsMutex);
        solvedEvents.insert_or_assign(event, solve.velocityChanges);
    }
    return result;
}

void __fastcall CollisionDispatchHook(void* event, void*) {
    std::array<Vec3, 2> velocityChanges{};
    {
        const std::scoped_lock lock(solvedEventsMutex);
        const auto found = solvedEvents.find(event);
        if (found != solvedEvents.end()) {
            velocityChanges = found->second;
            solvedEvents.erase(found);
        }
    }
    const auto* previous = dispatchVelocityChanges;
    dispatchVelocityChanges = &velocityChanges;
    collisionDispatchOriginal(event);
    dispatchVelocityChanges = previous;
}

uintptr_t __cdecl CollisionHook(const CollisionInfo& collision) {
    constexpr std::array<Vec3, 2> noSolve{};
    const bool usesEvent = reinterpret_cast<uintptr_t>(_ReturnAddress()) == 0x637DE9 && dispatchVelocityChanges;
    CaptureImpact(collision, usesEvent ? *dispatchVelocityChanges : noSolve);
    return collisionOriginal(collision);
}

void* __fastcall RestartHook(void* event, void*) {
    {
        const std::scoped_lock lock(impactsMutex);
        renderRestartVersion = ++restartVersion;
        pendingCars.clear();
    }
    while (!cars.empty()) RetireCar(cars.begin()->first);
    controls = {};
    if (TelemetryEnabled()) {
        std::array<damage::PanelCommand, 32> abandoned;
        telemetry::TakeActions(abandoned);
        telemetry::Snapshot frame{.tick = GetTickCount64(), .restarts = renderRestartVersion, .dentThreshold = impactSettings.threshold};
        frame.simulator.settings = impactSettings;
        frame.simulator.maxDepthLimit = configuredImpactDepth;
        telemetry::Publish(frame);
    }
    Log("race restart\n");
    return restartOriginal(event);
}

void* __fastcall DestroyHook(void* car, void*) {
    {
        const std::scoped_lock lock(impactsMutex);
        pendingCars.erase(car);
    }
    if (controls.renderInfo == car) controls = {};
    RetireCar(car);
    return destroyOriginal(car);
}

struct Hook {
    uintptr_t address;
    std::array<unsigned char, 6> signature;
    void* handler;
    void** trampoline;
};

bool InstallHooks() {
    const Hook hooks[] = {
        {0x74E160, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0}, reinterpret_cast<void*>(&RenderHook),
            reinterpret_cast<void**>(&renderOriginal)},
        {0x6E0AB0, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0}, reinterpret_cast<void*>(&QueueHook),
            reinterpret_cast<void**>(&queueOriginal)},
        {0x6E2F50, {0x8B, 0x0D, 0xDC, 0x2C, 0x98, 0x00}, reinterpret_cast<void*>(&FlushHook),
            reinterpret_cast<void**>(&flushOriginal)},
        {0x6F81C0, {0x57, 0x8B, 0x3D, 0xCC, 0x8E, 0x98}, reinterpret_cast<void*>(&CollisionHook),
            reinterpret_cast<void**>(&collisionOriginal)},
        {0x488830, {0x81, 0xEC, 0x9C, 0x01, 0x00, 0x00}, reinterpret_cast<void*>(&WorldCollisionSolverHook),
            reinterpret_cast<void**>(&worldCollisionSolverOriginal)},
        {0x488F70, {0x81, 0xEC, 0x54, 0x03, 0x00, 0x00}, reinterpret_cast<void*>(&PairCollisionSolverHook),
            reinterpret_cast<void**>(&pairCollisionSolverOriginal)},
        {0x6211D0, {0x56, 0x8B, 0xC1, 0x57, 0x8D, 0x78}, reinterpret_cast<void*>(&CollisionEventHook),
            reinterpret_cast<void**>(&collisionEventOriginal)},
        {0x637D30, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8}, reinterpret_cast<void*>(&CollisionDispatchHook),
            reinterpret_cast<void**>(&collisionDispatchOriginal)},
        {0x6308E0, {0x6A, 0xFF, 0x68, 0x68, 0x82, 0x87}, reinterpret_cast<void*>(&RestartHook),
            reinterpret_cast<void**>(&restartOriginal)},
        {0x7556C0, {0x6A, 0xFF, 0x68, 0x6F, 0x0F, 0x88}, reinterpret_cast<void*>(&DestroyHook),
            reinterpret_cast<void**>(&destroyOriginal)},
        {0x7387E0, {0x8B, 0x44, 0x24, 0x08, 0x85, 0xC0}, reinterpret_cast<void*>(&RenderPartHook),
            reinterpret_cast<void**>(&renderPartOriginal)},
        {0x7564C0, {0x56, 0x8B, 0xF1, 0x83, 0x7E, 0x28}, reinterpret_cast<void*>(&ConnUpdateHook),
            reinterpret_cast<void**>(&connUpdateOriginal)},
        {0x7536B0, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0}, reinterpret_cast<void*>(&WorldModelRenderHook),
            reinterpret_cast<void**>(&worldModelRenderOriginal)},
        {0x753650, {0x56, 0x8B, 0xF1, 0x57, 0x8B, 0x7E}, reinterpret_cast<void*>(&WorldModelDestroyHook),
            reinterpret_cast<void**>(&worldModelDestroyOriginal)},
        {0x6DA9B0, {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0}, reinterpret_cast<void*>(&ViewRenderHook),
            reinterpret_cast<void**>(&viewRenderOriginal)},
    };
    const auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (reinterpret_cast<uintptr_t>(base) != GameBase) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (pe->OptionalHeader.SizeOfImage != 0x678E4E) return false;
    for (const Hook& hook : hooks) {
        if (std::memcmp(reinterpret_cast<const void*>(hook.address), hook.signature.data(), hook.signature.size())) {
            Log("unexpected game code at %08lX\n", static_cast<unsigned long>(hook.address));
            return false;
        }
    }

    const MH_STATUS initialized = MH_Initialize();
    if (initialized != MH_OK && initialized != MH_ERROR_ALREADY_INITIALIZED) return false;
    size_t created = 0;
    bool queued = true;
    for (const Hook& hook : hooks) {
        void* address = reinterpret_cast<void*>(hook.address);
        MH_STATUS status = MH_CreateHook(address, hook.handler, hook.trampoline);
        if (status == MH_OK) {
            ++created;
            status = MH_QueueEnableHook(address);
        }
        if (status != MH_OK) {
            Log("hook error %08lX status=%d\n", static_cast<unsigned long>(hook.address), status);
            queued = false;
            break;
        }
    }
    if (queued && MH_ApplyQueued() == MH_OK) return true;
    for (size_t i = 0; i < created; ++i) MH_RemoveHook(reinterpret_cast<void*>(hooks[i].address));
    return false;
}
} // namespace
#endif

void InstallBumperDamage(HMODULE module) {
#if defined(_M_IX86)
    static std::once_flag initialized;
    std::call_once(initialized, [module] {
        pluginModule = module;
        auto mode = telemetry::Mode::Disabled;
        wchar_t filename[MAX_PATH];
        const DWORD length = GetModuleFileNameW(module, filename, MAX_PATH);
        if (length && length < MAX_PATH) {
            if (auto* extension = wcsrchr(filename, L'.')) {
                const size_t available = MAX_PATH - static_cast<size_t>(extension - filename);
                if (wcscpy_s(extension, available, L".log") == 0) _wfopen_s(&logFile, filename, L"w");
                if (wcscpy_s(extension, available, L".ini") == 0) {
                    LoadHotkeys(filename);
                    LoadDamageLimits(filename);
                    mode = telemetry::ReadMode(filename);
                }
            }
        }
        Log("damage limits impact=%.3f mm vertex=%.3f mm\n", configuredImpactDepth * 1000.0f,
            dentSettings.maxOffset * 1000.0f);
        telemetryMode.store(mode, std::memory_order_relaxed);
        const bool hooksReady = InstallHooks();
        Log(hooksReady ? "CrashingForeignCars: visual damage enabled\n" :
            "CrashingForeignCars: hooks disabled\n");
        telemetry::Start(mode, hooksReady);
    });
#endif
}
