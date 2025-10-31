#include "esp_camera.h"
#include "WiFi.h"
#include "FS.h"
#include "SD_MMC.h" // Используем SD_MMC для 1-линейного режима (часто используется в ESP32-CAM)
#define USE_SD_MMC
#include <ESP32FtpServer.h>
#include <WebServer.h>
#include "time.h"


// Настройки FTP
#define FTP_USER "esp32"
#define FTP_PASS "cam123"

FtpServer ftpSrv;

// Настройки Wi-Fi
const char* WIFI_SSID = "WIFI_SSID";
const char* WIFI_PASS = "WIFI_PASS";

// Настройки времени
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 5 * 3600;    // Например, Москва: UTC+3
const int daylightOffset_sec = 0;       // Без летнего времени (или 3600, если нужно)

// Пины камеры ESP32-CAM (AI-Thinker)
#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27
#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5
#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

WebServer server(80);

// Таймер для таймлапса
unsigned long lastCapture = 0;
const unsigned long captureInterval = 1800 * 1000; // 1800 секунд


// Инициализация камеры
void initCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sscb_sda = SIOD_GPIO_NUM;
  config.pin_sscb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  // Качество изображения
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size = FRAMESIZE_UXGA; // 1600x1200
    config.jpeg_quality = 10;
  } else {
    config.frame_size = FRAMESIZE_SVGA; // 800x600
    config.jpeg_quality = 12;
  }
  config.fb_count = 1; // ← Ключевое изменение!

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    Serial.printf("Ошибка инициализации камеры: 0x%x", err);
    return;
  }
}

// Найти следующий номер фото на основе существующих файлов
int findNextPhotoNumber() {
  int maxNum = 0;
  File root = SD_MMC.open("/");
  if (!root) return 0;

  File file = root.openNextFile();
  while (file) {
    String name = file.name();
    if (name.startsWith("/photo") && name.endsWith(".jpg")) {
      // Извлекаем номер: "/photo0067.jpg" → "0067" → 67
      String numStr = name.substring(6, name.length() - 4); // убираем "/photo" и ".jpg"
      if (numStr.length() <= 4) {
        int num = numStr.toInt();
        if (num > maxNum) maxNum = num;
      }
    }
    file = root.openNextFile();
  }
  root.close();
  return maxNum + 1;
}

// Вспомогательная функция: проверка окончания без учёта регистра
bool endsWithIgnoreCase(const String& str, const String& suffix) {
  if (str.length() < suffix.length()) return false;
  String end = str.substring(str.length() - suffix.length());
  end.toLowerCase();
  String suf = suffix;
  suf.toLowerCase();
  return end == suf;
}

// Генерация имени файла: photo0001.jpg
String genFileName() {
  time_t now = time(nullptr);
  struct tm timeinfo;
  localtime_r(&now, &timeinfo);

  // Формируем имя папки: /2025-10-30
  char dateStr[11];
  strftime(dateStr, sizeof(dateStr), "%Y-%m-%d", &timeinfo);
  String folder = "/" + String(dateStr);

  // Создаём папку, если её нет
  if (!SD_MMC.exists(folder.c_str())) {
    if (!SD_MMC.mkdir(folder.c_str())) {
      Serial.println("⚠️ Не удалось создать папку: " + folder);
    }
  }

  // Полное имя файла: photo_2025-10-30_221123.jpg
  char filename[64];
  strftime(filename, sizeof(filename), "/%Y-%m-%d/photo_%Y-%m-%d_%H%M%S.jpg", &timeinfo);

  return String(filename);
}

// Вспомогательная функция — получить сегодняшнюю дату
String getCurrentDateStr() {
  time_t now = time(nullptr);
  if (now < 1000000000) return "unknown";
  struct tm timeinfo;
  localtime_r(&now, &timeinfo);
  char buf[11];
  strftime(buf, sizeof(buf), "%Y-%m-%d", &timeinfo);
  return String(buf);
}

// Функция для получения списка фото за конкретную дату
String getPhotosForDate(const String& dateFolder) {
  String path = "/" + dateFolder;
  Serial.println("📂 Проверка каталога: " + path);

  if (!SD_MMC.exists(path.c_str())) {
    Serial.println("❌ Каталог НЕ существует");
    return "<p>Папка не найдена</p>";
  }

  File dir = SD_MMC.open(path.c_str());
  if (!dir) {
    Serial.println("❌ Не удалось открыть объект");
    return "<p>Ошибка открытия</p>";
  }

  if (!dir.isDirectory()) {
    Serial.println("❌ Это НЕ каталог! (возможно, файл)");
    dir.close();
    return "<p>Объект не является папкой</p>";
  }

  Serial.println("✅ Каталог открыт. Перечисление файлов:");

  std::vector<String> files;
  File file = dir.openNextFile();
  int total = 0;
  while (file) {
    total++;
    String name = file.name();
    Serial.println("📄 Найден: [" + name + "]");

    if (endsWithIgnoreCase(name, ".jpg")) {
      files.push_back(name); // ← ИСПРАВЛЕНО: не нужно искать слэш!
    }
    file = dir.openNextFile();
  }
  dir.close();

  Serial.println("📈 Всего файлов в цикле: " + String(total));
  Serial.println("📸 Подошло JPG: " + String(files.size()));

  // Сортируем по убыванию (самые свежие — первые)
  std::sort(files.begin(), files.end(), std::greater<String>());

  String html = "<h2>Фото за " + dateFolder + " (" + String(files.size()) + ")</h2><ul>";
  for (const auto& fname : files) {
    String fullFilePath = dateFolder + "/" + fname; // "2025-10-30/photo_2025-10-30_143022.jpg"
    html += "<li>";
    html += "<a href='/view?file=" + fullFilePath + "'>" + fname + "</a> ";
    html += "<a href='/download?file=" + fullFilePath + "'><button>Скачать</button></a> ";
    html += "<a href='/delete?file=" + fullFilePath + "' onclick='return confirm(\"Удалить?\")'><button>Удалить</button></a>";
    html += "</li>";
  }
  html += "</ul>";
  return html;
}

// Сделать фото и сохранить на SD
bool takePhoto() {
  time_t now = time(nullptr);
  if (now < 1000000000) {
    Serial.println("❌ Время не синхронизировано");
    return false;
  }

  // Отбрасываем текущий кадр (он "старый")
  camera_fb_t * fb = esp_camera_fb_get();
  if (fb) {
    esp_camera_fb_return(fb);
  }

  // Даём камере время обновиться (опционально)
  delay(100); // 100 мс — достаточно для 10–15 FPS

  // Получаем "свежий" кадр
  fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("Ошибка получения кадра");
    return false;
  }

  String path = genFileName();
  //Serial.println("put sohranenia " + path); // ← ДОБАВЬТЕ ЭТУ СТРОКУ

  File file = SD_MMC.open(path.c_str(), FILE_WRITE);
  if (!file) {
    esp_camera_fb_return(fb);
    Serial.println("Ошибка открытия файла");
    return false;
  }

  file.write(fb->buf, fb->len);
  file.close();
  esp_camera_fb_return(fb);
  Serial.println("Фото сохранено: " + path);
  return true;
}

// Получить список файлов на SD
#include <vector>
#include <algorithm>

String getPhotoList() {
  std::vector<String> photoFiles;
  File root = SD_MMC.open("/");
  if (!root) {
    return "<li>Ошибка открытия корня SD</li>";
  }

  File file = root.openNextFile();
  while (file) {
    String fileName = file.name();
    if (fileName.startsWith("/")) {
      fileName = fileName.substring(1);
    }
    if (fileName.endsWith(".jpg") && fileName.startsWith("photo_")) {
      photoFiles.push_back(fileName);
    }
    file = root.openNextFile();
  }
  root.close();

  // Сортируем по убыванию: самые свежие — первые
  std::sort(photoFiles.begin(), photoFiles.end(), std::greater<String>());

  String html = "<h2>Фотографии (" + String(photoFiles.size()) + ")</h2><ul>";
  for (const auto& fileName : photoFiles) {
    html += "<li>";
    html += "<a href='/view?file=" + fileName + "'>" + fileName + "</a> ";
    html += "<a href='/download?file=" + fileName + "'><button>Скачать</button></a> ";
    html += "<a href='/delete?file=" + fileName + "' onclick='return confirm(\"Удалить?\")'><button>Удалить</button></a>";
    html += "</li>";
  }
  html += "</ul>";
  return html;
}

// Страница /archive — список папок-дат
void handleArchive() {
  File root = SD_MMC.open("/");
  if (!root) {
    server.send(500, "text/html; charset=utf-8", "<h2>Ошибка открытия SD</h2>");
    return;
  }

  std::vector<String> dateFolders;
  File entry = root.openNextFile();
  while (entry) {
    if (entry.isDirectory()) {
      String name = entry.name();
      if (name.startsWith("/")) name = name.substring(1);
      // Проверяем формат: YYYY-MM-DD
      if (name.length() == 10 && 
          name[4] == '-' && name[7] == '-' &&
          isdigit(name[0]) && isdigit(name[1]) && isdigit(name[2]) && isdigit(name[3]) &&
          isdigit(name[5]) && isdigit(name[6]) &&
          isdigit(name[8]) && isdigit(name[9])) {
        dateFolders.push_back(name);
      }
    }
    entry = root.openNextFile();
  }
  root.close();

  // Сортируем по убыванию: свежие даты — сверху
  std::sort(dateFolders.begin(), dateFolders.end(), std::greater<String>());

  String html = "<html><head><meta charset='utf-8'><title>Архив</title></head><body>";
  html += "<h1>Архив по датам</h1>";
  html += "<p><a href='/'>← На главную</a></p>";
  html += "<ul>";
  for (const auto& date : dateFolders) {
    html += "<li><a href='/day?date=" + date + "'>" + date + "</a></li>";
  }
  html += "</ul>";
  html += "</body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

// Обработчик /day
void handleDay() {
  String date = server.arg("date");
  if (date == "") {
    server.send(400, "text/plain; charset=utf-8", "Не указана дата");
    return;
  }

  // Простая проверка формата (можно усилить)
  if (date.length() != 10 || date[4] != '-' || date[7] != '-') {
    server.send(400, "text/plain; charset=utf-8", "Неверный формат даты");
    return;
  }

  String html = "<html><head><meta charset='utf-8'><title>" + date + "</title></head><body>";
  html += "<h1>Фото за " + date + "</h1>";
  html += "<p><a href='/archive'>← К архиву</a> | <a href='/'>На главную</a></p>";
  html += getPhotosForDate(date);
  html += "</body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

// Обработчики веб-сервера
void handleRoot() {
  String today = getCurrentDateStr();
  String html = "<head><meta charset='utf-8'><meta name='viewport' content='width=device-width, initial-scale=1.0'><title>ESP32-CAM</title>";
  html += "<style>body { font-family: Arial, sans-serif; padding: 10px; }";
  html += "button { font-size: 14px; padding: 8px; margin: 5px; }";
  html += "ul { padding-left: 10px; }</style></head><body>";
  html += "<h1>ESP32-CAM Таймлапс</h1>";
  html += "<p><a href='/capture'><button>Сделать фото</button></a></p>";

  html += getPhotosForDate(today);

  html += "<p><a href='/archive'>📁 Архив по датам</a></p>";
  html += "</body></html>";
  server.send(200, "text/html; charset=utf-8", html);
}

void handleCapture() {
  if (takePhoto()) {
    server.send(200, "text/plain", "Photo taken!");
  } else {
    server.send(500, "text/plain", "Error");
  }
}

void handleView() {
  String filename = server.arg("file");
  if (filename == "" || !filename.endsWith(".jpg")) {
    server.send(400, "text/plain", "Invalid file name");
    return;
  }

  String path = "/" + filename;
  if (!SD_MMC.exists(path.c_str())) {
    server.send(404, "text/plain", "File not found");
    return;
  }

  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file) {
    server.send(500, "text/plain", "File opening error");
    return;
  }

  server.streamFile(file, "image/jpeg");
  file.close();
}

void handleDownload() {
  String filename = server.arg("file");
  if (filename == "" || !filename.endsWith(".jpg")) {
    server.send(400, "text/plain; charset=utf-8", "Неверное имя файла");
    return;
  }

  String path = "/" + filename;
  if (!SD_MMC.exists(path.c_str())) {
    server.send(404, "text/plain; charset=utf-8", "Файл не найден");
    return;
  }

  File file = SD_MMC.open(path.c_str(), FILE_READ);
  if (!file) {
    server.send(500, "text/plain; charset=utf-8", "Ошибка открытия файла");
    return;
  }

  // Формируем HTTP-ответ вручную
  String response = "HTTP/1.1 200 OK\r\n";
  response += "Content-Type: image/jpeg\r\n";
  response += "Content-Length: " + String(file.size()) + "\r\n";
  response += "Content-Disposition: attachment; filename=\"" + filename + "\"\r\n";
  response += "Connection: close\r\n";
  response += "\r\n";

  // Отправляем заголовки
  server.client().write(response.c_str(), response.length());

  // Отправляем файл
  uint8_t buffer[1024];
  size_t bytesRead;
  while (file.available()) {
    size_t toRead = std::min((size_t)file.available(), sizeof(buffer));
    bytesRead = file.read(buffer, toRead);
    server.client().write(buffer, bytesRead);
  }

  file.close();
  // Соединение закроется автоматически
}

void handleDelete() {
  String filename = server.arg("file");
  if (filename == "" || !filename.endsWith(".jpg")) {
    server.send(400, "text/plain", "Invalid file name");
    return;
  }

  String path = "/" + filename;
  if (SD_MMC.exists(path.c_str())) {
    SD_MMC.remove(path.c_str());
    server.send(200, "text/plain", "File deleted");
  } else {
    server.send(404, "text/plain", "File not found");
  }
}

void flipCamera(bool vertical, bool horizontal) {
  // Получаем указатель на сенсор
  sensor_t * s = esp_camera_sensor_get();
  if (s == NULL) return;

  // Включаем/выключаем отражение
  if (vertical) {
    s->set_vflip(s, 1);   // переворот сверху вниз
  } else {
    s->set_vflip(s, 0);
  }

  if (horizontal) {
    s->set_hmirror(s, 1); // зеркальное отражение (влево-вправо)
  } else {
    s->set_hmirror(s, 0);
  }
}

void setup() {
  Serial.begin(115200);
  Serial.println("Старт...");

  // Инициализация SD-карты
  if (!SD_MMC.begin()) {
    Serial.println("Ошибка инициализации SD");
    return;
  }

  // Инициализация камеры
  initCamera();

  // Переворачиваем изображение сверху вниз
  flipCamera(true, false); // (вертикально, горизонтально)

  // Подключение к Wi-Fi
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nWi-Fi подключён");
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());

    // Настройка NTP
  configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  Serial.println("Ожидание синхронизации времени...");
  time_t now = time(nullptr);
  while (now < 1000000000) { // ждём, пока время не станет валидным
    delay(500);
    Serial.print(".");
    now = time(nullptr);
  }
  struct tm timeinfo;
  localtime_r(&now, &timeinfo);
  Serial.println("");
  Serial.print("Текущее время: ");
  Serial.println(asctime(&timeinfo));

  // >>> ДОБАВЬТЕ ЭТО ПРЯМО ПЕРЕД server.begin(); <<<
  // ЗАПУСК FTP — только логин и пароль!
  ftpSrv.begin(FTP_USER, FTP_PASS); // ← БЕЗ SD_MMC!
  Serial.println("FTP сервер запущен: ftp://" + WiFi.localIP().toString());


  // Настройка веб-сервера
  server.on("/", HTTP_GET, handleRoot);
  server.on("/capture", HTTP_GET, handleCapture);
  server.on("/view", HTTP_GET, handleView);
  server.on("/download", HTTP_GET, handleDownload);
  server.on("/delete", HTTP_GET, handleDelete);
  server.on("/archive", HTTP_GET, handleArchive);
  server.on("/day", HTTP_GET, handleDay); // ← добавьте эту строку
  server.begin();
}

void loop() {
  // >>> Обязательно: обработка FTP <<<
  ftpSrv.handleFTP();

  server.handleClient();

  // Таймлапс: фото каждые 10 секунд
  if (millis() - lastCapture > captureInterval) {
    takePhoto();
    lastCapture = millis();
  }
}
