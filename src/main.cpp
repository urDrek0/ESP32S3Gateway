#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <UniversalTelegramBot.h>
#include <ArduinoJson.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <time.h> 

// Wifi network station credentials
const char* ssid = "Lantai 2.2";
const char* password = "jammalam";

// Telegram Bot Token
#define BOT_TOKEN "7910361449:AAFMjzZxkDQAg1y6oeIJ0gVapBXbd2e11DU"

// ID Telegram Kamu
String targetChatId = "5655210712"; 

// --- Device Storage ---
struct Device {
  String mac;
  String ip;
};

const int MAX_DEVICES = 10;
Device registeredDevices[MAX_DEVICES];
int deviceCount = 0;

// Indikator lampu merah agar bot tidak tabrakan
bool isBotBusy = false;

// Client untuk chat biasa
WiFiClientSecure client;
UniversalTelegramBot bot(BOT_TOKEN, client);
WebServer server(80);

// --- Photo Upload State ---
uint8_t *photo_buffer = nullptr;
size_t photo_len = 0;

int botRequestDelay = 1000;
String last_chat_id = ""; 

void handleRegister() {
  String jsonBody = "";
  if (server.hasArg("plain")) {
    jsonBody = server.arg("plain");
  } else if (server.args() > 0) {
    jsonBody = server.arg(0);
  }

  Serial.println("Request Register Masuk: " + jsonBody);

  if (jsonBody == "") {
    server.send(400, "text/plain", "Body Empty");
    return;
  }

  DynamicJsonDocument doc(512);
  DeserializationError error = deserializeJson(doc, jsonBody);

  String ip = doc["ip"].as<String>();
  String mac = doc["mac"].as<String>();
  mac.toUpperCase();

  for (int i = 0; i < deviceCount; i++) {
    if (registeredDevices[i].mac.equals(mac)) {
      registeredDevices[i].ip = ip;
      server.send(200, "text/plain", "Updated");
      return;
    }
  }

  if (deviceCount < MAX_DEVICES) {
    registeredDevices[deviceCount].mac = mac;
    registeredDevices[deviceCount].ip = ip;
    deviceCount++;
    Serial.printf("Kamera Terdeteksi: %s\n", mac.c_str());
    server.send(201, "text/plain", "Registered");
  } else {
    server.send(507, "text/plain", "Memory Full");
  }
}

void handleUploadImage() {
  if (photo_buffer != nullptr) {
    server.send(429, "text/plain", "Busy");
    return;
  }

  if (server.method() != HTTP_POST) {
    server.send(405, "text/plain", "Method Not Allowed");
    return;
  }

  String motionHeader = server.header("X-Motion-Detected");
  bool isMotion = (motionHeader == "true");

  String plainBody = server.arg("plain"); 
  if (plainBody.length() == 0) {
    Serial.println("Gagal! Body kosong.");
    server.send(400, "text/plain", "Empty Body");
    return;
  }

  photo_len = plainBody.length() / 2;
  Serial.printf("Menerima teks HEX (%d chars). Decode ke %d bytes...\n", plainBody.length(), photo_len);

  photo_buffer = new (std::nothrow) uint8_t[photo_len]; 
  if (!photo_buffer) {
    Serial.println("Gagal alokasi RAM internal!");
    server.send(500, "text/plain", "Out of memory");
    return;
  }

  // Decode HEX kembali menjadi gambar Binary
  const char* hexStr = plainBody.c_str();
  for(int i = 0; i < photo_len; i++) {
    char byteStr[3] = {hexStr[i*2], hexStr[i*2+1], '\0'};
    photo_buffer[i] = (uint8_t) strtol(byteStr, NULL, 16);
  }

  Serial.println("Gambar utuh berhasil di-decode! Proses kirim ke Telegram...");
  
  // Hapus teks hex agar RAM lega untuk SSL
  plainBody = ""; 

  String currentChatId = isMotion ? targetChatId : last_chat_id;
  if (currentChatId == "") currentChatId = targetChatId;

  String caption = isMotion ? "🚨 Gerakan Terdeteksi!" : "📸 Ambil Foto Manual";

  // Kunci bot agar tidak mengecek chat
  isBotBusy = true; 

  // =================================================================
  // JURUS PAMUNGKAS: BYPASS LIBRARY TELEGRAM, KIRIM PAKAI HTTP MURNI!
  // =================================================================
  
  // 1. Buat jalur SSL BARU khusus untuk foto
  WiFiClientSecure photoClient;
  photoClient.setInsecure();

  // 2. Rakit format bungkusan (Multipart Form Data)
  String boundary = "----Esp32BoundaryPalingSakti";
  String bodyHead = "--" + boundary + "\r\n";
  bodyHead += "Content-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + currentChatId + "\r\n";
  bodyHead += "--" + boundary + "\r\n";
  bodyHead += "Content-Disposition: form-data; name=\"caption\"\r\n\r\n" + caption + "\r\n";
  bodyHead += "--" + boundary + "\r\n";
  bodyHead += "Content-Disposition: form-data; name=\"photo\"; filename=\"image.jpg\"\r\n";
  bodyHead += "Content-Type: image/jpeg\r\n\r\n";

  String bodyTail = "\r\n--" + boundary + "--\r\n";

  // 3. Hitung total ukuran peluru = Kepala + Gambar Biner + Ekor
  size_t totalLen = bodyHead.length() + photo_len + bodyTail.length();

  // 4. Siapkan satu kontainer RAM besar untuk menyatukan semuanya
  uint8_t *final_payload = new (std::nothrow) uint8_t[totalLen];
  if (!final_payload) {
    Serial.println("Gagal alokasi RAM untuk payload final!");
    server.send(500, "text/plain", "Out of memory");
    delete[] photo_buffer;
    photo_buffer = nullptr;
    isBotBusy = false;
    return;
  }

  // 5. Masukkan semuanya ke dalam kontainer
  size_t offset = 0;
  memcpy(final_payload + offset, bodyHead.c_str(), bodyHead.length());
  offset += bodyHead.length();
  
  memcpy(final_payload + offset, photo_buffer, photo_len);
  offset += photo_len;
  
  memcpy(final_payload + offset, bodyTail.c_str(), bodyTail.length());

  // 6. KIRIM MENGGUNAKAN HTTPCLIENT BAWAAN ESP32
  HTTPClient https;
  https.begin(photoClient, "https://api.telegram.org/bot" + String(BOT_TOKEN) + "/sendPhoto");
  https.addHeader("Content-Type", "multipart/form-data; boundary=" + boundary);
  
  Serial.printf("Mengirim paket raksasa ke Telegram (%d bytes)...\n", totalLen);
  int httpCode = https.POST(final_payload, totalLen); // TEMBAK!

  // 7. Evaluasi Hasil
  if (httpCode == 200) {
    Serial.println("✅ BERHASIL KIRIM KE TELEGRAM!");
    server.send(200, "text/plain", "OK");
  } else {
    Serial.printf("❌ Gagal total. HTTP Code: %d\n", httpCode);
    String response = https.getString();
    Serial.println("Alasan dari Telegram: " + response);
    server.send(500, "text/plain", "Failed to send");
  }

  // 8. Bersih-bersih RAM agar tidak bocor
  https.end();
  photoClient.stop();
  delete[] final_payload;
  delete[] photo_buffer;
  photo_buffer = nullptr;
  isBotBusy = false; // Buka kembali kunci bot
}

void handleNewMessages(int numNewMessages) {
  for (int i=0; i<numNewMessages; i++) {
    String chat_id = String(bot.messages[i].chat_id);
    String text = bot.messages[i].text;

    if (bot.messages[i].type == "callback_query") {
      last_chat_id = chat_id; 
      String query_data = bot.messages[i].text;

      if (query_data.startsWith("capture_")) {
        String mac = query_data.substring(8);
        for (int j = 0; j < deviceCount; j++) {
          if (registeredDevices[j].mac.equals(mac)) {
            HTTPClient http;
            http.begin("http://" + registeredDevices[j].ip + "/trigger");
            http.GET();
            http.end();
            bot.sendMessage(chat_id, "Meminta foto dari " + mac, "");
            break;
          }
        }
      }
      bot.answerCallbackQuery(bot.messages[i].query_id, "OK");
      continue;
    }

    if (text == "/start") {
      Serial.println("User baru: " + chat_id);
      last_chat_id = chat_id;
      bot.sendMessage(chat_id, "Welcome to the ESP32-CAM Gateway Bot!\n\n Available commands:\n /devices - List Kamera dan Ambil Foto\n /setThisUserId - Set this chat for notifications\n", "");
    } else if (text == "/devices") {
      if (deviceCount == 0) {
        bot.sendMessage(chat_id, "Belum ada kamera terdaftar.", "");
      } else {
        for (int j = 0; j < deviceCount; j++) {
          String keyboardJson = "[[{ \"text\": \"Ambil Foto\", \"callback_data\": \"capture_" + registeredDevices[j].mac + "\" }]]";
          bot.sendMessageWithInlineKeyboard(chat_id, "Kamera: " + registeredDevices[j].mac, "", keyboardJson);
        }
      }
    }
  }
}

void setup() {
  Serial.begin(115200);
  WiFi.setSleep(false); // Memaksa WiFi tetap terjaga 100%
  WiFi.setAutoReconnect(true); // Biar dia usaha sendiri kalau putus
  WiFi.persistent(true);
  // --- KONFIGURASI IP TETAP (STATIC) ---
  IPAddress local_IP(192, 168, 1, 107);
  IPAddress gateway(192, 168, 1, 1);
  IPAddress subnet(255, 255, 255, 0);
  IPAddress primaryDNS(8, 8, 8, 8); 

  if (!WiFi.config(local_IP, gateway, subnet, primaryDNS)) {
    Serial.println("Gagal set Static IP");
  }
  // -------------------------------------

  client.setInsecure();
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) { delay(500); Serial.print("."); }
  
  // WAJIB: S3 butuh ini biar nggak gampang 'refused' saat standby
  WiFi.setSleep(false); 

  Serial.println("\nWiFi OK. IP Gateway: 192.168.1.107");

  // Sinkronisasi Waktu (NTP) dengan penahanan loop
  Serial.print("Menunggu sinkronisasi waktu NTP");
  configTime(7 * 3600, 0, "pool.ntp.org");
  time_t now = time(nullptr);
  while (now < 24 * 3600) {
    delay(500);
    Serial.print(".");
    now = time(nullptr);
  }
  Serial.println(" OK! Waktu berhasil disinkronisasi.");

  if (MDNS.begin("esp32gate")) { Serial.println("mDNS started"); }
  
  server.onNotFound([]() {
    String message = "Ada request nyasar!\n";
    message += "URI: " + server.uri() + "\n";
    message += "Method: " + String((server.method() == HTTP_GET) ? "GET" : "POST") + "\n";
    Serial.println(message);
    server.send(404, "text/plain", message);
  });

  const char * headerkeys[] = {"X-Motion-Detected", "Content-Length"} ;
  size_t headerkeyssize = sizeof(headerkeys)/sizeof(char*);
  server.collectHeaders(headerkeys, headerkeyssize);

  server.on("/register", HTTP_POST, handleRegister);
  server.on("/upload-image", HTTP_POST, handleUploadImage);
  server.begin();
}

unsigned long lastBotCheck = 0;

void loop() {
  server.handleClient();

  if (!isBotBusy && millis() - lastBotCheck > botRequestDelay) {
    int numNewMessages = bot.getUpdates(bot.last_message_received + 1);
    while(numNewMessages) {
      handleNewMessages(numNewMessages);
      numNewMessages = bot.getUpdates(bot.last_message_received + 1);
    }
    lastBotCheck = millis();
  }
}