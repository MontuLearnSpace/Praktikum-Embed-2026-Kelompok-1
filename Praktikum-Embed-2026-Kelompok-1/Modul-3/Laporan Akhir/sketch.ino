// =====================================================================
// Kontrol Multi Device I2C: 2x MPU6050 + 2x OLED SSD1306 (ESP32)
//
// Keempat perangkat berbagi SATU bus I2C (SDA = GPIO 21, SCL = GPIO 22)
// dan dibedakan hanya lewat alamat:
//   IMU 1  (MPU6050, AD0 -> GND)  = 0x68  --> ditampilkan di OLED 1 (0x3C)
//   IMU 2  (MPU6050, AD0 -> 3.3V) = 0x69  --> ditampilkan di OLED 2 (0x3D)
// =====================================================================

#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>

#define SDA_PIN   21
#define SCL_PIN   22
#define I2C_CLOCK 400000UL   // 400 kHz (Fast Mode), didukung MPU6050 dan SSD1306

// Register MPU6050
#define REG_CONFIG        0x1A
#define REG_GYRO_CONFIG   0x1B
#define REG_ACCEL_CONFIG  0x1C
#define REG_ACCEL_XOUT_H  0x3B
#define REG_PWR_MGMT_1    0x6B
#define REG_WHO_AM_I      0x75

// Dua objek OLED pada bus I2C yang sama (alamat diatur di setup)
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled1(U8G2_R0, U8X8_PIN_NONE);
U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled2(U8G2_R0, U8X8_PIN_NONE);

struct ImuData {
  float ax, ay, az;   // akselerometer (g)
  float gx, gy, gz;   // giroskop (derajat/detik)
  float temp;         // suhu (C)
};

// Satu "channel" = pasangan 1 IMU dengan 1 OLED
struct Channel {
  const char *name;
  uint8_t imuAddr;
  uint8_t oledAddr;
  U8G2 *oled;
  bool imuReady;
};

Channel channels[] = {
  { "IMU 1", 0x68, 0x3C, &oled1, false },
  { "IMU 2", 0x69, 0x3D, &oled2, false },
};
const uint8_t NUM_CHANNELS = sizeof(channels) / sizeof(channels[0]);

// ---------------------------------------------------------------------
// Fungsi akses register I2C (alamat perangkat menjadi parameter,
// sehingga fungsi yang sama dipakai untuk kedua MPU6050)
// ---------------------------------------------------------------------
bool writeRegister(uint8_t addr, uint8_t reg, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

bool readRegisters(uint8_t addr, uint8_t reg, uint8_t *data, uint8_t len) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) {   // repeated start
    return false;
  }

  uint8_t received = Wire.requestFrom(addr, len, (uint8_t)true);
  if (received != len) {
    while (Wire.available()) Wire.read();
    return false;
  }

  for (uint8_t i = 0; i < len; i++) {
    data[i] = Wire.read();
  }
  return true;
}

int16_t toInt16(uint8_t highByte, uint8_t lowByte) {
  return (int16_t)(((uint16_t)highByte << 8) | lowByte);
}

// ---------------------------------------------------------------------
// MPU6050
// ---------------------------------------------------------------------
bool initImu(uint8_t addr) {
  if (!writeRegister(addr, REG_PWR_MGMT_1, 0x00)) return false;   // bangunkan dari sleep
  delay(100);
  if (!writeRegister(addr, REG_GYRO_CONFIG, 0x00)) return false;  // +/-250 dps
  if (!writeRegister(addr, REG_ACCEL_CONFIG, 0x00)) return false; // +/-2 g
  if (!writeRegister(addr, REG_CONFIG, 0x03)) return false;       // digital low-pass filter
  return true;
}

bool readImu(uint8_t addr, ImuData &d) {
  uint8_t raw[14];   // ACCEL(6) + TEMP(2) + GYRO(6)
  if (!readRegisters(addr, REG_ACCEL_XOUT_H, raw, 14)) return false;

  d.ax = toInt16(raw[0], raw[1]) / 16384.0f;
  d.ay = toInt16(raw[2], raw[3]) / 16384.0f;
  d.az = toInt16(raw[4], raw[5]) / 16384.0f;

  d.temp = toInt16(raw[6], raw[7]) / 340.0f + 36.53f;

  d.gx = toInt16(raw[8], raw[9]) / 131.0f;
  d.gy = toInt16(raw[10], raw[11]) / 131.0f;
  d.gz = toInt16(raw[12], raw[13]) / 131.0f;
  return true;
}

// ---------------------------------------------------------------------
// Tampilan OLED
// ---------------------------------------------------------------------
void showMessage(U8G2 *oled, const char *line1, const char *line2) {
  oled->clearBuffer();
  oled->setFont(u8g2_font_6x12_tr);
  oled->drawStr(0, 20, line1);
  oled->drawStr(0, 40, line2);
  oled->sendBuffer();
}

void showImu(const Channel &ch, const ImuData &d) {
  U8G2 *oled = ch.oled;
  char line[32];

  oled->clearBuffer();
  oled->setFont(u8g2_font_5x7_tr);

  // Judul: nama IMU, alamat IMU, dan alamat OLED tujuan
  snprintf(line, sizeof(line), "%s @0x%02X > OLED 0x%02X",
           ch.name, ch.imuAddr, ch.oledAddr);
  oled->drawStr(0, 7, line);
  oled->drawHLine(0, 9, 128);

  oled->drawStr(0, 18, "ACC [g]");
  oled->drawStr(64, 18, "GYRO [dps]");

  snprintf(line, sizeof(line), "X:%+.2f", d.ax); oled->drawStr(0, 28, line);
  snprintf(line, sizeof(line), "X:%+.1f", d.gx); oled->drawStr(64, 28, line);
  snprintf(line, sizeof(line), "Y:%+.2f", d.ay); oled->drawStr(0, 37, line);
  snprintf(line, sizeof(line), "Y:%+.1f", d.gy); oled->drawStr(64, 37, line);
  snprintf(line, sizeof(line), "Z:%+.2f", d.az); oled->drawStr(0, 46, line);
  snprintf(line, sizeof(line), "Z:%+.1f", d.gz); oled->drawStr(64, 46, line);

  oled->drawHLine(0, 50, 128);
  snprintf(line, sizeof(line), "Temp: %.1f C", d.temp);
  oled->drawStr(0, 60, line);

  oled->sendBuffer();
}

// ---------------------------------------------------------------------
// Scan bus I2C: membuktikan keempat alamat ada pada bus yang sama
// ---------------------------------------------------------------------
void scanI2C() {
  Serial.println("Scan bus I2C (SDA=21, SCL=22)...");
  uint8_t found = 0;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission() == 0) {
      Serial.printf("  Perangkat ditemukan di 0x%02X\n", addr);
      found++;
    }
  }
  Serial.printf("Total perangkat pada bus: %u\n\n", found);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("=== Kontrol Multi Device I2C: 2x MPU6050 + 2x OLED ===");

  // Bus I2C diaktifkan sekali, dipakai bersama oleh keempat perangkat
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(I2C_CLOCK);

  // Inisialisasi kedua OLED (U8g2 memakai format alamat 8-bit -> x2)
  for (uint8_t i = 0; i < NUM_CHANNELS; i++) {
    Channel &ch = channels[i];
    ch.oled->setI2CAddress(ch.oledAddr * 2);
    ch.oled->setBusClock(I2C_CLOCK);
    ch.oled->begin();
    showMessage(ch.oled, ch.name, "Initializing...");
  }

  scanI2C();

  // Inisialisasi kedua MPU6050
  for (uint8_t i = 0; i < NUM_CHANNELS; i++) {
    Channel &ch = channels[i];
    uint8_t whoAmI = 0;

    if (readRegisters(ch.imuAddr, REG_WHO_AM_I, &whoAmI, 1) && initImu(ch.imuAddr)) {
      ch.imuReady = true;
      Serial.printf("%s (0x%02X) siap, WHO_AM_I = 0x%02X -> OLED 0x%02X\n",
                    ch.name, ch.imuAddr, whoAmI, ch.oledAddr);
    } else {
      Serial.printf("%s (0x%02X) tidak merespons! Periksa wiring dan pin AD0.\n",
                    ch.name, ch.imuAddr);
      showMessage(ch.oled, ch.name, "IMU I2C ERROR");
    }
  }
  Serial.println();
  delay(500);
}

void loop() {
  for (uint8_t i = 0; i < NUM_CHANNELS; i++) {
    Channel &ch = channels[i];
    if (!ch.imuReady) continue;

    ImuData d;
    if (readImu(ch.imuAddr, d)) {
      showImu(ch, d);
      Serial.printf("%s | ACC[g] X:%+.2f Y:%+.2f Z:%+.2f | "
                    "GYRO[dps] X:%+.1f Y:%+.1f Z:%+.1f | T:%.1f C\n",
                    ch.name, d.ax, d.ay, d.az, d.gx, d.gy, d.gz, d.temp);
    } else {
      showMessage(ch.oled, ch.name, "Read error");
      Serial.printf("%s: gagal membaca data\n", ch.name);
    }
  }
  Serial.println();
  delay(200);
}
