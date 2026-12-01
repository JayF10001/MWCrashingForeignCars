#pragma once

#include "damage/BumperDamage.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace telemetry {

enum class Mode { Disabled, Inspector, Console };
inline constexpr wchar_t InspectorWindowClass[] = L"CrashingForeignCars.DamageInspector";
constexpr size_t HeatColumns = 12;
constexpr size_t HeatRows = 10;
constexpr float MovementThresholdMm = 0.1f;
constexpr unsigned RefreshMs = 125;

struct PartDamage {
    unsigned points = 0;
    unsigned moved = 0;
    float maximumMm = 0;
    float lastMm = 0;
    float movedSumMm = 0;
    bool estimated = false;
    bool hasJoint = false;
    bool loose = false;
    bool detached = false;
    std::array<uint16_t, HeatColumns * HeatRows> heat{};
};

struct Hit {
    uint64_t tick = 0;
    float strength = 0;
    float speedKph = 0;
    float depth = 0;
    damage::Vec3 point{};
    float maxStepSquared = 0;
    bool object = false;
    damage::Vec3 direction{};
};

struct ContactRecord {
    Hit hit;
    bool fixed = false;
};
constexpr size_t ContactCapacity = 64;

struct Operation {
    uint64_t tick = 0;
    std::array<wchar_t, 112> text{};
};

struct ControlStats {
    unsigned compareToggles = 0;
    std::array<Operation, 3> operations{};
};

struct Simulator {
    damage::SimulatorControls input;
    bool hasSnapshot = false;
    bool canUndo = false;
    bool repeating = false;
    damage::SimulatorSettings settings;
    float maxDepthLimit = damage::DefaultImpactDepth;
};

struct MeshSteps {
    size_t hit = 0;
    float maximumSquared = 0;
    std::array<float, damage::GeometryCount> byRegion{};
};

struct PlayerHits {
    unsigned contacts = 0;
    unsigned dents = 0;
    unsigned fixed = 0;
    Hit lastContact;
    Hit lastDent;
    Hit lastFixed;
};

struct CollisionStats {
    PlayerHits hits;
    size_t contactCount = 0;
    std::array<ContactRecord, ContactCapacity> contacts;
};

struct Snapshot {
    uint64_t tick = 0;
    uint32_t worldId = 0;
    uint32_t restarts = 0;
    std::array<char, 25> carName{};
    float speedKph = 0;
    float dentThreshold = 0;
    bool showStock = false;
    Simulator simulator;
    ControlStats controls;
    unsigned lampMask = 0;
    unsigned glassMask = 0;
    unsigned visibleLamps = 0;
    unsigned visibleGlass = 0;
    std::array<float, 4> wheels{};
    unsigned wheelMask = 0;
    size_t loose = 0;
    size_t detached = 0;
    CollisionStats collisions;
    std::array<PartDamage, damage::GeometryCount> parts;
};

Mode ReadMode(const wchar_t* iniPath);
void Start(Mode mode, bool hooksReady);
void Publish(const Snapshot& frame);
Snapshot ReadSnapshot();
void RequestAction(damage::PanelAction action);
void RequestAction(const damage::PanelCommand& command);
size_t TakeActions(std::array<damage::PanelCommand, 32>& commands);
bool RunInspector(bool hooksReady);
const wchar_t* DescribeHitLocation(damage::Vec3 point);
const wchar_t* DescribeHitLocation(damage::ImpactLocation location);

} // namespace telemetry
