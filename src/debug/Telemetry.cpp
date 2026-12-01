#include "pch.h"
#include "Telemetry.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cwchar>
#include <memory>

namespace telemetry {
using namespace damage;

const wchar_t* DescribeHitLocation(damage::Vec3 point) {
    if (point.x > 1.0f) {
        if (point.y > 0.33f) return L"左前角";
        if (point.y < -0.33f) return L"右前角";
        return L"车头中央";
    }
    if (point.x < -1.0f) {
        if (point.y > 0.33f) return L"左后角";
        if (point.y < -0.33f) return L"右后角";
        return L"车尾中央";
    }
    if (point.y > 0.33f) return L"车身左侧";
    if (point.y < -0.33f) return L"车身右侧";
    return L"车身中部";
}

const wchar_t* DescribeHitLocation(ImpactLocation location) {
    constexpr const wchar_t* names[]{L"正前方", L"左前角", L"左侧", L"左后角", L"正后方", L"右后角", L"右侧", L"右前角", L"自定义"};
    return names[static_cast<size_t>(location)];
}

namespace {
constexpr SHORT Width = 80;
constexpr SHORT Height = 21;
constexpr WORD Text = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
constexpr WORD Cyan = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY;
constexpr WORD Green = FOREGROUND_GREEN | FOREGROUND_INTENSITY;
constexpr WORD Yellow = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
constexpr WORD Red = FOREGROUND_RED | FOREGROUND_INTENSITY;
constexpr uintptr_t HooksReadyFlag = 1;
constexpr uintptr_t UseConsoleFlag = 2;
struct Line {
    wchar_t text[Width + 1]{};
    WORD color = Text;
};
using Lines = std::array<Line, Height>;
SRWLOCK snapshotLock = SRWLOCK_INIT;
SRWLOCK commandLock = SRWLOCK_INIT;
std::array<PanelCommand, 32> panelCommands{};
size_t panelCommandCount = 0;

Snapshot& LatestSnapshot() {
    static const auto snapshot = std::make_unique<Snapshot>();
    return *snapshot;
}

double Age(uint64_t now, uint64_t event) {
    return (now >= event ? now - event : 0) / 1000.0;
}

void Format(Lines& lines, const Snapshot& frame, uint64_t now, bool hooksReady, bool focused) {
    const auto& hits = frame.collisions.hits;
    auto row = [&lines](int index, WORD color, const wchar_t* pattern, auto... values) {
        auto& line = lines[index];
        line.color = color;
        _snwprintf_s(line.text, std::size(line.text), _TRUNCATE, pattern, values...);
    };
    row(0, Cyan, L"MW05 车损测试");
    if (!hooksReady) {
        row(2, Red, L"车损插件没能启动。打开 CrashingForeignCars.log 查看原因。");
        return;
    }
    const bool stale = frame.tick && Age(now, frame.tick) >= 1.0;
    const wchar_t* status = L"游戏数据正在更新";
    if (!frame.tick) status = L"等待游戏启动";
    else if (stale) status = L"游戏数据已暂停更新";
    row(1, frame.tick && !stale ? Green : Yellow, L"%ls", status);
    row(2, Cyan, L"模拟撞击 %ls　强度 %.2f　%ls", DescribeHitLocation(frame.simulator.input.location),
        frame.simulator.input.strength, frame.simulator.input.frozen ? L"车损已冻结" : L"车损计算中");
    if (!focused) row(3, Yellow, L"请在游戏窗口里按键。");
    if (frame.worldId) {
        const auto damagedWheels = std::count_if(frame.wheels.begin(), frame.wheels.end(), [](float damage) { return damage > 0; });
        row(4, Cyan, L"当前车速 %.1f km/h    车型 %hs", frame.speedKph, frame.carName.data());
        row(5, frame.showStock ? Yellow : Text, L"当前显示 %ls    已重开 %u 次", frame.showStock ? L"原车外观" : L"受损外观", frame.restarts);
        row(6, Text, L"车灯损坏 %d    车窗破裂 %d    车轮变形 %td", std::popcount(frame.lampMask), std::popcount(frame.glassMask), damagedWheels);
        row(7, Text, L"零件松动 %zu    零件掉落 %zu", frame.loose, frame.detached);
    } else {
        row(4, Text, L"等你进场开车    已重开 %u 次", frame.restarts);
    }

    row(9, Cyan, L"真实碰撞    共记录 %u 次，其中 %u 次达到凹陷条件", hits.contacts, hits.dents);
    if (hits.lastContact.tick) {
        const auto& hit = hits.lastContact;
        row(10, hit.depth > 0 ? Text : Yellow, L"%.1f 秒前 %ls，强度 %.2f%ls", Age(now, hit.tick),
            hit.object ? L"撞到车辆或物体" : L"撞到墙面或地面", hit.strength,
            hit.depth > 0 ? L"" : L"，力度不足以触发凹陷");
    } else {
        row(10, Text, L"还没收到碰撞记录。");
    }
    if (hits.lastDent.tick) {
        const auto& hit = hits.lastDent;
        const float movement = 1000.0f * std::sqrt(hit.maxStepSquared);
        row(12, Text, L"最近一次达到凹陷条件    %.1f 秒前    大致撞在%ls", Age(now, hit.tick), DescribeHitLocation(hit.point));
        row(13, Text, L"当时车速 %.1f km/h    撞击强度 %.2f    计算用的凹陷深度 %.1f 毫米", hit.speedKph, hit.strength, hit.depth * 1000.0f);
        if (movement >= 0.05f) row(14, Green, L"车身最大变形 %.1f 毫米", movement);
        else row(14, Yellow, L"这次撞击没有测到车身变形。");
    }
    row(16, Cyan, L"模拟撞击 %u 次    切换外观 %u 次    %ls",
        hits.fixed, frame.controls.compareToggles, frame.simulator.hasSnapshot ? L"快照已保存" : L"尚未保存快照");
    if (hits.lastFixed.tick) {
        const auto& hit = hits.lastFixed;
        const float movement = 1000.0f * std::sqrt(hit.maxStepSquared);
        if (movement >= 0.05f) row(17, Green, L"%.1f 秒前    车身最大变形 %.1f 毫米", Age(now, hit.tick), movement);
        else row(17, Yellow, L"%.1f 秒前触发，车身形状没有明显变化。", Age(now, hit.tick));
    } else if (frame.worldId) {
        row(17, Text, L"等待模拟撞击。");
    }
    if (frame.controls.operations.front().tick) row(18, Cyan, L"%ls", frame.controls.operations.front().text.data());
    if (frame.dentThreshold > 0) row(19, Text, L"撞击强度超过 %.1f 时才会尝试让车身凹陷。", frame.dentThreshold);
    row(20, Text, L"碰撞坐标、方向和历史记录见 CrashingForeignCars.log。");
}

using Cells = CHAR_INFO[Height][Width];

void DrawLines(const Lines& lines, SHORT columns, Cells& cells) {
    for (int row = 0; row < Height; ++row) {
        std::fill_n(cells[row], Width, CHAR_INFO{{.UnicodeChar = L' '}, Text});
        size_t column = 0;
        for (const wchar_t* letter = lines[row].text; *letter; ++letter) {
            // The panel uses ASCII and double-width Chinese characters and punctuation.
            const bool wide = *letter >= 0x3000;
            if (column + (wide ? 2 : 1) > static_cast<size_t>(columns)) break;
            const WORD color = lines[row].color;
            if (wide) {
                cells[row][column++] = {{.UnicodeChar = *letter}, static_cast<WORD>(color | COMMON_LVB_LEADING_BYTE)};
                cells[row][column++] = {{.UnicodeChar = *letter}, static_cast<WORD>(color | COMMON_LVB_TRAILING_BYTE)};
            } else {
                cells[row][column++] = {{.UnicodeChar = *letter}, color};
            }
        }
    }
}

DWORD WINAPI Run(void* parameter) {
    const auto flags = reinterpret_cast<uintptr_t>(parameter);
    const bool hooksReady = (flags & HooksReadyFlag) != 0;
    if (!(flags & UseConsoleFlag) && RunInspector(hooksReady)) return 0;
    constexpr DWORD standardHandles[]{STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    HANDLE previous[std::size(standardHandles)];
    for (size_t i = 0; i < std::size(standardHandles); ++i) previous[i] = GetStdHandle(standardHandles[i]);
    if (!AllocConsole()) return 0;

    const HANDLE output = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    for (size_t i = 0; i < std::size(standardHandles); ++i) SetStdHandle(standardHandles[i], previous[i]);
    if (output == INVALID_HANDLE_VALUE) {
        FreeConsole();
        return 0;
    }
    SetConsoleTitleW(L"MW05 车损测试");
    if (const HWND window = GetConsoleWindow()) {
        if (const HMENU menu = GetSystemMenu(window, FALSE)) EnableMenuItem(menu, SC_CLOSE, MF_BYCOMMAND | MF_GRAYED);
    }

    for (;;) {
        CONSOLE_SCREEN_BUFFER_INFO info{};
        if (!GetConsoleScreenBufferInfo(output, &info)) break;
        const Snapshot frame = ReadSnapshot();

        Lines lines{};
        Format(lines, frame, GetTickCount64(), hooksReady, GameHasFocus());
        SMALL_RECT area = info.srWindow;
        area.Right = std::min<SHORT>(area.Right, area.Left + Width - 1);
        area.Bottom = std::min<SHORT>(area.Bottom, area.Top + Height - 1);
        Cells cells;
        DrawLines(lines, area.Right - area.Left + 1, cells);
        if (!WriteConsoleOutputW(output, &cells[0][0], {Width, Height}, {}, &area)) break;
        Sleep(RefreshMs);
    }
    CloseHandle(output);
    FreeConsole();
    return 0;
}

} // namespace

Mode ReadMode(const wchar_t* iniPath) {
    if (GetPrivateProfileIntW(L"Telemetry", L"Enabled", 0, iniPath) != 1) return Mode::Disabled;
    return GetPrivateProfileIntW(L"Telemetry", L"UseConsole", 0, iniPath) == 1 ? Mode::Console : Mode::Inspector;
}

void Start(Mode mode, bool hooksReady) {
    if (mode == Mode::Disabled) return;
    const auto flags = (hooksReady ? HooksReadyFlag : 0) | (mode == Mode::Console ? UseConsoleFlag : 0);
    if (const HANDLE thread = CreateThread(nullptr, 0, Run, reinterpret_cast<void*>(flags), 0, nullptr))
        CloseHandle(thread);
}

void Publish(const Snapshot& frame) {
    auto& latest = LatestSnapshot();
    AcquireSRWLockExclusive(&snapshotLock);
    latest = frame;
    ReleaseSRWLockExclusive(&snapshotLock);
}

Snapshot ReadSnapshot() {
    const auto& latest = LatestSnapshot();
    AcquireSRWLockShared(&snapshotLock);
    const Snapshot frame = latest;
    ReleaseSRWLockShared(&snapshotLock);
    return frame;
}

void RequestAction(PanelAction action) {
    RequestAction(PanelCommand{action});
}

void RequestAction(const PanelCommand& command) {
    AcquireSRWLockExclusive(&commandLock);
    if (panelCommandCount < panelCommands.size()) panelCommands[panelCommandCount++] = command;
    ReleaseSRWLockExclusive(&commandLock);
}

size_t TakeActions(std::array<PanelCommand, 32>& commands) {
    AcquireSRWLockExclusive(&commandLock);
    const size_t count = panelCommandCount;
    std::copy_n(panelCommands.begin(), count, commands.begin());
    panelCommandCount = 0;
    ReleaseSRWLockExclusive(&commandLock);
    return count;
}

} // namespace telemetry
