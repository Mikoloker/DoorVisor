#include "MapProject.h"

#include <fstream>
#include <sstream>
#include <filesystem>
#include <ctime>
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace fs = std::filesystem;

// ---------- Утилиты ----------

std::string MapProject::BasePath() {
    return "Maps";
}

std::string MapProject::MapPath() const {
    return BasePath() + "/" + m_name + "/map.txt";
}

std::string MapProject::DoorsPath() const {
    return BasePath() + "/" + m_name + "/doors.txt";
}

std::string MapProject::LogsDir() const {
    return BasePath() + "/" + m_name + "/logs";
}

std::string MapProject::DateString(uint64_t unixTime) const {
    std::time_t t = static_cast<std::time_t>(unixTime);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return buf;
}

// ---------- Exists ----------

bool MapProject::Exists(const std::string& name) {
    if (name.empty()) return false;
    std::string dir = BasePath() + "/" + name;
    return fs::exists(dir) && fs::is_directory(dir);
}

// ---------- Load ----------

bool MapProject::Load(const std::string& name) {
    m_name = name;
    m_walls.clear();
    m_doors.clear();
    m_todayEvents.clear();
    m_todayDate.clear();
    m_grid = GridConfig{};

    // ---------- map.txt ----------
    {
        std::ifstream in(MapPath());
        if (!in.is_open()) return false;

        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#') continue;
            std::istringstream ss(line);
            std::string tag;
            ss >> tag;

            if (tag == "version") {
                int v = 0;
                ss >> v;
                // пока поддерживаем только v1
            } else if (tag == "name") {
                std::string rest;
                std::getline(ss, rest);
                if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
                if (!rest.empty()) m_name = rest;
            } else if (tag == "grid") {
                int cols = 64, rows = 32;
                float cell = 32.0f;
                int dots = 0, snap = 1, show = 1;
                ss >> cols >> rows >> cell >> dots >> snap >> show;
                m_grid.cols = cols;
                m_grid.rows = rows;
                m_grid.cellSize = cell;
                m_grid.dots = (dots != 0);
                m_grid.snapToGrid = (snap != 0);
                m_grid.showGrid = (show != 0);
            } else if (tag == "wall") {
                Wall w;
                ss >> w.x1 >> w.y1 >> w.x2 >> w.y2 >> w.thickness;
                m_walls.push_back(w);
            }
        }
    }

    // ---------- doors.txt ----------
    {
        std::ifstream in(DoorsPath());
        if (in.is_open()) {
            std::string line;
            while (std::getline(in, line)) {
                if (line.empty() || line[0] == '#') continue;
                std::istringstream ss(line);

                Door d;
                // Новый формат: id ip x y angle length name
                if (ss >> d.id >> d.ip >> d.x >> d.y >> d.angle >> d.length) {
                    std::string rest;
                    std::getline(ss, rest);
                    if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
                    d.name = rest;
                    m_doors.push_back(d);
                }
            }
        }
    }

    return true;
}

// ---------- CreateNew ----------

bool MapProject::CreateNew(const std::string& name) {
    std::error_code ec;
    fs::create_directories(BasePath() + "/" + name, ec);
    if (ec) return false;

    fs::create_directories(BasePath() + "/" + name + "/logs", ec);

    m_name = name;
    m_grid = GridConfig{};
    m_walls.clear();
    m_doors.clear();
    m_todayEvents.clear();
    m_todayDate.clear();

    return Save();
}

// ---------- Save ----------

bool MapProject::Save() {
    std::error_code ec;
    fs::create_directories(BasePath() + "/" + m_name, ec);
    fs::create_directories(LogsDir(), ec);

    // ---------- map.txt ----------
    {
        std::ofstream out(MapPath(), std::ios::trunc);
        if (!out.is_open()) return false;

        out << "version 1\n";
        out << "name " << m_name << "\n";
        out << "grid "
            << m_grid.cols << ' '
            << m_grid.rows << ' '
            << m_grid.cellSize << ' '
            << (m_grid.dots ? 1 : 0) << ' '
            << (m_grid.snapToGrid ? 1 : 0) << ' '
            << (m_grid.showGrid ? 1 : 0) << "\n";

        for (const auto& w : m_walls) {
            out << "wall " << w.x1 << ' ' << w.y1 << ' '
                          << w.x2 << ' ' << w.y2 << ' '
                          << w.thickness << "\n";
        }
    }

    // ---------- doors.txt ----------
    {
        std::ofstream out(DoorsPath(), std::ios::trunc);
        if (!out.is_open()) return false;

        out << "# id ip x y angle length name\n";
        for (const auto& d : m_doors) {
            out << d.id << ' '
                << d.ip << ' '
                << d.x << ' ' << d.y << ' '
                << d.angle << ' ' << d.length << ' '
                << d.name << "\n";
        }
    }

    return true;
}

// ---------- Логи ----------

std::vector<LogEvent> MapProject::ReadLogFile(const std::string& path) const {
    std::vector<LogEvent> result;
    std::ifstream in(path);
    if (!in.is_open()) return result;

    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        LogEvent ev;
        int openFlag = 0;
        if (ss >> ev.timestamp >> ev.doorId >> openFlag) {
            ev.isOpen = (openFlag != 0);
            result.push_back(ev);
        }
    }
    return result;
}

std::vector<LogEvent> MapProject::LoadLogsForDate(int year, int month, int day) const {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d.log", year, month, day);
    std::string path = LogsDir() + "/" + buf;
    return ReadLogFile(path);
}

std::vector<LogEvent> MapProject::LoadLogsInRange(uint64_t startTime, uint64_t endTime) const {
    std::vector<LogEvent> all;

    std::error_code ec;
    if (!fs::exists(LogsDir(), ec)) return all;

    for (auto& entry : fs::directory_iterator(LogsDir(), ec)) {
        if (!entry.is_regular_file()) continue;
        std::string fname = entry.path().filename().string();
        if (fname.size() < 10) continue;
        if (fname.substr(fname.size() - 4) != ".log") continue;

        int y, mo, d;
        if (std::sscanf(fname.c_str(), "%d-%d-%d.log", &y, &mo, &d) != 3) continue;

        std::tm tm{};
        tm.tm_year = y - 1900;
        tm.tm_mon  = mo - 1;
        tm.tm_mday = d;
        tm.tm_hour = 0; tm.tm_min = 0; tm.tm_sec = 0;
        std::time_t dayStart = std::mktime(&tm);
        if (dayStart == -1) continue;
        uint64_t dayStartU = static_cast<uint64_t>(dayStart);
        uint64_t dayEndU = dayStartU + 86400;

        if (dayEndU < startTime || dayStartU > endTime) continue;

        auto evs = ReadLogFile(entry.path().string());
        for (auto& e : evs) {
            if (e.timestamp >= startTime && e.timestamp <= endTime)
                all.push_back(e);
        }
    }

    std::sort(all.begin(), all.end(),
              [](const LogEvent& a, const LogEvent& b) {
                  return a.timestamp < b.timestamp;
              });
    return all;
}

bool MapProject::AppendLogEvent(int doorId, bool isOpen, uint64_t timestamp) {
    std::string date = DateString(timestamp);

    if (date != m_todayDate) {
        m_todayDate = date;
        m_todayEvents.clear();
    }

    const LogEvent* last = nullptr;
    for (auto it = m_todayEvents.rbegin(); it != m_todayEvents.rend(); ++it) {
        if (it->doorId == doorId) { last = &(*it); break; }
    }

    // Состояние не изменилось — не пишем (оптимизация)
    if (last && last->isOpen == isOpen) {
        return false;
    }

    LogEvent ev{timestamp, doorId, isOpen};
    m_todayEvents.push_back(ev);

    std::string path = LogsDir() + "/" + date + ".log";

    // Каталог журналов может отсутствовать (например, карта скопирована
    // без папки logs) — создаём его перед записью.
    std::error_code ec;
    if (!fs::exists(LogsDir(), ec)) {
        fs::create_directories(LogsDir(), ec);
    }

    bool needHeader = !fs::exists(path);
    std::ofstream out(path, std::ios::app);
    if (!out.is_open()) return false;
    if (needHeader) out << "# timestamp doorId isOpen\n";

    out << ev.timestamp << ' ' << ev.doorId << ' ' << (ev.isOpen ? 1 : 0) << "\n";
    return true;
}

bool MapProject::GetDoorStateAt(int doorId, uint64_t time, bool& outIsOpen) const {
    std::string date = DateString(time);
    int y, mo, d;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &y, &mo, &d) != 3) return false;

    auto evs = LoadLogsForDate(y, mo, d);
    bool found = false;
    uint64_t bestTs = 0;
    bool bestState = false;

    for (const auto& e : evs) {
        if (e.doorId != doorId) continue;
        if (e.timestamp > time) continue;
        if (!found || e.timestamp > bestTs) {
            found = true;
            bestTs = e.timestamp;
            bestState = e.isOpen;
        }
    }

    if (!found) return false;
    outIsOpen = bestState;
    return true;
}

bool MapProject::GetLogTimeRange(uint64_t& outMin, uint64_t& outMax) const {
    bool any = false;
    outMin = 0; outMax = 0;

    std::error_code ec;
    if (!fs::exists(LogsDir(), ec)) return false;

    for (auto& entry : fs::directory_iterator(LogsDir(), ec)) {
        if (!entry.is_regular_file()) continue;
        auto evs = ReadLogFile(entry.path().string());
        for (const auto& e : evs) {
            if (!any) { outMin = outMax = e.timestamp; any = true; }
            else {
                if (e.timestamp < outMin) outMin = e.timestamp;
                if (e.timestamp > outMax) outMax = e.timestamp;
            }
        }
    }
    return any;
}

void MapProject::RefreshDoorStates() {
    uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    for (auto& d : m_doors) {
        bool st = false;
        if (GetDoorStateAt(d.id, now, st))
            d.isOpen = st;
    }
}