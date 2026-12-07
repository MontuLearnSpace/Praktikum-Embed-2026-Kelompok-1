/*
 * ==========================================================================
 *  Matrix Pushbutton 3x3 -> Matrix LED 3x3 dengan Debouncing (ESP32)
 * ==========================================================================
 *  Tombol pada posisi (baris, kolom) mengendalikan LED pada posisi yang sama.
 *  Contoh: tombol B1K1 -> LED B1K1, tombol B2K3 -> LED B2K3.
 *
 *  Debouncing (pola Percobaan 4, metode millis()), diterapkan pada SETIAP
 *  tombol dengan variabel debounce masing-masing (array 3x3):
 *    1. Jika pembacaan mentah berbeda dari pembacaan sebelumnya (karena
 *       tombol ditekan/dilepas ATAU karena bouncing), timer tombol itu
 *       di-reset (lastDebounceTime = millis()).
 *    2. Status tombol baru dianggap berubah jika pembacaan sudah sama terus
 *       selama lebih dari DEBOUNCE_DELAY (50 ms).
 *    3. LED hanya diubah ketika status STABIL berubah, bukan mengikuti
 *       sinyal mentah yang masih bouncing.
 *
 *  Rangkaian (lihat diagram.json):
 *    Keypad 3x3 : baris B1,B2,B3 -> GPIO 33, 25, 26 (di-scan, aktif LOW)
 *                 kolom K1,K2,K3 -> GPIO 27, 14, 13 (INPUT_PULLUP)
 *    LED 3x3    : anoda  baris B1,B2,B3 -> GPIO 23, 22, 21 (aktif HIGH)
 *                 katoda kolom K1,K2,K3 -> R 220 ohm -> GPIO 19, 18, 4 (aktif LOW)
 *    Matriks LED dinyalakan secara multiplexing (bergiliran 1 baris tiap 2 ms).
 * ==========================================================================
 */

#include <Arduino.h>

// ------------------------------ Konfigurasi -------------------------------
const uint8_t JUMLAH_BARIS = 3;
const uint8_t JUMLAH_KOLOM = 3;

// Pin matriks pushbutton
const uint8_t PIN_KEY_BARIS[JUMLAH_BARIS] = {33, 25, 26};
const uint8_t PIN_KEY_KOLOM[JUMLAH_KOLOM] = {27, 14, 13};

// Pin matriks LED
const uint8_t PIN_LED_BARIS[JUMLAH_BARIS] = {23, 22, 21};  // anoda
const uint8_t PIN_LED_KOLOM[JUMLAH_KOLOM] = {19, 18, 4};   // katoda (via 220 ohm)

// true  : setiap penekanan (yang sudah stabil) membalik status LED (toggle)
// false : LED menyala selama tombol ditekan, padam saat dilepas
const bool MODE_TOGGLE = true;

const unsigned long DEBOUNCE_DELAY   = 50;    // ms, waktu tunggu sinyal stabil
const unsigned long INTERVAL_SCAN_US = 250;   // keypad di-scan tiap 250 us
const unsigned long INTERVAL_LED_US  = 2000;  // tiap baris LED aktif 2 ms

// -------------------------- Variabel debouncing ---------------------------
// Sama seperti Percobaan 4, tetapi berbentuk array 3x3 (satu set per tombol).
// Nilai true = tombol ditekan, false = dilepas.
bool          lastButtonState[JUMLAH_BARIS][JUMLAH_KOLOM];   // pembacaan mentah sebelumnya
bool          buttonState[JUMLAH_BARIS][JUMLAH_KOLOM];       // status stabil hasil debounce
unsigned long lastDebounceTime[JUMLAH_BARIS][JUMLAH_KOLOM];  // waktu terakhir sinyal mentah berubah

// Hanya untuk log Serial: berapa kali sinyal mentah berubah sebelum stabil
uint16_t jumlahPerubahanMentah[JUMLAH_BARIS][JUMLAH_KOLOM];

// Status LED yang ditampilkan pada matriks
bool ledState[JUMLAH_BARIS][JUMLAH_KOLOM];

uint8_t       barisLedAktif     = 0;
unsigned long waktuScanTerakhir = 0;
unsigned long waktuLedTerakhir  = 0;

// --------------------------------------------------------------------------
void cetakMatriksLed() {
  Serial.println("          K1  K2  K3");
  for (uint8_t b = 0; b < JUMLAH_BARIS; b++) {
    Serial.printf("     B%d  ", b + 1);
    for (uint8_t k = 0; k < JUMLAH_KOLOM; k++) {
      Serial.print(ledState[b][k] ? "[#] " : "[ ] ");
    }
    Serial.println();
  }
  Serial.println();
}

// Dipanggil HANYA ketika status tombol sudah stabil dan benar-benar berubah
void tombolBerubah(uint8_t b, uint8_t k, bool ditekan, unsigned long sekarang) {
  if (MODE_TOGGLE) {
    if (ditekan) {
      ledState[b][k] = !ledState[b][k];   // tekan sekali = nyala, tekan lagi = padam
    }
  } else {
    ledState[b][k] = ditekan;             // nyala selama tombol ditahan
  }

  Serial.printf("[%7lu ms] Tombol B%dK%d %-7s | sinyal mentah berubah %2d kali -> 1 perubahan stabil | LED B%dK%d: %s\n",
                sekarang, b + 1, k + 1, ditekan ? "DITEKAN" : "DILEPAS",
                (int)jumlahPerubahanMentah[b][k], b + 1, k + 1,
                ledState[b][k] ? "NYALA" : "PADAM");
  jumlahPerubahanMentah[b][k] = 0;

  if (ditekan || !MODE_TOGGLE) {
    cetakMatriksLed();
  }
}

// Debouncing satu tombol (logika Percobaan 4)
void debounceTombol(uint8_t b, uint8_t k, bool reading, unsigned long sekarang) {
  // 1) Sinyal mentah berubah (ditekan/dilepas atau bouncing) -> reset timer
  if (reading != lastButtonState[b][k]) {
    lastDebounceTime[b][k] = sekarang;
    jumlahPerubahanMentah[b][k]++;
  }

  // 2) Sinyal sudah tidak berubah lebih lama dari DEBOUNCE_DELAY -> stabil
  if ((sekarang - lastDebounceTime[b][k]) > DEBOUNCE_DELAY) {
    // 3) Status stabil berbeda dari status sebelumnya -> baru diproses
    if (reading != buttonState[b][k]) {
      buttonState[b][k] = reading;
      tombolBerubah(b, k, reading, sekarang);
    }
  }

  lastButtonState[b][k] = reading;
}

// Scan matriks pushbutton: aktifkan satu baris (LOW), baca ketiga kolom
void scanKeypad() {
  unsigned long sekarang = millis();

  for (uint8_t b = 0; b < JUMLAH_BARIS; b++) {
    // Baris aktif = OUTPUT LOW; baris lain tetap INPUT (high-Z) agar tidak
    // terjadi hubung singkat antar-pin bila beberapa tombol ditekan bersamaan
    pinMode(PIN_KEY_BARIS[b], OUTPUT);
    digitalWrite(PIN_KEY_BARIS[b], LOW);
    delayMicroseconds(10);  // beri waktu level kolom stabil

    for (uint8_t k = 0; k < JUMLAH_KOLOM; k++) {
      bool reading = (digitalRead(PIN_KEY_KOLOM[k]) == LOW);  // LOW = ditekan
      debounceTombol(b, k, reading, sekarang);
    }

    pinMode(PIN_KEY_BARIS[b], INPUT);  // kembalikan ke high-Z
  }
}

// Multiplexing matriks LED: nyalakan satu baris setiap kali dipanggil
void refreshMatriksLed() {
  digitalWrite(PIN_LED_BARIS[barisLedAktif], LOW);  // padamkan baris lama (anti-ghosting)

  barisLedAktif = (barisLedAktif + 1) % JUMLAH_BARIS;

  for (uint8_t k = 0; k < JUMLAH_KOLOM; k++) {
    // Katoda LOW = LED pada kolom ini menyala; HIGH = padam
    digitalWrite(PIN_LED_KOLOM[k], ledState[barisLedAktif][k] ? LOW : HIGH);
  }
  digitalWrite(PIN_LED_BARIS[barisLedAktif], HIGH);  // aktifkan baris baru
}

// --------------------------------------------------------------------------
void setup() {
  Serial.setTxBufferSize(1024);  // agar Serial.print tidak menahan multiplexing LED
  Serial.begin(115200);

  for (uint8_t b = 0; b < JUMLAH_BARIS; b++) {
    pinMode(PIN_KEY_BARIS[b], INPUT);         // baris keypad: high-Z saat tidak di-scan
    pinMode(PIN_LED_BARIS[b], OUTPUT);
    digitalWrite(PIN_LED_BARIS[b], LOW);      // semua baris LED padam
  }
  for (uint8_t k = 0; k < JUMLAH_KOLOM; k++) {
    pinMode(PIN_KEY_KOLOM[k], INPUT_PULLUP);  // kolom keypad: HIGH bila tidak ditekan
    pinMode(PIN_LED_KOLOM[k], OUTPUT);
    digitalWrite(PIN_LED_KOLOM[k], HIGH);     // katoda HIGH = LED padam
  }

  Serial.println();
  Serial.println("=== Matrix Pushbutton 3x3 -> Matrix LED 3x3 (ESP32) ===");
  Serial.printf("Mode     : %s\n", MODE_TOGGLE ? "TOGGLE (tekan = nyala, tekan lagi = padam)"
                                              : "MOMENTARY (nyala selama ditekan)");
  Serial.printf("Debounce : %lu ms untuk setiap tombol\n", DEBOUNCE_DELAY);
  Serial.println("Klik tombol, atau tahan tombol keyboard 1-9 (klik area simulasi dulu).");
  Serial.println();
  cetakMatriksLed();
}

void loop() {
  unsigned long sekarangUs = micros();

  if (sekarangUs - waktuScanTerakhir >= INTERVAL_SCAN_US) {
    waktuScanTerakhir = sekarangUs;
    scanKeypad();
  }

  if (sekarangUs - waktuLedTerakhir >= INTERVAL_LED_US) {
    waktuLedTerakhir = sekarangUs;
    refreshMatriksLed();
  }
}
