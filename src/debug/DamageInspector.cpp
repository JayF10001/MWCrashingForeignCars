#include "pch.h"
#include "Telemetry.h"
#include "damage/VehicleEffects.h"

#include <commdlg.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <deque>
#include <string_view>

#undef min
#undef max

#pragma comment(lib, "Gdi32.lib")
#pragma comment(lib, "Comdlg32.lib")

namespace telemetry {
using namespace damage;

namespace {

constexpr int Width = 1150;
constexpr int Height = 760;
constexpr uint64_t HistoryMs = 30000;
constexpr COLORREF Background = RGB(17, 23, 31);
constexpr COLORREF Panel = RGB(23, 32, 43);
constexpr COLORREF Line = RGB(48, 61, 76);
constexpr COLORREF Text = RGB(231, 237, 244);
constexpr COLORREF Muted = RGB(159, 178, 197);
constexpr COLORREF Blue = RGB(105, 176, 245);
constexpr COLORREF Green = RGB(112, 206, 171);
constexpr COLORREF Amber = RGB(247, 185, 104);
constexpr COLORREF Red = RGB(247, 133, 128);

constexpr const wchar_t* PartNames[TotalParts]{
    L"前保险杠", L"机盖", L"右前翼子板", L"左前翼子板", L"左前门", L"右前门", L"后备箱盖", L"后保险杠",
    L"左后视镜", L"右后视镜", L"尾翼", L"左前轮", L"右前轮", L"左后轮", L"右后轮",
    L"左前灯", L"右前灯", L"左尾灯", L"右尾灯", L"前挡风玻璃", L"后挡风玻璃",
    L"左前窗", L"左后窗", L"右前窗", L"右后窗"
};
constexpr RECT ChartArea{17, 566, 790, 703};
constexpr RECT Plot{70, 608, 765, 672};
constexpr RECT RowArea{296, 198, 654, 198 + 29 * GeometryCount};
constexpr RECT TabAreas[]{{296,155,380,182},{384,155,456,182},{460,155,572,182}};
constexpr RECT ChartTabs[]{{616,575,693,600},{697,575,778,600}};
constexpr RECT Buttons[]{{17,716,149,747},{158,716,287,747},{296,716,403,747},{412,716,531,747},{540,716,665,747}};
constexpr RECT SimulatorTab{1004,716,1133,747};
constexpr RECT SimulatorButtons[]{
    {400,328,560,365},{575,328,735,365},{400,377,560,414},{575,377,735,414},
    {806,258,947,295},{961,258,1102,295},{806,305,947,342},{961,305,1102,342},
    {806,400,947,437},{961,400,1102,437},{806,447,947,484},{961,447,1102,484},
    {806,494,947,531},{961,494,1102,531}
};
constexpr PanelAction SimulatorActions[]{SaveDamage,RestoreDamage,FreezeDamage,RepairDamage,DamagePart,RepairPart,
    LoosenPart,DropSelected,UndoDamage,ExtremeDamage,RepeatDamage,CustomHit,UpdateSettings,CompareView};
constexpr ImpactLocation KeypadLocations[]{ImpactLocation::FrontLeft, ImpactLocation::Front, ImpactLocation::FrontRight,
    ImpactLocation::Left, ImpactLocation::Custom, ImpactLocation::Right,
    ImpactLocation::RearLeft, ImpactLocation::Rear, ImpactLocation::RearRight};

RECT KeypadArea(size_t i) {
    const auto x = 38 + 108 * static_cast<LONG>(i % 3);
    const auto y = 236 + 85 * static_cast<LONG>(i / 3);
    return {x,y,x+97,y+72};
}
constexpr RECT WeakerButton{38,510,189,549};
constexpr RECT StrongerButton{200,510,351,549};

struct MapPart {
    size_t part;
    RECT area;
};
constexpr MapPart MapParts[]{
    {FirstWheel, {73,223,94,269}}, {FirstWheel+1, {208,223,229,269}},
    {FirstWheel+2, {73,421,94,467}}, {FirstWheel+3, {208,421,229,467}},
    {FrontBumper, {113,199,189,218}}, {Hood, {116,224,186,265}},
    {LeftFender, {97,225,113,264}}, {RightFender, {189,225,205,264}},
    {LeftMirror, {78,279,96,295}}, {RightMirror, {206,279,224,295}},
    {LeftDoor, {95,307,114,391}}, {RightDoor, {188,307,207,391}},
    {Trunk, {115,422,187,455}}, {Spoiler, {109,460,193,467}}, {RearBumper, {108,476,194,491}},
    {FirstLamp, {99,209,111,225}}, {FirstLamp+1, {191,209,203,225}},
    {FirstLamp+2, {95,466,108,481}}, {FirstLamp+3, {194,466,207,481}},
    {FirstGlass, {116,271,186,304}}, {FirstGlass+1, {115,390,187,417}},
    {FirstGlass+2, {117,312,126,347}}, {FirstGlass+3, {117,351,126,385}},
    {FirstGlass+4, {177,312,186,347}}, {FirstGlass+5, {177,351,186,385}}
};

struct Sample {
    uint64_t tick;
    std::array<float, GeometryCount> maximum;
};

struct Inspector {
    Snapshot frame{};
    std::deque<Sample> series;
    std::deque<ContactRecord> contacts;
    size_t readContacts = 0;
    size_t selected = Hood;
    int tab = 0;
    int chart = 0;
    int hoverX = -1;
    bool paused = false;
    bool skipBufferedContacts = false;
    bool hooksReady = false;
    bool simulator = false;
    const wchar_t* notice = L"";

    void ClearHistory() {
        series.clear();
        contacts.clear();
        readContacts = frame.collisions.contactCount;
        hoverX = -1;
    }

    void Update(const Snapshot& next) {
        if (next.tick == frame.tick) return;
        if (paused) {
            frame.simulator = next.simulator;
            frame.controls = next.controls;
            frame.showStock = next.showStock;
            frame.collisions.hits.fixed = next.collisions.hits.fixed;
            return;
        }
        if (next.worldId != frame.worldId || next.restarts != frame.restarts || next.collisions.contactCount < readContacts) {
            ClearHistory();
            readContacts = 0;
        }
        frame = next;
        if (!frame.worldId) return;
        if (skipBufferedContacts) {
            readContacts = frame.collisions.contactCount;
            skipBufferedContacts = false;
        }
        Sample sample{frame.tick};
        for (size_t i = 0; i < GeometryCount; ++i)
            sample.maximum[i] = frame.parts[i].points ? frame.parts[i].maximumMm : -1.f;
        series.push_back(sample);
        const size_t oldest = frame.collisions.contactCount - std::min(frame.collisions.contactCount, frame.collisions.contacts.size());
        for (size_t i = std::max(oldest, readContacts); i < frame.collisions.contactCount; ++i)
            contacts.push_back(frame.collisions.contacts[i % frame.collisions.contacts.size()]);
        readContacts = frame.collisions.contactCount;
        const uint64_t start = frame.tick > HistoryMs ? frame.tick - HistoryMs : 0;
        while (!series.empty() && series.front().tick < start) series.pop_front();
        // Time stamps describe the physics event. A queued event may reach rendering out of time order.
        std::erase_if(contacts, [start](const ContactRecord& item) { return item.hit.tick < start; });
    }

    void Select(size_t part) {
        selected = part;
        tab = part < FirstWheel ? 0 : part < FirstLamp ? 1 : 2;
    }
};

template <size_t Size, typename... Values>
void Format(wchar_t (&out)[Size], const wchar_t* pattern, Values... values) {
    _snwprintf_s(out, Size, _TRUNCATE, pattern, values...);
}

COLORREF Blend(COLORREF a, COLORREF b, float alpha) {
    const auto mix = [alpha](int from, int to) { return static_cast<int>(from + (to - from) * alpha); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

class Canvas {
public:
    explicit Canvas(HDC context) : dc(context) {
        constexpr int sizes[]{12, 14, 19, 25};
        for (size_t i = 0; i < fonts.size(); ++i)
            fonts[i] = CreateFontW(-sizes[i], 0, 0, 0, i < 2 ? FW_NORMAL : FW_SEMIBOLD,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        SetBkMode(dc, TRANSPARENT);
    }

    ~Canvas() {
        for (auto font : fonts) if (font) DeleteObject(font);
    }

    void Fill(RECT area, COLORREF color) const {
        SetDCBrushColor(dc, color);
        FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    void Border(RECT area, COLORREF color = Line) const {
        SetDCBrushColor(dc, color);
        FrameRect(dc, &area, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }

    void Box(RECT area, COLORREF color = Panel) const {
        Fill(area, color);
        Border(area);
    }

    void Label(RECT area, std::wstring_view text, COLORREF color = Text, size_t font = 1,
        UINT align = DT_LEFT) const {
        const auto previous = SelectObject(dc, fonts[font] ? fonts[font] : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, color);
        DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | align);
        SelectObject(dc, previous);
    }

    void Segment(int x, int y, int endX, int endY, COLORREF color) const {
        const auto previous = SelectObject(dc, GetStockObject(DC_PEN));
        SetDCPenColor(dc, color);
        MoveToEx(dc, x, y, nullptr);
        LineTo(dc, endX, endY);
        SelectObject(dc, previous);
    }

    void PolygonFill(const POINT* points, int count, COLORREF fill, COLORREF edge) const {
        const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
        const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
        SetDCPenColor(dc, edge);
        SetDCBrushColor(dc, fill);
        Polygon(dc, points, count);
        SelectObject(dc, brush);
        SelectObject(dc, pen);
    }

private:
    HDC dc;
    std::array<HFONT,4> fonts{};
};

enum PartState { Unmeasured, Intact, Deformed, Broken, Loose, Detached };

PartState State(const Snapshot& frame, size_t part) {
    if (part < GeometryCount) {
        const auto& data = frame.parts[part];
        if (data.detached) return Detached;
        if (data.loose) return Loose;
        if (!data.points) return Unmeasured;
        return data.maximumMm >= MovementThresholdMm ? Deformed : Intact;
    }
    if (part < FirstLamp) {
        const auto index = part - FirstWheel;
        if (!(frame.wheelMask & (1u << index))) return Unmeasured;
        return frame.wheels[index] > 0 ? Deformed : Intact;
    }
    if (part < FirstGlass) {
        const unsigned mask = LampBits[part - FirstLamp];
        if (frame.lampMask & mask) return Broken;
        return frame.visibleLamps & mask ? Intact : Unmeasured;
    }
    const unsigned mask = 1u << (part - FirstGlass);
    if (frame.glassMask & mask) return Broken;
    return frame.visibleGlass & mask ? Intact : Unmeasured;
}

const wchar_t* StateLabel(PartState state, size_t part) {
    switch (state) {
    case Intact: return L"正常";
    case Deformed: return L"已变形";
    case Broken: return part >= FirstGlass ? L"破裂" : L"损坏";
    case Loose: return L"松动";
    case Detached: return L"已掉落";
    default: return L"未测量";
    }
}

COLORREF StateColor(PartState state) {
    if (state == Broken || state == Detached) return Red;
    if (state == Deformed || state == Loose) return Amber;
    if (state == Intact) return Green;
    return Muted;
}

void Button(const Canvas& canvas, RECT area, std::wstring_view label, bool selected = false, bool active = true) {
    canvas.Box(area, selected ? RGB(42, 65, 87) : Panel);
    canvas.Label(area, label, active ? (selected ? Blue : Text) : Muted, 0, DT_CENTER);
}

void DrawHeader(const Canvas& canvas, const Inspector& ui, uint64_t now) {
    const auto& frame = ui.frame;
    const bool live = frame.tick && now <= frame.tick + 1000;
    canvas.Fill({0,0,Width,55}, RGB(24,34,46));
    canvas.Fill({18,16,22,40}, Blue);
    canvas.Label({33,0,315,55}, L"MW05 车损检查", Text, 3);
    canvas.Label({800,0,1132,55}, !ui.hooksReady ? L"车损插件未能启动" : ui.paused ? L"采集已暂停" :
        !live ? L"等待游戏更新" : L"正在接收游戏数据",
        !ui.hooksReady ? Red : ui.paused || !live ? Amber : Green, 1, DT_RIGHT);
    wchar_t model[42], speed[32], contacts[28], dents[28];
    Format(model, L"%hs", frame.carName.data());
    Format(speed, L"%.1f km/h", frame.speedKph);
    Format(contacts, L"%u 次", frame.collisions.hits.contacts);
    Format(dents, L"%u 次", frame.collisions.hits.dents);
    constexpr const wchar_t* labels[]{L"当前车型",L"当前车速",L"碰撞记录",L"达到凹陷条件"};
    const wchar_t* values[]{model, speed, contacts, dents};
    for (int i = 0; i < 4; ++i) {
        const int x = 26 + 232*i;
        canvas.Label({x,66,x+215,91}, labels[i], Muted, 0);
        canvas.Label({x,91,x+214,126}, frame.worldId ? values[i] : L"—", i == 1 ? Blue : Text, 3);
        canvas.Segment(x+211,73,x+211,119,Line);
    }
    canvas.Label({960,69,1130,94}, L"当前显示", Muted, 0, DT_RIGHT);
    canvas.Label({938,94,1130,124}, frame.showStock ? L"原车外观" : L"受损外观",
        frame.showStock ? Amber : Muted, 1, DT_RIGHT);
}

void DrawVehicle(const Canvas& canvas, const Inspector& ui) {
    canvas.Box({17,137,272,552});
    canvas.Label({33,147,257,180}, L"车辆俯视图", Text, 2);
    canvas.Segment(150,194,150,494,Line);
    constexpr POINT body[]{{122,195},{181,195},{205,212},{211,248},{211,422},{207,472},
        {186,493},{116,493},{95,472},{91,421},{91,247},{98,213}};
    canvas.PolygonFill(body, std::size(body), RGB(32,46,60), RGB(80,101,124));
    canvas.Box({130,312,173,384}, RGB(23,32,43));
    canvas.Label({32,186,85,207}, L"车头", Muted, 0);
    canvas.Label({32,480,85,503}, L"车尾", Muted, 0);
    for (const auto& item : MapParts) {
        const auto state = State(ui.frame, item.part);
        const auto color = StateColor(state);
        const auto fill = Blend(Panel, color, state == Intact || state == Unmeasured ? 0.12f : 0.48f);
        canvas.Fill(item.area, fill);
        canvas.Border(item.area, item.part == ui.selected ? Blue : state >= Deformed ? color : Line);
    }
    canvas.Label({30,512,261,540}, L"点击部件查看详情", Muted, 0, DT_CENTER);
}

std::pair<size_t,size_t> TabParts(int tab) {
    if (tab == 0) return {0, FirstWheel};
    if (tab == 1) return {FirstWheel, FirstLamp};
    return {FirstLamp, TotalParts};
}

void DrawParts(const Canvas& canvas, const Inspector& ui) {
    canvas.Box({284,137,668,552});
    Button(canvas, TabAreas[0], L"车身", ui.tab == 0);
    Button(canvas, TabAreas[1], L"车轮", ui.tab == 1);
    Button(canvas, TabAreas[2], L"车灯和车窗", ui.tab == 2);
    canvas.Label({310,183,467,198}, L"部件", Muted, 0);
    canvas.Label({504,183,642,198}, ui.tab == 0 ? L"累计最大位移" : L"当前状态", Muted, 0, DT_RIGHT);
    const auto [first, end] = TabParts(ui.tab);
    for (size_t part = first; part < end; ++part) {
        const int y = RowArea.top + static_cast<int>(part-first)*29;
        const auto state = State(ui.frame, part);
        const auto color = StateColor(state);
        canvas.Fill({RowArea.left,y,RowArea.right,y+28}, part == ui.selected ? RGB(38,57,76) : RGB(27,37,49));
        if (part == ui.selected) canvas.Fill({RowArea.left,y,RowArea.left+3,y+28}, Blue);
        canvas.Label({310,y,455,y+28}, PartNames[part], Text, 1);
        wchar_t value[50];
        Format(value, L"%ls", StateLabel(state, part));
        if (part < FirstWheel && ui.frame.parts[part].points) {
            const auto& data = ui.frame.parts[part];
            Format(value, L"%.1f mm", data.maximumMm);
            canvas.Label({457,y,535,y+28},
                state == Loose || state == Detached ? StateLabel(state, part) : data.estimated ? L"区域估算" : L"",
                state == Loose || state == Detached ? color : Muted, 0);
        } else if (part >= FirstWheel && part < FirstLamp && state != Unmeasured) {
            Format(value, L"外倾 %.1f°   前束 %.1f°", ui.frame.wheels[part-FirstWheel]*damage::WheelCamberDegrees,
                ui.frame.wheels[part-FirstWheel]*damage::WheelToeDegrees);
        }
        canvas.Label({ui.tab == 1 ? 455 : 536,y,641,y+28}, value, state == Intact && part < FirstLamp ? Muted : color,
            1, DT_RIGHT);
    }
    if (ui.tab == 0) canvas.Label({310,521,655,543}, L"区域估算按车身上的位置统计。", Muted, 0);
}

void DrawHeat(const Canvas& canvas, const PartDamage& part) {
    constexpr RECT area{700,220,1117,345};
    canvas.Box(area, RGB(19,28,38));
    int minX = HeatColumns, maxX = -1, minY = HeatRows, maxY = -1;
    for (int y = 0; y < HeatRows; ++y) {
        for (int x = 0; x < HeatColumns; ++x) {
            if (!part.heat[y * HeatColumns + x]) continue;
            minX = std::min(minX, x); maxX = std::max(maxX, x);
            minY = std::min(minY, y); maxY = std::max(maxY, y);
        }
    }
    if (maxX < minX) return;
    const int cellWidth = std::min(31, 371 / (maxX-minX+1));
    const int cellHeight = std::min(19, 99 / (maxY-minY+1));
    const int left = (area.left+area.right - (maxX-minX+1)*cellWidth)/2;
    const int top = (area.top+area.bottom - (maxY-minY+1)*cellHeight)/2;
    for (int y = minY; y <= maxY; ++y) {
        for (int x = minX; x <= maxX; ++x) {
            const auto intensity = part.heat[y * HeatColumns + x];
            if (!intensity) continue;
            const int l = left+(x-minX)*cellWidth, t = top+(y-minY)*cellHeight;
            const float weight = std::clamp((intensity-1)*0.1f / std::max(part.maximumMm, 1.f), 0.f, 1.f);
            canvas.Fill({l,t,l+cellWidth-1,t+cellHeight-1}, Blend(RGB(53,75,96), Amber, weight));
        }
    }
}

void MeasureLabel(const Canvas& canvas, RECT row, const wchar_t* label, std::wstring_view value) {
    canvas.Segment(row.left,row.bottom,row.right,row.bottom,Line);
    canvas.Label(row, label, Muted, 1);
    canvas.Label(row, value, Text, 1, DT_RIGHT);
}

void DrawDetail(const Canvas& canvas, const Inspector& ui) {
    const size_t selected = ui.selected;
    const auto state = State(ui.frame, selected);
    canvas.Box({680,137,1133,552});
    canvas.Label({700,150,1109,174}, L"选中部件", Muted, 0);
    canvas.Label({700,177,993,213}, PartNames[selected], Text, 3);
    canvas.Label({991,178,1115,211}, StateLabel(state, selected), StateColor(state), 1, DT_RIGHT);
    wchar_t value[60];
    if (selected < FirstWheel) {
        const auto& part = ui.frame.parts[selected];
        if (!part.points) {
            canvas.Label({700,229,1115,265}, L"这辆车暂时没有该部件的变形数据。", Muted, 1);
            return;
        }
        DrawHeat(canvas, part);
        const bool side = selected == LeftDoor || selected == RightDoor || selected == LeftFender || selected == RightFender;
        Format(value, L"%ls · %ls · 颜色越亮，位移越大", part.estimated ? L"区域估算" : L"独立部件", side ? L"侧视" : L"俯视");
        canvas.Label({700,349,1115,368}, value, Muted, 0);
        Format(value,L"%.1f mm",part.maximumMm);
        MeasureLabel(canvas,{700,374,1116,404},L"累计最大位移",value);
        Format(value,L"%.1f mm",part.lastMm);
        MeasureLabel(canvas,{700,406,1116,435},L"最近一次撞击最大位移",value);
        Format(value,L"%u / %u",part.moved,part.points);
        MeasureLabel(canvas,{700,437,1116,466},L"移动至少 0.1 mm 的顶点",value);
        Format(value,L"%.1f mm",part.moved ? part.movedSumMm/part.moved : 0.f);
        MeasureLabel(canvas,{700,468,1116,497},L"这些顶点的平均位移",value);
        canvas.Label({700,501,1116,538}, part.hasJoint ? (part.detached ? L"部件已脱离车身" : part.loose ? L"部件松动，仍挂在车上" :
            L"部件固定正常") : L"这里只测量形状变化", part.detached ? Red : part.loose ? Amber : Muted, 0);
    } else if (selected < FirstLamp && state != Unmeasured) {
        const float amount = ui.frame.wheels[selected-FirstWheel];
        Format(value,L"%.1f°",amount*damage::WheelCamberDegrees);
        MeasureLabel(canvas,{700,230,1116,280},L"外倾变化 · 车轮顶部向内或向外倾",value);
        Format(value,L"%.1f°",amount*damage::WheelToeDegrees);
        MeasureLabel(canvas,{700,285,1116,335},L"前束变化 · 轮子朝内或朝外偏",value);
        canvas.Label({700,350,1116,383},L"角度取自插件施加的车轮外观变化。",Muted,0);
    } else if (selected < FirstLamp) {
        canvas.Label({700,229,1115,265}, L"等游戏返回这个车轮的位置。", Muted, 1);
    } else {
        canvas.Label({700,229,1115,265}, selected >= FirstGlass ? L"这里记录玻璃是否破裂。" :
            L"这里记录灯组是否损坏。", Muted, 1);
    }
}

void DrawChart(const Canvas& canvas, const Inspector& ui) {
    canvas.Box(ChartArea);
    canvas.Label({32,572,590,601}, ui.chart ? L"撞击强度 · 最近 30 秒" : L"部件最大位移 · 最近 30 秒", Text, 2);
    Button(canvas,ChartTabs[0],L"部件位移",ui.chart==0);
    Button(canvas,ChartTabs[1],L"撞击强度",ui.chart==1);
    const uint64_t end = std::max(ui.frame.tick, HistoryMs);
    const uint64_t start = end-HistoryMs;
    const auto plotX = [start,end](uint64_t tick) {
        return Plot.left + static_cast<int>(static_cast<double>(std::clamp(tick,start,end)-start)/HistoryMs *
            (Plot.right-Plot.left));
    };
    const size_t third = ui.selected < FirstWheel && ui.selected != FrontBumper && ui.selected != Hood ? ui.selected : RightFender;
    const std::array<size_t,3> lines{FrontBumper,Hood,third};
    constexpr std::array<COLORREF,3> colors{Blue,Green,Amber};
    float peak = ui.chart ? std::max(5.f, ui.frame.dentThreshold) : 5.f;
    if (ui.chart) {
        for (const auto& contact : ui.contacts) if (!contact.fixed) peak = std::max(peak, contact.hit.strength);
    } else {
        for (const auto& sample : ui.series)
            for (auto line : lines) peak = std::max(peak, sample.maximum[line]);
    }
    const float unit = peak > 25.f ? 10.f : 5.f;
    peak = std::ceil(peak/unit)*unit;
    const auto plotY = [peak](float value) { return Plot.bottom - static_cast<int>(value / peak * (Plot.bottom-Plot.top)); };
    wchar_t label[90];
    for (int row = 0; row < 3; ++row) {
        const float v = peak * row/2.f;
        const int y = plotY(v);
        canvas.Segment(Plot.left,y,Plot.right,y,Line);
        Format(label,L"%.0f",v);
        canvas.Label({36,y-7,63,y+8},label,Muted,0,DT_RIGHT);
    }
    if (ui.chart) {
        const int t = plotY(std::min(ui.frame.dentThreshold,peak));
        for (int x = Plot.left; x < Plot.right; x += 8) canvas.Segment(x,t,std::min<int>(x+4,Plot.right),t,Amber);
        for (const auto& event : ui.contacts) {
            if (event.fixed) continue;
            const int x = plotX(event.hit.tick), y = plotY(event.hit.strength);
            canvas.Fill({x-1,y,x+2,Plot.bottom}, Blue);
        }
    } else {
        int legend = 142;
        for (size_t i = 0; i < lines.size(); ++i) {
            int lastX = -1, lastY = 0;
            uint64_t lastTick = 0;
            for (const auto& sample : ui.series) {
                const float v = sample.maximum[lines[i]];
                if (v < 0) { lastX = -1; continue; }
                const int x = plotX(sample.tick), y = plotY(v);
                if (lastX >= 0 && sample.tick - lastTick < 1200) {
                    canvas.Segment(lastX,lastY,x,lastY,colors[i]);
                    canvas.Segment(x,lastY,x,y,colors[i]);
                }
                canvas.Fill({x-1,y-1,x+2,y+2},colors[i]);
                lastX = x;
                lastY = y;
                lastTick = sample.tick;
            }
            canvas.Fill({legend,685,legend+8,692},colors[i]);
            canvas.Label({legend+13,676,legend+121,699},PartNames[lines[i]],Muted,0);
            legend += 129;
        }
        if (ui.hoverX >= Plot.left && ui.hoverX <= Plot.right && !ui.series.empty()) {
            const uint64_t target = start + static_cast<uint64_t>((ui.hoverX-Plot.left)*HistoryMs/(Plot.right-Plot.left));
            const auto nearest = std::min_element(ui.series.begin(),ui.series.end(),[target](const Sample& a,const Sample& b) {
                return std::llabs(static_cast<int64_t>(a.tick)-static_cast<int64_t>(target)) <
                    std::llabs(static_cast<int64_t>(b.tick)-static_cast<int64_t>(target));
            });
            const int x = plotX(nearest->tick);
            canvas.Segment(x,Plot.top,x,Plot.bottom,Muted);
            const int left = std::clamp(x+8, 73, 621);
            canvas.Box({left,613,left+132,670});
            for (int i = 0; i < 3; ++i) {
                const float value = nearest->maximum[lines[i]];
                if (value >= 0) Format(label,L"%ls  %.1f",PartNames[lines[i]],value);
                else Format(label,L"%ls  —",PartNames[lines[i]]);
                canvas.Label({left+6,615+i*17,left+128,632+i*17},label,colors[i],0);
            }
        }
    }
    canvas.Label({Plot.left,675,128,699}, L"30 秒前", Muted, 0);
    canvas.Label({713,675,765,699}, L"现在", Muted,0,DT_RIGHT);
    if (ui.chart) canvas.Label({340,675,551,699},L"黄线表示凹陷强度门槛",Muted,0);
    else canvas.Label({588,675,645,699},L"单位 mm",Muted,0);
}

void DrawEvents(const Canvas& canvas, const Inspector& ui) {
    canvas.Box({803,566,1133,703});
    canvas.Label({821,573,1117,603}, L"最近碰撞", Text, 2);
    int row = 0;
    wchar_t label[100];
    for (auto i = ui.contacts.rbegin(); i != ui.contacts.rend() && row < 4; ++i, ++row) {
        const auto& event = *i;
        const auto& hit = event.hit;
        const double age = ui.frame.tick >= hit.tick ? (ui.frame.tick - hit.tick)/1000.0 : 0.0;
        const float step = std::sqrt(hit.maxStepSquared)*1000.f;
        if (event.fixed) Format(label,L"%.1f 秒前  模拟撞击",age);
        else Format(label,L"%.1f 秒前  %ls  强度 %.2f",age,DescribeHitLocation(hit.point),hit.strength);
        canvas.Label({821,603+row*22,1118,625+row*22},label,Muted,0);
        if (row == 0) {
            Format(label,L"计算用的凹陷深度 %.1f mm   实际移动 %.1f mm",hit.depth*1000.f,step);
            canvas.Label({821,625,1118,647},label,hit.depth > 0 && step < MovementThresholdMm ? Amber : Text,0);
            ++row;
        }
    }
    if (!row) canvas.Label({821,603,1114,632},L"最近 30 秒没有碰撞记录。",Muted,0);
}

bool SimulatorActionAvailable(const Inspector& ui, PanelAction action) {
    if (!ui.hooksReady || !ui.frame.worldId) return false;
    const auto& sim = ui.frame.simulator;
    if (action == RestoreDamage) return sim.hasSnapshot;
    if (action == UndoDamage) return sim.canUndo;
    if (action == DropSelected || action == LoosenPart) {
        return !sim.input.frozen && ui.selected < GeometryCount && ui.frame.parts[ui.selected].hasJoint &&
            !ui.frame.parts[ui.selected].detached && (action != DropSelected || ui.selected != Hood);
    }
    if (action == DamagePart || action == ExtremeDamage) return !sim.input.frozen;
    if (action == RepeatDamage) return sim.repeating || !sim.input.frozen;
    return true;
}

void DrawSimulator(const Canvas& canvas, const Inspector& ui) {
    const auto& sim = ui.frame.simulator;
    canvas.Box({17,137,374,698});
    canvas.Box({382,137,758,698});
    canvas.Box({773,137,1133,698});
    canvas.Label({38,153,353,185},L"模拟撞击",Text,2);
    canvas.Label({38,188,353,224},L"先选撞击位置，再执行撞击。",Muted,0);
    for (size_t i = 0; i < std::size(KeypadLocations); ++i) {
        const bool hit = i == 4;
        const auto location = KeypadLocations[i];
        const auto area = KeypadArea(i);
        const bool selected = !hit && location == sim.input.location;
        wchar_t key[12];
        swprintf_s(key,L"%u",static_cast<unsigned>((2 - i / 3) * 3 + i % 3 + 1));
        canvas.Box(area,selected ? RGB(42,63,83) : Panel);
        if (selected || hit) canvas.Border(area,Blue);
        canvas.Label({area.left,area.top+4,area.right,area.top+36},key,selected || hit ? Blue : Muted,2,DT_CENTER);
        canvas.Label({area.left,area.top+36,area.right,area.bottom-4},hit ? L"执行撞击" : DescribeHitLocation(location),Text,0,DT_CENTER);
    }
    Button(canvas,WeakerButton,L"− 降低强度");
    Button(canvas,StrongerButton,L"+ 提高强度");
    canvas.Label({38,560,355,587},L"这些数字对应默认小键盘设置。",Muted,0);

    wchar_t label[100];
    canvas.Label({400,153,739,185},L"当前设置",Text,2);
    swprintf_s(label,L"撞击位置   %ls",DescribeHitLocation(sim.input.location));
    canvas.Label({400,193,739,223},label,Blue,2);
    swprintf_s(label,L"撞击强度 %.2f   模拟 %u 次",sim.input.strength,ui.frame.collisions.hits.fixed);
    canvas.Label({400,228,739,256},label,Amber,1);
    swprintf_s(label,L"%ls   %ls",sim.input.frozen ? L"车损已冻结" : L"车损计算中",ui.frame.showStock ? L"原车外观" : L"受损外观");
    canvas.Label({400,261,739,286},label,sim.input.frozen ? Amber : Green,0);
    canvas.Label({400,288,739,315},sim.hasSnapshot ? L"车损快照已保存" : L"尚未保存车损快照",Muted,0);
    canvas.Label({400,439,739,473},L"最近操作",Text,2);
    int y = 474;
    for (const auto& record : ui.frame.controls.operations) {
        if (!record.tick) continue;
        canvas.Label({400,y,739,y+33},record.text.data(),y == 474 ? Text : Muted,0);
        y += 36;
    }

    canvas.Label({806,153,1105,185},L"测试工具",Text,2);
    swprintf_s(label,L"选中部件   %ls",PartNames[ui.selected]);
    canvas.Label({806,202,1105,240},label,Blue,1);
    constexpr const wchar_t* labels[]{L"保存快照",L"恢复快照",L"冻结车损",L"修复车辆",L"损坏部件",L"修复部件",
        L"强制松动",L"强制脱落",L"撤销损伤",L"全车极限测试",L"重复撞击",L"自定义撞击",L"算法参数",L"切换外观"};
    for (size_t i = 0; i < std::size(SimulatorButtons); ++i) {
        const auto action = SimulatorActions[i];
        const auto name = action == FreezeDamage && sim.input.frozen ? L"解冻车损" :
            action == RepeatDamage && sim.repeating ? L"停止重复撞击" : labels[i];
        Button(canvas,SimulatorButtons[i],name,false,SimulatorActionAvailable(ui,action));
    }
    canvas.Label({806,552,1111,582},L"到车损检查页切换要测试的部件。",Muted,0);
}

void Draw(HDC dc, const Inspector& ui, uint64_t now) {
    const Canvas canvas(dc);
    canvas.Fill({0,0,Width,Height},Background);
    DrawHeader(canvas,ui,now);
    if (ui.simulator) DrawSimulator(canvas,ui);
    else {
        DrawVehicle(canvas,ui);
        DrawParts(canvas,ui);
        DrawDetail(canvas,ui);
        DrawChart(canvas,ui);
        DrawEvents(canvas,ui);
    }
    Button(canvas,Buttons[0],L"模拟撞击",false,ui.hooksReady && ui.frame.worldId && !ui.frame.simulator.input.frozen);
    Button(canvas,Buttons[1],L"切换外观",false,ui.hooksReady && ui.frame.worldId);
    Button(canvas,Buttons[2],L"清空记录");
    Button(canvas,Buttons[3],ui.paused ? L"继续采集" : L"暂停采集",ui.paused);
    Button(canvas,Buttons[4],L"导出 CSV",false,!ui.series.empty());
    canvas.Label({681,716,994,747},ui.notice,Muted,0,DT_RIGHT);
    Button(canvas,SimulatorTab,ui.simulator ? L"车损检查" : L"模拟控制",ui.simulator);
}

bool WriteCsv(const wchar_t* path, const Inspector& ui) {
    FILE* file = nullptr;
    if (_wfopen_s(&file,path,L"wb") != 0) return false;
    fputs("\xEF\xBB\xBF",file);
    fputs("type,ms_before_export,part,max_movement_mm,speed_kph,impact_strength,input_depth_mm,"
        "point_x_m,point_y_m,point_z_m,direction_x,direction_y,direction_z,state,camber_deg,toe_deg\n",file);
    const auto nameFor = [](size_t part, char (&name)[48]) {
        WideCharToMultiByte(CP_UTF8,0,PartNames[part],-1,name,std::size(name),nullptr,nullptr);
    };
    for (size_t i = 0; i < TotalParts; ++i) {
        char name[48]{};
        nameFor(i,name);
        if (i < GeometryCount) {
            const auto& part = ui.frame.parts[i];
            if (part.points) fprintf(file,"current,0,%s,%.3f,,,,,,,,,,%s,,\n",name,part.maximumMm,
                part.detached ? "detached" : part.loose ? "loose" : part.maximumMm > 0 ? "deformed" : "normal");
        } else if (i < FirstLamp) {
            const auto wheel = i-FirstWheel;
            if (ui.frame.wheelMask & (1u << wheel)) {
                const float bend = ui.frame.wheels[wheel];
                fprintf(file,"current,0,%s,,,,,,,,,,,%s,%.3f,%.3f\n",name,bend > 0 ? "deformed" : "normal",
                    bend * damage::WheelCamberDegrees,bend * damage::WheelToeDegrees);
            }
        } else if (i < FirstGlass) {
            const auto bit = LampBits[i-FirstLamp];
            if (ui.frame.visibleLamps & bit) fprintf(file,"current,0,%s,,,,,,,,,,,%s,,\n",name,
                ui.frame.lampMask & bit ? "broken" : "normal");
        } else {
            const auto bit = 1u << (i-FirstGlass);
            if (ui.frame.visibleGlass & bit) fprintf(file,"current,0,%s,,,,,,,,,,,%s,,\n",name,
                ui.frame.glassMask & bit ? "cracked" : "normal");
        }
    }
    for (const auto& sample : ui.series) {
        for (size_t i = 0; i < GeometryCount; ++i) {
            if (sample.maximum[i] < 0) continue;
            char name[48]{};
            nameFor(i,name);
            fprintf(file,"part,%llu,%s,%.3f,,,,,,,,,,,,\n",ui.frame.tick-sample.tick,name,sample.maximum[i]);
        }
    }
    for (const auto& event : ui.contacts) {
        const auto& hit = event.hit;
        fprintf(file,"%s,%llu,,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.4f,%.4f,%.4f,,,\n",event.fixed ? "fixed" : "collision",
            ui.frame.tick >= hit.tick ? ui.frame.tick-hit.tick : 0,
            std::sqrt(hit.maxStepSquared)*1000.f,hit.speedKph,hit.strength,hit.depth*1000.f,
            hit.point.x,hit.point.y,hit.point.z,hit.direction.x,hit.direction.y,hit.direction.z);
    }
    const bool written = !ferror(file);
    return fclose(file) == 0 && written;
}

void Export(HWND window, Inspector& ui) {
    if (ui.series.empty()) return;
    wchar_t path[MAX_PATH] = L"MW05-damage.csv";
    OPENFILENAMEW dialog{sizeof(dialog)};
    dialog.hwndOwner = window;
    dialog.lpstrFilter = L"CSV 文件\0*.csv\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = std::size(path);
    dialog.lpstrDefExt = L"csv";
    dialog.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog)) return;
    ui.notice = WriteCsv(path,ui) ? L"最近 30 秒的数据已导出。" : L"无法写入 CSV，请换一个保存位置。";
}

struct NumberForm {
    const wchar_t* title;
    const wchar_t* const* labels;
    size_t count;
    float* values;
};

INT_PTR CALLBACK NumberFormProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    constexpr int FieldId = 100;
    if (message == WM_INITDIALOG) {
        auto* form = reinterpret_cast<NumberForm*>(lParam);
        SetWindowLongPtrW(dialog,DWLP_USER,lParam);
        SetWindowTextW(dialog,form->title);
        const auto module = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog,GWLP_HINSTANCE));
        const auto font = GetStockObject(DEFAULT_GUI_FONT);
        const auto create = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id, RECT area) {
            MapDialogRect(dialog,&area);
            HWND child = CreateWindowExW(0,cls,text,WS_CHILD | WS_VISIBLE | style,area.left,area.top,
                area.right-area.left,area.bottom-area.top,dialog,reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),module,nullptr);
            SendMessageW(child,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
        };
        for (size_t i = 0; i < form->count; ++i) {
            const long y = 9 + 17 * static_cast<long>(i);
            wchar_t value[24];
            swprintf_s(value,L"%.5g",form->values[i]);
            create(L"STATIC",form->labels[i],0,0,{10,y+2,129,y+15});
            create(L"EDIT",value,WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,FieldId+static_cast<int>(i),{133,y,208,y+14});
        }
        const long y = 13 + 17 * static_cast<long>(form->count);
        create(L"BUTTON",L"应用",WS_TABSTOP | BS_DEFPUSHBUTTON,IDOK,{95,y,149,y+17});
        create(L"BUTTON",L"取消",WS_TABSTOP,IDCANCEL,{154,y,208,y+17});
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) { EndDialog(dialog,0); return TRUE; }
    if (LOWORD(wParam) != IDOK) return FALSE;
    auto* form = reinterpret_cast<NumberForm*>(GetWindowLongPtrW(dialog,DWLP_USER));
    std::array<float,6> values{};
    for (size_t i = 0; i < form->count; ++i) {
        wchar_t text[64];
        const int id = FieldId+static_cast<int>(i);
        GetDlgItemTextW(dialog,id,text,std::size(text));
        wchar_t* end = nullptr;
        values[i] = std::wcstof(text,&end);
        if (end != text && *end == L'\0' && std::isfinite(values[i])) continue;
        MessageBoxW(dialog,L"每一项都需要填入数字。",form->title,MB_ICONWARNING);
        SetFocus(GetDlgItem(dialog,id));
        return TRUE;
    }
    std::copy_n(values.begin(),form->count,form->values);
    EndDialog(dialog,1);
    return TRUE;
}

bool EditNumbers(HWND owner, NumberForm& form) {
    struct alignas(4) Template {
        DLGTEMPLATE dialog;
        WORD menu = 0, windowClass = 0, title = 0;
    } layout{};
    layout.dialog.style = WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_MODALFRAME | DS_CENTER;
    layout.dialog.cx = 218;
    layout.dialog.cy = static_cast<short>(37 + 17 * form.count);
    const auto module = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner,GWLP_HINSTANCE));
    return DialogBoxIndirectParamW(module,&layout.dialog,owner,NumberFormProc,reinterpret_cast<LPARAM>(&form)) == 1;
}

void ClickSimulator(HWND window, const Inspector& ui, POINT point) {
    if (!ui.hooksReady || !ui.frame.worldId) return;
    for (size_t i = 0; i < std::size(KeypadLocations); ++i) {
        const auto rect = KeypadArea(i);
        if (!PtInRect(&rect,point)) continue;
        if (i != 4) RequestAction({.action = SelectLocation, .location = KeypadLocations[i]});
        else if (!ui.frame.simulator.input.frozen) RequestAction(TestHit);
        return;
    }
    if (PtInRect(&WeakerButton,point) || PtInRect(&StrongerButton,point)) {
        RequestAction({.action = AdjustStrength, .strengthDelta = PtInRect(&StrongerButton,point) ? 1.0f : -1.0f});
        return;
    }
    for (size_t i = 0; i < std::size(SimulatorButtons); ++i) {
        if (!PtInRect(&SimulatorButtons[i],point)) continue;
        const auto action = SimulatorActions[i];
        if (!SimulatorActionAvailable(ui,action)) return;
        PanelCommand command{action,ui.selected};
        if (action == CustomHit) {
            constexpr const wchar_t* labels[]{L"接触点 X（前，米）",L"接触点 Y（左，米）",L"接触点 Z（上，米）",
                L"方向 X（前）",L"方向 Y（左）",L"方向 Z（上）"};
            const auto& sim = ui.frame.simulator;
            float values[]{sim.input.customPoint.x,sim.input.customPoint.y,sim.input.customPoint.z,
                sim.input.customDirection.x,sim.input.customDirection.y,sim.input.customDirection.z};
            NumberForm form{L"自定义撞击",labels,std::size(labels),values};
            if (!EditNumbers(window,form)) return;
            command.point = {values[0],values[1],values[2]};
            command.direction = {values[3],values[4],values[5]};
        } else if (action == UpdateSettings) {
            wchar_t depthLabel[48];
            swprintf_s(depthLabel,L"单次上限（最高 %.6g mm）",ui.frame.simulator.maxDepthLimit * 1000.0f);
            const wchar_t* labels[]{L"凹陷门槛（0.5–50）",L"每单位凹陷（0.1–100 mm）",depthLabel};
            const auto settings = ui.frame.simulator.settings;
            float values[]{settings.threshold,settings.depthPerStrength*1000.0f,settings.maxDepth*1000.0f};
            NumberForm form{L"车损算法参数",labels,std::size(labels),values};
            if (!EditNumbers(window,form)) return;
            command.settings = {values[0],values[1] / 1000.0f,values[2] / 1000.0f};
        }
        RequestAction(command);
        return;
    }
}

void Click(HWND window, Inspector& ui, POINT point) {
    if (PtInRect(&SimulatorTab,point)) { ui.simulator = !ui.simulator; return; }
    for (size_t i = 0; i < std::size(Buttons); ++i) {
        if (!PtInRect(&Buttons[i],point)) continue;
        switch (i) {
        case 0:
            if (ui.hooksReady && ui.frame.worldId && !ui.frame.simulator.input.frozen) {
                RequestAction(TestHit);
                ui.notice = L"已请求模拟撞击，请到游戏中查看结果。";
            }
            break;
        case 1:
            if (ui.hooksReady && ui.frame.worldId) {
                RequestAction(CompareView);
                ui.notice = L"已请求切换外观。";
            }
            break;
        case 2: ui.ClearHistory(); ui.notice = L"已清空曲线和碰撞记录。"; break;
        case 3: ui.paused = !ui.paused; ui.skipBufferedContacts = !ui.paused; ui.notice = L""; break;
        case 4: Export(window,ui); break;
        }
        return;
    }
    if (ui.simulator) { ClickSimulator(window,ui,point); return; }
    for (int i = 0; i < std::size(TabAreas); ++i) {
        if (PtInRect(&TabAreas[i],point)) { ui.Select(TabParts(i).first); return; }
    }
    for (int i = 0; i < std::size(ChartTabs); ++i) {
        if (PtInRect(&ChartTabs[i],point)) { ui.chart = i; return; }
    }
    if (PtInRect(&RowArea,point)) {
        const auto [first,end] = TabParts(ui.tab);
        const size_t selected = first + (point.y-RowArea.top)/29;
        if (selected < end) ui.Select(selected);
        return;
    }
    for (const auto& item : MapParts) {
        if (PtInRect(&item.area,point)) { ui.Select(item.part); return; }
    }
}

RECT Viewport(RECT client) {
    const float scale = std::min(static_cast<float>(client.right)/Width,static_cast<float>(client.bottom)/Height);
    const LONG w = static_cast<LONG>(Width*scale), h = static_cast<LONG>(Height*scale);
    const LONG x = (client.right-w)/2, y = (client.bottom-h)/2;
    return {x,y,x+w,y+h};
}

POINT LogicalPoint(HWND window, LPARAM coordinates) {
    RECT client{};
    GetClientRect(window,&client);
    const RECT area = Viewport(client);
    return {MulDiv(GET_X_LPARAM(coordinates)-area.left,Width,std::max(1L,area.right-area.left)),
        MulDiv(GET_Y_LPARAM(coordinates)-area.top,Height,std::max(1L,area.bottom-area.top))};
}

void Paint(HWND window, const Inspector& ui) {
    PAINTSTRUCT paint;
    HDC target = BeginPaint(window,&paint);
    RECT client{};
    GetClientRect(window,&client);
    const HDC back = CreateCompatibleDC(target);
    const HBITMAP bitmap = CreateCompatibleBitmap(target,client.right,client.bottom);
    if (back && bitmap && client.right && client.bottom) {
        const auto previous = SelectObject(back,bitmap);
        const HBRUSH matte = CreateSolidBrush(Background);
        if (matte) { FillRect(back,&client,matte); DeleteObject(matte); }
        const RECT view = Viewport(client);
        const int saved = SaveDC(back);
        SetMapMode(back,MM_ANISOTROPIC);
        SetWindowExtEx(back,Width,Height,nullptr);
        SetViewportExtEx(back,view.right-view.left,view.bottom-view.top,nullptr);
        SetViewportOrgEx(back,view.left,view.top,nullptr);
        Draw(back,ui,GetTickCount64());
        RestoreDC(back,saved);
        BitBlt(target,0,0,client.right,client.bottom,back,0,0,SRCCOPY);
        SelectObject(back,previous);
    }
    if (bitmap) DeleteObject(bitmap);
    if (back) DeleteDC(back);
    EndPaint(window,&paint);
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return TRUE;
    }
    auto* ui = reinterpret_cast<Inspector*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if (!ui) return DefWindowProcW(window,message,wParam,lParam);
    switch (message) {
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {939,648};
        return 0;
    case WM_ERASEBKGND: return TRUE;
    case WM_SIZE: InvalidateRect(window,nullptr,FALSE); return 0;
    case WM_TIMER:
        ui->Update(ReadSnapshot());
        if (!IsIconic(window)) InvalidateRect(window,nullptr,FALSE);
        return 0;
    case WM_PAINT: Paint(window,*ui); return 0;
    case WM_LBUTTONUP: Click(window,*ui,LogicalPoint(window,lParam)); InvalidateRect(window,nullptr,FALSE); return 0;
    case WM_MOUSEMOVE: {
        const POINT point = LogicalPoint(window,lParam);
        const int hover = PtInRect(&Plot,point) ? point.x : -1;
        if (ui->hoverX != hover) {
            ui->hoverX = hover;
            InvalidateRect(window,nullptr,FALSE);
        }
        if (hover >= 0) {
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window,0};
            TrackMouseEvent(&track);
        }
        return 0;
    }
    case WM_MOUSELEAVE: ui->hoverX = -1; InvalidateRect(window,nullptr,FALSE); return 0;
    case WM_DESTROY: KillTimer(window,1); PostQuitMessage(0); return 0;
    default: return DefWindowProcW(window,message,wParam,lParam);
    }
}

} // namespace

bool RunInspector(bool hooksReady) {
    HINSTANCE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCWSTR>(&RunInspector), &module);
    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = module;
    wc.hCursor = LoadCursorW(nullptr,IDC_ARROW);
    wc.lpszClassName = InspectorWindowClass;
    if (!RegisterClassW(&wc)) return false;
    Inspector ui;
    ui.hooksReady = hooksReady;
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    const int width = std::min<int>(Width+16,std::max<LONG>(939,work.right-work.left-36));
    const int height = std::min<int>(Height+40,std::max<LONG>(648,work.bottom-work.top-36));
    const HWND window = CreateWindowExW(0,InspectorWindowClass,L"MW05 车损检查",WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,
        CW_USEDEFAULT,width,height,nullptr,nullptr,module,&ui);
    if (!window) { UnregisterClassW(InspectorWindowClass,module); return false; }
    SetTimer(window,1,RefreshMs,nullptr);
    ShowWindow(window,SW_SHOWNOACTIVATE);
    MSG message;
    while (GetMessageW(&message,nullptr,0,0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    UnregisterClassW(InspectorWindowClass,module);
    return true;
}

} // namespace telemetry
