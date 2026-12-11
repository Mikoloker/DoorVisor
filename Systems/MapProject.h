#pragma once
#include <string>
#include <vector>
#include <cstdint>

// ---------- Конфигурация сетки ----------
struct GridConfig {
    int cols = 64;
    int rows = 32;
    float cellSize = 32.0f;   // размер клетки в пикселях (для отрисовки)
    bool dots = false;        // true — точки, false — линии
    bool snapToGrid = true;
    bool showGrid = true;
};

// ---------- Стена (отрезок) ----------
struct Wall {
    float x1 = 0, y1 = 0;
    float x2 = 0, y2 = 0;
    float thickness = 0.3f;   // в клетках
};

// ---------- Дверь ----------
struct Door {
    int id = 0;
    std::string ip;
    float x = 0.5f;          // координата в клетках (0.5 = центр первой клетки)
    float y = 0.5f;
    float angle = 0;         // ориентация, градусы
    float length = 0.9f;     // длина двери в клетках
    std::string name;
    bool isOpen = false;
};
// ---------- Событие в логе ----------
struct LogEvent {
    uint64_t timestamp = 0;   // unix-время, секунды
    int doorId = 0;
    bool isOpen = false;
};

// ---------- Карта ----------
class MapProject {
public:
    // Загрузить карту из Maps/<name>/. Если папки нет — вернёт false.
    bool Load(const std::string& name);

    // Создать новую карту (папка + пустые файлы).
    bool CreateNew(const std::string& name);

    // Сохранить текущее состояние в файлы.
    bool Save();

    // Существует ли карта с таким именем.
    static bool Exists(const std::string& name);

    // Доступ к данным
    const std::string& GetName() const { return m_name; }
    void SetName(const std::string& n) { m_name = n; }

    GridConfig& Grid() { return m_grid; }
    const GridConfig& Grid() const { return m_grid; }

    std::vector<Wall>& Walls() { return m_walls; }
    const std::vector<Wall>& Walls() const { return m_walls; }

    std::vector<Door>& Doors() { return m_doors; }
    const std::vector<Door>& Doors() const { return m_doors; }

    // ---------- Логи ----------

    // Добавить событие: если состояние двери не изменилось — запись не создаётся.
    // Возвращает true, если событие реально записано.
    bool AppendLogEvent(int doorId, bool isOpen, uint64_t timestamp);

    // Загрузить все события за указанную дату.
    std::vector<LogEvent> LoadLogsForDate(int year, int month, int day) const;

    // Загрузить события в диапазоне [startTime, endTime]. Файлы читаются
    // по мере необходимости, по одному на каждый день в диапазоне.
    std::vector<LogEvent> LoadLogsInRange(uint64_t startTime, uint64_t endTime) const;

    // Состояние двери на момент времени (по всем логам).
    // Возвращает false, если данных о двери нет.
    bool GetDoorStateAt(int doorId, uint64_t time, bool& outIsOpen) const;

    // Минимальная и максимальная метка времени по всем логам.
    // Если логов нет — возвращает false.
    bool GetLogTimeRange(uint64_t& outMin, uint64_t& outMax) const;

    // Применить актуальное состояние ко всем дверям (по последнему событию).
    void RefreshDoorStates();

    // Базовый путь: "Maps"
    static std::string BasePath();

private:
    std::string m_name;
    GridConfig m_grid;
    std::vector<Wall> m_walls;
    std::vector<Door> m_doors;

    // Кэш «последнее известное состояние» для быстрой записи логов
    std::vector<LogEvent> m_todayEvents;
    std::string m_todayDate;   // "YYYY-MM-DD"

    std::string MapPath()   const;
    std::string DoorsPath() const;
    std::string LogsDir()   const;

    std::string DateString(uint64_t unixTime) const;

    // Прочитать один файл логов в вектор
    std::vector<LogEvent> ReadLogFile(const std::string& path) const;

    // Дописать событие в файл (append).
    bool WriteLogEvent(const std::string& path, const LogEvent& ev) const;
};