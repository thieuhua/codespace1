package com.genymobile.scrcpy.video;

import java.util.ArrayDeque;
import java.util.Iterator;

/** Pure Java policy. Times are monotonic milliseconds supplied by the caller. No socket/codec I/O under its lock. */
public final class CongestionPolicy {
    public interface Logger {
        void log(String message);
    }

    public static final class Packet {
        public final byte[] data;
        public final boolean protectedPacket;
        public final boolean keyFrame;
        final long queuedAt;

        private Packet(byte[] data, boolean protectedPacket, boolean keyFrame, long queuedAt) {
            this.data = data;
            this.protectedPacket = protectedPacket;
            this.keyFrame = keyFrame;
            this.queuedAt = queuedAt;
        }
    }

    public static final class Actions {
        public final int bitrate;
        public final boolean requestSync;

        private Actions(int bitrate, boolean requestSync) {
            this.bitrate = bitrate;
            this.requestSync = requestSync;
        }
    }

    private final ArrayDeque<Packet> queue = new ArrayDeque<>();
    private final int maxPackets;
    private final int maxBytes;
    private final long budgetMs;
    private final int maximumBitrate;
    private final int minimumBitrate;
    private final Logger logger;
    private int queuedBytes;
    private int bitrate;
    private int reportedBitrate;
    private boolean waitingForKeyFrame;
    private boolean syncPending;
    private boolean syncEverRequested;
    private long lastSync;
    private long lastAdjustment;
    private long lastCongestion = Long.MIN_VALUE / 2;
    private long lastDecrease = Long.MIN_VALUE / 2;
    private int droppedWhileWaiting;
    private long bytesSinceAdjustment;

    public CongestionPolicy(int maxPackets, int maxBytes, long budgetMs, int requestedBitrate, int minimumBitrate, long now, Logger logger) {
        if (maxPackets <= 0 || maxBytes <= 0 || budgetMs <= 0 || requestedBitrate <= 0 || minimumBitrate <= 0) {
            throw new IllegalArgumentException("Congestion policy limits must be positive");
        }
        this.maxPackets = maxPackets;
        this.maxBytes = maxBytes;
        this.budgetMs = budgetMs;
        maximumBitrate = requestedBitrate;
        this.minimumBitrate = Math.min(minimumBitrate, requestedBitrate);
        bitrate = requestedBitrate;
        reportedBitrate = bitrate;
        lastAdjustment = now;
        this.logger = logger;
    }

    /** False means a whole media packet was discarded. Protected overflow fails instead of dropping configuration. */
    public synchronized boolean offer(byte[] data, boolean protectedPacket, boolean keyFrame, long now) {
        checkAge(now);
        if (queue.size() >= maxPackets || data.length > maxBytes - queuedBytes) {
            congested(now, "queue capacity");
        }
        if (!protectedPacket && waitingForKeyFrame && !keyFrame) {
            // Counted, not logged per frame: server logs travel over the same congested link.
            ++droppedWhileWaiting;
            return false;
        }
        if (queue.size() >= maxPackets || data.length > maxBytes - queuedBytes) {
            if (protectedPacket) {
                logger.log("video protected queue exhausted: fail session rather than drop config/metadata");
                throw new IllegalStateException("Protected video packets exceed bounded queue");
            }
            logger.log("video drop oversized/capacity frame");
            return false;
        }
        if (!protectedPacket && waitingForKeyFrame) {
            waitingForKeyFrame = false;
            syncPending = false;
            logger.log("video IDR accepted: resume frames (dropped " + droppedWhileWaiting + " while waiting)");
            droppedWhileWaiting = 0;
        }
        queue.addLast(new Packet(data, protectedPacket, keyFrame, now));
        queuedBytes += data.length;
        return true;
    }

    public synchronized Packet poll(long now) {
        checkAge(now);
        Packet packet = queue.pollFirst();
        if (packet != null) {
            queuedBytes -= packet.data.length;
        }
        return packet;
    }

    private void checkAge(long now) {
        // Config/session records cannot expire, and must not repeatedly retrigger congestion by themselves.
        for (Packet packet : queue) {
            if (!packet.protectedPacket) {
                long age = now - packet.queuedAt;
                if (age > severeMs()) {
                    congested(now, "oldest queue age=" + age + "ms");
                } else if (age > budgetMs) {
                    slowDown(now, "oldest queue age=" + age + "ms");
                }
                break;
            }
        }
    }

    public synchronized void onWriteCompleted(long durationMs, long now) {
        onWriteCompleted(durationMs, now, 0);
    }

    public synchronized void onWriteCompleted(long durationMs, long now, int bytes) {
        bytesSinceAdjustment += bytes;
        // A slow write ages the queue too: if the encoder thread already reacted during this write, do not react twice
        // (that would drop the fresh recovery IDR and cut the bitrate a second time).
        if (durationMs > severeMs() && lastCongestion < now - durationMs) {
            congested(now, "write duration=" + durationMs + "ms");
        } else if (durationMs > budgetMs) {
            slowDown(now, "write duration=" + durationMs + "ms");
        }
    }

    /**
     * Two tiers. Above the budget, only lower the bitrate (at most every 500 ms) and keep every frame: dropping means freezing
     * until the next IDR, and the IDR itself is large enough to re-trigger congestion on a jittery link (observed on a 2.4 GHz
     * hotspot: freeze, IDR, freeze... about 1 s per round). Only a backlog of three budgets drops frames and waits for an IDR.
     */
    private long severeMs() {
        return 3L * budgetMs;
    }

    /** End-to-end feedback uses the same mild/severe recovery paths as local congestion. */
    public synchronized void onDeliveryDelay(long delayMs, long now) {
        if (delayMs > severeMs()) {
            if (now - lastCongestion >= 500) {
                congested(now, "ACK delivery median=" + delayMs + "ms");
            }
        } else if (delayMs > budgetMs) {
            slowDown(now, "ACK delivery median=" + delayMs + "ms");
        }
    }

    public synchronized long feedbackBudgetBytes() {
        return (long) bitrate * budgetMs / 8000;
    }

    private void slowDown(long now, String reason) {
        if (now - lastDecrease < 500) {
            return;
        }
        lastDecrease = now;
        int next = Math.max(minimumBitrate, (int) (bitrate * 0.7));
        if (next != bitrate) {
            logger.log("video congestion (mild): " + reason + "; lower bitrate, keep frames");
        }
        setBitrate(next, "decrease");
        lastAdjustment = now;
        bytesSinceAdjustment = 0;
    }

    private void congested(long now, String reason) {
        int dropped = 0;
        for (Iterator<Packet> iterator = queue.iterator(); iterator.hasNext();) {
            Packet packet = iterator.next();
            if (!packet.protectedPacket) {
                queuedBytes -= packet.data.length;
                iterator.remove();
                ++dropped;
            }
        }
        lastCongestion = now;
        lastDecrease = now;
        waitingForKeyFrame = true;
        syncPending = true;
        logger.log("video congestion: " + reason + "; dropped=" + dropped + "; wait for IDR");
        int next = Math.max(minimumBitrate, (int) (bitrate * 0.7));
        setBitrate(next, "decrease");
        lastAdjustment = now;
        bytesSinceAdjustment = 0;
    }

    public synchronized Actions actions(long now) {
        checkAge(now);
        if (!waitingForKeyFrame && now - lastAdjustment >= 2000) {
            // Probe upwards only when the link actually carried at least half the current rate. A still screen sends
            // almost nothing, proves nothing about capacity, and must not let the bitrate climb back to the maximum
            // (the next interaction would then burst far above what the link can carry).
            long carriedBits = bytesSinceAdjustment * 8;
            long expectedBits = (long) bitrate * (now - lastAdjustment) / 1000;
            if (carriedBits * 2 >= expectedBits) {
                int next = (int) Math.min(maximumBitrate, (long) bitrate + Math.max(1, maximumBitrate / 10));
                setBitrate(next, "increase after 2s uncongested");
            }
            lastAdjustment = now;
            bytesSinceAdjustment = 0;
        }
        // Retry while waiting: the codec may ignore a sync request during a reset.
        boolean sync = waitingForKeyFrame && syncPending && (!syncEverRequested || now - lastSync >= 1000);
        if (sync) {
            syncEverRequested = true;
            lastSync = now;
            logger.log("video request sync frame");
        }
        int changed = bitrate != reportedBitrate ? bitrate : 0;
        reportedBitrate = bitrate;
        return new Actions(changed, sync);
    }

    /** Unsent bytes the kernel may hold before the sender waits: half the latency budget at the current bitrate. */
    public synchronized int kernelBudgetBytes() {
        long bytes = (long) bitrate * budgetMs / 8000 / 2;
        return (int) Math.max(16 * 1024, Math.min(bytes, 1024 * 1024));
    }

    private void setBitrate(int next, String reason) {
        if (next != bitrate) {
            logger.log("video bitrate " + bitrate + " -> " + next + " (" + reason + ")");
            bitrate = next;
        }
    }

    public synchronized int getBitrate() {
        return bitrate;
    }

    public synchronized int size() {
        return queue.size();
    }

    public synchronized int bytes() {
        return queuedBytes;
    }
}
