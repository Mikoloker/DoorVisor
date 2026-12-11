#pragma once
#include <string>
#include <functional>
#include <atomic>
#include <thread>
#include <mutex>
#include <cstdint>

// UDP-сервер для приёма пакетов от Arduino.
// Формат пакета: "ID=<doorId>;STATE=<0|1>" или "1 1" или "1,1"
class NetworkServer {
public:
    // Колбэк вызывается из сетевого потока при успешном разборе пакета.
    // ВНИМАНИЕ: не трогайте UI и MapProject внутри — используйте очередь.
    using LogCallback = std::function<void(int doorId, bool isOpen, uint64_t timestamp)>;

    NetworkServer() = default;
    ~NetworkServer();

    NetworkServer(const NetworkServer&) = delete;
    NetworkServer& operator=(const NetworkServer&) = delete;

    // Запустить прослушивание. Возвращает false, если порт занят.
    bool Start(uint16_t port, LogCallback callback);
    void Stop();

    bool IsRunning() const { return m_running.load(); }
    uint16_t GetPort() const { return m_port; }

    // IP последнего отправителя (для отладки)
    std::string GetLastSourceIP() const;

    // Отправить тестовый пакет на указанный адрес.
    // Возвращает true, если отправка прошла.
    static bool SendPacket(const std::string& address, uint16_t port,
                           int doorId, bool isOpen);

private:
    void ReceiveLoop();
    static bool ParsePacket(const std::string& data, int& outId, bool& outState);

    uintptr_t m_socket = ~static_cast<uintptr_t>(0);
    uint16_t m_port = 0;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
    LogCallback m_callback;

    mutable std::mutex m_mutex;
    std::string m_lastSourceIP;
};