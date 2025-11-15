#define BOTON 35   // conectado a GND cuando se presiona (botón principal, activo LOW)
#define MANUAL_PIN 33 // pulsador manual (cuando se presione, actúa como API estado=1)
#define RELE 26    // controla el motor (activo en HIGH)
#define TRIG_PIN 5
#define ECHO_PIN 18

#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>

// ---------------------------
// 🔗 CONFIGURACIÓN
// ---------------------------
const char* ssid = "JadeMajesty";
const char* password = "lollol890";
const char* apiUrl = "https://laika.jademajesty.com/api/estado-dispensador?codigo=12345";
const char* medicionUrl = "https://laika.jademajesty.com/api/mediciones";
const char* calibrarUrl = "https://laika.jademajesty.com/api/calibrar?codigo=12345";

// ---------------------------
// ⏱️ VARIABLES DE CONTROL (compartidas entre núcleos)
// ---------------------------
volatile bool en_ciclo = false;      // volatile porque lo usan CORE0 y CORE1
int estadoBoton = HIGH;
int anteriorBoton = HIGH;
int estadoManual = HIGH;
int anteriorManual = HIGH;

// ---------------------------
// ⚙️ SERIAL Arduino
// ---------------------------
#define RXD2 16
#define TXD2 17

volatile float latestPesoValue = 0.0;       // valor en float (evita compartir String entre núcleos)
volatile unsigned long latestPesoTime = 0;
const unsigned long PESO_FRESH_MS = 3000;

// ---------------------------
// ⏱️ Interválo API
// ---------------------------
unsigned long ultimoCheck = 0;
const unsigned long intervalo = 10000;

// ---------------------------
// 🔧 FREE RTOS TASK HANDLE
// ---------------------------
TaskHandle_t TaskAPI;

// ---------------------------
// 🔧 SETUP
// ---------------------------
void setup() {
  Serial.begin(115200);
  Serial2.begin(9600, SERIAL_8N1, RXD2, TXD2);
  Serial2.setTimeout(50);

  // Usamos INPUT_PULLUP asumiendo que conectas el botón a GND al presionar
  pinMode(BOTON, INPUT_PULLUP);
  pinMode(MANUAL_PIN, INPUT_PULLUP);

  pinMode(RELE, OUTPUT);
  digitalWrite(RELE, LOW);

  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);

  Serial.print("Conectando a WiFi");
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println(" ✔ Conectado a WiFi");


    //---------------------------------------------
  // 🔵 OTA CONFIGURACIÓN
  //---------------------------------------------
  ArduinoOTA.setHostname("ESP32-DISPENSADOR");

  ArduinoOTA.onStart([]() {
    Serial.println("🔵 OTA: Inicio de actualización");
  });
  ArduinoOTA.onEnd([]() {
    Serial.println("🔵 OTA: Actualización completa");
  });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("🔴 OTA Error[%u]\n", error);
  });

  ArduinoOTA.begin();   // <<---- LISTO PARA ACTUALIZAR POR WIFI
  Serial.println("✔ OTA listo para recibir actualizaciones");

  // Crear tarea API en CORE 0 (para no bloquear el control del dispensador en CORE 1)
  xTaskCreatePinnedToCore(
      taskApi,       // función
      "TaskAPI",     // nombre
      10000,         // stack
      NULL,          // parámetro
      1,             // prioridad
      &TaskAPI,      // handle
      0              // CORE 0
  );

  Serial.println("✔ Tarea API creada en CORE 0");
}

// ---------------------------
// 🔄 LOOP PRINCIPAL (CORE 1)
// ---------------------------
void loop() {
  procesarSerialArduino();

  // Lectura botones (ambos activos LOW)
  estadoBoton = digitalRead(BOTON);
  estadoManual = digitalRead(MANUAL_PIN);

  // --- Mecanismo: botón manual D33 (flanco de bajada) → actúa como API estado=1 ---
  if (anteriorManual == HIGH && estadoManual == LOW) {
    // flanco descendente detectado: iniciar dispensado si no está en ciclo
    Serial.println("🔘 Manual (D33) presionado → emulando API estado=1");
    if (!en_ciclo) {
      digitalWrite(RELE, HIGH);
      en_ciclo = true;
      Serial.println("➡ Dispensador activado por MANUAL (D33)");
    } else {
      Serial.println("➡ Ya en ciclo, ignorando manual");
    }
  }

  // --- Control con BOTON (D35) como antes: mantener relé mientras se presiona ---
  if (estadoBoton == LOW) {
    digitalWrite(RELE, HIGH);
  } else if (!en_ciclo) {
    digitalWrite(RELE, LOW);
  }

  // Si estamos en ciclo iniciado por API o manual, detectar fin con BOTON (flanco subida)
  if (en_ciclo) {
    if (anteriorBoton == LOW && estadoBoton == HIGH) {
      Serial.println("Ciclo completado, apagando motor");
      digitalWrite(RELE, LOW);
      en_ciclo = false;
    }
  }

  anteriorBoton = estadoBoton;
  anteriorManual = estadoManual;

  // pequeña espera cooperativa
  delay(10);

  ArduinoOTA.handle();
}

// =======================================================
// 🧵 TAREA PARA EL CORE 0 (HTTP / API)
// =======================================================
void taskApi(void * parameter) {
  for (;;) {
    unsigned long ahora = millis();

    if (ahora - ultimoCheck >= intervalo) {
      ultimoCheck = ahora;
      consultarAPI();
      enviarMedicion();
      consultarCalibracion();
    }

    vTaskDelay(200 / portTICK_PERIOD_MS);
  }
}

// =======================================================
// 🌐 Consultar API dispensador
// =======================================================
void consultarAPI() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  http.begin(apiUrl);
  int httpResponseCode = http.GET();

  if (httpResponseCode == 200) {
    String payload = http.getString();
    Serial.println("API: " + payload);

    DynamicJsonDocument doc(256);
    DeserializationError err = deserializeJson(doc, payload);
    if (!err) {
      int estado = doc["estado"];
      if (estado == 1 && !en_ciclo) {
        Serial.println("🚀 API activó ciclo");
        digitalWrite(RELE, HIGH);
        en_ciclo = true;
      }
    } else {
      Serial.println("❌ Error parseando JSON API");
    }
  } else {
    Serial.print("Error HTTP consultarAPI: ");
    Serial.println(httpResponseCode);
  }
  http.end();
}

// =======================================================
// 🔁 Procesar Serial Arduino (CORE 1)
// =======================================================
void procesarSerialArduino() {
  while (Serial2.available()) {
    String linea = Serial2.readStringUntil('\n');
    linea.trim();
    if (linea.length() == 0) continue;

    // Ejemplo que envía el Arduino: "Peso: 1 kg"
    if (linea.startsWith("Peso:")) {
      int idx = linea.indexOf("kg");
      if (idx > 0) {
        String valor = linea.substring(6, idx);
        valor.trim();
        float peso = valor.toFloat();

        // actualizar variables compartidas (primitivas, seguras para compartir)
        latestPesoValue = peso;
        latestPesoTime = millis();
        Serial.print("📦 Nuevo peso (float): ");
        Serial.println(peso);
      }
    }
  }
}

// =======================================================
// 📤 Enviar medición (CORE 0)
// =======================================================
void enviarMedicion() {
  if (WiFi.status() != WL_CONNECTED) return;

  int nivelComida = leerSensorUltrasonico();

  float peso = 0;
  // lectura "fresca" si no ha pasado PESO_FRESH_MS
  if (millis() - latestPesoTime <= PESO_FRESH_MS) {
    peso = latestPesoValue;
  } else {
    // si quieres, podrías no enviar el campo; aquí enviamos 0 si no hay lectura fresca
    peso = 0.0;
  }

  StaticJsonDocument<200> json;
  json["codigo"] = "12345";
  json["nivel_comida"] = nivelComida;
  json["peso_comida"] = peso;

  String body;
  serializeJson(json, body);

  HTTPClient http;
  http.begin(medicionUrl);
  http.addHeader("Content-Type", "application/json");
  int res = http.POST(body);
  if (res > 0) {
    Serial.print("POST medicion HTTP code: ");
    Serial.println(res);
  } else {
    Serial.print("Error POST medicion: ");
    Serial.println(res);
  }
  http.end();
}

// =======================================================
// 🧭 Calibración (CORE 0)
// =======================================================
void consultarCalibracion() {
  if (WiFi.status() != WL_CONNECTED) return;

  HTTPClient http;
  http.begin(calibrarUrl);
  int code = http.GET();

  if (code == 200) {
    String payload = http.getString();
    DynamicJsonDocument doc(256);
    DeserializationError err = deserializeJson(doc, payload);
    if (!err) {
      if (doc["tare"] == true) {
        Serial.println("Tara solicitada → Arduino");
        Serial2.println("t");
      }
    } else {
      Serial.println("❌ Error parseando JSON calibrar");
    }
  } else {
    Serial.print("Error HTTP calibrar: ");
    Serial.println(code);
  }
  http.end();
}

// =======================================================
// 📏 Sensor ultrasónico
// =======================================================
int leerSensorUltrasonico() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);

  long duracion = pulseIn(ECHO_PIN, HIGH, 30000);
  float distancia = duracion * 0.034 / 2;

  int nivel = map(distancia, 2, 10.28, 100, 0);
  return constrain(nivel, 0, 100);
}
