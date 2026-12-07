/*
 * SISTEM KENDALI KONVEYOR PABRIK (ESP32)
 * Contoh sistem yang memakai sekaligus:
 *   1. External interrupt : tombol E-STOP (darurat) dan sensor barang (penghitung)
 *   2. Timer interrupt    : sampling sensor kecepatan setiap 100 ms secara presisi
 *   3. Multitasking       : 3 task FreeRTOS (Control, Sensor, Display) + 2 queue
 *   4. Watchdog timer     : Task Watchdog mengawasi ketiga task, reset otomatis bila ada yang macet
 *
 * Komponen (lihat diagram.json):
 *   Potensiometer  -> GPIO 34  : setpoint kecepatan motor (0-100%)
 *   LED hijau      -> GPIO 2   : "motor" konveyor (kecerahan = PWM)
 *   LED merah      -> GPIO 4   : lampu alarm saat E-STOP
 *   Tombol merah   -> GPIO 27  : E-STOP (external interrupt, FALLING)
 *   Tombol hijau   -> GPIO 26  : RESUME (dibaca polling oleh task Control)
 *   Tombol biru    -> GPIO 25  : sensor barang lewat (external interrupt, FALLING)
 *   Slide switch   -> GPIO 14  : FAULT, menyimulasikan task Sensor yang macet (bug)
 *   OLED SSD1306   -> SDA 21, SCL 22
 */

#include <Arduino.h>
#include <Wire.h>
#include <U8g2lib.h>
#include <esp_task_wdt.h>
#include <esp_system.h>

// ---------------- Pin ----------------
#define PIN_ESTOP 27
#define PIN_RESUME 26
#define PIN_ITEM 25
#define PIN_FAULT 14
#define PIN_POT 34
#define PIN_MOTOR 2
#define PIN_ALARM 4
#define SDA_PIN 21
#define SCL_PIN 22
#define OLED_ADDR 0x3C

// ---------------- Konfigurasi ----------------
#define WDT_TIMEOUT_S 3        // task yang tidak "memberi makan" WDT selama 3 detik -> reset
#define SAMPLE_PERIOD_US 100000 // timer interrupt tiap 100 ms
#define MOTOR_PWM_CH 0
#define MOTOR_PWM_FREQ 5000
#define MOTOR_PWM_RES 8         // 8 bit -> duty 0..255

U8G2_SSD1306_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);

// ---------------- Struktur data antar task ----------------
enum EventType : uint8_t
{
    EV_SPEED, // setpoint kecepatan baru dari task Sensor
    EV_ESTOP  // tombol darurat ditekan (dikirim dari ISR)
};

struct Event
{
    EventType type;
    int value;
};

struct Status
{
    bool running;
    int speedPct;
    uint32_t items;
    uint32_t uptimeS;
};

QueueHandle_t eventQueue;  // Sensor & ISR E-STOP  -> Control
QueueHandle_t statusQueue; // Control              -> Display (panjang 1, selalu nilai terbaru)

TaskHandle_t sensorTaskHandle = NULL;
hw_timer_t *sampleTimer = NULL;

// Penghitung barang, diubah dari ISR -> volatile + critical section
volatile uint32_t itemCount = 0;
volatile uint32_t lastItemUs = 0;
portMUX_TYPE itemMux = portMUX_INITIALIZER_UNLOCKED;

esp_reset_reason_t bootReason;

// =====================================================================
// INTERRUPT SERVICE ROUTINE
// =====================================================================

// External interrupt E-STOP: harus direspons secepat mungkin, kapan pun,
// tanpa menunggu loop/task memeriksa tombol. ISR tetap singkat: hanya
// mengirim event ke DEPAN antrean supaya diproses lebih dulu oleh task Control
// (task berprioritas tertinggi yang langsung bangun karena event ini).
void IRAM_ATTR estopISR()
{
    Event ev = {EV_ESTOP, 0};
    BaseType_t woken = pdFALSE;
    xQueueSendToFrontFromISR(eventQueue, &ev, &woken);
    if (woken == pdTRUE)
    {
        portYIELD_FROM_ISR();
    }
}

// External interrupt sensor barang: setiap barang yang lewat harus terhitung,
// walaupun task sedang sibuk. Ada debounce sederhana 50 ms.
void IRAM_ATTR itemISR()
{
    uint32_t nowUs = micros();
    portENTER_CRITICAL_ISR(&itemMux);
    if (nowUs - lastItemUs > 50000)
    {
        itemCount++;
        lastItemUs = nowUs;
    }
    portEXIT_CRITICAL_ISR(&itemMux);
}

// Timer interrupt: memberi "ketukan" tepat tiap 100 ms ke task Sensor,
// sehingga periode sampling tidak bergeser walau CPU sedang sibuk.
void IRAM_ATTR onSampleTimer()
{
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(sensorTaskHandle, &woken);
    if (woken == pdTRUE)
    {
        portYIELD_FROM_ISR();
    }
}

// =====================================================================
// TASK FREERTOS
// =====================================================================

// Task Sensor (core 1, prioritas 2): dibangunkan oleh timer interrupt,
// membaca potensiometer lalu mengirim setpoint ke task Control lewat queue.
void taskSensor(void *pv)
{
    esp_task_wdt_add(NULL); // task ini diawasi watchdog

    // Simpan posisi awal switch FAULT. Hang hanya dipicu saat switch DIGESER
    // dari OFF ke ON, supaya setelah reset oleh watchdog sistem tidak langsung macet lagi.
    bool lastFault = digitalRead(PIN_FAULT);
    int lastSent = -1;

    while (true)
    {
        // Tunggu notifikasi dari timer interrupt (maks 1 detik)
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));

        int raw = analogRead(PIN_POT);
        int pct = map(raw, 0, 4095, 0, 100);
        if (pct != lastSent)
        {
            Event ev = {EV_SPEED, pct};
            xQueueSend(eventQueue, &ev, 0);
            lastSent = pct;
        }

        bool fault = digitalRead(PIN_FAULT);
        if (fault == LOW && lastFault == HIGH)
        {
            // Simulasi bug: task Sensor terjebak selamanya dan berhenti memberi makan WDT.
            // Task lain tetap jalan, tetapi setpoint kecepatan tidak lagi diperbarui.
            Serial.println("[SENSOR] FAULT! Task Sensor macet. Watchdog akan reset dalam 3 detik...");
            while (true)
            {
            }
        }
        lastFault = fault;

        esp_task_wdt_reset(); // "memberi makan" watchdog: task Sensor masih sehat
    }
}

// Task Control (core 1, prioritas 3 = tertinggi): satu-satunya task yang
// mengendalikan motor. Menerima event dari queue (E-STOP atau kecepatan baru).
void taskControl(void *pv)
{
    esp_task_wdt_add(NULL);

    bool running = true;
    int speedPct = 0;
    bool lastResume = HIGH;

    while (true)
    {
        Event ev;
        // Blok menunggu event maks 50 ms, lalu tetap lanjut untuk cek tombol RESUME
        if (xQueueReceive(eventQueue, &ev, pdMS_TO_TICKS(50)) == pdTRUE)
        {
            if (ev.type == EV_ESTOP && running)
            {
                running = false;
                ledcWrite(MOTOR_PWM_CH, 0); // matikan motor secepatnya
                Serial.println("[CONTROL] E-STOP! Motor dihentikan.");
            }
            else if (ev.type == EV_SPEED)
            {
                speedPct = ev.value;
            }
        }

        // Tombol RESUME dibaca polling (tidak kritis waktu, cukup tiap <= 50 ms).
        // Hanya bisa jalan lagi kalau tombol E-STOP sudah dilepas.
        bool resume = digitalRead(PIN_RESUME);
        if (!running && resume == LOW && lastResume == HIGH && digitalRead(PIN_ESTOP) == HIGH)
        {
            running = true;
            Serial.println("[CONTROL] RESUME. Konveyor berjalan lagi.");
        }
        lastResume = resume;

        ledcWrite(MOTOR_PWM_CH, running ? map(speedPct, 0, 100, 0, 255) : 0);
        digitalWrite(PIN_ALARM, running ? LOW : HIGH);

        Status st;
        st.running = running;
        st.speedPct = speedPct;
        portENTER_CRITICAL(&itemMux);
        st.items = itemCount;
        portEXIT_CRITICAL(&itemMux);
        st.uptimeS = millis() / 1000;
        xQueueOverwrite(statusQueue, &st); // kirim status terbaru ke task Display

        esp_task_wdt_reset();
    }
}

const char *resetReasonText(esp_reset_reason_t r)
{
    switch (r)
    {
    case ESP_RST_POWERON:
        return "POWER ON";
    case ESP_RST_TASK_WDT:
        return "TASK WDT";
    case ESP_RST_PANIC:
        return "PANIC/WDT";
    case ESP_RST_INT_WDT:
        return "INT WDT";
    case ESP_RST_SW:
        return "SOFTWARE";
    default:
        return "LAINNYA";
    }
}

// Task Display (core 0, prioritas 1 = terendah): menggambar OLED tiap 100 ms.
// Pekerjaan I2C yang lambat dipisah ke core lain agar tidak mengganggu kendali motor.
void taskDisplay(void *pv)
{
    esp_task_wdt_add(NULL);

    Status st = {true, 0, 0, 0};
    int beltOffset = 0;
    int frame = 0;

    while (true)
    {
        xQueuePeek(statusQueue, &st, 0); // ambil status terbaru (non-blocking)

        oled.clearBuffer();
        oled.setFont(u8g2_font_6x10_tf);

        oled.setCursor(0, 9);
        oled.print(st.running ? "KONVEYOR: JALAN" : "!! E-STOP AKTIF !!");

        // Bar kecepatan
        oled.setCursor(0, 21);
        oled.printf("Kec:%3d%%", st.speedPct);
        oled.drawFrame(56, 13, 72, 8);
        oled.drawBox(56, 13, (72 * st.speedPct) / 100, 8);

        oled.setCursor(0, 33);
        oled.printf("Barang: %lu", (unsigned long)st.items);
        oled.setCursor(0, 45);
        oled.printf("Uptime: %lu s", (unsigned long)st.uptimeS);
        oled.setCursor(0, 57);
        oled.printf("Reset : %s", resetReasonText(bootReason));

        // Animasi sabuk konveyor: bergeser sesuai kecepatan, diam saat E-STOP
        if (st.running)
        {
            beltOffset = (beltOffset + 1 + st.speedPct / 15) % 8;
        }
        for (int x = -8 + beltOffset; x < 128; x += 8)
        {
            oled.drawPixel(x, 62);
            oled.drawPixel(x + 1, 62);
        }
        oled.drawHLine(0, 63, 128);

        oled.sendBuffer();

        if (++frame % 10 == 0) // log status tiap ~1 detik
        {
            Serial.printf("[DISPLAY] %s | Kec: %d%% | Barang: %lu | Uptime: %lu s\n",
                          st.running ? "JALAN" : "E-STOP", st.speedPct,
                          (unsigned long)st.items, (unsigned long)st.uptimeS);
        }

        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

// =====================================================================
// SETUP & LOOP
// =====================================================================
void setup()
{
    Serial.begin(115200);
    bootReason = esp_reset_reason();
    Serial.printf("\n=== Sistem Konveyor mulai. Penyebab reset terakhir: %s ===\n",
                  resetReasonText(bootReason));

    pinMode(PIN_ESTOP, INPUT_PULLUP);
    pinMode(PIN_RESUME, INPUT_PULLUP);
    pinMode(PIN_ITEM, INPUT_PULLUP);
    pinMode(PIN_FAULT, INPUT_PULLUP);
    pinMode(PIN_ALARM, OUTPUT);

    ledcSetup(MOTOR_PWM_CH, MOTOR_PWM_FREQ, MOTOR_PWM_RES);
    ledcAttachPin(PIN_MOTOR, MOTOR_PWM_CH);

    Wire.begin(SDA_PIN, SCL_PIN);
    oled.setI2CAddress(OLED_ADDR * 2);
    oled.begin();

    // Queue dibuat sebelum interrupt dipasang, karena ISR E-STOP memakainya
    eventQueue = xQueueCreate(10, sizeof(Event));
    statusQueue = xQueueCreate(1, sizeof(Status));

    // Watchdog: timeout 3 detik, panic -> restart otomatis
    esp_task_wdt_init(WDT_TIMEOUT_S, true);

    // Multitasking: kendali & sensor di core 1, tampilan di core 0
    xTaskCreatePinnedToCore(taskControl, "Control", 4096, NULL, 3, NULL, 1);
    xTaskCreatePinnedToCore(taskSensor, "Sensor", 4096, NULL, 2, &sensorTaskHandle, 1);
    xTaskCreatePinnedToCore(taskDisplay, "Display", 4096, NULL, 1, NULL, 0);

    // External interrupt
    attachInterrupt(digitalPinToInterrupt(PIN_ESTOP), estopISR, FALLING);
    attachInterrupt(digitalPinToInterrupt(PIN_ITEM), itemISR, FALLING);

    // Timer interrupt 100 ms (prescaler 80 -> 1 tick = 1 us). Dipasang setelah
    // task Sensor dibuat karena ISR-nya memberi notifikasi ke task tersebut.
    sampleTimer = timerBegin(0, 80, true);
    timerAttachInterrupt(sampleTimer, &onSampleTimer, true);
    timerAlarmWrite(sampleTimer, SAMPLE_PERIOD_US, true);
    timerAlarmEnable(sampleTimer);
}

void loop()
{
    // Semua pekerjaan ada di task FreeRTOS, loop() hanya tidur.
    vTaskDelay(portMAX_DELAY);
}
