# Neko

**Room open/closed status monitor** (ESP32 + ultrasonic sensor + Telegram)

Neko is a small IoT system that tells a Telegram group whether a room is **open** or **closed**, using one ultrasonic sensor mounted **behind the door**.

## The idea

Most door sensors need a magnet or a contact on the door. Here the sensor is simply placed behind the door, facing where the door swings:

- **Door closed:** nothing is in front of the sensor, so there is no obstacle.
- **Door open:** the door swings in front of the sensor and becomes the obstacle.

So the door itself signals the state of the room. No contact or magnet on the door, and a single sensor does the job.

## What it does

- **"The room is open."** when an obstacle (the open door) appears
- **"The room is closed."** when the area has stayed clear for 90 seconds
- **`/status`** (or exactly `room status`) gives a live reading on request
- **"The room monitor is offline."** when the ESP has no power or WiFi (answered by a small Cloudflare Worker)

## How it works

### ESP32 sketch (`esp32/neko`)
- Reads the sensor about 4 times a second (median of 5 readings; 3 agreeing measurements are needed to accept a change).
- No obstacle -> obstacle sends "open". Obstacle -> no obstacle starts a 90 s wait; if still clear, it sends "closed". If an obstacle returns during the wait, the pending "closed" is cancelled.
- Steady states send nothing.
- Every 3 s it checks Telegram (`getUpdates`) for a status request and answers with a fresh sensor reading.
- Failed sends are retried every 5 s.

### Offline responder (`offline-responder`)
A Cloudflare Worker on a once-a-minute cron. If a status request has been waiting in Telegram for more than 10 s, the ESP did not pick it up, so the Worker replies that the monitor is offline and marks those messages as handled. No webhook is used.

## Hardware

- ESP32 dev board
- HC-SR04 ultrasonic sensor
- 1 k and 2 k resistors (voltage divider on ECHO: the sensor outputs 5 V, the ESP32 pins are 3.3 V)
- 5 V USB charger and cable

```
Charger -> USB -> ESP32
ESP32 VIN (5V) -> HC-SR04 VCC
ESP32 GND      -> HC-SR04 GND
HC-SR04 TRIG   -> GPIO 5
HC-SR04 ECHO   -> 1k -> GPIO 18, and 2k from that GPIO pin to GND
```

## Setup

### 1. Telegram
1. Create a bot with @BotFather and copy the token.
2. Add the bot to your group (make it an admin if you want plain `room status` to work).
3. Find the chat ID and topic ID from `https://api.telegram.org/bot<TOKEN>/getUpdates` after sending a message in the topic.

### 2. ESP32
1. In Arduino IDE install the ESP32 board package.
2. Copy `esp32/neko/secrets.h.example` to `secrets.h` and fill it in.
3. Mount the sensor behind the door, open `neko.ino`, check the distances in the Serial Monitor with the door open and closed, set `OBSTACLE_CM` between them, and upload.

### 3. Offline responder
1. Install Node.js and create a free Cloudflare account.
2. In `offline-responder/wrangler.toml` set `CHAT_ID` and `THREAD_ID`.
3. Run:
   ```
   npx wrangler login
   npx wrangler secret put BOT_TOKEN
   npx wrangler deploy
   ```
4. Make sure no webhook is set: open `https://api.telegram.org/bot<TOKEN>/deleteWebhook` once.

## Notes
- If you change the bot token, update both `secrets.h` (then re-upload) and the Worker secret (`npx wrangler secret put BOT_TOKEN`).
- The offline reply takes roughly 10 to 70 seconds, because Cloudflare's free cron runs once a minute.
- Never commit `secrets.h` or paste your token anywhere public.
