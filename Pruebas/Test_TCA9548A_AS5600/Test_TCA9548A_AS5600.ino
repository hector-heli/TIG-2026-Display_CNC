#include <Wire.h>
#include <AS5600.h>

#define I2C_SDA 21
#define I2C_SCL 22
#define I2C_HZ 100000

#define AS5600_ADDR 0x36
#define TCA_FIRST 0x70
#define TCA_LAST 0x77
#define MAX_CHANNELS 8
#define MAX_SENSORS 3
#define POLL_MS 250

uint8_t tcaAddr = 0;
uint8_t sensorChannel[MAX_SENSORS];
uint8_t sensorCount = 0;
uint32_t lastPoll = 0;

AS5600 s0(&Wire);
AS5600 s1(&Wire);
AS5600 s2(&Wire);
AS5600* sensorPool[MAX_SENSORS] = { &s0, &s1, &s2 };
AS5600* sensor[MAX_SENSORS];

bool i2cPresent(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

bool muxSelect(uint8_t channel) {
  if (channel > 7) return false;
  Wire.beginTransmission(tcaAddr);
  Wire.write((uint8_t)(1 << channel));
  return Wire.endTransmission() == 0;
}

bool muxNone() {
  Wire.beginTransmission(tcaAddr);
  Wire.write((uint8_t)0x00);
  return Wire.endTransmission() == 0;
}

void printAddress(uint8_t addr) {
  Serial.print("0x");
  if (addr < 16) Serial.print('0');
  Serial.print(addr, HEX);
}

void scanBus(const char* label) {
  uint8_t count = 0;
  Serial.print(label);
  Serial.print(": ");
  for (uint8_t addr = 1; addr < 127; addr++) {
    if (i2cPresent(addr)) {
      printAddress(addr);
      Serial.print(' ');
      count++;
    }
  }
  if (count == 0) Serial.print("(ninguno)");
  Serial.println();
}

uint8_t findTca() {
  for (uint8_t addr = TCA_FIRST; addr <= TCA_LAST; addr++) {
    if (i2cPresent(addr)) return addr;
  }
  return 0;
}

void setup() {
  Serial.begin(115200);
  delay(500);

  Serial.println();
  Serial.println("=== Prueba TCA9548A + AS5600 ===");
  Serial.print("I2C: SDA=GPIO");
  Serial.print(I2C_SDA);
  Serial.print(" SCL=GPIO");
  Serial.print(I2C_SCL);
  Serial.print(" a ");
  Serial.print(I2C_HZ);
  Serial.println(" Hz");

  Wire.begin(I2C_SDA, I2C_SCL, I2C_HZ);
  Wire.setTimeOut(50);
  delay(100);

  scanBus("Bus raiz");

  if (i2cPresent(AS5600_ADDR)) {
    Serial.println("AVISO: hay un AS5600 (0x36) en el bus raiz, fuera del mux.");
  }

  tcaAddr = findTca();
  if (tcaAddr == 0) {
    Serial.println("ERROR: no se encontro TCA9548A en 0x70..0x77.");
    Serial.println("Revisa alimentacion, GND, SDA/SCL y los jumpers A0-A2.");
    return;
  }

  Serial.print("TCA9548A detectado en ");
  printAddress(tcaAddr);
  Serial.println();

  uint8_t channelsWithSensor = 0;

  for (uint8_t channel = 0; channel < MAX_CHANNELS; channel++) {
    if (!muxSelect(channel)) {
      Serial.print("CH");
      Serial.print(channel);
      Serial.println(": error al seleccionar el canal");
      continue;
    }

    delay(1);

    Serial.print("CH");
    Serial.print(channel);
    Serial.print(": ");

    uint8_t count = 0;
    bool hasAs5600 = false;

    for (uint8_t addr = 1; addr < 127; addr++) {
      if (addr == tcaAddr) continue;
      if (i2cPresent(addr)) {
        printAddress(addr);
        Serial.print(' ');
        count++;
        if (addr == AS5600_ADDR) hasAs5600 = true;
      }
    }

    if (count == 0) {
      Serial.print("(vacio)");
    }

    if (hasAs5600) {
      channelsWithSensor++;
      if (sensorCount < MAX_SENSORS) {
        sensorChannel[sensorCount] = channel;
        sensor[sensorCount] = sensorPool[sensorCount];
        sensorCount++;
      }
    }

    Serial.println();
  }

  muxNone();

  if (channelsWithSensor > MAX_SENSORS) {
    Serial.print("AVISO: ");
    Serial.print(channelsWithSensor);
    Serial.print(" canales con AS5600; solo se usaran los primeros ");
    Serial.println(MAX_SENSORS);
  }

  if (sensorCount == 0) {
    Serial.println("No se detecto ningun AS5600 detras del mux.");
    return;
  }

  Serial.println("--- Sensores detectados ---");

  for (uint8_t i = 0; i < sensorCount; i++) {
    if (!muxSelect(sensorChannel[i])) {
      Serial.print("S");
      Serial.print(i);
      Serial.print(" (CH");
      Serial.print(sensorChannel[i]);
      Serial.println("): error de mux");
      continue;
    }

    bool ok = sensor[i]->begin();

    if (!ok) {
      Serial.print("S");
      Serial.print(i);
      Serial.print(" (CH");
      Serial.print(sensorChannel[i]);
      Serial.println("): no responde");
      muxNone();
      continue;
    }

    float deg = sensor[i]->readAngle() * 360.0f / 4096.0f;

    Serial.print("S");
    Serial.print(i);
    Serial.print(" -> CH");
    Serial.print(sensorChannel[i]);
    Serial.print("  raw=");
    Serial.print(sensor[i]->rawAngle());
    Serial.print("  deg=");
    Serial.print(deg, 2);
    Serial.print("  status=0x");
    if (sensor[i]->readStatus() < 16) Serial.print('0');
    Serial.print(sensor[i]->readStatus(), HEX);
    Serial.print("  AGC=");
    Serial.print(sensor[i]->readAGC());
    Serial.print("  mag=");
    Serial.print(sensor[i]->readMagnitude());
    Serial.print("  MD=");
    Serial.print(sensor[i]->magnetDetected() ? 1 : 0);
    Serial.print(" ML=");
    Serial.print(sensor[i]->magnetTooWeak() ? 1 : 0);
    Serial.print(" MH=");
    Serial.println(sensor[i]->magnetTooStrong() ? 1 : 0);

    muxNone();
  }

  Serial.println("Gira los ejes a mano para verificar los angulos.");
}

void loop() {
  if (tcaAddr == 0 || sensorCount == 0) {
    delay(1000);
    return;
  }

  if (millis() - lastPoll < POLL_MS) return;
  lastPoll = millis();

  Serial.print('[');
  Serial.print(millis());
  Serial.print(" ms]");

  for (uint8_t i = 0; i < sensorCount; i++) {
    if (!muxSelect(sensorChannel[i])) {
      Serial.print(" | S");
      Serial.print(i);
      Serial.print(": mux error");
      muxNone();
      continue;
    }

    uint16_t raw = sensor[i]->rawAngle();
    float deg = sensor[i]->readAngle() * 360.0f / 4096.0f;
    bool md = sensor[i]->magnetDetected();
    bool weak = sensor[i]->magnetTooWeak();
    bool strong = sensor[i]->magnetTooStrong();
    int err = sensor[i]->lastError();

    Serial.print(" | S");
    Serial.print(i);
    Serial.print(" CH");
    Serial.print(sensorChannel[i]);
    Serial.print(" raw=");
    Serial.print(raw);
    Serial.print(" deg=");
    Serial.print(deg, 2);
    Serial.print(md ? " MD" : " SIN IMAN");

    if (weak) Serial.print(" ML");
    if (strong) Serial.print(" MH");
    if (err != 0) {
      Serial.print(" err=");
      Serial.print(err);
    }
  }

  muxNone();
  Serial.println();
}
