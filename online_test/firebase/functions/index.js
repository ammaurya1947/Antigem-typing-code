const { onValueWritten } = require("firebase-functions/v2/database");
const { onSchedule } = require("firebase-functions/v2/scheduler");
const admin = require("firebase-admin");

admin.initializeApp();
const db = admin.database();

/**
 * Authoritative validation & score normalization for Live Typing Test results.
 */
exports.onRoomResultWrite = onValueWritten(
  "/AnywhereTests/rooms/{roomId}/results/{attemptId}",
  async (event) => {
    const after = event.data.after.val();
    if (!after) return;

    const netWpm = Math.max(0, Math.min(400, Number(after.netWpm || 0)));
    const accuracy = Math.max(0, Math.min(100, Number(after.accuracy || 0)));
    const expectedScore = Number((netWpm * (accuracy / 100.0)).toFixed(2));
    if (Math.abs(Number(after.score || 0) - expectedScore) > 0.25) {
      await event.data.after.ref.update({
        netWpm,
        accuracy,
        score: expectedScore,
      });
    }
  }
);

/**
 * Periodic server watchdog: enforces 5-minute Host offline expiry before test start
 * and cleans up stale rooms older than 24 hours.
 */
exports.roomHousekeeping = onSchedule("every 5 minutes", async () => {
  const now = Date.now();
  const snap = await db.ref("/AnywhereTests/rooms").once("value");
  const updates = {};
  snap.forEach((child) => {
    const r = child.val();
    const id = child.key;
    if (!r) return;
    if (r.status === "waiting" && r.hostLastSeen && now - r.hostLastSeen > 312000) {
      updates[`/AnywhereTests/rooms/${id}/status`] = "expired";
    }
    if (r.createdAt && now - r.createdAt > 24 * 3600 * 1000) {
      updates[`/AnywhereTests/rooms/${id}`] = null;
    }
  });

  if (Object.keys(updates).length > 0) {
    await db.ref().update(updates);
  }
});
