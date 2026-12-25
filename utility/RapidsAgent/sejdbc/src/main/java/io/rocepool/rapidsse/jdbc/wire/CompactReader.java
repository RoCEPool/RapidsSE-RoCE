package io.rocepool.rapidsse.jdbc.wire;

import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Reader for the Thrift Compact Protocol over one message payload. */
public final class CompactReader {
    private final byte[] b;
    private int p;
    private final int end;
    private int lastId;
    private int[] idStack = new int[8];
    private int depth;
    /** the type of the field {@link #nextField()} last returned; for a bool field it carries the value */
    public int type;

    public CompactReader(byte[] payload, int off, int len) {
        b = payload;
        p = off;
        end = off + len;
    }

    private IOException truncated() {
        return new IOException("wireline message is truncated or malformed");
    }

    private int u8() throws IOException {
        if (p >= end) throw truncated();
        return b[p++] & 0xFF;
    }

    private long varint() throws IOException {
        long v = 0;
        int shift = 0;
        while (true) {
            int x = u8();
            v |= (long) (x & 0x7F) << shift;
            if ((x & 0x80) == 0) return v;
            shift += 7;
            if (shift > 63) throw truncated();
        }
    }

    public void structBegin() {
        if (depth == idStack.length) idStack = java.util.Arrays.copyOf(idStack, depth * 2);
        idStack[depth++] = lastId;
        lastId = 0;
    }

    public void structEnd() {
        lastId = idStack[--depth];
    }

    /** @return the id of the next field, or 0 at the end of the struct */
    public int nextField() throws IOException {
        int h = u8();
        if (h == 0) return 0;
        type = h & 0x0F;
        int delta = h >> 4;
        if (delta == 0) {
            long z = varint();
            lastId = (int) ((z >>> 1) ^ -(z & 1));
        } else {
            lastId += delta;
        }
        return lastId;
    }

    public boolean bool() {
        return type == CompactWriter.T_TRUE;
    }

    public int i8() throws IOException {
        return (byte) u8();
    }

    public long zigzag() throws IOException {
        long z = varint();
        return (z >>> 1) ^ -(z & 1);
    }

    public int i32() throws IOException {
        return (int) zigzag();
    }

    public double f64() throws IOException {
        if (p + 8 > end) throw truncated();
        long v = 0;
        for (int i = 7; i >= 0; i--) v = (v << 8) | (b[p + i] & 0xFF);   // little endian
        p += 8;
        return Double.longBitsToDouble(v);
    }

    public byte[] binary() throws IOException {
        long n = varint();
        if (n < 0 || n > end - p) throw truncated();
        byte[] r = new byte[(int) n];
        System.arraycopy(b, p, r, 0, r.length);
        p += r.length;
        return r;
    }

    public String string() throws IOException {
        long n = varint();
        if (n < 0 || n > end - p) throw truncated();
        String s = new String(b, p, (int) n, StandardCharsets.UTF_8);
        p += (int) n;
        return s;
    }

    /** Reads a list header: returns the size, leaves the element type in {@link #type}. */
    public int listBegin() throws IOException {
        int h = u8();
        type = h & 0x0F;
        int n = h >> 4;
        if (n == 15) {
            long l = varint();
            if (l < 0 || l > Integer.MAX_VALUE) throw truncated();
            n = (int) l;
        }
        return n;
    }

    /** Skips a value of the given type (a field this client does not know). */
    public void skip(int t) throws IOException {
        switch (t) {
            case CompactWriter.T_TRUE: case CompactWriter.T_FALSE: break;
            case CompactWriter.T_BYTE: u8(); break;
            case CompactWriter.T_I16: case CompactWriter.T_I32: case CompactWriter.T_I64: varint(); break;
            case CompactWriter.T_DOUBLE: f64(); break;
            case CompactWriter.T_BINARY: { long n = varint(); if (n < 0 || n > end - p) throw truncated(); p += (int) n; break; }
            case CompactWriter.T_LIST: case CompactWriter.T_SET: {
                int n = listBegin(); int et = type;
                for (int i = 0; i < n; i++) { if (et == CompactWriter.T_TRUE || et == CompactWriter.T_FALSE) u8(); else skip(et); }
                break;
            }
            case CompactWriter.T_MAP: {
                long n = varint();
                if (n > 0) {
                    int kv = u8(); int kt = kv >> 4, vt = kv & 0x0F;
                    for (long i = 0; i < n; i++) {
                        if (kt == CompactWriter.T_TRUE || kt == CompactWriter.T_FALSE) u8(); else skip(kt);
                        if (vt == CompactWriter.T_TRUE || vt == CompactWriter.T_FALSE) u8(); else skip(vt);
                    }
                }
                break;
            }
            case CompactWriter.T_STRUCT: {
                structBegin();
                while (nextField() != 0) skip(type);
                structEnd();
                break;
            }
            default: throw new IOException("unknown Thrift compact type " + t);
        }
    }

    /** Skips the field {@link #nextField()} just returned. */
    public void skipField() throws IOException {
        skip(type);
    }
}
