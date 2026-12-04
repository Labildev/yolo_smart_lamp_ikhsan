// ==============================================================================
// KONFIGURASI SISTEM KENDALI LAMPU PINTAR ESP32-S3 N16R8 (16MB FLASH + 8MB OPI PSRAM)
// Berdasarkan Dokumen PRD & TRD v1.0 Final - Ikhsan Wahyudi (235520110043)
// ==============================================================================
// PENGATURAN WAJIB DI ARDUINO IDE (Agar tidak bootloop RTCWDT_RTC_RST):
// - Board            : ESP32S3 Dev Module
// - USB CDC On Boot  : Enabled (jika pakai port USB) / Disabled (jika pakai port UART)
// - Flash Size       : 16MB (128Mb)
// - Flash Mode       : QIO 80MHz (atau DIO 80MHz)
// - Partition Scheme : 16M Flash (3MB APP/9.9MB FATFS) / Huge APP
// - PSRAM            : OPI PSRAM  <-- WAJIB OPI untuk varian R8 (8MB Octal PSRAM)
// ==============================================================================

#ifndef CONFIG_H
#define CONFIG_H

// --- 1. Konfigurasi Jaringan Wi-Fi ---
// Sesuaikan dengan nama hotspot / Wi-Fi lokal Anda (Frekuensi wajib 2.4 GHz)
#define WIFI_SSID       "Fikom"
#define WIFI_PASSWORD   "12345678"

// --- 2. Konfigurasi Server (Server Lokal maupun Cloud Hosting) ---
// OPSI A (Cloud Hosting): Server produksi online di cPanel Rumahweb:
// URL endpoint lengkap: "https://ikhsan.mhsfikom.my.id/api/detect"
// Catatan: Kosongkan ("") jika ingin beralih sementara ke server lokal (Opsi B).
#define CLOUD_SERVER_URL  "https://ikhsan.mhsfikom.my.id/api/detect"

// OPSI B (Lokal Laptop): Digunakan hanya jika CLOUD_SERVER_URL di atas kosong ("")
// Masukkan IP Address Laptop/PC Anda di jaringan lokal (cek via 'ipconfig' di CMD)
#define SERVER_HOST     "192.168.1.100"
#define SERVER_PORT     5000
#define SERVER_ENDPOINT "/api/detect"

// --- 3. Konfigurasi Pin GPIO (Relay Pin 14 & PIR Pin 21) ---
#define RELAY_PIN       14    // Output Kendali Modul Relay 5V (Beban Lampu LED 12V 5W)

// CATATAN TEKNIS KRUSIAL (PENYEBAB PIR SELALU MENDETEKSI WALAU TIDAK ADA OBJEK):
// Pada ESP32-S3-CAM N16R8, GPIO 13 dipakai secara internal oleh jalur PCLK (Pixel Clock)
// kamera OV2640 (sinyal clock berkecepatan tinggi). Jika PIR dipasang ke GPIO 13,
// maka pin akan selalu membaca pulsa clock kamera sebagai gerakan terus-menerus!
// Pindahkan kabel OUT sensor PIR ke pin bebas konflik: GPIO 21 (atau alternatif: 1, 2, 47, 48).
#define PIR_PIN         21    // Input Sensor PIR HC-SR501/HC-SR505 (100% bebas bentrok kamera)

// --- 4. Karakteristik Modul Relay 5V ---
// Umumnya modul relay 5V di pasaran bertipe Active LOW:
// set true  = Relay ON saat pin bernilai LOW (0V), OFF saat HIGH (3.3V)
// set false = Relay ON saat pin bernilai HIGH (3.3V), OFF saat LOW (0V)
#define RELAY_ACTIVE_LOW  true

// --- 5. Parameter Optimasi Kecepatan, Kamera & Filter PIR ---
#define FLASH_WARMUP_MS     250     // Jeda nyala flash sebelum jepret (dipercepat dari 500ms -> 250ms)
#define HTTP_TIMEOUT_MS     15000   // Batas waktu tunggu koneksi HTTPS POST ke Cloud (15 detik)
#define MAIN_LIGHT_HOLD_MS  10000   // Durasi dasar nyala lampu utama (10 detik)
#define COOLDOWN_MS         2000    // Waktu tenang setelah siklus selesai (dipercepat ke 2 detik)

#define PIR_DEBOUNCE_MS     80      // Filter noise: sinyal PIR harus stabil HIGH min. 80ms
#define PIR_WARMUP_MAX_MS   8000    // Batas tunggu stabilisasi awal PIR saat booting (maks 8 detik)
#define JPEG_QUALITY_PSRAM  14      // Kompresi optimal (14 = tajam utk YOLOv8, ukuran byte ~45% lebih kecil & cepat)

#endif // CONFIG_H
