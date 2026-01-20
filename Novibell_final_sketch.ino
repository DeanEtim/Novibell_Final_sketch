#include <Arduino.h>
#include <driver/i2s.h>
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <WiFiProv.h>
#include <ArduinoJson.h>
#include "MyWebPage.h"  // Test web page for streaming

// I2S configuration
#define I2S_SCK_PIN 13
#define I2S_WS_PIN 14
#define I2S_SD_PIN 15
#define I2S_LR_IO 26
#define I2S_PORT I2S_NUM_0
#define SAMPLE_RATE 16000
#define BUFFER_SIZE 1024  // Buffer size for audio samples

// Pin definitions
const int buttonPin = 4;
const int led_indicator = 5;
const int resetPin = 19;

// WiFi and system state variables
bool isI2SInitialized = false;
bool isServerInitialized = false;
unsigned long previousMillis = 0;
bool ledState = LOW;

// Web server on port 80
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

// Buffer for audio samples
int32_t samples[BUFFER_SIZE];

// Variables for WebSocket control
unsigned long lastWsSendTime = 0;
const int wsMinSendInterval = 5;  // Send every 10ms
bool wsClientConnected = false;
bool audioStreamingActive = false;

//pushbutton parameters
unsigned long DEBOUNCE_DELAY = 50;            // milliseconds
volatile bool buttonState = HIGH;             // Current buttonstate
volatile bool lastButtonState = HIGH;         // Previous buttonstate
volatile unsigned long lastDebounceTime = 0;  // Last time buttonstate changed

// WiFi Provisioning
const char *service_name = "PROV_NoviBell";
const char *pop = "abcd1234";  // Proof of Possession
char ssid[32] = "";
char password[64] = "";

// Function prototypes
void setupI2S();
void setupWebServer();
void onWebSocketEvent(AsyncWebSocket *server, AsyncWebSocketClient *client, AwsEventType type, void *arg, uint8_t *data, size_t len);
void handleWiFiEvent(WiFiEvent_t event);
void blinkLED();
void startWiFiProvisioning();

void setup() {
  // Initialize serial
  Serial.begin(115200);

  // Initialize GPIO pins
  pinMode(I2S_SCK_PIN, OUTPUT);
  pinMode(I2S_WS_PIN, OUTPUT);
  pinMode(I2S_SD_PIN, INPUT);
  pinMode(I2S_LR_IO, OUTPUT);
  pinMode(led_indicator, OUTPUT);
  pinMode(resetPin, INPUT_PULLUP);
  pinMode(buttonPin, INPUT_PULLUP);

  digitalWrite(I2S_LR_IO, LOW);
  digitalWrite(led_indicator, LOW);

  // Check WiFi credentials
  WiFi.onEvent(SysProvEvent);

  if (WiFi.SSID().length() > 0) {
    WiFi.begin();
  } else {
    Serial.println("Start Provisioning");
    startWiFiProvisioning();
  }
}

void loop() {
  // Handle LED indicator
  blinkLED();

  if (WiFi.status() == WL_CONNECTED) {
    // Only process audio if WiFi is connected and streaming is active
    if (audioStreamingActive && wsClientConnected) {
      size_t bytes_read = 0;

      // Read from I2S
      esp_err_t result = i2s_read(I2S_PORT, &samples, sizeof(samples), &bytes_read, portMAX_DELAY);

      if (result == ESP_OK && bytes_read > 0) {
        // Number of samples read
        size_t num_samples = bytes_read / sizeof(int32_t);

        // Send data to WebSocket clients at controlled intervals
        unsigned long currentTime = millis();
        if (currentTime - lastWsSendTime >= wsMinSendInterval) {
          // Create a JSON array of samples
          DynamicJsonDocument jsonDoc(2048);
          JsonArray array = jsonDoc.to<JsonArray>();

          // Add a subset of samples to prevent overwhelming the websocket
          for (int i = 0; i < num_samples; i += 1) {
            array.add(samples[i] >> 16);  // Convert 32-bit to 16-bit
          }

          String jsonString;
          serializeJson(jsonDoc, jsonString);
          ws.textAll(jsonString);  // Send to all connected clients
          lastWsSendTime = currentTime;
        }
      } else if (result != ESP_OK) {
        Serial.printf("I2S read error: %d\n", result);
        delay(1000);
      }
    }  // end if
    checkButton();
  }  // end if wifi.status() is WL_CONNECTED

  // Factory reset
  if (digitalRead(resetPin) == LOW) {
    delay(3000);  // Wait to confirm long press
    if (digitalRead(resetPin) == LOW) {
      Serial.println("Factory reset");
      wifi_prov_mgr_reset_provisioning();
      ESP.restart();
    }
  }
  delay(2);  // Short delay to prevent CPU hogging
}  // end mainloop

void startWiFiProvisioning() {
  // Start provisioning with BLE transport
  WiFiProv.beginProvision(WIFI_PROV_SCHEME_BLE, WIFI_PROV_SCHEME_HANDLER_FREE_BTDM,
                          WIFI_PROV_SECURITY_1, pop, service_name);
}  // end startWiFiProvisioning()

void setupI2S() {
  // Configure I2S
  i2s_config_t i2s_config = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_RX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT,  // Using 32-bit for better quality
    .channel_format = I2S_CHANNEL_FMT_ONLY_RIGHT,  // Use RIGHT for mono
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = BUFFER_SIZE,
    .use_apll = false,
    .tx_desc_auto_clear = false,
    .fixed_mclk = 0
  };

  // I2S pin configuration
  i2s_pin_config_t pin_config = {
    .bck_io_num = I2S_SCK_PIN,
    .ws_io_num = I2S_WS_PIN,
    .data_out_num = I2S_PIN_NO_CHANGE,
    .data_in_num = I2S_SD_PIN
  };

  // Install and start I2S driver
  esp_err_t err = i2s_driver_install(I2S_PORT, &i2s_config, 0, NULL);
  if (err != ESP_OK) {
    Serial.printf("Failed installing I2S driver: %d\n", err);
    return;
  }

  err = i2s_set_pin(I2S_PORT, &pin_config);
  if (err != ESP_OK) {
    Serial.printf("Failed setting I2S pins: %d\n", err);
    i2s_driver_uninstall(I2S_PORT);  // Clean up if pin config fails
    return;
  }

  err = i2s_start(I2S_PORT);
  if (err != ESP_OK) {
    Serial.printf("Failed starting I2S: %d\n", err);
    i2s_driver_uninstall(I2S_PORT);  // Clean up if start fails
    return;
  }
  Serial.println("I2S driver successfully initialized");
}  // end setupI2S()

void setupWebServer() {
  if (isServerInitialized) {
    Serial.println("Web server already initialized, skipping");
    return;
  }
  // Setup WebSocket
  ws.onEvent(onWebSocketEvent);
  server.addHandler(&ws);
  // Initialize web page
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(200, "text/html", test_Page);
  });

  // Start server
  server.begin();
  Serial.println("Web server successfully started");
}  // end setupWebServer()

void onWebSocketEvent(AsyncWebSocket *server, AsyncWebSocketClient *client,
                      AwsEventType type, void *arg, uint8_t *data, size_t len) {
  switch (type) {
    case WS_EVT_CONNECT:
      Serial.printf("WebSocket client #%u connected from %s\n", client->id(), client->remoteIP().toString().c_str());
      wsClientConnected = true;
      break;

    case WS_EVT_DISCONNECT:
      Serial.printf("WebSocket client #%u disconnected\n", client->id());
      if (ws.count() == 0) {
        wsClientConnected = false;
        audioStreamingActive = false;  // Stop streaming if all clients disconnect
      }
      break;

    case WS_EVT_DATA:
      // Handle incoming WebSocket data (play/stop commands)
      if (len) {
        // Convert payload to a null-terminated string
        char *message = (char *)malloc(len + 1);
        memcpy(message, data, len);
        message[len] = '\0';

        // Process the command
        String command = String(message);
        Serial.println("Received command: " + command);

        if (command == "play") {
          audioStreamingActive = true;
          Serial.println("Audio started");
        } else if (command == "stop") {
          audioStreamingActive = false;
          Serial.println("Audio stopped");
        }
        free(message);
      }
      break;
  }
}  // end onWeSocketEvent()

void SysProvEvent(arduino_event_t *sys_event) {
  switch (sys_event->event_id) {
    case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      Serial.print("Connected to WiFi network: ");
      Serial.println(WiFi.SSID());
      Serial.print("IP Address: ");
      Serial.println(WiFi.localIP());

      // Initialize I2S and web server
      setupI2S();
      setupWebServer();
      break;

    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
      Serial.println("Disconnected from WiFi network");
      wsClientConnected = false;
      audioStreamingActive = false;
      break;

    case ARDUINO_EVENT_PROV_CRED_RECV:
      Serial.println("Received WiFi credentials");
      strncpy(ssid, (const char *)sys_event->event_info.prov_cred_recv.ssid, sizeof(ssid));
      strncpy(password, (const char *)sys_event->event_info.prov_cred_recv.password, sizeof(password));
      break;

    case ARDUINO_EVENT_PROV_CRED_SUCCESS:
      Serial.println("Provisioning successful!");
      break;

    case ARDUINO_EVENT_PROV_CRED_FAIL:
      Serial.println("Provisioning failed!");
      break;

    case ARDUINO_EVENT_PROV_END:
      Serial.println(F("Provisioning complete"));
      break;
  }
}  // end SysProvEvent()

void blinkLED() {
  unsigned long currentMillis = millis();
  unsigned long interval;

  // Set interval based on WiFi connection status
  interval = (WiFi.status() == WL_CONNECTED) ? 4000 : 300;

  // Check if it's time to blink
  if (currentMillis - previousMillis >= interval) {
    previousMillis = currentMillis;

    // Blink pattern: ON for 300ms then OFF
    digitalWrite(led_indicator, HIGH);
    delay(100);
    digitalWrite(led_indicator, LOW);
  }
}  //end blinkLED()

void checkButton() {
  // Read Current button_state
  bool current_reading = digitalRead(buttonPin);

  // If the button state has changed
  if (current_reading != lastButtonState) {
    // Reset the debounce timer
    lastDebounceTime = millis();
  }

  if ((millis() - lastDebounceTime) > DEBOUNCE_DELAY) {
    // Button_state Changed?
    if (current_reading != buttonState) {
      buttonState = current_reading;

      if (buttonState == LOW) {
        Serial.println("Button pressed!");
        // doSomething();
      }
    }
  }
  lastButtonState = current_reading;
}  // end checkButton()
