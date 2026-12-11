// DoorVisor — WinAPI + OpenGL 3 + ImGui
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <GL/gl.h>
#include <cstdio>
#include <string>
#include <vector>
#include <ctime>
#include <cmath>
#include <algorithm>
#include <deque>
#include <mutex>
#include <tuple>

#include "imgui.h"
#include "backends/imgui_impl_win32.h"
#include "backends/imgui_impl_opengl3.h"
#include "imgui_internal.h"

#include "../Systems/MapProject.h"
#include "../Systems/NetworkServer.h"

#pragma comment(lib, "opengl32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static bool g_running = true;

// ---------- Параметры запуска ----------

struct LaunchOptions {
    std::string mapName = "Untitled";
    bool editorMode = false;
};

static LaunchOptions ParseCommandLine() {
    LaunchOptions opt;
    int argc = 0;
    LPWSTR* argvW = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argvW) return opt;

    auto w2u8 = [](const wchar_t* w) -> std::string {
        int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
        std::string s(len - 1, 0);
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len, nullptr, nullptr);
        return s;
    };

    for (int i = 1; i < argc; ++i) {
        std::string arg = w2u8(argvW[i]);
        if (arg == "-editor") opt.editorMode = true;
        else if (arg == "-map" && i + 1 < argc) opt.mapName = w2u8(argvW[++i]);
    }

    LocalFree(argvW);
    return opt;
}

// ---------- Глобальное состояние ----------

static MapProject g_project;
static NetworkServer g_server;
static bool g_showDemoWindow = false;
static bool g_layoutInitialized = false;

static const uint16_t kNetPort = 8888;
static std::atomic<bool> g_logEnabled{false};  // true — писать логи (наблюдение)

// Очередь событий от сетевого потока к главному
struct PendingEvent {
    int doorId;
    bool isOpen;
    uint64_t timestamp;
};
static std::mutex g_eventMutex;
static std::deque<PendingEvent> g_eventQueue;

// Последний полученный пакет (для статуса в UI)
static std::mutex g_lastPktMutex;
static std::string g_lastPktSource = "-";
static std::string g_lastPktText = "-";
static uint64_t g_lastPktTime = 0;

// Кэш журнала событий на выбранную дату: чтобы не читать файл каждый кадр
static std::vector<LogEvent> g_histEvents;
static std::string g_histKey;
static bool g_historyDirty = true;

// Режим просмотра истории: карта показывает состояние дверей на выбранный
// момент времени, а не текущее
static bool g_historyMode = false;

struct Camera {
    ImVec2 offset{0, 0};
    float  zoom = 1.0f;
};
static Camera g_cam;

enum class Tool { Select, Wall, Door, Erase };
static Tool g_tool = Tool::Select;
static Tool g_prevTool = Tool::Select;

static int g_selectedDoor = -1;
static int g_selectedWall = -1;

static float g_newWallThickness = 0.3f;
static float g_newDoorAngle = 0.0f;
static float g_newDoorLength = 0.85f;
static bool  g_doorUseCenter = false;

static bool   g_wallDrawing = false;
static ImVec2 g_wallStartCell{0, 0};

static int g_timeSeconds = 0;
static int g_dateDay = 1, g_dateMonth = 1, g_dateYear = 2026;

// --- Параметры тестового пакета (панель в редакторе) ---
static int  g_testDoorId = 1;
static int g_testOpenState = 1;

// ---------- Оконная процедура ----------

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp))
        return true;

    switch (msg) {
        case WM_SIZE: {
            int w = LOWORD(lp), h = HIWORD(lp);
            glViewport(0, 0, w, h);
            return 0;
        }
        case WM_CLOSE:
            g_running = false;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

// ---------- Хелперы ----------

static ImVec2 CellToScreen(ImVec2 canvasPos, float cx, float cy, float cellPx) {
    return ImVec2(canvasPos.x + g_cam.offset.x + cx * cellPx,
                  canvasPos.y + g_cam.offset.y + cy * cellPx);
}

static ImVec2 ScreenToCell(ImVec2 canvasPos, ImVec2 screen, float cellPx) {
    return ImVec2((screen.x - canvasPos.x - g_cam.offset.x) / cellPx,
                  (screen.y - canvasPos.y - g_cam.offset.y) / cellPx);
}

static float CellPx() {
    return g_project.Grid().cellSize * g_cam.zoom;
}

static void SnapDoorPosition(ImVec2 cellFloat, float angle, bool useCenter,
                              float& outX, float& outY) {
    const auto& grid = g_project.Grid();

    if (useCenter) {
        outX = std::floor(cellFloat.x) + 0.5f;
        outY = std::floor(cellFloat.y) + 0.5f;
    } else {
        float a = angle;
        while (a < 0) a += 360.0f;
        while (a >= 360.0f) a -= 360.0f;

        bool horizontal = (a < 45.0f || a >= 315.0f) ||
                          (a >= 135.0f && a < 225.0f);
        if (horizontal) {
            outX = std::floor(cellFloat.x) + 0.5f;
            outY = std::floor(cellFloat.y);
        } else {
            outX = std::floor(cellFloat.x);
            outY = std::floor(cellFloat.y) + 0.5f;
        }
    }

    if (outX < 0) outX = 0;
    if (outY < 0) outY = 0;
    if (outX > (float)grid.cols) outX = (float)grid.cols;
    if (outY > (float)grid.rows) outY = (float)grid.rows;
}

static ImVec2 ClosestPointOnSegment(ImVec2 A, ImVec2 B, ImVec2 P) {
    ImVec2 AB(B.x - A.x, B.y - A.y);
    ImVec2 AP(P.x - A.x, P.y - A.y);
    float ab2 = AB.x*AB.x + AB.y*AB.y;
    if (ab2 < 1e-6f) return A;
    float t = (AP.x*AB.x + AP.y*AB.y) / ab2;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return ImVec2(A.x + AB.x * t, A.y + AB.y * t);
}

static int HitTestDoor(ImVec2 canvasPos, ImVec2 mouse, float cellPx) {
    float radius = std::max(8.0f, cellPx * 0.6f);
    auto& doors = g_project.Doors();
    for (int i = (int)doors.size() - 1; i >= 0; --i) {
        const auto& d = doors[i];
        ImVec2 p = CellToScreen(canvasPos, d.x, d.y, cellPx);
        float dx = mouse.x - p.x, dy = mouse.y - p.y;
        if (dx*dx + dy*dy <= radius*radius) return i;
    }
    return -1;
}

static int HitTestWall(ImVec2 canvasPos, ImVec2 mouse, float cellPx) {
    auto& walls = g_project.Walls();
    int best = -1;
    float bestDist = 1e9f;
    for (int i = 0; i < (int)walls.size(); ++i) {
        const auto& w = walls[i];
        ImVec2 a = CellToScreen(canvasPos, w.x1, w.y1, cellPx);
        ImVec2 b = CellToScreen(canvasPos, w.x2, w.y2, cellPx);
        ImVec2 c = ClosestPointOnSegment(a, b, mouse);
        float dx = mouse.x - c.x, dy = mouse.y - c.y;
        float dist = std::sqrt(dx*dx + dy*dy);
        float threshold = std::max(4.0f, w.thickness * cellPx * 0.5f + 3.0f);
        if (dist <= threshold && dist < bestDist) {
            bestDist = dist;
            best = i;
        }
    }
    return best;
}

static void DrawGrid(ImDrawList* draw, ImVec2 canvasPos, ImVec2 canvasSize, float cellPx) {
    const auto& grid = g_project.Grid();
    if (!grid.showGrid) return;

    ImU32 col = IM_COL32(50, 50, 60, 255);

    ImVec2 topLeft  = ScreenToCell(canvasPos, canvasPos, cellPx);
    ImVec2 botRight = ScreenToCell(canvasPos,
        ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), cellPx);

    int x0 = std::max(0, (int)std::floor(topLeft.x));
    int y0 = std::max(0, (int)std::floor(topLeft.y));
    int x1 = std::min(grid.cols, (int)std::ceil(botRight.x));
    int y1 = std::min(grid.rows, (int)std::ceil(botRight.y));

    if (grid.dots) {
        float r = std::max(1.0f, cellPx * 0.04f);
        for (int x = x0; x <= x1; ++x)
            for (int y = y0; y <= y1; ++y) {
                ImVec2 p = CellToScreen(canvasPos, (float)x, (float)y, cellPx);
                draw->AddCircleFilled(p, r, col);
            }
    } else {
        for (int x = x0; x <= x1; ++x) {
            ImVec2 a = CellToScreen(canvasPos, (float)x, 0, cellPx);
            ImVec2 b = CellToScreen(canvasPos, (float)x, (float)grid.rows, cellPx);
            draw->AddLine(a, b, col);
        }
        for (int y = y0; y <= y1; ++y) {
            ImVec2 a = CellToScreen(canvasPos, 0, (float)y, cellPx);
            ImVec2 b = CellToScreen(canvasPos, (float)grid.cols, (float)y, cellPx);
            draw->AddLine(a, b, col);
        }
    }
}

static void DrawWalls(ImDrawList* draw, ImVec2 canvasPos, float cellPx,
                      bool editorMode, int selectedIdx) {
    auto& walls = g_project.Walls();
    for (int i = 0; i < (int)walls.size(); ++i) {
        const auto& w = walls[i];
        ImVec2 a = CellToScreen(canvasPos, w.x1, w.y1, cellPx);
        ImVec2 b = CellToScreen(canvasPos, w.x2, w.y2, cellPx);
        float thick = std::max(1.0f, w.thickness * cellPx);
        ImU32 col = (editorMode && i == selectedIdx)
            ? IM_COL32(255, 200, 60, 255)
            : IM_COL32(200, 200, 210, 255);
        draw->AddLine(a, b, col, thick);
    }
}

static void DrawOneDoor(ImDrawList* draw, ImVec2 canvasPos, float cellPx,
                        const Door& d, ImU32 col, float alpha = 1.0f) {
    ImVec2 p = CellToScreen(canvasPos, d.x, d.y, cellPx);

    float half = cellPx * (d.length * 0.5f);
    float angleRad = d.angle * 3.14159265f / 180.0f;
    float dx = std::cos(angleRad) * half;
    float dy = std::sin(angleRad) * half;

    ImVec2 a(p.x - dx, p.y - dy);
    ImVec2 b(p.x + dx, p.y + dy);

    float thick = std::max(3.0f, cellPx * 0.15f);

    ImU32 outlineCol = IM_COL32(0, 0, 0, (int)(220 * alpha));
    draw->AddLine(a, b, outlineCol, thick + 2.0f);

    ImU32 mainCol = (col & 0x00FFFFFF) | ((int)(alpha * 255) << 24);
    draw->AddLine(a, b, mainCol, thick);

    char label[16];
    std::snprintf(label, sizeof(label), "%d", d.id);
    ImVec2 ts = ImGui::CalcTextSize(label);
    ImU32 labelCol = IM_COL32(255, 255, 255, (int)(230 * alpha));
    draw->AddText(ImVec2(p.x - ts.x * 0.5f, p.y - cellPx * 0.55f - ts.y),
                  labelCol, label);
}

static void DrawDoors(ImDrawList* draw, ImVec2 canvasPos, float cellPx,
                      bool editorMode, int selectedIdx) {
    auto& doors = g_project.Doors();
    for (int i = 0; i < (int)doors.size(); ++i) {
        const auto& d = doors[i];
        ImU32 col;
        if (editorMode)
            col = (i == selectedIdx) ? IM_COL32(255, 200, 60, 255)
                                     : IM_COL32(100, 140, 220, 255);
        else
            col = d.isOpen ? IM_COL32(70, 200, 70, 255)
                           : IM_COL32(230, 70, 70, 255);
        DrawOneDoor(draw, canvasPos, cellPx, d, col);
    }
}

static bool HandleCamera(ImVec2 canvasPos, ImVec2 canvasSize, bool hovered) {
    ImGuiIO& io = ImGui::GetIO();
    bool captured = false;

    if (hovered) {
        if (io.MouseWheel != 0.0f) {
            float oldZoom = g_cam.zoom;
            g_cam.zoom *= (io.MouseWheel > 0) ? 1.15f : (1.0f / 1.15f);
            if (g_cam.zoom < 0.15f) g_cam.zoom = 0.15f;
            if (g_cam.zoom > 8.0f)  g_cam.zoom = 8.0f;

            float px = io.MousePos.x - canvasPos.x;
            float py = io.MousePos.y - canvasPos.y;
            float k = g_cam.zoom / oldZoom;
            g_cam.offset.x = px - (px - g_cam.offset.x) * k;
            g_cam.offset.y = py - (py - g_cam.offset.y) * k;
            captured = true;
        }
        if (ImGui::IsMouseDragging(ImGuiMouseButton_Right) ||
            ImGui::IsMouseDragging(ImGuiMouseButton_Middle)) {
            ImVec2 d = io.MouseDelta;
            g_cam.offset.x += d.x;
            g_cam.offset.y += d.y;
            captured = true;
        }
    }
    return captured;
}

// ---------- История событий ----------

// Начало суток (локальное время) в формате unix-времени
static uint64_t DayStartTimestamp(int year, int month, int day) {
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon  = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = 0;
    tm.tm_min  = 0;
    tm.tm_sec  = 0;
    tm.tm_isdst = -1;
    std::time_t t = std::mktime(&tm);
    if (t == (std::time_t)-1) return 0;
    return (uint64_t)t;
}

// Перечитать журнал за выбранную дату, если дата сменилась или пришли
// новые события
static void RefreshHistoryCache() {
    char key[32];
    std::snprintf(key, sizeof(key), "%04d-%02d-%02d",
                  g_dateYear, g_dateMonth, g_dateDay);
    if (!g_historyDirty && g_histKey == key) return;

    g_histEvents = g_project.LoadLogsForDate(g_dateYear, g_dateMonth, g_dateDay);
    std::sort(g_histEvents.begin(), g_histEvents.end(),
              [](const LogEvent& a, const LogEvent& b) {
                  return a.timestamp < b.timestamp;
              });
    g_histKey = key;
    g_historyDirty = false;
}

static const char* DoorNameById(int id) {
    for (const auto& d : g_project.Doors())
        if (d.id == id) return d.name.c_str();
    return "(нет в карте)";
}

// Применить к дверям состояние на момент времени ts
static void ApplyHistoryState(uint64_t ts) {
    for (auto& d : g_project.Doors()) {
        bool found = false;
        // События отсортированы по возрастанию — идём с конца
        for (auto it = g_histEvents.rbegin(); it != g_histEvents.rend(); ++it) {
            if (it->doorId != d.id) continue;
            if (it->timestamp > ts) continue;
            d.isOpen = it->isOpen;
            found = true;
            break;
        }
        if (!found) d.isOpen = false;
    }
}

static void SetDateTimeToNow() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    g_dateDay   = tm.tm_mday;
    g_dateMonth = tm.tm_mon + 1;
    g_dateYear  = tm.tm_year + 1900;
    g_timeSeconds = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
}

// ---------- Обработка событий от сети (в главном потоке) ----------

static void ProcessNetworkEvents() {
    std::deque<PendingEvent> local;
    {
        std::lock_guard<std::mutex> lk(g_eventMutex);
        std::swap(local, g_eventQueue);
    }
    for (const auto& ev : local) {
        // Обновляем состояние двери в карте
        for (auto& d : g_project.Doors()) {
            if (d.id == ev.doorId) {
                d.isOpen = ev.isOpen;
                break;
            }
        }
        // Пишем в лог
        if (g_logEnabled.load()) {
            g_project.AppendLogEvent(ev.doorId, ev.isOpen, ev.timestamp);
        }
        g_historyDirty = true;
    }
}

// ---------- UI: наблюдение ----------

static void DrawMonitorUI() {
    // Перечитываем журнал, если пришли новые события или сменилась дата
    RefreshHistoryCache();

    // В режиме истории карта показывает состояние на выбранный момент
    if (g_historyMode) {
        uint64_t dayStart = DayStartTimestamp(g_dateYear, g_dateMonth, g_dateDay);
        ApplyHistoryState(dayStart + (uint64_t)g_timeSeconds);
    }

    ImGui::Begin("Устройства");
    ImGui::Text("Карта: %s", g_project.GetName().c_str());
    ImGui::Separator();
    for (auto& door : g_project.Doors()) {
        ImVec4 color = door.isOpen
            ? ImVec4(0.3f, 1.0f, 0.3f, 1.0f)
            : ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
        ImGui::TextColored(color, "[%s] %s",
                           door.isOpen ? "ОТКР" : "ЗАКР",
                           door.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%s)", door.ip.c_str());
    }
    if (g_project.Doors().empty())
        ImGui::TextDisabled("Двери не настроены");

    ImGui::Separator();
    ImGui::Text("Сеть: порт %u %s", g_server.GetPort(),
                g_server.IsRunning() ? "активен" : "выключен");
    if (!g_server.IsRunning()) {
        ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f),
                           "Порт %u занят другой программой", kNetPort);
    }
    {
        std::lock_guard<std::mutex> lk(g_lastPktMutex);
        ImGui::TextDisabled("Последний: %s '%s'",
                            g_lastPktSource.c_str(), g_lastPktText.c_str());
    }
    ImGui::End();

    ImGui::Begin("История");
    ImGui::Text("События за %02d.%02d.%04d: %d",
                g_dateDay, g_dateMonth, g_dateYear, (int)g_histEvents.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("Обновить")) g_historyDirty = true;
    ImGui::Separator();

    if (g_histEvents.empty()) {
        ImGui::TextDisabled("За эту дату событий нет.");
    } else if (ImGui::BeginTable("logs", 3,
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Время", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("Дверь", ImGuiTableColumnFlags_WidthFixed, 120.0f);
        ImGui::TableSetupColumn("Событие", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        ImGuiListClipper clipper;
        clipper.Begin((int)g_histEvents.size());
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                // Новые события показываем сверху
                const LogEvent& ev = g_histEvents[g_histEvents.size() - 1 - i];

                std::time_t t = (std::time_t)ev.timestamp;
                std::tm tm{};
#ifdef _WIN32
                localtime_s(&tm, &t);
#else
                localtime_r(&t, &tm);
#endif
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::Text("%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%s", DoorNameById(ev.doorId));
                ImGui::TableSetColumnIndex(2);
                ImVec4 col = ev.isOpen ? ImVec4(0.3f, 1.0f, 0.3f, 1.0f)
                                       : ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
                ImGui::TextColored(col, "%s", ev.isOpen ? "Открыта" : "Закрыта");
            }
        }
        ImGui::EndTable();
    }
    ImGui::End();

    ImGui::Begin("Карта");

    ImGui::Text("Дата:");
    ImGui::SameLine(); ImGui::SetNextItemWidth(70);
    ImGui::InputInt("##day",   &g_dateDay,   0, 0);
    ImGui::SameLine(); ImGui::Text(".");
    ImGui::SameLine(); ImGui::SetNextItemWidth(70);
    ImGui::InputInt("##month", &g_dateMonth, 0, 0);
    ImGui::SameLine(); ImGui::Text(".");
    ImGui::SameLine(); ImGui::SetNextItemWidth(100);
    ImGui::InputInt("##year",  &g_dateYear,  0, 0);

    if (g_dateDay < 1) g_dateDay = 1;
    if (g_dateDay > 31) g_dateDay = 31;
    if (g_dateMonth < 1) g_dateMonth = 1;
    if (g_dateMonth > 12) g_dateMonth = 12;
    if (g_dateYear < 2000) g_dateYear = 2000;
    if (g_dateYear > 2100) g_dateYear = 2100;

    ImGui::SameLine();
    ImGui::Text("   Зум: %.2f", g_cam.zoom);
    ImGui::SameLine();
    if (ImGui::SmallButton("100%")) g_cam.zoom = 1.0f;
    ImGui::SameLine();
    if (ImGui::SmallButton("Сброс камеры")) { g_cam.offset = ImVec2(0,0); g_cam.zoom = 1.0f; }

    ImGui::SetNextItemWidth(-1);
    ImGui::SliderInt("##timesec", &g_timeSeconds, 0, 86399, "", ImGuiSliderFlags_AlwaysClamp);
    int hh = g_timeSeconds / 3600;
    int mm = (g_timeSeconds % 3600) / 60;
    int ss = g_timeSeconds % 60;
    ImGui::Text("Время: %02d:%02d:%02d", hh, mm, ss);

    if (ImGui::Checkbox("Режим истории", &g_historyMode)) {
        // При выходе из режима истории возвращаем актуальное состояние
        if (!g_historyMode) g_project.RefreshDoorStates();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Сейчас")) SetDateTimeToNow();
    if (g_historyMode)
        ImGui::TextDisabled("Карта и список дверей показывают состояние "
                            "на выбранные дату и время");

    ImVec2 canvasPos = ImGui::GetCursorScreenPos();
    ImVec2 canvasSize = ImGui::GetContentRegionAvail();
    if (canvasSize.x < 50) canvasSize.x = 50;
    if (canvasSize.y < 50) canvasSize.y = 50;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(canvasPos,
        ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
        IM_COL32(20, 20, 25, 255));

    ImGui::InvisibleButton("##canvas", canvasSize,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
        ImGuiButtonFlags_MouseButtonMiddle);
    bool hovered = ImGui::IsItemHovered();
    HandleCamera(canvasPos, canvasSize, hovered);

    draw->PushClipRect(canvasPos,
        ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), true);
    float cellPx = CellPx();
    DrawGrid(draw, canvasPos, canvasSize, cellPx);
    DrawWalls(draw, canvasPos, cellPx, false, -1);
    DrawDoors(draw, canvasPos, cellPx, false, -1);
    draw->PopClipRect();
    ImGui::End();
}

// ---------- UI: редактор ----------

static void DrawEditorUI() {
    if (g_tool != g_prevTool) {
        g_wallDrawing = false;
        g_prevTool = g_tool;
    }

    ImGui::Begin("Инструменты");
    ImGui::Text("Редактор: %s", g_project.GetName().c_str());
    ImGui::Separator();

    ImGui::Text("Инструмент:");
    if (ImGui::RadioButton("Выбор (S)", g_tool == Tool::Select)) g_tool = Tool::Select;
    if (ImGui::RadioButton("Стена (W)", g_tool == Tool::Wall))   g_tool = Tool::Wall;
    if (ImGui::RadioButton("Дверь (D)", g_tool == Tool::Door))   g_tool = Tool::Door;
    if (ImGui::RadioButton("Удалить (E)", g_tool == Tool::Erase)) g_tool = Tool::Erase;

    ImGui::Separator();
    if (ImGui::Button("Сохранить")) g_project.Save();
    ImGui::SameLine();
    if (ImGui::Button("Перезагрузить")) g_project.Load(g_project.GetName());

    ImGui::Separator();
    ImGui::Text("Сетка");
    GridConfig& grid = g_project.Grid();
    ImGui::DragInt("Столбцы", &grid.cols, 1.0f, 4, 256);
    ImGui::DragInt("Строки",  &grid.rows, 1.0f, 4, 128);
    ImGui::Checkbox("Точки",      &grid.dots);
    ImGui::Checkbox("Показывать", &grid.showGrid);
    ImGui::Checkbox("Привязка",   &grid.snapToGrid);

    ImGui::Separator();
    ImGui::Text("Новая стена");
    ImGui::DragFloat("Толщина стены", &g_newWallThickness, 0.05f, 0.05f, 3.0f, "%.2f");

    ImGui::Separator();
    ImGui::Text("Новая дверь");
    ImGui::Checkbox("Центр клетки", &g_doorUseCenter);
    ImGui::DragFloat("Длина двери", &g_newDoorLength, 0.05f, 0.1f, 3.0f, "%.2f");
    ImGui::DragFloat("Угол двери",  &g_newDoorAngle, 5.0f, 0.0f, 360.0f, "%.0f°");

    ImGui::Separator();
    ImGui::Text("Камера: зум %.2f", g_cam.zoom);
    ImGui::SameLine();
    if (ImGui::SmallButton("100%")) g_cam.zoom = 1.0f;
    if (ImGui::SmallButton("Сброс камеры")) { g_cam.offset = ImVec2(0,0); g_cam.zoom = 1.0f; }
    ImGui::TextDisabled("Колесо — зум, ПКМ/СКМ — панорама");

    // ============ ТЕСТ СЕТИ ============
    ImGui::Separator();
    ImGui::Text("Тест сети");
    ImGui::TextDisabled("Отправка UDP-пакета на 127.0.0.1:%u", kNetPort);

    ImGui::Text("Дверь:");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    if (ImGui::BeginCombo("##testdoor", 
            g_project.Doors().empty() ? "(нет дверей)" :
            std::to_string(g_testDoorId).c_str())) {
        for (const auto& d : g_project.Doors()) {
            bool selected = (g_testDoorId == d.id);
            char label[128];
            std::snprintf(label, sizeof(label), "ID %d — %s", d.id, d.name.c_str());
            if (ImGui::Selectable(label, selected))
                g_testDoorId = d.id;
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }

    ImGui::RadioButton("Открыть",  &g_testOpenState, 1);
	ImGui::SameLine();
	ImGui::RadioButton("Закрыть", &g_testOpenState, 0);

    if (ImGui::Button("Отправить пакет")) {
		if (!g_project.Doors().empty()) {
			NetworkServer::SendPacket("127.0.0.1", kNetPort,
									   g_testDoorId, g_testOpenState == 1);
			printf("[TEST] Sent: ID=%d;STATE=%d\n",
				   g_testDoorId, g_testOpenState);
		}
	}

    ImGui::TextDisabled("Сервер: %s (порт %u)",
                        g_server.IsRunning() ? "активен" : "выключен",
                        g_server.GetPort());
    bool logOn = g_logEnabled.load();
    if (ImGui::Checkbox("Писать события в журнал", &logOn))
        g_logEnabled.store(logOn);
    ImGui::TextDisabled("Логи: %s", g_logEnabled.load() ? "включены" : "выключены");

    ImGui::End();

    // ============ ДВЕРИ ============
    ImGui::Begin("Двери");
    if (g_selectedDoor >= 0 && g_selectedDoor < (int)g_project.Doors().size()) {
        auto& d = g_project.Doors()[g_selectedDoor];
        ImGui::Text("Дверь ID %d", d.id);
        ImGui::Separator();
        char nameBuf[128];
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", d.name.c_str());
        if (ImGui::InputText("Имя", nameBuf, sizeof(nameBuf))) d.name = nameBuf;
        char ipBuf[64];
        std::snprintf(ipBuf, sizeof(ipBuf), "%s", d.ip.c_str());
        if (ImGui::InputText("IP", ipBuf, sizeof(ipBuf))) d.ip = ipBuf;
        float xy[2] = { d.x, d.y };
        if (ImGui::InputFloat2("Позиция", xy, "%.2f")) { d.x = xy[0]; d.y = xy[1]; }
        ImGui::DragFloat("Угол", &d.angle, 5.0f, 0.0f, 360.0f, "%.0f°");
        ImGui::DragFloat("Длина", &d.length, 0.05f, 0.1f, 3.0f, "%.2f");
        if (ImGui::Button("Удалить дверь")) {
            g_project.Doors().erase(g_project.Doors().begin() + g_selectedDoor);
            g_selectedDoor = -1;
        }
        ImGui::Separator();
    } else {
        ImGui::TextDisabled("Дверь не выбрана");
        ImGui::Separator();
    }

    if (ImGui::BeginTable("##doors_table", 4,
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("ID",  ImGuiTableColumnFlags_WidthFixed, 30);
        ImGui::TableSetupColumn("Поз", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Имя", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("",    ImGuiTableColumnFlags_WidthFixed, 24);
        ImGui::TableHeadersRow();
        int eraseIdx = -1;
        for (int i = 0; i < (int)g_project.Doors().size(); ++i) {
            auto& d = g_project.Doors()[i];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable(std::to_string(d.id).c_str(), i == g_selectedDoor,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, 0)))
                g_selectedDoor = i;
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("(%.1f,%.1f)", d.x, d.y);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%s", d.name.c_str());
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton("X")) eraseIdx = i;
            ImGui::PopID();
        }
        if (eraseIdx >= 0) {
            g_project.Doors().erase(g_project.Doors().begin() + eraseIdx);
            if (g_selectedDoor == eraseIdx) g_selectedDoor = -1;
            else if (g_selectedDoor > eraseIdx) g_selectedDoor--;
        }
        ImGui::EndTable();
    }

    if (ImGui::Button("Добавить дверь")) {
        Door d;
        d.id = (int)g_project.Doors().size() + 1;
        d.name = "Новая дверь";
        d.ip = "192.168.1.100";
        d.x = 0.5f; d.y = 0.5f;
        d.length = g_newDoorLength;
        g_project.Doors().push_back(d);
        g_selectedDoor = (int)g_project.Doors().size() - 1;
        g_selectedWall = -1;
    }
    ImGui::End();

    // ============ СТЕНЫ ============
    ImGui::Begin("Стены");
    if (g_selectedWall >= 0 && g_selectedWall < (int)g_project.Walls().size()) {
        auto& w = g_project.Walls()[g_selectedWall];
        ImGui::Text("Стена #%d", g_selectedWall + 1);
        ImGui::Separator();
        float xy[4] = { w.x1, w.y1, w.x2, w.y2 };
        if (ImGui::InputFloat4("x1 y1 x2 y2", xy, "%.0f")) {
            w.x1 = xy[0]; w.y1 = xy[1]; w.x2 = xy[2]; w.y2 = xy[3];
        }
        ImGui::DragFloat("Толщина", &w.thickness, 0.05f, 0.05f, 3.0f, "%.2f");
        if (ImGui::Button("Удалить стену")) {
            g_project.Walls().erase(g_project.Walls().begin() + g_selectedWall);
            g_selectedWall = -1;
        }
        ImGui::Separator();
    } else {
        ImGui::TextDisabled("Стена не выбрана");
        ImGui::Separator();
    }

    if (ImGui::BeginTable("##walls_table", 4,
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("#",     ImGuiTableColumnFlags_WidthFixed, 30);
        ImGui::TableSetupColumn("От",    ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("До",    ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("",      ImGuiTableColumnFlags_WidthFixed, 24);
        ImGui::TableHeadersRow();
        int eraseIdx = -1;
        for (int i = 0; i < (int)g_project.Walls().size(); ++i) {
            auto& w = g_project.Walls()[i];
            ImGui::PushID(i + 10000);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char buf[16]; std::snprintf(buf, sizeof(buf), "%d", i + 1);
            if (ImGui::Selectable(buf, i == g_selectedWall,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap,
                                  ImVec2(0, 0)))
                g_selectedWall = i;
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("(%.0f,%.0f)", w.x1, w.y1);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("(%.0f,%.0f)", w.x2, w.y2);
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton("X")) eraseIdx = i;
            ImGui::PopID();
        }
        if (eraseIdx >= 0) {
            g_project.Walls().erase(g_project.Walls().begin() + eraseIdx);
            if (g_selectedWall == eraseIdx) g_selectedWall = -1;
            else if (g_selectedWall > eraseIdx) g_selectedWall--;
        }
        ImGui::EndTable();
    }
    ImGui::End();

    // ============ КАРТА ============
    ImGui::Begin("Карта (редактор)");
    ImVec2 canvasPos = ImGui::GetCursorScreenPos();
    ImVec2 canvasSize = ImGui::GetContentRegionAvail();
    if (canvasSize.x < 50) canvasSize.x = 50;
    if (canvasSize.y < 50) canvasSize.y = 50;

    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(canvasPos,
        ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y),
        IM_COL32(25, 25, 30, 255));

    ImGui::InvisibleButton("##canvas", canvasSize,
        ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight |
        ImGuiButtonFlags_MouseButtonMiddle);
    bool hovered = ImGui::IsItemHovered();
    bool camCaptured = HandleCamera(canvasPos, canvasSize, hovered);

    float cellPx = CellPx();
    ImGuiIO& io = ImGui::GetIO();
    static int draggingDoor = -1;

    if (hovered && !camCaptured) {
        int hitDoor = HitTestDoor(canvasPos, io.MousePos, cellPx);
        int hitWall = HitTestWall(canvasPos, io.MousePos, cellPx);

        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            ImVec2 cell = ScreenToCell(canvasPos, io.MousePos, cellPx);
            int cx = (int)std::floor(cell.x);
            int cy = (int)std::floor(cell.y);
            if (cx < 0) cx = 0; if (cy < 0) cy = 0;
            if (cx >= grid.cols) cx = grid.cols - 1;
            if (cy >= grid.rows) cy = grid.rows - 1;

            switch (g_tool) {
                case Tool::Select:
                    if (hitDoor >= 0) {
                        g_selectedDoor = hitDoor;
                        g_selectedWall = -1;
                        draggingDoor = hitDoor;
                    } else if (hitWall >= 0) {
                        g_selectedWall = hitWall;
                        g_selectedDoor = -1;
                        draggingDoor = -1;
                    } else {
                        g_selectedDoor = -1;
                        g_selectedWall = -1;
                        draggingDoor = -1;
                    }
                    break;
                case Tool::Door:
                    if (hitDoor < 0) {
                        Door d;
                        d.id = (int)g_project.Doors().size() + 1;
                        d.name = "Новая дверь";
                        d.ip = "192.168.1.100";
                        SnapDoorPosition(cell, g_newDoorAngle, g_doorUseCenter, d.x, d.y);
                        d.angle = g_newDoorAngle;
                        d.length = g_newDoorLength;
                        g_project.Doors().push_back(d);
                        g_selectedDoor = (int)g_project.Doors().size() - 1;
                        g_selectedWall = -1;
                    }
                    break;
                case Tool::Wall: {
                    if (!g_wallDrawing) {
                        g_wallStartCell = ImVec2((float)cx, (float)cy);
                        g_wallDrawing = true;
                    } else {
                        Wall w;
                        w.x1 = g_wallStartCell.x;
                        w.y1 = g_wallStartCell.y;
                        w.x2 = (float)cx;
                        w.y2 = (float)cy;
                        w.thickness = g_newWallThickness;
                        g_project.Walls().push_back(w);
                        g_wallDrawing = false;
                    }
                    break;
                }
                case Tool::Erase:
                    if (hitDoor >= 0) {
                        g_project.Doors().erase(g_project.Doors().begin() + hitDoor);
                        g_selectedDoor = -1;
                    } else if (hitWall >= 0) {
                        g_project.Walls().erase(g_project.Walls().begin() + hitWall);
                        g_selectedWall = -1;
                    }
                    break;
            }
        }

        if (draggingDoor >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            ImVec2 cell = ScreenToCell(canvasPos, io.MousePos, cellPx);
            if (draggingDoor < (int)g_project.Doors().size()) {
                auto& d = g_project.Doors()[draggingDoor];
                SnapDoorPosition(cell, d.angle, g_doorUseCenter, d.x, d.y);
            }
        }
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) draggingDoor = -1;
        if (g_wallDrawing && ImGui::IsKeyPressed(ImGuiKey_Escape)) g_wallDrawing = false;
    }

    draw->PushClipRect(canvasPos,
        ImVec2(canvasPos.x + canvasSize.x, canvasPos.y + canvasSize.y), true);

    DrawGrid(draw, canvasPos, canvasSize, cellPx);
    DrawWalls(draw, canvasPos, cellPx, true, g_selectedWall);
    DrawDoors(draw, canvasPos, cellPx, true, g_selectedDoor);

    if (g_wallDrawing) {
        ImVec2 startP = CellToScreen(canvasPos, g_wallStartCell.x, g_wallStartCell.y, cellPx);
        draw->AddCircleFilled(startP, 7.0f, IM_COL32(255, 200, 60, 220));
        draw->AddCircle(startP, 7.0f, IM_COL32(0, 0, 0, 220), 0, 2.0f);
        if (hovered) {
            ImVec2 cell = ScreenToCell(canvasPos, io.MousePos, cellPx);
            int cx = (int)std::floor(cell.x);
            int cy = (int)std::floor(cell.y);
            if (cx < 0) cx = 0; if (cy < 0) cy = 0;
            if (cx >= grid.cols) cx = grid.cols - 1;
            if (cy >= grid.rows) cy = grid.rows - 1;
            ImVec2 a = CellToScreen(canvasPos, g_wallStartCell.x, g_wallStartCell.y, cellPx);
            ImVec2 b = CellToScreen(canvasPos, (float)cx, (float)cy, cellPx);
            draw->AddLine(a, b, IM_COL32(255, 200, 60, 220),
                          std::max(1.0f, g_newWallThickness * cellPx));
            draw->AddCircleFilled(b, 5.0f, IM_COL32(255, 200, 60, 180));
        }
    }

    if (g_tool == Tool::Door && hovered && !camCaptured) {
        ImVec2 cell = ScreenToCell(canvasPos, io.MousePos, cellPx);
        float px, py;
        SnapDoorPosition(cell, g_newDoorAngle, g_doorUseCenter, px, py);

        Door preview;
        preview.id = (int)g_project.Doors().size() + 1;
        preview.x = px; preview.y = py;
        preview.angle = g_newDoorAngle;
        preview.length = g_newDoorLength;
        DrawOneDoor(draw, canvasPos, cellPx, preview,
                    IM_COL32(100, 140, 220, 255), 0.45f);

        ImVec2 p = CellToScreen(canvasPos, px, py, cellPx);
        draw->AddCircleFilled(p, 4.0f, IM_COL32(255, 200, 60, 200));
        draw->AddCircle(p, 4.0f, IM_COL32(0, 0, 0, 200), 0, 1.5f);
    }

    draw->PopClipRect();
    ImGui::End();
}

// ---------- Раскладка ----------

static void SetupLayout(ImGuiID dockspaceId, bool editorMode) {
    ImGui::DockBuilderRemoveNode(dockspaceId);
    ImGui::DockBuilderAddNode(dockspaceId, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspaceId, ImGui::GetMainViewport()->WorkSize);

    ImGuiID dockMain = dockspaceId;

    if (editorMode) {
        ImGuiID dockLeft   = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Left,  0.22f, nullptr, &dockMain);
        ImGuiID dockRight  = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Right, 0.28f, nullptr, &dockMain);
        ImGuiID dockRightBot;
        ImGui::DockBuilderSplitNode(dockRight, ImGuiDir_Up, 0.60f, nullptr, &dockRightBot);

        ImGui::DockBuilderDockWindow("Инструменты",      dockLeft);
        ImGui::DockBuilderDockWindow("Двери",            dockRight);
        ImGui::DockBuilderDockWindow("Стены",            dockRightBot);
        ImGui::DockBuilderDockWindow("Карта (редактор)", dockMain);
    } else {
        ImGuiID dockLeft = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Left, 0.28f, nullptr, &dockMain);
        ImGuiID dockLeftBottom = ImGui::DockBuilderSplitNode(dockLeft, ImGuiDir_Down, 0.55f, nullptr, &dockLeft);

        ImGui::DockBuilderDockWindow("Устройства", dockLeft);
        ImGui::DockBuilderDockWindow("История",    dockLeftBottom);
        ImGui::DockBuilderDockWindow("Карта",      dockMain);
    }

    ImGui::DockBuilderFinish(dockspaceId);
}

// ---------- Точка входа ----------

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    LaunchOptions opt = ParseCommandLine();
    printf("[DoorVisor] Карта: %s, режим: %s\n",
           opt.mapName.c_str(), opt.editorMode ? "редактор" : "наблюдатель");

    if (!MapProject::Exists(opt.mapName)) {
        if (!g_project.CreateNew(opt.mapName)) {
            MessageBoxA(nullptr, "Не удалось создать карту", "DoorVisor", MB_ICONERROR);
            return 1;
        }
    } else {
        if (!g_project.Load(opt.mapName)) {
            MessageBoxA(nullptr, "Не удалось загрузить карту", "DoorVisor", MB_ICONERROR);
            return 1;
        }
    }

    // Журнал ведём в обоих режимах: события должны фиксироваться всегда
    g_logEnabled.store(true);

    // Начальные дата и время для просмотра истории — текущие
    SetDateTimeToNow();

    // Запускаем UDP-сервер в обоих режимах, но логи — только в наблюдении
    g_server.Start(kNetPort, [](int doorId, bool isOpen, uint64_t ts) {
        {
            std::lock_guard<std::mutex> lk(g_lastPktMutex);
            g_lastPktSource = g_server.GetLastSourceIP();
            char buf[64];
            std::snprintf(buf, sizeof(buf), "ID=%d;STATE=%d", doorId, isOpen ? 1 : 0);
            g_lastPktText = buf;
            g_lastPktTime = ts;
        }
        std::lock_guard<std::mutex> lk(g_eventMutex);
        g_eventQueue.push_back({doorId, isOpen, ts});
    });

    WNDCLASSA wc{};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = "DoorVisorWnd";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassA(&wc);

    HWND hwnd = CreateWindowExA(0, "DoorVisorWnd", "DoorVisor",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720,
        nullptr, nullptr, hInst, nullptr);

    HDC hdc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd{};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    int pf = ChoosePixelFormat(hdc, &pfd);
    SetPixelFormat(hdc, pf, &pfd);
    HGLRC glrc = wglCreateContext(hdc);
    wglMakeCurrent(hdc, glrc);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    ImGui::StyleColorsDark();

    ImFont* font = io.Fonts->AddFontFromFileTTF(
        "C:/Windows/Fonts/segoeui.ttf", 18.0f, nullptr,
        io.Fonts->GetGlyphRangesCyrillic());
    if (!font)
        font = io.Fonts->AddFontFromFileTTF(
            "C:/Windows/Fonts/consola.ttf", 16.0f, nullptr,
            io.Fonts->GetGlyphRangesCyrillic());
    if (!font) io.Fonts->AddFontDefault();

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");

    MSG msg{};
    while (g_running) {
        while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
            if (msg.message == WM_QUIT) g_running = false;
        }
        if (!g_running) break;

        // Обработка событий из сети
        ProcessNetworkEvents();

        if (opt.editorMode && !io.WantCaptureKeyboard) {
            if (ImGui::IsKeyPressed(ImGuiKey_S)) g_tool = Tool::Select;
            if (ImGui::IsKeyPressed(ImGuiKey_W)) g_tool = Tool::Wall;
            if (ImGui::IsKeyPressed(ImGuiKey_D)) g_tool = Tool::Door;
            if (ImGui::IsKeyPressed(ImGuiKey_E)) g_tool = Tool::Erase;

            if (ImGui::IsKeyPressed(ImGuiKey_Delete)) {
                if (g_selectedDoor >= 0 && g_selectedDoor < (int)g_project.Doors().size()) {
                    g_project.Doors().erase(g_project.Doors().begin() + g_selectedDoor);
                    g_selectedDoor = -1;
                } else if (g_selectedWall >= 0 && g_selectedWall < (int)g_project.Walls().size()) {
                    g_project.Walls().erase(g_project.Walls().begin() + g_selectedWall);
                    g_selectedWall = -1;
                }
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);
        ImGui::SetNextWindowViewport(vp->ID);
        ImGuiWindowFlags hostFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
            ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_MenuBar;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::Begin("##DockHost", nullptr, hostFlags);
        ImGui::PopStyleVar(3);

        if (ImGui::BeginMenuBar()) {
            if (ImGui::BeginMenu("Файл")) {
                if (ImGui::MenuItem("Сохранить")) g_project.Save();
                ImGui::Separator();
                if (ImGui::MenuItem("Выход")) g_running = false;
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu("Вид")) {
                ImGui::MenuItem("Demo ImGui", nullptr, &g_showDemoWindow);
                ImGui::EndMenu();
            }
            ImGui::EndMenuBar();
        }

        ImGuiID dockspaceId = ImGui::GetID("DoorVisorDock");
        ImGui::DockSpace(dockspaceId, ImVec2(0, 0), ImGuiDockNodeFlags_None);

        if (!g_layoutInitialized) {
            SetupLayout(dockspaceId, opt.editorMode);
            g_layoutInitialized = true;
        }

        ImGui::End();

        if (opt.editorMode) DrawEditorUI();
        else                DrawMonitorUI();

        if (g_showDemoWindow) ImGui::ShowDemoWindow(&g_showDemoWindow);

        ImGui::Render();

        RECT rc;
        GetClientRect(hwnd, &rc);
        glViewport(0, 0, rc.right, rc.bottom);
        glClearColor(0.1f, 0.1f, 0.12f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SwapBuffers(hdc);
        Sleep(16);
    }

    g_project.Save();
    g_server.Stop();

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();

    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(glrc);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
    return 0;
}