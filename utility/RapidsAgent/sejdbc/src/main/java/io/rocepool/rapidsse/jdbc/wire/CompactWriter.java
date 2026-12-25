package io.rocepool.rapidsse.jdbc.wire;

import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * Writer for the Thrift Compact Protocol, the encoding RapidsSE uses for wireline messages.
 * Only what the client requests need is here (bool, i32, i64, string, nested struct end).
 */
public final class CompactWriter {
    static final int T_TRUE = 1, T_FALSE = 2, T_BYTE = 3, T_I16 = 4, T_I32 = 5, T_I64 = 6, T_DOUBLE = 7,
            T_BINARY = 8, T_LIST = 9, T_SET = 10, T_MAP = 11, T_STRUCT = 12;

    private byte[] buf;
    private int len;
    private int lastId;

    /** @param reserve bytes left free at the start (for the message header) */
    public CompactWriter(int reserve) {
        buf = new byte[Math.max(64, reserve * 4)];
        len = reserve;
    }

    private void put(int b) {
        if (len == buf.length) buf = Arrays.copyOf(buf, buf.length * 2);
        buf[len++] = (byte) b;
    }

    private void varint(long v) {
        while ((v & ~0x7FL) != 0) {
            put((int) ((v & 0x7F) | 0x80));
            v >>>= 7;
        }
        put((int) v);
    }

    private void fieldHeader(int id, int type) {
        int delta = id - lastId;
        if (delta > 0 && delta <= 15) {
            put((delta << 4) | type);
        } else {
            put(type);
            varint(((long) id << 1) ^ (id >> 31));
        }
        lastId = id;
    }

    public void bool(int id, boolean v) {
        fieldHeader(id, v ? T_TRUE : T_FALSE);
    }

    public void i32(int id, int v) {
        fieldHeader(id, T_I32);
        varint(((v << 1) ^ (v >> 31)) & 0xFFFFFFFFL);
    }

    public void i64(int id, long v) {
        fieldHeader(id, T_I64);
        varint((v << 1) ^ (v >> 63));
    }

    public void string(int id, String s) {
        fieldHeader(id, T_BINARY);
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        varint(b.length);
        if (len + b.length > buf.length) buf = Arrays.copyOf(buf, Math.max(buf.length * 2, len + b.length + 16));
        System.arraycopy(b, 0, buf, len, b.length);
        len += b.length;
    }

    /** Ends the top-level struct and returns the buffer; {@link #length()} bytes of it are used. */
    public byte[] finish() {
        put(0);
        return buf;
    }

    public int length() {
        return len;
    }
}
