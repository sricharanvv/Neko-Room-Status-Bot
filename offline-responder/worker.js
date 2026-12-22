// Neko offline responder for the room open/closed status monitor (Cloudflare Worker, runs on a cron schedule).
//
// How it works
//   - While the ESP is ON it reads Telegram messages itself every ~3 seconds,
//     so a /status message is taken within a few seconds.
//   - This Worker wakes up every minute and looks at the messages that are still
//     waiting. A status request that has been sitting there for more than
//     OLD_AFTER_S seconds means the ESP did NOT pick it up, so the ESP is off.
//   - In that case the Worker replies "The room monitor is offline." and marks
//     those old messages as handled.
//   - Messages younger than OLD_AFTER_S are never touched, so the ESP keeps
//     full control while it is running.
//
// The ESP sketch needs NO changes. No webhook is used.

const OLD_AFTER_S = 10;   // a message older than this was not picked up by the ESP

async function tg(env, method, params) {
  const r = await fetch(`https://api.telegram.org/bot${env.BOT_TOKEN}/${method}`, {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(params),
  });
  return r.json();
}

// Only a message that IS a status request, not one that merely contains the words
function isStatusRequest(text) {
  const t = text.trim().toLowerCase();
  return t === "/status" || t.startsWith("/status@") || t === "room status";
}

async function checkOffline(env) {
  // Look at what is waiting (without marking anything as handled)
  const res = await tg(env, "getUpdates", {
    timeout: 0,
    limit: 100,
    allowed_updates: ["message"],
  });

  if (!res.ok) {
    // e.g. a webhook is still set on the bot, or a token problem
    console.log("getUpdates failed:", JSON.stringify(res));
    return;
  }

  const now = Math.floor(Date.now() / 1000);
  let lastOldId = null;
  let needsReply = false;

  // Updates arrive oldest first. Take the old ones, stop at the first recent one.
  for (const u of res.result) {
    const m = u.message;
    const date = m ? m.date : 0;
    if (now - date < OLD_AFTER_S) break;   // recent: leave it for the ESP

    lastOldId = u.update_id;

    if (
      m && m.text &&
      String(m.chat.id) === env.CHAT_ID &&
      String(m.message_thread_id) === env.THREAD_ID &&
      isStatusRequest(m.text)
    ) {
      needsReply = true;
    }
  }

  if (lastOldId === null) return;          // nothing old is waiting: ESP is keeping up

  if (needsReply) {
    await tg(env, "sendMessage", {
      chat_id: env.CHAT_ID,
      message_thread_id: Number(env.THREAD_ID),
      text: "The room monitor is offline.",
    });
    console.log("Replied: offline");
  }

  // Mark the old messages as handled so they are not answered again
  await tg(env, "getUpdates", { offset: lastOldId + 1, limit: 1, timeout: 0 });
}

export default {
  async scheduled(event, env, ctx) {
    try {
      await checkOffline(env);
    } catch (err) {
      console.log("checkOffline error:", String(err));
    }
  },

  // Opening the Worker's address in a browser just shows that it is deployed
  async fetch() {
    return new Response("door monitor offline-responder is deployed");
  },
};
