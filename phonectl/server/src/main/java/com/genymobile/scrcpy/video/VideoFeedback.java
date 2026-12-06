package com.genymobile.scrcpy.video;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;
import java.util.Arrays;

/** Optional reverse-video ACK channel. Pure Java; all times are monotonic milliseconds. */
public final class VideoFeedback {
    public interface Clock {
        long now();
    }

    public static final long TIMEOUT_MS = 2000;
    private static final long WARMUP_MS = 1000;
    private static final int WINDOW = 9;
    private static final int MAX_RECORDS = 4096;

    private static final class Written {
        final long end;
        final long time;

        Written(long end, long time) {
            this.end = end;
            this.time = time;
        }
    }

    private final ArrayDeque<Written> packets = new ArrayDeque<>();
    private final long[] delays = new long[WINDOW];
    private int delayCount;
    private int delayIndex;
    private boolean disabled;
    private boolean acknowledged;
    private long written;
    private long writingEnd;
    private long received;
    private long lastAck;
    private long sampleAfter;
    private long flightStarted;
    private long ackCount;
    private long audioBufferMs;
    private long sampleVersion;
    private long appliedVersion;
    private long lastLog;
    private enum State { ACTIVE, FALLBACK, DISABLED }
    private State loggedState = State.FALLBACK;

    public VideoFeedback(long now) {
        lastLog = now;
    }

    /** Reads exactly one 16-byte big-endian record, including fragmented TCP reads. */
    public boolean readAck(InputStream input, Clock clock) throws IOException {
        byte[] record = new byte[16];
        new DataInputStream(input).readFully(record);
        return accept(record, clock.now());
    }

    public synchronized boolean accept(byte[] record, long now) {
        if (disabled) {
            return false;
        }
        if (record.length != 16 || record[0] != 1 || record[1] != 0 || record[2] != 0 || record[3] != 0) {
            disable();
            return false;
        }
        ByteBuffer buffer = ByteBuffer.wrap(record);
        long next = buffer.getLong(4);
        // The client may ACK a write before OutputStream.write() returns on the sender thread.
        if (next < received || next < 0 || next > writingEnd) {
            disable();
            return false;
        }
        if (!acknowledged || now - lastAck >= TIMEOUT_MS) {
            clearDelays();
        }
        if (!acknowledged) {
            sampleAfter = now + WARMUP_MS;
        }
        received = next;
        audioBufferMs = buffer.getInt(12) & 0xffffffffL;
        lastAck = now;
        acknowledged = true;
        ++ackCount;
        long delay = -1;
        while (!packets.isEmpty() && packets.peekFirst().end <= received) {
            Written packet = packets.removeFirst();
            // Client codec/device startup is not network congestion. Filter by
            // write time, even if the ACK arrives well after the warmup ends.
            if (packet.time >= sampleAfter) {
                delay = Math.max(delay, Math.max(0, now - packet.time));
            }
        }
        if (delay >= 0) {
            addDelay(delay);
        }
        return true;
    }

    private void addDelay(long delay) {
        delays[delayIndex] = delay;
        delayIndex = (delayIndex + 1) % WINDOW;
        delayCount = Math.min(WINDOW, delayCount + 1);
        ++sampleVersion;
    }

    private void clearDelays() {
        delayCount = 0;
        delayIndex = 0;
        appliedVersion = sampleVersion;
    }

    /** One writer only. Reservation makes ACK validation safe across a completing write. */
    public synchronized void beginWrite(int bytes) {
        writingEnd = written + bytes;
    }

    public synchronized void completeWrite(long now) {
        boolean wasEmpty = inFlightBytes() == 0;
        written = writingEnd;
        if (wasEmpty && inFlightBytes() > 0) {
            flightStarted = now;
        }
        if (disabled) {
            return;
        }
        if (acknowledged && received >= written) {
            if (now >= sampleAfter) {
                addDelay(Math.max(0, lastAck - now));
            }
        } else {
            if (packets.size() == MAX_RECORDS) {
                packets.removeFirst(); // Bound memory even for a stock client that never ACKs.
            }
            packets.addLast(new Written(written, now));
        }
    }

    /** Wrap once, after the dummy byte, so metadata and complete video packets share the ACK offset. */
    public OutputStream wrap(OutputStream output, Clock clock) {
        return new OutputStream() {
            @Override
            public void write(int value) throws IOException {
                write(new byte[] {(byte) value});
            }

            @Override
            public void write(byte[] data, int offset, int length) throws IOException {
                beginWrite(length);
                output.write(data, offset, length);
                completeWrite(clock.now());
            }
        };
    }

    public synchronized void disable() {
        disabled = true;
        packets.clear();
        clearDelays();
    }

    public synchronized boolean active(long now) {
        // A still screen needs no ACKs. When transmission resumes, give the
        // first newly outstanding bytes their own full feedback timeout.
        return !disabled && acknowledged && (inFlightBytes() == 0 || now - Math.max(lastAck, flightStarted) < TIMEOUT_MS);
    }

    public synchronized long inFlightBytes() {
        return Math.max(0, written - received);
    }

    public synchronized boolean canWrite(long now, long budgetBytes) {
        return !active(now) || inFlightBytes() <= budgetBytes;
    }

    public synchronized long medianDelayMs() {
        if (delayCount == 0) {
            return 0;
        }
        long[] sorted = Arrays.copyOf(delays, delayCount);
        Arrays.sort(sorted);
        return sorted[delayCount / 2];
    }

    public synchronized void applyPolicy(CongestionPolicy policy, long now) {
        if (active(now) && delayCount > 0 && sampleVersion != appliedVersion) {
            appliedVersion = sampleVersion;
            policy.onDeliveryDelay(medianDelayMs(), now);
        }
    }

    /** Caller logs state changes independently of the periodic numerical summary. */
    public synchronized String transition(long now) {
        State state = disabled ? State.DISABLED : active(now) ? State.ACTIVE : State.FALLBACK;
        if (state == loggedState) {
            return null;
        }
        loggedState = state;
        return "video ACK " + (state == State.ACTIVE ? "active" : state == State.DISABLED ? "disabled" : "fallback");
    }

    /** Caller sends the returned summary to Ln.i. Never more than once per five seconds. */
    public synchronized String stats(long now) {
        if (now - lastLog < 5000) {
            return null;
        }
        lastLog = now;
        return "video ACK stats: count=" + ackCount
                + " received=" + received + " written=" + written + " in-flight=" + inFlightBytes()
                + " median=" + medianDelayMs() + "ms audio-buffer=" + audioBufferMs + "ms";
    }
}
