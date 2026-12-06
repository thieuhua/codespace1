package com.genymobile.scrcpy.video;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;

public final class VideoFeedbackTest {
    private static int passed;

    private static void check(boolean value, String message) {
        if (!value) {
            throw new AssertionError(message);
        }
    }

    private static byte[] ack(long received, int audioMs) {
        return ByteBuffer.allocate(16).putInt(0x01000000).putLong(received).putInt(audioMs).array();
    }

    private static void written(VideoFeedback feedback, int bytes, long time) {
        feedback.beginWrite(bytes);
        feedback.completeWrite(time);
    }

    private static void run(String name, Runnable test) {
        test.run();
        ++passed;
        System.out.println("PASS " + name);
    }

    public static void main(String[] args) throws Exception {
        run("stock client and stopped ACKs fall back after exactly 2 seconds", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            written(feedback, 1000, 10);
            check(feedback.canWrite(1999, 1) && feedback.canWrite(2000, 1), "stock client must not be gated");
            check(feedback.accept(ack(500, 40), 100), "valid ACK");
            check(!feedback.canWrite(2099, 499), "feedback gate before timeout");
            check(feedback.canWrite(2100, 499), "gate must release at timeout");
            check(!feedback.active(2100), "stale feedback inactive");
        });
        run("wire offset includes device, codec and session metadata, excluding dummy", () -> {
            try {
                ByteArrayOutputStream wire = new ByteArrayOutputStream();
                wire.write(0); // DesktopConnection sends dummy before wrapping.
                VideoFeedback feedback = new VideoFeedback(0);
                long[] clock = {10};
                OutputStream output = feedback.wrap(wire, () -> clock[0]);
                output.write(new byte[64]);
                output.write(new byte[4]);
                output.write(new byte[20]);
                clock[0] = 20;
                output.write(new byte[112]); // 12-byte header + 100-byte payload.
                check(wire.size() == 201, "wire bytes include dummy");
                check(feedback.inFlightBytes() == 200, "ACK offset excludes dummy");
                check(feedback.accept(ack(200, 55), 70), "complete cumulative ACK");
                check(feedback.inFlightBytes() == 0, "all headers and payload acknowledged");
                check(feedback.medianDelayMs() == 0, "startup metadata does not contribute delay");
                clock[0] = 1070;
                output.write(new byte[112]);
                feedback.accept(ack(312, 55), 1130);
                check(feedback.medianDelayMs() == 60, "post-warmup packet delay");
            } catch (IOException e) {
                throw new AssertionError(e);
            }
        });
        run("partial packet ACK only retires completed offsets; budget uses current bitrate", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            feedback.accept(ack(0, 0), 0);
            written(feedback, 64, 1010);
            written(feedback, 100, 1020);
            check(feedback.accept(ack(100, 0), 1060), "partial packet offset is legal");
            check(feedback.inFlightBytes() == 64, "cumulative byte difference");
            check(feedback.medianDelayMs() == 50, "only offset 64 retired");
            check(feedback.canWrite(1060, 64) && !feedback.canWrite(1060, 63), "inclusive gate boundary");
            CongestionPolicy policy = new CongestionPolicy(32, 65536, 100, 8_000_000, 1_000_000, 0, s -> { });
            check(policy.feedbackBudgetBytes() == 100000, "bits to bytes and ms to seconds");
            policy.onDeliveryDelay(101, 100);
            check(policy.feedbackBudgetBytes() == 70000, "budget tracks AIMD bitrate");
        });
        run("strict mild/severe thresholds reuse frame preservation, IDR recovery and sync limiting", () -> {
            List<String> logs = new ArrayList<>();
            CongestionPolicy policy = new CongestionPolicy(32, 65536, 100, 8_000_000, 1_000_000, 0, logs::add);
            policy.offer(new byte[4], true, false, 0);
            policy.offer(new byte[4], false, false, 0);
            policy.onDeliveryDelay(100, 1);
            check(policy.getBitrate() == 8_000_000, "at budget is healthy");
            policy.onDeliveryDelay(300, 2);
            check(policy.getBitrate() == 5_600_000 && policy.size() == 2, "at 3x only mild");
            policy.onDeliveryDelay(301, 3);
            check(policy.size() == 1, "severe preserves config and drops media");
            check(policy.actions(3).requestSync, "same sync recovery path");
            check(!policy.actions(999).requestSync, "sync rate limited");
            check(!policy.offer(new byte[1], false, false, 4), "wait for IDR");
            check(policy.offer(new byte[1], false, true, 5), "IDR recovers");
            int bitrate = policy.getBitrate();
            policy.onDeliveryDelay(400, 100);
            check(policy.getBitrate() == bitrate, "ACK burst cannot repeatedly cut bitrate");
        });
        run("sliding median resists a single delayed ACK and forgets samples after silence", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            feedback.accept(ack(0, 0), 0);
            for (int i = 0; i < 10; ++i) {
                long start = (i + 1) * 1000L;
                written(feedback, 100, start);
                check(feedback.accept(ack((i + 1) * 100, 0), start + (i == 9 ? 900 : 50)), "ACK");
            }
            check(feedback.medianDelayMs() == 50, "outlier filtered");
            written(feedback, 100, 14000);
            feedback.accept(ack(1100, 0), 14350);
            check(feedback.medianDelayMs() == 350, "stale window reset");
        });
        run("ACK median drives policy once per new sample, then releases on timeout", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            CongestionPolicy policy = new CongestionPolicy(32, 65536, 100, 8_000_000, 1_000_000, 0, s -> { });
            feedback.accept(ack(0, 0), 0);
            written(feedback, 100, 1000);
            feedback.accept(ack(100, 0), 1101);
            feedback.applyPolicy(policy, 1101);
            check(policy.getBitrate() == 5_600_000, "delivery delay lowers rate");
            feedback.applyPolicy(policy, 1150);
            check(policy.getBitrate() == 5_600_000, "same sample not applied twice");
            written(feedback, 100, 1200);
            feedback.applyPolicy(policy, 3200);
            check(!feedback.active(3200), "outstanding bytes time out");
            check(policy.getBitrate() == 5_600_000, "stale sample ignored");
        });
        run("startup delay samples are filtered by write time through first ACK plus 1s", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            CongestionPolicy policy = new CongestionPolicy(32, 65536, 100, 8_000_000, 1_000_000, 0, s -> { });
            written(feedback, 100, 0);
            feedback.accept(ack(100, 0), 1090);
            feedback.applyPolicy(policy, 1090);
            check(feedback.active(1090) && feedback.medianDelayMs() == 0, "first ACK activates gating without startup sample");
            check(policy.getBitrate() == 8_000_000, "false 1090ms delay must not lower bitrate");
            written(feedback, 100, 2089);
            feedback.accept(ack(200, 0), 2200);
            check(feedback.medianDelayMs() == 0, "late ACK still ignores a write before cutoff");
            written(feedback, 100, 2200);
            written(feedback, 100, 2230);
            feedback.accept(ack(400, 0), 2360);
            check(feedback.medianDelayMs() == 160, "oldest eligible packet per ACK");
            feedback.applyPolicy(policy, 2360);
            check(policy.getBitrate() == 5_600_000, "eligible congestion sample applies normally");
        });
        run("mixed startup and eligible writes only measure eligible delivery", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            written(feedback, 100, 0);
            feedback.accept(ack(0, 0), 100);
            written(feedback, 100, 1099);
            written(feedback, 100, 1100);
            written(feedback, 100, 1120);
            feedback.accept(ack(400, 0), 1150);
            check(feedback.inFlightBytes() == 0 && feedback.medianDelayMs() == 50, "retire all offsets but omit old delay samples");
        });
        run("idle screen stays active and resumed traffic gets a full timeout; transitions log once", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            check(feedback.transition(0) == null, "initial fallback is not a transition");
            written(feedback, 100, 10);
            feedback.accept(ack(100, 0), 20);
            check("video ACK active".equals(feedback.transition(20)), "activation logged immediately");
            check(feedback.active(10000) && feedback.transition(10000) == null, "idle does not lose feedback");
            written(feedback, 100, 10000);
            check(feedback.active(11999) && !feedback.active(12000), "timeout starts with resumed in-flight bytes");
            check("video ACK fallback".equals(feedback.transition(12000)), "fallback logged immediately");
            check(feedback.transition(12001) == null, "fallback logged only once");
            feedback.accept(ack(200, 0), 12010);
            check("video ACK active".equals(feedback.transition(12010)), "ACK restores active transition");
            check(feedback.transition(12011) == null, "active logged only once");
            String stats = feedback.stats(12011);
            check(stats != null && !stats.contains("active") && !stats.contains("fallback"), "periodic stats do not repeat transitions");
            feedback.disable();
            check("video ACK disabled".equals(feedback.transition(12012)) && feedback.transition(12013) == null,
                    "disabled transition logged once");
        });
        run("ACK progress renews timeout while bytes remain outstanding", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            feedback.accept(ack(0, 0), 0);
            written(feedback, 1000, 10);
            feedback.accept(ack(500, 0), 1900);
            check(feedback.active(3899) && !feedback.active(3900), "timeout follows most recent ACK while busy");
        });
        run("malformed records permanently disable feedback and release gate", () -> {
            for (int kind = 0; kind < 7; ++kind) {
                VideoFeedback feedback = new VideoFeedback(0);
                written(feedback, 1000, 0);
                feedback.accept(ack(500, 0), 1);
                byte[] record = ack(600, 0);
                switch (kind) {
                    case 0: record[0] = 2; break;
                    case 1: record[1] = 1; break;
                    case 2: record[3] = 1; break;
                    case 3: record = ack(-1, 0); break;
                    case 4: record = ack(499, 0); break;
                    case 5: record = ack(1001, 0); break;
                    default: record = new byte[15]; break;
                }
                check(!feedback.accept(record, 2), "bad record rejected " + kind);
                check(!feedback.active(2) && feedback.canWrite(2, 0), "feedback disabled, stream may continue");
                check(!feedback.accept(ack(1000, 0), 3), "cannot reactivate malformed channel");
            }
        });
        run("ACK may race write completion without false protocol failure", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            feedback.beginWrite(100);
            check(feedback.accept(ack(100, 0), 10), "ACK within pending write reservation");
            feedback.completeWrite(11);
            check(feedback.active(11) && feedback.inFlightBytes() == 0, "early ACK retained");
            check(feedback.medianDelayMs() == 0, "no negative delivery delay");
            feedback.beginWrite(100);
            feedback.accept(ack(200, 0), 1010);
            feedback.completeWrite(1011);
            check(feedback.inFlightBytes() == 0 && feedback.medianDelayMs() == 0, "eligible early ACK is clamped to zero");
            written(feedback, 100, 1020);
            feedback.accept(ack(300, 0), 1070);
            check(feedback.medianDelayMs() == 50, "post-warmup race sample participates in median");
        });
        run("bounded accounting for stock client, duplicate ACK, unsigned audio and 5s log throttle", () -> {
            VideoFeedback feedback = new VideoFeedback(0);
            for (int i = 0; i < 20000; ++i) {
                written(feedback, 100, i);
            }
            check(feedback.inFlightBytes() == 2000000, "no offset reset when history is bounded");
            check(feedback.accept(ack(2000000, -1), 21000), "audio field is uint32");
            check(feedback.accept(ack(2000000, 40), 21001), "duplicate cumulative ACK legal");
            check(feedback.stats(4999) == null, "no early log");
            String stats = feedback.stats(21001);
            check(stats.contains("count=2") && stats.contains("audio-buffer=40ms"), "summary fields");
            check(feedback.stats(26000) == null && feedback.stats(26001) != null, "one log per 5 seconds");
        });
        // Fragmented and coalesced stream records, with time sampled only AFTER the full record is read.
        VideoFeedback feedback = new VideoFeedback(0);
        feedback.accept(ack(0, 0), 0);
        written(feedback, 0x01020304, 1010);
        byte[] pair = ByteBuffer.allocate(32).put(ack(0x01020304, 0x01020304)).put(ack(0x01020304, 0)).array();
        InputStream fragmented = new ByteArrayInputStream(pair) {
            @Override
            public synchronized int read(byte[] data, int offset, int length) {
                return super.read(data, offset, Math.min(length, 1));
            }
        };
        check(feedback.readAck(fragmented, () -> 1060), "fragmented first ACK");
        check(feedback.medianDelayMs() == 50, "clock after record read");
        check(feedback.readAck(fragmented, () -> 1070), "coalesced second ACK");
        try {
            feedback.readAck(new ByteArrayInputStream(new byte[15]), () -> 1080);
            throw new AssertionError("truncated record accepted");
        } catch (EOFException expected) {
            feedback.disable(); // Reader handles EOF/I/O failure without closing the video transport.
        }
        check(feedback.canWrite(1080, 0), "EOF releases gating");
        System.out.println("PASS fragmented/coalesced big-endian ACK parser and truncated EOF");
        System.out.println("VideoFeedbackTest: " + (passed + 1) + " passed");
    }
}
