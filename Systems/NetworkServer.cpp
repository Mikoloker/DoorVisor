#include "NetworkServer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <sstream>

#pragma comment(lib, "ws2_32.lib")

NetworkServer::~NetworkServer() {
    Stop();
}

// ---------- Разбор пакета ----------
// Поддерживаем:
//   "ID=1;STATE=1"
//   "ID=1 STATE=1"
//   "1 1"
//   "1,1"
bool NetworkServer::ParsePacket(const std::string& data, int& outId, bool& outState) {
    int id = -1;
    int state = -1;

    if (data.find("ID=") != std::string::npos) {
        auto extractInt = [&](const char* key) -> int {
            size_t pos = data.find(key);
            if (pos == std::string::npos) return -1;
            pos += std::strlen(key);
            return std::atoi(data.c_str() + pos);
        };
        id = extractInt("ID=");
        state = extractInt("STATE=");
        if (state < 0) state = extractInt("STATE");
        if (state < 0) state = extractInt("S=");
    } else {
        // Заменяем запятые и точки с запятой на пробелы
        std::string norm = data;
        for (char& c : norm) {
            if (c == ',' || c == ';') c = ' ';
        }
        std::istringstream ss(norm);
        ss >> id >> state;
    }

    if (id < 0 || (state != 0 && state != 1)) return false;
    outId = id;
    outState = (state == 1);
    return true;
}

// ---------- Запуск ----------
bool NetworkServer::Start(uint16_t port, LogCallback callback) {
    if (m_running.load()) return false;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::printf("[NET] WSAStartup failed\n");
        return false;
    }

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        std::printf("[NET] socket() failed: %d\n", WSAGetLastError());
        WSACleanup();
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        std::printf("[NET] bind() failed on port %u: %d\n", port, WSAGetLastError());
        closesocket(sock);
        WSACleanup();
        return false;
    }

    // Таймаут на recvfrom — чтобы поток можно было остановить корректно
    DWORD timeout = 500;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO,
               (const char*)&timeout, sizeof(timeout));

    m_socket = (uintptr_t)sock;
    m_port = port;
    m_callback = std::move(callback);
    m_running.store(true);
    m_thread = std::thread(&NetworkServer::ReceiveLoop, this);

    std::printf("[NET] UDP server listening on port %u\n", port);
    return true;
}

void NetworkServer::Stop() {
    if (!m_running.load()) return;
    m_running.store(false);

    if (m_thread.joinable()) m_thread.join();

    if (m_socket != ~static_cast<uintptr_t>(0)) {
        closesocket((SOCKET)m_socket);
        m_socket = ~static_cast<uintptr_t>(0);
    }
    WSACleanup();
    std::printf("[NET] Server stopped\n");
}

// ---------- Цикл приёма ----------
void NetworkServer::ReceiveLoop() {
    char buf[512];
    sockaddr_in from{};

    while (m_running.load()) {
        int fromLen = sizeof(from);
        int n = recvfrom((SOCKET)m_socket, buf, sizeof(buf) - 1, 0,
                         (sockaddr*)&from, &fromLen);

        if (n == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT) continue;
            if (!m_running.load()) break;
            continue;
        }
        if (n <= 0) continue;
        buf[n] = 0;

        char ipStr[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &from.sin_addr, ipStr, sizeof(ipStr));

        int doorId = -1;
        bool isOpen = false;
        if (ParsePacket(buf, doorId, isOpen)) {
            {
                std::lock_guard<std::mutex> lk(m_mutex);
                m_lastSourceIP = ipStr;
            }
            uint64_t now = (uint64_t)std::time(nullptr);
            std::printf("[NET] %s: door %d -> %s\n",
                        ipStr, doorId, isOpen ? "OPEN" : "CLOSE");
            if (m_callback) m_callback(doorId, isOpen, now);
        } else {
            std::printf("[NET] %s: bad packet: '%s'\n", ipStr, buf);
        }
    }
}

std::string NetworkServer::GetLastSourceIP() const {
    std::lock_guard<std::mutex> lk(m_mutex);
    return m_lastSourceIP;
}

// ---------- Отправка тестового пакета ----------
bool NetworkServer::SendPacket(const std::string& address, uint16_t port,
                                int doorId, bool isOpen) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) {
        closesocket(s);
        WSACleanup();
        return false;
    }

    char buf[64];
    std::snprintf(buf, sizeof(buf), "ID=%d;STATE=%d", doorId, isOpen ? 1 : 0);
    int sent = sendto(s, buf, (int)std::strlen(buf), 0,
                      (sockaddr*)&addr, sizeof(addr));

    closesocket(s);
    WSACleanup();

    return sent != SOCKET_ERROR;
}