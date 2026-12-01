#pragma once

#include <windows.h>

#include "Dent.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace damage {

enum GeometryPart : size_t {
    FrontBumper, Hood, RightFender, LeftFender, LeftDoor, RightDoor, Trunk, RearBumper,
    LeftMirror, RightMirror, Spoiler, GeometryCount
};

enum PanelAction : unsigned {
    TestHit = 1, CompareView = 2, SaveDamage = 4, RestoreDamage = 8, FreezeDamage = 16, RepairDamage = 32,
    UndoDamage = 64, RepeatDamage = 128, ExtremeDamage = 256, CustomHit = 512, DamagePart = 1024,
    RepairPart = 2048, LoosenPart = 4096, DropSelected = 8192, UpdateSettings = 16384,
    SelectLocation = 32768, AdjustStrength = 65536
};

enum class ImpactLocation : uint8_t { Front, FrontLeft, Left, RearLeft, Rear, RearRight, Right, FrontRight, Custom };
constexpr std::array<unsigned, 4> LampBits{1, 2, 8, 16};
constexpr size_t FirstWheel = GeometryCount, FirstLamp = FirstWheel + 4, FirstGlass = FirstLamp + 4;
constexpr size_t TotalParts = FirstGlass + 6;

struct SimulatorSettings {
    float threshold = 4.0f;
    float depthPerStrength = 0.007f;
    float maxDepth = DefaultImpactDepth;
};

struct PanelCommand {
    PanelAction action;
    size_t part = TotalParts;
    Vec3 point{};
    Vec3 direction{};
    SimulatorSettings settings;
    ImpactLocation location = ImpactLocation::Front;
    float strengthDelta = 0;
};

struct SimulatorControls {
    ImpactLocation location = ImpactLocation::Front;
    float strength = 20.0f;
    bool frozen = false;
    Vec3 customPoint{2,0,0.3f};
    Vec3 customDirection{-1,0,0};
};

bool GameHasFocus();

} // namespace damage

void InstallBumperDamage(HMODULE module);
