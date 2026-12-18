# Gantungan Kunci Interaktif Berbasis ESP32 dan OLED SSD1306

Proyek akhir gantungan kunci interaktif berbasis ESP32 DevKit dengan layar OLED SSD1306 128×64 piksel. Perangkat ini menampilkan enam kondisi ekspresi wajah animatif (`NORMAL`, `HAPPY`, `SUPER_HAPPY`, `ANGRY`, `BORED`, dan `SLEEP`) yang berubah berdasarkan sentuhan pada sensor TTP223 dan timer acak, disertai bunyi buzzer, penyimpanan kondisi terakhir pada NVS, serta mode hemat daya **light sleep** dan **deep sleep**.

## Fitur Utama
- **6 Ekspresi Wajah Animatif:** `NORMAL` (dengan kedipan berkala), `HAPPY`, `SUPER_HAPPY`, `ANGRY`, `BORED`, dan `SLEEP`.
- **Interaksi Sentuhan (Interrupt & Debounce):** Menggunakan sensor kapasitif TTP223 dengan interrupt eksternal (`RISING`) dan jeda kunci 220 ms agar tidak terbaca ganda.
- **Penyimpanan NVS:** Suasana hati terakhir (`lastMood`) dan total jumlah sentuhan (`petCount`) disimpan otomatis pada memori non-volatil (NVS).
- **Mode Hemat Daya:**
  - *Light Sleep:* Aktif otomatis saat lingkungan gelap selama 1,5 detik atau tidak ada aktivitas selama 2 menit. Bangun kembali saat disentuh atau cahaya kembali terang.
  - *Deep Sleep:* Dikendalikan oleh saklar geser (posisi OFF) dan bangun kembali melalui *wake-up* `ext0` saat saklar digeser ke ON.
- **Keandalan Sistem:** Menggunakan *watchdog timer* 5 detik dan *finite state machine* (FSM) dengan pewaktuan non-blocking berbasis `millis()`.

## Daftar Komponen
- ESP32 DevKit (`esp32doit-devkit-v1`)
- Layar OLED SSD1306 128×64 piksel (I2C, alamat `0x3C`)
- Sensor sentuh kapasitif TTP223
- Saklar geser SPDT (3 pin)
- Modul sensor cahaya LDR GL5516
- Buzzer aktif 3 pin (*active-low*)
- Breadboard, kabel jumper, dan sumber daya 5V (USB / power bank)

## Konfigurasi Pin (Wiring)
| Pin ESP32 | Komponen | Keterangan |
| :--- | :--- | :--- |
| **GPIO21 (SDA)** | OLED SSD1306 | Jalur data I2C |
| **GPIO22 (SCL)** | OLED SSD1306 | Jalur clock I2C |
| **GPIO27** | Sensor TTP223 | `INPUT_PULLDOWN`, Interrupt `RISING` |
| **GPIO26** | Saklar Geser SPDT | `INPUT`, `LOW` = OFF, wake-up `ext0` `HIGH` |
| **GPIO33** | Modul LDR GL5516 | ADC 12-bit, pull-up internal RTC |
| **GPIO23** | Buzzer Aktif | `OUTPUT`, *active-low*, ditahan (`gpio_hold`) saat tidur |
| **3V3 & GND** | Semua Komponen | Catu daya logika 3,3 V |

## Anggota Kelompok

| Nama | NIM |
| :--- | :--- |
| **Harry Widjaya** | 255150300111044 |
| **A. Zhafir Mahfudz Ubaidillah** | 255150307111042 |
| **Muhammad Akbar Andhika Putra** | 255150307111061 |
| **Muhammad Farhan Rifa' Athaya** | 255150307111075 |
```[cite: 2]
