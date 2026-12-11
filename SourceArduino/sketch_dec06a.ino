#include <SPI.h>
#include <Ethernet.h>
#include <EthernetUdp.h>

// ================== Настройки сети ==================

byte mac[] = { 0xDE, 0xAD, 0xBE, 0xEF, 0xFE, 0xED };

// Порт, который слушает DoorVisor на компьютере оператора
const uint16_t SERVER_PORT = 8888;

// Локальный порт Arduino (не обязан совпадать с портом сервера)
const uint16_t LOCAL_PORT = 8889;

// Адрес получателя.
// По умолчанию — широковещательная рассылка: IP компьютера знать не нужно,
// работает и через роутер, и при прямом подключении патч-кордом.
// Если нужен конкретный IP — раскомментируйте строку ниже и укажите адрес.
//#define USE_FIXED_IP
#ifdef USE_FIXED_IP
  IPAddress destIP(192, 168, 0, 157);
#else
  IPAddress destIP(255, 255, 255, 255);
#endif

// ================== Параметры устройства ==================

// Идентификатор двери (должен совпадать с ID в doors.txt)
const uint8_t doorId = 1;

// Датчик Холла SS49E — линейный, его выход подключён к A0.
// ВАЖНО: не включайте INPUT_PULLUP — подтяжка искажает аналоговый уровень.
const uint8_t PIN_HALL = A0;

// Выход SS49E без магнита — примерно половина питания (2,5 В при 5 В),
// что соответствует ~512 отсчётам АЦП. Магнит уводит напряжение к 0 или к 5 В,
// поэтому «магнит рядом» определяется по отклонению от середины.
const int HALL_CENTER   = 512;  // середина шкалы
const int HALL_TRIGGER  = 120;  // отклонение, при котором считаем «магнит рядом»
const int HALL_RELEASE  = 80;   // отклонение, при котором считаем «магнит убран»

// Переменные состояния
bool magnetNear = false;   // магнит у датчика => дверь закрыта
bool doorIsOpen = false;
bool lastSentState = false;

EthernetUDP Udp;

// ---------- Датчик ----------
// Возвращает true, если магнит рядом (дверь закрыта).
// Гистерезис TRIGGER/RELEASE не даёт состоянию «дребезжать» у порога.
bool sampleMagnet() {
  int value = analogRead(PIN_HALL);
  int delta = value - HALL_CENTER;
  if (delta < 0) delta = -delta;

  if (magnetNear) {
    if (delta < HALL_RELEASE) magnetNear = false;
  } else {
    if (delta > HALL_TRIGGER) magnetNear = true;
  }
  return magnetNear;
}

// ---------- Отправка состояния двери ----------
void sendDoorState(bool isOpen) {
  char buffer[32];
  snprintf(buffer, sizeof(buffer), "ID=%u;STATE=%u", doorId, isOpen ? 1 : 0);

  Udp.beginPacket(destIP, SERVER_PORT);
  Udp.write(buffer);
  Udp.endPacket();

  Serial.print("Sent: ");
  Serial.print(buffer);
  Serial.print(" (A0=");
  Serial.print(analogRead(PIN_HALL));
  Serial.print(") -> ");
  Serial.println(destIP);
}

void setup() {
  Serial.begin(115200);
  while (!Serial) { delay(10); }

  // Датчик Холла: обычный вход, без внутренней подтяжки!
  pinMode(PIN_HALL, INPUT);

  Serial.println("Door Sensor SS49E (analog A0) initialized");

  // Инициализация сети.
  // Если кабель идёт к роутеру, адрес выдаст DHCP. Ждём недолго (8 с),
  // чтобы при прямом подключении к ПК не задерживать запуск.
  if (Ethernet.begin(mac, 8000, 2000) == 0) {
    Serial.println("DHCP failed, using static IP 169.254.1.50");
    // Статический адрес из диапазона link-local: тот же диапазон,
    // который Windows назначает сетевой карте при прямом подключении.
    Ethernet.begin(mac,
                   IPAddress(169, 254, 1, 50),    // IP
                   IPAddress(169, 254, 1, 1),     // DNS
                   IPAddress(169, 254, 1, 1),     // Gateway
                   IPAddress(255, 255, 0, 0));    // Subnet
  }

  // Диагностика сетевого модуля
  Serial.print("SS pin:    ");
  Serial.println(SS);

  EthernetHardwareStatus hw = Ethernet.hardwareStatus();
  Serial.print("Ethernet module: ");
  switch (hw) {
    case EthernetW5100: Serial.println("W5100 found"); break;
    case EthernetW5200: Serial.println("W5200 found"); break;
    case EthernetW5500: Serial.println("W5500 found"); break;
    default:            Serial.println("NOT FOUND (check SPI, CS and power)"); break;
  }
  if (hw == EthernetNoHardware) {
    Serial.println("Check: VCC=5V, GND, CS=D10, MOSI=D11, MISO=D12, SCK=D13");
  }

  Serial.print("Local IP:  ");
  Serial.println(Ethernet.localIP());
  Serial.print("Subnet:    ");
  Serial.println(Ethernet.subnetMask());
  Serial.print("Dest IP:   ");
  Serial.println(destIP);

  // Запускаем UDP
  Udp.begin(LOCAL_PORT);

  // Первичное чтение состояния датчика.
  // Магнит рядом => дверь закрыта, магнит убран => дверь открыта.
  magnetNear = false;
  doorIsOpen = !sampleMagnet();
  lastSentState = doorIsOpen;

  Serial.print("Initial A0=");
  Serial.print(analogRead(PIN_HALL));
  Serial.print(" state: ");
  Serial.println(doorIsOpen ? "OPEN" : "CLOSE");

  // Сообщаем серверу начальное состояние, чтобы карта в DoorVisor
  // сразу соответствовала реальному положению двери.
  sendDoorState(doorIsOpen);
}

void loop() {
  // Текущее состояние: магнит рядом => дверь закрыта
  bool currentState = !sampleMagnet();

  // Программный антидребезг
  if (currentState != doorIsOpen) {
    delay(50);
    currentState = !sampleMagnet();

    if (currentState != doorIsOpen) {
      doorIsOpen = currentState;

      // Отправка пакета только при реальной смене состояния
      if (doorIsOpen != lastSentState) {
        sendDoorState(doorIsOpen);

        Serial.print("State changed: ");
        Serial.println(doorIsOpen ? "OPEN" : "CLOSE");

        lastSentState = doorIsOpen;
      }
    }
  }

  delay(10);
}
