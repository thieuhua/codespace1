package com.genymobile.scrcpy.video;

import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class VideoSenderTest {
    private static void check(boolean value, String message) {
        if (!value) {
            throw new AssertionError(message);
        }
    }

    private static byte[] ack(long received) {
        return ByteBuffer.allocate(16).putInt(0x01000000).putLong(received).putInt(0).array();
    }

    public static void main(String[] args) throws Exception {
        long now = VideoSender.now();
        VideoFeedback feedback = new VideoFeedback(now);
        CongestionPolicy policy = new CongestionPolicy(32, 65536, 100, 80_000, 80_000, now, s -> { });
        AtomicInteger writes = new AtomicInteger();
        CountDownLatch first = new CountDownLatch(1);
        CountDownLatch second = new CountDownLatch(1);
        OutputStream output = feedback.wrap(new OutputStream() {
            @Override
            public void write(int value) {
                throw new AssertionError("sender must write whole packets");
            }

            @Override
            public void write(byte[] data, int offset, int length) {
                int count = writes.incrementAndGet();
                if (count == 1) {
                    check(length == 1001, "whole first packet");
                    first.countDown();
                } else {
                    check(length == 100, "whole second packet");
                    second.countDown();
                }
            }
        }, VideoSender::now);
        VideoSender sender = new VideoSender(output, policy, () -> { }, BacklogProbe.NONE, feedback,
                () -> { throw new AssertionError("unexpected sender failure"); });
        feedback.accept(ack(0), now);
        sender.offer(new byte[1001], true, false);
        sender.offer(new byte[100], true, false);
        sender.start();
        try {
            check(first.await(1, TimeUnit.SECONDS), "first write");
            check(!second.await(100, TimeUnit.MILLISECONDS), "in-flight above bitrate*vlat must gate next packet");
            check(policy.size() == 1, "gated packet remains in policy queue");
            check(feedback.accept(ack(1001), VideoSender.now()), "ACK first packet");
            check(second.await(1, TimeUnit.SECONDS), "ACK progress releases gate");
            sender.finish();
            check(sender.join(1000), "normal drain completes");
            check(!sender.hasFailed() && writes.get() == 2, "no partial/duplicate writes");
        } finally {
            sender.stop();
            check(sender.join(1000), "sender terminates");
        }
        System.out.println("PASS VideoSender gates before policy.poll and releases on cumulative ACK");

        now = VideoSender.now();
        VideoFeedback stopped = new VideoFeedback(now);
        stopped.beginWrite(2000);
        stopped.completeWrite(now);
        stopped.accept(ack(0), now);
        CountDownLatch released = new CountDownLatch(1);
        OutputStream sink = new OutputStream() {
            @Override
            public void write(int value) {
                released.countDown();
            }
        };
        CongestionPolicy fallbackPolicy = new CongestionPolicy(32, 65536, 100, 80_000, 80_000, now, s -> { });
        VideoSender fallback = new VideoSender(stopped.wrap(sink, VideoSender::now), fallbackPolicy, () -> { }, BacklogProbe.NONE,
                stopped, () -> { throw new AssertionError("feedback silence must not fail session"); });
        fallback.offer(new byte[1], true, false);
        fallback.start();
        try {
            check(!released.await(100, TimeUnit.MILLISECONDS), "live ACK channel gates");
            check(released.await(3, TimeUnit.SECONDS), "2s ACK silence restores phase-3 sending");
            fallback.finish();
            check(fallback.join(1000), "fallback sender drains");
            check(!fallback.hasFailed(), "fallback is not session failure");
        } finally {
            fallback.stop();
            check(fallback.join(1000), "fallback thread terminates");
        }
        System.out.println("PASS VideoSender resumes phase-3 sending after ACKs stop for 2s");
    }
}
