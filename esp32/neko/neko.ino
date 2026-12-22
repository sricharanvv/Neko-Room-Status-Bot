/*
  Neko - room open/closed status monitor: ultrasonic obstacle transitions -> Telegram (ESP32 / ESP8266)

  Idea: the sensor is mounted BEHIND the door. When the door is closed the sensor sees
  nothing close by; when the door swings open it moves in front of the sensor and
  becomes the obstacle. So the door itself signals whether the room is open or closed.

  Automatic alerts (unchanged):
    no obstacle -> obstacle            : "The room is open"
    obstacle stays / no obstacle stays : do nothing
    obstacle -> no obstacle, and it is STILL no obstacle after
    CLOSE_DELAY_MS (1-2 min)           : "The room is closed"
    (if an obstacle comes back during the wait, the pending "closed" is cancelled)

  NEW - status on request:
    When someone sends  /status  or  room status  in the topic, the sensor is read
    right then (no transition logic, no delay):
      obstacle detected -> "The room is open."
      no obstacle       -> "The room is closed."

  Pins:
    TRIG -> GPIO 5 (ESP32) / D1 (ESP8266)
    ECHO -> GPIO 18 (ESP32) / D2 (ESP8266), through the 1k/2k voltage divider

  Telegram note: /status always reaches the bot. For the plain text "room status"
  to work too, make the bot a group admin, or send /setprivacy to @BotFather,
  pick the bot, choose Disable, then remove and re-add the bot to the group.
*/

#if defined(ESP32)
  #include <WiFi.h>
  #include <HTTPClient.h>
  #include <WiFiClientSecure.h>
  #define TRIG_PIN 5
  #define ECHO_PIN 18
#else
  #include <ESP8266WiFi.h>
  #include <ESP8266HTTPClient.h>
  #include <WiFiClientSecure.h>
  #define TRIG_PIN 5   // D1
  #define ECHO_PIN 4   // D2
#endif

// Private values (WiFi, bot token, chat and topic IDs) live in secrets.h,
// which is NOT uploaded to GitHub. Copy secrets.h.example to secrets.h and fill it in.
#include "secrets.h"

// --- Tune these ---
const float OBSTACLE_CM          = 60.0;     // distance <= this = obstacle present
const unsigned long CLOSE_DELAY_MS = 90000;  // 90 s of continuous "no obstacle" -> closed
const int  SAMPLES               = 5;        // readings per measurement (median used)
const int  CONFIRM_COUNT         = 3;        // consecutive measurements needed to accept a change
const unsigned long LOOP_MS      = 250;
const unsigned long RETRY_MS     = 5000;     // retry gap if a Telegram send fails
const unsigned long POLL_MS      = 3000;     // how often to check for /status messages

enum Msg { NONE, OPEN_MSG, CLOSED_MSG };

bool obstacle = false;            // debounced sensor state
int  changeCount = 0;             // consecutive measurements disagreeing with `obstacle`
bool closeArmed = false;          // waiting to confirm "closed"
unsigned long clearSince = 0;     // when the obstacle -> no obstacle transition happened
Msg target = NONE;                // message we want to be the last one sent
Msg announced = NONE;             // last message actually delivered
unsigned long lastTry = 0;

long updateOffset = 0;            // next Telegram update to read
unsigned long lastPoll = 0;

void connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connecting to WiFi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println("\nConnected, IP: " + WiFi.localIP().toString());
}

bool sendTelegram(const String& text) {
  if (WiFi.status() != WL_CONNECTED) connectWiFi();

  WiFiClientSecure client;
  client.setInsecure();  // skips certificate check; fine for a hobby project

  HTTPClient http;
  String url = String("https://api.telegram.org/bot") + BOT_TOKEN + "/sendMessage";
  if (!http.begin(client, url)) return false;
  http.addHeader("Content-Type", "application/json");

  String body = String("{\"chat_id\":\"") + CHAT_ID + "\",\"message_thread_id\":" + THREAD_ID + ",\"text\":\"" + text + "\"}";
  int code = http.POST(body);
  Serial.printf("Telegram HTTP code: %d\n", code);
  http.end();
  return code == 200;
}

float readOnceCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(3);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long dur = pulseIn(ECHO_PIN, HIGH, 30000);
  if (dur == 0) return -1;
  return dur * 0.0343f / 2.0f;
}

// Median of several readings; no echo counts as "far" (no obstacle)
float readDistanceCm() {
  float v[SAMPLES];
  for (int i = 0; i < SAMPLES; i++) {
    float d = readOnceCm();
    v[i] = (d < 0) ? 400.0f : d;
    delay(30);
  }
  for (int i = 0; i < SAMPLES - 1; i++)
    for (int j = i + 1; j < SAMPLES; j++)
      if (v[j] < v[i]) { float t = v[i]; v[i] = v[j]; v[j] = t; }
  return v[SAMPLES / 2];
}

// ------------------------------------------------------------ /status support

String httpGet(const String& url) {
  if (WiFi.status() != WL_CONNECTED) connectWiFi();

  WiFiClientSecure client;
  client.setInsecure();

  HTTPClient http;
  if (!http.begin(client, url)) return "";
  http.setTimeout(5000);
  int code = http.GET();
  String payload = (code == 200) ? http.getString() : "";
  if (code != 200) Serial.printf("getUpdates HTTP code: %d\n", code);
  http.end();
  return payload;
}

// Text between startKey and the next endCh ("" if not found)
String between(const String& s, const char* startKey, char endCh) {
  int i = s.indexOf(startKey);
  if (i < 0) return "";
  i += strlen(startKey);
  int j = s.indexOf(endCh, i);
  if (j < 0) return "";
  return s.substring(i, j);
}

// On boot, ignore messages that were sent while the device was off
void skipOldUpdates() {
  String resp = httpGet(String("https://api.telegram.org/bot") + BOT_TOKEN +
                        "/getUpdates?offset=-1&limit=1&timeout=0");
  String id = between(resp, "\"update_id\":", ',');
  if (id.length()) updateOffset = id.toInt() + 1;
  Serial.printf("Update offset: %ld\n", updateOffset);
}

// Reads the sensor right now and answers. Does NOT touch the transition state.
void replyWithCurrentStatus() {
  float cm = readDistanceCm();
  bool nowObstacle = (cm <= OBSTACLE_CM);
  Serial.printf("/status check: %.1f cm -> %s\n", cm, nowObstacle ? "obstacle" : "no obstacle");
  sendTelegram(nowObstacle ? "The room is open." : "The room is closed.");
}

// True only when the WHOLE message is a status request, not when the words
// merely appear inside a longer sentence.
bool isStatusRequest(String text) {
  text.trim();
  if (text == "/status") return true;
  if (text.startsWith("/status@")) return true;   // /status@your_bot_name
  if (text == "room status") return true;         // delete this line to allow /status only
  return false;
}

void checkCommands() {
  String url = String("https://api.telegram.org/bot") + BOT_TOKEN +
               "/getUpdates?timeout=0&limit=5&offset=" + String(updateOffset) +
               "&allowed_updates=%5B%22message%22%5D";
  String resp = httpGet(url);
  if (resp.length() == 0) return;

  int pos = 0;
  while (true) {
    int u = resp.indexOf("\"update_id\":", pos);
    if (u < 0) break;
    int next = resp.indexOf("\"update_id\":", u + 12);
    String chunk = (next < 0) ? resp.substring(u) : resp.substring(u, next);
    pos = u + 12;

    long uid = between(chunk, "\"update_id\":", ',').toInt();
    if (uid + 1 > updateOffset) updateOffset = uid + 1;

    String chat   = between(chunk, "\"chat\":{\"id\":", ',');
    String thread = between(chunk, "\"message_thread_id\":", ',');

    // The message's own text is the last "text" key (a replied-to message may come first)
    int t = chunk.lastIndexOf("\"text\":\"");
    if (t < 0) continue;
    t += 8;
    int e = chunk.indexOf('"', t);
    if (e < 0) continue;
    String text = chunk.substring(t, e);
    text.replace("\\/", "/");     // Telegram escapes "/" as "\/" in its JSON
    text.toLowerCase();

    // Only react in our group and our topic
    if (chat != String(CHAT_ID) || thread != String(THREAD_ID)) continue;

    Serial.println("Message in topic: " + text);
    if (isStatusRequest(text)) {
      replyWithCurrentStatus();
    }
  }
}

// ------------------------------------------------------------ Main

void setup() {
  Serial.begin(115200);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  connectWiFi();

  // Take the starting state silently (no message for a steady state)
  obstacle = (readDistanceCm() <= OBSTACLE_CM);
  Serial.printf("Initial state: %s\n", obstacle ? "obstacle" : "no obstacle");

  skipOldUpdates();
  sendTelegram("Room monitor online.");
}

void loop() {
  float cm = readDistanceCm();
  bool reading = (cm <= OBSTACLE_CM);
  Serial.printf("Distance: %.1f cm -> %s\n", cm, reading ? "obstacle" : "no obstacle");

  // Debounce: accept a change only after CONFIRM_COUNT agreeing measurements
  if (reading != obstacle) {
    if (++changeCount >= CONFIRM_COUNT) {
      obstacle = reading;
      changeCount = 0;

      if (obstacle) {
        // no obstacle -> obstacle
        closeArmed = false;           // cancel any pending "closed"
        target = OPEN_MSG;
        Serial.println("Transition: no obstacle -> obstacle");
      } else {
        // obstacle -> no obstacle: start the wait
        closeArmed = true;
        clearSince = millis();
        Serial.println("Transition: obstacle -> no obstacle (waiting to confirm closed)");
      }
    }
  } else {
    changeCount = 0;
  }

  // Still no obstacle after the wait -> room is closed
  if (closeArmed && !obstacle && millis() - clearSince >= CLOSE_DELAY_MS) {
    closeArmed = false;
    target = CLOSED_MSG;
  }

  // Deliver the wanted message once (retry on failure); repeats are never sent
  if (target != NONE && target != announced && millis() - lastTry >= RETRY_MS) {
    lastTry = millis();
    bool ok = sendTelegram(target == OPEN_MSG ? "The room is open." : "The room is closed.");
    if (ok) announced = target;
  }

  // Check for /status requests
  if (millis() - lastPoll >= POLL_MS) {
    lastPoll = millis();
    checkCommands();
  }

  delay(LOOP_MS);
}
