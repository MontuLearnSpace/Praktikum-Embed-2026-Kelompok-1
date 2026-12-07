/*
 * ==========================================================================
 *  Jam Analog dengan 3 Motor Stepper (ESP32 + driver A4988)
 * ==========================================================================
 *  Motor 1 = jarum MILIDETIK : 1 putaran tiap 1 detik    (60 rpm)
 *  Motor 2 = jarum DETIK     : 1 putaran tiap 60 detik   (1 rpm)
 *  Motor 3 = jarum MENIT     : 1 putaran tiap 60 menit   (1/60 rpm)
 *
 *  Kecepatan tiap motor diatur lewat jarak waktu antar-step:
 *      interval = waktu 1 putaran / jumlah step per putaran
 *  Motor 1,8 derajat/step -> 200 step per putaran (A4988 mode full-step):
 *      milidetik : 1.000.000 us     / 200 = 5.000 us       (5 ms per step)
 *      detik     : 60.000.000 us    / 200 = 300.000 us     (0,3 s per step)
 *      menit     : 3.600.000.000 us / 200 = 18.000.000 us  (18 s per step)
 *
 *  Penjadwalan memakai micros() tanpa delay(), sehingga ketiga motor
 *  berputar bersamaan dengan kecepatan masing-masing. Jadwal step berikutnya
 *  dihitung dari jadwal sebelumnya (bukan dari waktu sekarang), sehingga
 *  jam tidak bergeser (drift) walaupun dijalankan lama.
 *
 *  Rangkaian (lihat diagram.json), tiap driver A4988:
 *      Jarum milidetik : STEP -> GPIO 32, DIR -> GPIO 33
 *      Jarum detik     : STEP -> GPIO 25, DIR -> GPIO 26
 *      Jarum menit     : STEP -> GPIO 27, DIR -> GPIO 14
 *      RESET disambung ke SLEEP (HIGH), MS1-MS3 LOW = full-step
 * ==========================================================================
 */

#include <Arduino.h>

const uint16_t STEP_PER_PUTARAN = 200;                     // 1,8 derajat per step
const float    DERAJAT_PER_STEP = 360.0f / STEP_PER_PUTARAN;

// Arah putar. Ganti ke LOW jika jarum di simulasi berputar berlawanan arah jarum jam
const uint8_t ARAH_PUTAR = HIGH;

struct Jarum {
  const char* nama;
  uint8_t     pinStep;
  uint8_t     pinDir;
  uint32_t    periodeMs;         // waktu untuk 1 putaran penuh
  uint32_t    intervalUs;        // jarak antar-step (dihitung di setup)
  uint32_t    waktuStepBerikut;  // jadwal step berikutnya (micros)
  uint32_t    jumlahStep;        // total step yang sudah dikirim
};

Jarum jarum[3] = {
  // nama        STEP DIR  1 putaran (ms)
  {"Milidetik",  32,  33,  1000UL,    0, 0, 0},
  {"Detik",      25,  26,  60000UL,   0, 0, 0},
  {"Menit",      27,  14,  3600000UL, 0, 0, 0},
};
const uint8_t JUMLAH_JARUM = 3;

// --------------------------------------------------------------------------
void kirimPulsaStep(uint8_t pin) {
  digitalWrite(pin, HIGH);
  delayMicroseconds(2);  // A4988 butuh pulsa HIGH minimal 1 us
  digitalWrite(pin, LOW);
}

float sudutJarum(const Jarum& j) {
  return (j.jumlahStep % STEP_PER_PUTARAN) * DERAJAT_PER_STEP;
}

// Dicetak tiap kali jarum milidetik menyelesaikan 1 putaran (= 1 detik)
void cetakStatus() {
  uint32_t detikBerjalan = jarum[0].jumlahStep / STEP_PER_PUTARAN;
  float targetDetik = (detikBerjalan % 60) * 6.0f;     // 6 derajat per detik
  float targetMenit = (detikBerjalan % 3600) * 0.1f;   // 6 derajat per menit

  Serial.printf("[%02lu:%02lu] Milidetik: %lu putaran (%5.1f deg) | "
                "Detik: %4lu step = %5.1f deg (ideal %5.1f) | "
                "Menit: %3lu step = %5.1f deg (ideal %5.1f)\n",
                (unsigned long)(detikBerjalan / 60), (unsigned long)(detikBerjalan % 60),
                (unsigned long)detikBerjalan, sudutJarum(jarum[0]),
                (unsigned long)jarum[1].jumlahStep, sudutJarum(jarum[1]), targetDetik,
                (unsigned long)jarum[2].jumlahStep, sudutJarum(jarum[2]), targetMenit);
}

// --------------------------------------------------------------------------
void setup() {
  Serial.setTxBufferSize(1024);  // agar Serial.print tidak menunda jadwal step
  Serial.begin(115200);

  for (uint8_t i = 0; i < JUMLAH_JARUM; i++) {
    pinMode(jarum[i].pinStep, OUTPUT);
    digitalWrite(jarum[i].pinStep, LOW);
    pinMode(jarum[i].pinDir, OUTPUT);
    digitalWrite(jarum[i].pinDir, ARAH_PUTAR);
    // interval = periode / 200 step (dihitung 64-bit agar tidak overflow)
    jarum[i].intervalUs = (uint32_t)((uint64_t)jarum[i].periodeMs * 1000ULL / STEP_PER_PUTARAN);
  }

  Serial.println();
  Serial.println("=== Jam Analog 3 Motor Stepper (ESP32 + A4988) ===");
  Serial.println("Jarum      | 1 putaran      | Kecepatan     | Interval step");
  for (uint8_t i = 0; i < JUMLAH_JARUM; i++) {
    Serial.printf("%-10s | %8lu ms    | %9.4f rpm | %lu us\n",
                  jarum[i].nama, (unsigned long)jarum[i].periodeMs,
                  60000.0f / jarum[i].periodeMs, (unsigned long)jarum[i].intervalUs);
  }
  Serial.println();

  // Semua jarum mulai dari posisi 0 pada saat yang sama
  uint32_t mulai = micros();
  for (uint8_t i = 0; i < JUMLAH_JARUM; i++) {
    jarum[i].waktuStepBerikut = mulai + jarum[i].intervalUs;
  }
}

void loop() {
  uint32_t sekarang = micros();
  bool satuDetikLewat = false;

  for (uint8_t i = 0; i < JUMLAH_JARUM; i++) {
    Jarum& j = jarum[i];
    // Selisih bertanda agar tetap benar saat micros() overflow (~71 menit)
    if ((int32_t)(sekarang - j.waktuStepBerikut) >= 0) {
      kirimPulsaStep(j.pinStep);
      j.jumlahStep++;
      j.waktuStepBerikut += j.intervalUs;  // jadwal berikutnya, tanpa drift

      if (i == 0 && j.jumlahStep % STEP_PER_PUTARAN == 0) {
        satuDetikLewat = true;
      }
    }
  }

  if (satuDetikLewat) {
    cetakStatus();
  }
}
