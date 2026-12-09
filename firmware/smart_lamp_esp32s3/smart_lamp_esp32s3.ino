// ==============================================================================
// SKRIPSI INFORMATIKA - UNIVERSITAS ALMUSLIM
// Peneliti   : Ikhsan Wahyudi (235520110043)
// Judul      : Implementasi Sistem Kendali Lampu Pintar Menggunakan Deep Learning
//              Untuk Deteksi dan Pelacakan Objek Yang Melintas
// Deskripsi  : Firmware ESP32-S3-CAM (ESP32-S3 N16R8: 16MB Flash + 8MB OPI PSRAM)
//              Versi Optimal: Keep-Alive HTTPS, No-Sleep Wi-Fi, Debounce Anti-Noise PIR
// ==============================================================================

#include "esp_camera.h"
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include "config.h"
#include "camera_pins.h"

// Proteksi Compile-Time: Cegah konflik GPIO PIR dengan pin kamera atau Relay
#if (PIR_PIN == PCLK_GPIO_NUM) || (PIR_PIN == XCLK_GPIO_NUM) || (PIR_PIN == VSYNC_GPIO_NUM) || (PIR_PIN == HREF_GPIO_NUM) || (PIR_PIN == SIOD_GPIO_NUM) || (PIR_PIN == SIOC_GPIO_NUM)
  #error "KONFLIK PIN KAMERA: PIR_PIN tidak boleh memakai pin kamera OV2640 (GPIO 13 adalah PCLK!). Pindahkan PIR_PIN ke GPIO 21 (atau 1, 2, 47)."
#endif
#if (PIR_PIN == RELAY_PIN)
  #error "KONFLIK PIN: PIR_PIN tidak boleh sama dengan RELAY_PIN!"
#endif

// Klien HTTP/TLS Persisten (Keep-Alive untuk memangkas waktu TLS handshake berulang)
WiFiClientSecure globalSecureClient;
WiFiClient globalRegularClient;
HTTPClient globalHttp;

// Status kesiapan sensor PIR (mencegah re-trigger palsu saat pulsa HIGH lama belum turun)
bool pirArmed = false;

// Prototipe Fungsi
void setRelay(bool state);
bool initCamera();
void calibratePIR();
bool isPirMotionConfirmed(unsigned long confirmMs);
String getServerEndpointUrl();
void checkServerHealth();
bool sendImageToServer(camera_fb_t *fb, String &responseBody);
bool parseLampAction(const String &jsonResponse);

void setup() {
  Serial.begin(115200);

  // Tunggu koneksi Serial Monitor (maks 1.5 detik agar booting tetap cepat)
  unsigned long startWait = millis();
  while (!Serial && (millis() - startWait < 1500));
  delay(200);

  Serial.println("\n=======================================================");
  Serial.println("  SISTEM KENDALI LAMPU PINTAR ESP32-S3 N16R8 (YOLOv8)");
  Serial.println("  Peneliti: Ikhsan Wahyudi (235520110043)");
  Serial.println("=======================================================");

  // Informasi Diagnostik Hardware ESP32-S3 N16R8
  Serial.printf("[INFO HW] Chip: %s (Rev %d)\n", ESP.getChipModel(), ESP.getChipRevision());
  Serial.printf("[INFO HW] Flash Size: %u MB (N16)\n", ESP.getFlashChipSize() / (1024 * 1024));
  Serial.printf("[INFO HW] Free Heap : %u KB\n", ESP.getFreeHeap() / 1024);
  if (psramFound()) {
    Serial.printf("[INFO HW] PSRAM Size: %u MB (Octal PSRAM R8 Aktif)\n", ESP.getPsramSize() / (1024 * 1024));
    Serial.printf("[INFO HW] Free PSRAM: %u KB\n", ESP.getFreePsram() / 1024);
  } else {
    Serial.println("[WARN HW] PSRAM belum aktif! Di Arduino IDE pilih Tools -> PSRAM: 'OPI PSRAM'.");
  }

  // 1. Inisialisasi Pin Relay & Sensor PIR
  pinMode(RELAY_PIN, OUTPUT);
  setRelay(false); // Pastikan relay selalu OFF saat booting (Fail-Safe)

  pinMode(PIR_PIN, INPUT_PULLDOWN);
  Serial.printf("[INFO PIN] Relay: GPIO %d | PIR: GPIO %d\n", RELAY_PIN, PIR_PIN);

  // 2. Inisialisasi Kamera OV2640 SEBELUM TLS/Wi-Fi agar buffer DMA internal bersih
  //    dan gunakan CAMERA_GRAB_WHEN_EMPTY + CAMERA_FB_IN_PSRAM (tanpa FB-OVF)
  if (!initCamera()) {
    Serial.println("[ERROR] Gagal inisialisasi modul kamera OV2640!");
    Serial.println("[ERROR] Periksa kabel pita kamera atau pilih PSRAM: 'OPI PSRAM' di Arduino IDE.");
    while (true) {
      delay(1000);
    }
  }
  if (psramFound()) {
    Serial.printf("[OK] Kamera OV2640 aktif (VGA 640x480 di PSRAM, JPEG Quality=%d).\n", JPEG_QUALITY_PSRAM);
  } else {
    Serial.println("[OK] Kamera OV2640 aktif (Mode DRAM: QVGA 320x240, JPEG Quality=16).");
  }

  // 3. Hubungkan Wi-Fi & Panaskan Koneksi TLS HTTPS ke Server Produksi
  Serial.print("[WIFI] Menghubungkan ke: ");
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false); // Matikan modem sleep agar pengiriman JPEG & respons server instan
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int wifiAttempts = 0;
  while (WiFi.status() != WL_CONNECTED && wifiAttempts < 30) {
    delay(400);
    Serial.print(".");
    wifiAttempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[WIFI] Berhasil terhubung!");
    Serial.print("[WIFI] IP ESP32-S3: ");
    Serial.println(WiFi.localIP());
    Serial.printf("[WIFI] Kekuatan Sinyal (RSSI): %d dBm\n", WiFi.RSSI());
    checkServerHealth();
  } else {
    Serial.println("\n[WIFI-WARN] Belum terhubung ke Wi-Fi. Sistem akan mencoba ulang secara berkala.");
  }

  // 4. Stabilisasi Awal Sensor PIR (Mencegah false-trigger sesaat setelah nyala)
  calibratePIR();

  Serial.println("[STATUS] Mode Siaga (Idle). Menunggu pemicu Sensor PIR...");
}

void loop() {
  // Pastikan koneksi Wi-Fi tetap aktif tanpa membanjiri reconnect
  static unsigned long lastWifiReconnectMs = 0;
  if (WiFi.status() != WL_CONNECTED) {
    if (millis() - lastWifiReconnectMs >= 10000) {
      lastWifiReconnectMs = millis();
      Serial.println("[WIFI] Koneksi terputus, mencoba menghubungkan ulang...");
      WiFi.reconnect();
    }
  }

  // State Machine Anti-Retrigger PIR:
  // Jika siklus baru saja selesai atau PIR masih HIGH dari deteksi sebelumnya,
  // tunggu sampai output PIR kembali LOW stabil sebelum siap mendeteksi lagi.
  static unsigned long pirHighWaitStartMs = 0;
  static bool pirStuckWarned = false;

  if (!pirArmed) {
    if (digitalRead(PIR_PIN) == LOW) {
      delay(120);
      if (digitalRead(PIR_PIN) == LOW) {
        pirArmed = true;
        pirHighWaitStartMs = 0;
        pirStuckWarned = false;
        Serial.println("[STATUS] PIR kembali LOW -> Mode Siaga Aktif.");
      }
    } else {
      if (pirHighWaitStartMs == 0) {
        pirHighWaitStartMs = millis();
      } else if (!pirStuckWarned && (millis() - pirHighWaitStartMs > 15000)) {
        pirStuckWarned = true;
        Serial.println("[PIR-WARN] Sinyal PIR masih HIGH >15 detik! Cek potensiometer Sensitivity/Time Delay atau kabel sensor.");
      }
    }
    delay(30);
    return;
  }

  // Baca & validasi sensor PIR dengan debounce anti-noise (mengabaikan spike < 80ms)
  if (digitalRead(PIR_PIN) == HIGH && isPirMotionConfirmed(PIR_DEBOUNCE_MS)) {
    unsigned long cycleStartMs = millis();
    Serial.println("\n-------------------------------------------------------");
    Serial.println("[PIR] Gerakan valid terdeteksi! (Terkonfirmasi)");

    // -------------------------------------------------------------------------
    // TAHAP 1 & 2: FLASH LAMPU KILAT & AMBIL CITRA CEPAT (ANTI FB-OVF)
    // -------------------------------------------------------------------------
    setRelay(true);             // Nyalakan lampu 12V sebagai flash

    // Kosongkan buffer lama terlebih dahulu agar DMA mengambil frame saat flash menyala
    int flushCount = psramFound() ? 2 : 1;
    for (int i = 0; i < flushCount; i++) {
      camera_fb_t *stale = esp_camera_fb_get();
      if (stale) {
        esp_camera_fb_return(stale);
      }
    }

    delay(FLASH_WARMUP_MS);     // Jeda stabilisasi eksposur kamera (250 ms)

    unsigned long camStartMs = millis();
    camera_fb_t *trans_fb = esp_camera_fb_get();
    if (trans_fb) {
      esp_camera_fb_return(trans_fb);
    }
    camera_fb_t *fb = esp_camera_fb_get();
    unsigned long camMs = millis() - camStartMs;

    // Matikan lampu flash segera setelah pemotretan selesai
    setRelay(false);

    if (!fb) {
      Serial.println("[ERROR] Gagal mengambil frame dari kamera!");
      delay(COOLDOWN_MS);
      return;
    }

    // -------------------------------------------------------------------------
    // TAHAP 3: TRANSMISI CITRA VIA HTTPS/HTTP POST (DENGAN KEEP-ALIVE REUSE)
    // -------------------------------------------------------------------------
    String responseBody = "";
    bool postSuccess = false;
    unsigned long httpStartMs = millis();

    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[HTTP] Mengirim citra (%u byte, jepret %lu ms) ke Server...\n", fb->len, camMs);
      postSuccess = sendImageToServer(fb, responseBody);
    } else {
      Serial.println("[FAIL-SAFE] Wi-Fi terputus! Mengabaikan pengiriman.");
    }
    unsigned long httpMs = millis() - httpStartMs;

    // Kembalikan buffer frame kamera ke pool memori PSRAM segera
    esp_camera_fb_return(fb);

    // -------------------------------------------------------------------------
    // TAHAP 4: KEPUTUSAN KENDALI LAMPU UTAMA & AUTO-EXTEND
    // -------------------------------------------------------------------------
    bool shouldTurnOn = false;

    if (postSuccess && responseBody.length() > 0) {
      Serial.printf("[TIMING] Upload+AI: %lu ms | Total Siklus: %lu ms\n", httpMs, millis() - cycleStartMs);
      Serial.println("[SERVER-RESP] " + responseBody);
      shouldTurnOn = parseLampAction(responseBody);
    } else {
      Serial.println("[FAIL-SAFE] Gagal komunikasi / Server tidak merespons. Lampu tetap OFF.");
      shouldTurnOn = false;
    }

    if (shouldTurnOn) {
      Serial.println("[ACTION] Target Positif (Manusia / Kendaraan) terverifikasi!");
      Serial.println("[RELAY] Menyalakan Lampu Utama (10 detik + Auto-Extend)...");
      setRelay(true);

      unsigned long startTime = millis();
      unsigned long lastExtendLogMs = 0;

      while (millis() - startTime < MAIN_LIGHT_HOLD_MS) {
        delay(100);

        // Mekanisme Auto-Extend dengan filter 40ms agar kebal terhadap gangguan listrik
        if (digitalRead(PIR_PIN) == HIGH && isPirMotionConfirmed(40)) {
          startTime = millis();
          if (millis() - lastExtendLogMs >= 2000) {
            lastExtendLogMs = millis();
            Serial.println("[AUTO-EXTEND] PIR masih aktif! Durasi nyala diperpanjang...");
          }
        }
      }

      setRelay(false);
      Serial.println("[RELAY] Lampu Utama dimatikan (Area telah sepi).");
    } else {
      Serial.println("[ACTION] Hewan / Kosong / Bukan Target. Lampu Utama tetap PADAM.");
      setRelay(false);
    }

    // -------------------------------------------------------------------------
    // TAHAP 5: WAKTU TENANG (COOLDOWN) & WAJIBKAN RE-ARM PIR (TUNGGU LOW)
    // -------------------------------------------------------------------------
    Serial.printf("[COOLDOWN] Stabilisasi sensor %d ms...\n", COOLDOWN_MS);
    delay(COOLDOWN_MS);
    pirArmed = false; // Wajib turun ke LOW dulu sebelum siklus baru (cegah pemicu ganda/kosong)
    if (digitalRead(PIR_PIN) == LOW) {
      pirArmed = true;
      Serial.println("[STATUS] Kembali ke Mode Siaga (Idle).");
    } else {
      Serial.println("[PIR] Menunggu sinyal PIR turun ke LOW sebelum siaga lagi...");
    }
  }

  delay(20); // Polling cepat 50 Hz untuk respons deteksi lebih sigap
}

// ==============================================================================
// FUNGSI PENDUKUNG
// ==============================================================================

// Mengatur status modul Relay dengan memperhitungkan Active LOW / Active HIGH
void setRelay(bool state) {
  if (RELAY_ACTIVE_LOW) {
    digitalWrite(RELAY_PIN, state ? LOW : HIGH);
  } else {
    digitalWrite(RELAY_PIN, state ? HIGH : LOW);
  }
}

// Menunggu sinyal PIR tenang setelah booting agar tidak memicu deteksi palsu di awal
void calibratePIR() {
  Serial.println("[PIR-CAL] Menstabilkan sensor PIR (tunggu sinyal LOW)...");
  unsigned long calStart = millis();
  unsigned long lowStableStart = 0;

  while (millis() - calStart < PIR_WARMUP_MAX_MS) {
    if (digitalRead(PIR_PIN) == LOW) {
      if (lowStableStart == 0) {
        lowStableStart = millis();
      } else if (millis() - lowStableStart >= 600) {
        pirArmed = true;
        Serial.println("[PIR-CAL] Sensor PIR stabil & siap memantau.");
        return;
      }
    } else {
      lowStableStart = 0;
    }
    delay(50);
  }

  if (digitalRead(PIR_PIN) == HIGH) {
    pirArmed = false;
    Serial.println("[PIR-WARN] Pin PIR masih HIGH saat booting! Menunggu sinyal turun ke LOW terlebih dahulu (cek potensiometer/kabel jika terus HIGH).");
  } else {
    pirArmed = true;
    Serial.println("[PIR-CAL] Sensor PIR selesai stabilisasi.");
  }
}

// Memastikan sinyal PIR HIGH bukan lonjakan noise sesaat (RF Wi-Fi / EMI Relay)
bool isPirMotionConfirmed(unsigned long confirmMs) {
  const int steps = 4;
  unsigned long stepDelay = max(1UL, confirmMs / steps);

  for (int i = 0; i < steps; i++) {
    if (digitalRead(PIR_PIN) != HIGH) {
      return false;
    }
    if (i < steps - 1) {
      delay(stepDelay);
    }
  }
  return true;
}

// Inisialisasi Hardware Kamera OV2640 dengan frame buffer Octal PSRAM
bool initCamera() {
  // Zero-initialize struct agar field fb_location/grab_mode tidak berisi nilai acak dari stack!
  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer   = LEDC_TIMER_0;
  config.pin_d0       = Y2_GPIO_NUM;
  config.pin_d1       = Y3_GPIO_NUM;
  config.pin_d2       = Y4_GPIO_NUM;
  config.pin_d3       = Y5_GPIO_NUM;
  config.pin_d4       = Y6_GPIO_NUM;
  config.pin_d5       = Y7_GPIO_NUM;
  config.pin_d6       = Y8_GPIO_NUM;
  config.pin_d7       = Y9_GPIO_NUM;
  config.pin_xclk     = XCLK_GPIO_NUM;
  config.pin_pclk     = PCLK_GPIO_NUM;
  config.pin_vsync    = VSYNC_GPIO_NUM;
  config.pin_href     = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn     = PWDN_GPIO_NUM;
  config.pin_reset    = RESET_GPIO_NUM;
  config.pixel_format = PIXFORMAT_JPEG;

  // PENTING: CAMERA_GRAB_WHEN_EMPTY dan CAMERA_FB_IN_PSRAM adalah enum (bukan #define),
  // sehingga harus di-assign langsung tanpa #if defined(...)!
  config.grab_mode    = CAMERA_GRAB_WHEN_EMPTY;

  if (psramFound()) {
    Serial.println("[PSRAM] Octal PSRAM 8MB (R8) terdeteksi dan diaktifkan.");
    config.xclk_freq_hz = 20000000;              // 20 MHz stabil dengan PSRAM
    config.frame_size   = FRAMESIZE_VGA;         // Resolusi VGA 640x480 (Standar PRD)
    config.jpeg_quality = JPEG_QUALITY_PSRAM;    // Kompresi cepat (14) untuk unggah HTTPS ngebut
    config.fb_count     = 2;                     // Dual Frame Buffer di PSRAM
    config.fb_location  = CAMERA_FB_IN_PSRAM;    // Paksa alokasi frame buffer ke 8MB Octal PSRAM
  } else {
    Serial.println("[WARN] PSRAM tidak terdeteksi! Menggunakan DRAM internal (QVGA, bebas FB-OVF).");
    Serial.println("[WARN] Tips: Di Arduino IDE pilih Tools -> PSRAM: 'OPI PSRAM'.");
    config.xclk_freq_hz = 10000000;              // 10 MHz agar internal DRAM tidak overflow
    config.frame_size   = FRAMESIZE_QVGA;        // 320x240 aman di internal RAM
    config.jpeg_quality = 16;
    config.fb_count     = 1;
    config.fb_location  = CAMERA_FB_IN_DRAM;
  }

  esp_err_t err = esp_camera_init(&config);

  // Jika gagal probe sensor (0x105/0x106), beberapa modul OV2640 V2 / kabel fleksibel panjang
  // tidak stabil di XCLK 20 MHz -> coba ulang otomatis dengan XCLK 10 MHz.
  if ((err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_NOT_FOUND) && config.xclk_freq_hz > 10000000) {
    Serial.printf("[CAM-WARN] Probe kamera gagal (0x%x) pada XCLK %d Hz, mencoba ulang pada 10 MHz...\n",
                  err, config.xclk_freq_hz);
    esp_camera_deinit();
    config.xclk_freq_hz = 10000000;
    err = esp_camera_init(&config);
  }

  if (err != ESP_OK && psramFound() && config.fb_count > 1) {
    Serial.printf("[CAM-WARN] Init 2 buffer gagal (0x%x), mencoba ulang dengan 1 buffer di PSRAM...\n", err);
    esp_camera_deinit();
    config.fb_count = 1;
    err = esp_camera_init(&config);
  }

  if (err == ESP_ERR_NOT_SUPPORTED) {
    Serial.println("[CAM-DIAG] Error 0x106 (ESP_ERR_NOT_SUPPORTED): Chip sensor terdeteksi di jalur I2C/SCCB, namun ID/PID-nya bukan OV2640 yang didukung atau pembacaan PID korup.");
    Serial.println("[CAM-DIAG] Periksa: (1) Posisi/kedalaman kabel fleksibel FPC 24-pin, (2) Apakah modul 'OV2640 V2' memakai chip non-OV2640 atau pinout FPC berbeda.");
  }

  return (err == ESP_OK);
}

// Menentukan URL endpoint tujuan (/api/detect) dari CLOUD_SERVER_URL atau host lokal
String getServerEndpointUrl() {
  String cloudUrl = String(CLOUD_SERVER_URL);
  cloudUrl.trim();
  if (cloudUrl.length() > 0) {
    return cloudUrl;
  }
  return "http://" + String(SERVER_HOST) + ":" + String(SERVER_PORT) + String(SERVER_ENDPOINT);
}

// Memverifikasi konektivitas & melakukan TLS handshake awal ke web server saat booting
void checkServerHealth() {
  String healthUrl = getServerEndpointUrl();
  healthUrl.replace("/api/detect", "/api/health");

  Serial.println("[HEALTH] Menguji & memanaskan koneksi TLS ke: " + healthUrl);

  globalHttp.setReuse(true);
  globalHttp.setTimeout(HTTP_TIMEOUT_MS);
  globalHttp.setUserAgent("ESP32-S3-CAM-SmartLamp/1.0");
  globalHttp.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

  if (healthUrl.startsWith("https://")) {
    globalSecureClient.setInsecure();
    globalSecureClient.setNoDelay(true);
    globalHttp.begin(globalSecureClient, healthUrl);
  } else {
    globalRegularClient.setNoDelay(true);
    globalHttp.begin(globalRegularClient, healthUrl);
  }

  int httpCode = globalHttp.GET();
  if (httpCode == HTTP_CODE_OK) {
    Serial.println("[HEALTH-OK] Web server terhubung: " + globalHttp.getString());
  } else if (httpCode > 0) {
    Serial.printf("[HEALTH-WARN] Server merespons kode %d: %s\n", httpCode, globalHttp.getString().c_str());
  } else {
    Serial.printf("[HEALTH-ERR] Gagal menghubungi web server: %s\n", globalHttp.errorToString(httpCode).c_str());
  }
  globalHttp.end();
}

// Mengirim raw bytes JPEG via HTTPS/HTTP POST dengan Keep-Alive Reuse + Auto-Retry
bool sendImageToServer(camera_fb_t *fb, String &responseBody) {
  String serverUrl = getServerEndpointUrl();
  bool isHttps = serverUrl.startsWith("https://");

  // Maksimal 2 percobaan:
  // Percobaan 1 memakai koneksi Keep-Alive yang ada (hemat ~1.5s TLS handshake).
  // Jika soket Keep-Alive lama sudah ditutup server, percobaan 2 membuka soket baru.
  for (int attempt = 1; attempt <= 2; attempt++) {
    bool wasConnected = isHttps ? globalSecureClient.connected() : globalRegularClient.connected();

    globalHttp.setReuse(true);
    globalHttp.setTimeout(HTTP_TIMEOUT_MS);
    globalHttp.setUserAgent("ESP32-S3-CAM-SmartLamp/1.0");
    globalHttp.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    if (isHttps) {
      globalSecureClient.setInsecure();
      globalSecureClient.setNoDelay(true);
      globalHttp.begin(globalSecureClient, serverUrl);
    } else {
      globalRegularClient.setNoDelay(true);
      globalHttp.begin(globalRegularClient, serverUrl);
    }

    globalHttp.addHeader("Content-Type", "image/jpeg");
    int httpCode = globalHttp.POST(fb->buf, fb->len);

    if (httpCode == HTTP_CODE_OK) {
      responseBody = globalHttp.getString();
      globalHttp.end();
      return true;
    } else if (httpCode > 0) {
      Serial.printf("[HTTP] Server merespons kode %d: %s\n", httpCode, globalHttp.getString().c_str());
      globalHttp.end();
      return false;
    } else {
      Serial.printf("[HTTP] Percobaan %d gagal (%s)", attempt, globalHttp.errorToString(httpCode).c_str());
      globalHttp.end();
      if (isHttps) {
        globalSecureClient.stop();
      } else {
        globalRegularClient.stop();
      }
      if (attempt == 1 && wasConnected) {
        Serial.println(" -> Soket lama ditutup server, membuka koneksi baru...");
      } else {
        Serial.println(".");
        return false;
      }
    }
  }

  return false;
}

// Parser JSON ringan tanpa ketergantungan library tambahan
bool parseLampAction(const String &jsonResponse) {
  String clean = jsonResponse;
  clean.toLowerCase();
  clean.replace(" ", "");
  clean.replace("\n", "");
  clean.replace("\r", "");
  clean.replace("\t", "");
  return (clean.indexOf("\"lamp_action\":\"on\"") != -1);
}
