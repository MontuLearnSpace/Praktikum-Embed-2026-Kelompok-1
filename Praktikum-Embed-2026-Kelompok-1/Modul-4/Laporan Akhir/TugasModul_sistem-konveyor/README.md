# Sistem Kendali Konveyor Pabrik — Interrupt + Watchdog + Multitasking (Simulasi Wokwi)

## Gambaran sistem
Sebuah konveyor di lini produksi membawa barang. ESP32 bertugas:
- mengatur kecepatan motor konveyor sesuai setpoint dari operator (potensiometer),
- **menghentikan motor seketika** saat tombol E-STOP ditekan,
- **menghitung setiap barang** yang lewat sensor,
- menampilkan status di OLED,
- **pulih sendiri** kalau ada bagian program yang macet.

Di simulasi, motor diwakili LED hijau (kecerahan = PWM), sensor barang diwakili tombol biru, dan bug/kerusakan sensor diwakili slide switch FAULT.

## Mengapa ketiga metode dibutuhkan
| Metode | Dipakai untuk | Alasan tidak cukup dengan cara biasa |
|---|---|---|
| **External interrupt** (GPIO 27, 25) | E-STOP dan sensor barang | E-STOP menyangkut keselamatan, jadi harus direspons dalam hitungan mikrodetik walau CPU sibuk. Barang yang lewat cepat bisa terlewat kalau tombol hanya dicek polling. |
| **Timer interrupt** (100 ms) | Jadwal sampling sensor kecepatan | Periode sampling harus tetap dan tidak bergeser oleh lamanya pekerjaan lain (seperti `delay()` di Percobaan 3). |
| **Multitasking FreeRTOS** (3 task + 2 queue) | Control, Sensor, Display berjalan terpisah | Update OLED lewat I2C lambat. Dengan task terpisah (Display di core 0), kendali motor di core 1 tidak ikut tertunda. Queue membuat pertukaran data antar task aman. |
| **Task watchdog** (3 detik) | Mengawasi ketiga task | Kalau satu task macet (bug, sensor tidak merespons) sistem tidak boleh diam terus, sehingga watchdog me-reset ESP32 otomatis tanpa operator. |

## Arsitektur
```
 [Tombol E-STOP]--ext. interrupt--> estopISR ----(event E-STOP, depan antrean)--+
 [Timer 100 ms ]--timer interrupt-> onSampleTimer --notify--> Task Sensor        |
                                                    (baca potensiometer)        |
                                                         |--(event SPEED)-------+--> eventQueue --> Task Control (prioritas 3, core 1)
 [Tombol barang]--ext. interrupt--> itemISR --> itemCount                              | atur PWM motor + LED alarm
                                                                                        +--> statusQueue --> Task Display (prioritas 1, core 0)
 Task Watchdog (3 s) mengawasi: Task Control, Task Sensor, Task Display                                          OLED + Serial
```

## Rangkaian virtual (`diagram.json`)
| Komponen | Pin ESP32 | Fungsi |
|---|---|---|
| Potensiometer | GPIO 34 | Setpoint kecepatan 0–100 % |
| LED hijau + 220 Ω | GPIO 2 | "Motor" konveyor (PWM) |
| LED merah + 220 Ω | GPIO 4 | Lampu alarm E-STOP |
| Tombol merah **E-STOP** | GPIO 27 → GND | External interrupt (FALLING) |
| Tombol hijau **RESUME** | GPIO 26 → GND | Dibaca polling oleh task Control |
| Tombol biru **SENSOR BARANG** | GPIO 25 → GND | External interrupt (FALLING) |
| Slide switch **FAULT** | GPIO 14 → GND | Memicu task Sensor macet |
| OLED SSD1306 | SDA 21, SCL 22 | Tampilan status |

## Persiapan & menjalankan
1. Install **VS Code**, extension **PlatformIO IDE** dan **Wokwi Simulator**. Aktifkan lisensi Wokwi: `F1` → **Wokwi: Request a New License**.
2. Ekstrak zip → **File → Open Folder…** → pilih `sistem-konveyor-wokwi`.
3. Build (ikon ✓ di status bar), lalu `F1` → **Wokwi: Start Simulator**.

## Skenario pengujian
1. **Multitasking + timer interrupt:** putar potensiometer (klik lalu geser). Bar `Kec` di OLED dan kecerahan LED hijau berubah, dan animasi sabuk di bawah OLED makin cepat.
   Serial menampilkan `[DISPLAY] ...` tiap ±1 detik.
2. **External interrupt sensor barang:** klik tombol biru beberapa kali. `Barang` bertambah 1 tiap klik, dan klik cepat berulang tetap terhitung.
3. **External interrupt E-STOP:** klik tombol merah. Motor (LED hijau) langsung mati, LED merah menyala, OLED menampilkan `!! E-STOP AKTIF !!`, dan sabuk berhenti.
   Putar potensiometer, motor tetap mati. Klik tombol hijau **RESUME** untuk menjalankan lagi.
4. **Watchdog:** geser slide switch **FAULT** ke posisi sebaliknya. Serial menampilkan `[SENSOR] FAULT! Task Sensor macet...`.
   - Selama ±3 detik, OLED dan E-STOP masih berfungsi (task lain tetap jalan), tetapi potensiometer **tidak lagi berpengaruh** karena task Sensor macet.
   - Setelah 3 detik, Serial menampilkan `Task watchdog got triggered`, lalu ESP32 restart sendiri. OLED baris `Reset :` menunjukkan penyebab reset (`TASK WDT` atau `PANIC/WDT`).
   - Hang hanya dipicu saat switch **digeser**, jadi setelah restart sistem berjalan normal walau posisi switch tidak dikembalikan. Untuk mengulang, geser switch bolak-balik.
   - Jika switch tidak memicu apa pun, geser ke arah sebaliknya (posisi awal switch dibaca saat boot).

## Pertanyaan analisis (opsional untuk laporan)
1. Mengapa ISR E-STOP memakai `xQueueSendToFrontFromISR` dan tidak langsung mematikan motor di ISR?
2. Mengapa task Control diberi prioritas tertinggi dan Display terendah?
3. Saat task Sensor macet, mengapa task Control dan Display tetap berjalan, dan mengapa watchdog tetap me-reset?
4. Apa yang terjadi jika `esp_task_wdt_reset()` dipanggil dari `loop()` saja, bukan dari tiap task?
