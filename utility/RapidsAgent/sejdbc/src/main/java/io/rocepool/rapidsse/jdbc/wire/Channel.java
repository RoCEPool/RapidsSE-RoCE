package io.rocepool.rapidsse.jdbc.wire;

import java.io.BufferedInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;

/**
 * One TCP connection to a RapidsSE node: the welcome message, the 8-byte message header
 * (4 bytes total length, big endian; 1 byte message type; 3 bytes reserved) and the payloads.
 */
public final class Channel implements AutoCloseable {
    private static final byte[] WELCOME = "RapidsSE".getBytes(StandardCharsets.US_ASCII);
    /** a payload larger than this is read, but its buffer is not kept for the next message */
    private static final int KEEP = 4 << 20;

    private final Socket socket;
    private final InputStream in;
    private final OutputStream out;
    private byte[] payload = new byte[8192];
    private final byte[] header = new byte[8];
    /** set by {@link #read()} */
    public int length;

    public Channel(String host, int port, int connectTimeoutMillis, boolean tcpNoDelay) throws IOException {
        socket = new Socket();
        try {
            socket.setTcpNoDelay(tcpNoDelay);
            socket.setKeepAlive(true);
            socket.connect(new InetSocketAddress(host, port), connectTimeoutMillis);
            socket.setSoTimeout(connectTimeoutMillis);
            in = new BufferedInputStream(socket.getInputStream(), 64 * 1024);
            out = socket.getOutputStream();
            byte[] w = new byte[WELCOME.length];
            readFully(w, w.length);
            if (!java.util.Arrays.equals(w, WELCOME))
                throw new IOException("not a RapidsSE client port: the welcome message was '"
                        + new String(w, StandardCharsets.ISO_8859_1).replaceAll("[^\\x20-\\x7e]", "?") + "'");
        } catch (IOException | RuntimeException e) {
            try { socket.close(); } catch (IOException ignored) { }
            throw e;
        }
    }

    public void setReadTimeout(int millis) throws IOException {
        socket.setSoTimeout(millis);
    }

    public int getReadTimeout() throws IOException {
        return socket.getSoTimeout();
    }

    private void readFully(byte[] dst, int n) throws IOException {
        int got = 0;
        while (got < n) {
            int k = in.read(dst, got, n - got);
            if (k < 0) throw new EOFException("the RapidsSE server closed the connection");
            got += k;
        }
    }

    /** A writer that leaves room for the header; send it with {@link #send}. */
    public CompactWriter message() {
        return new CompactWriter(8);
    }

    public void send(int type, CompactWriter w) throws IOException {
        byte[] b = w.finish();
        int n = w.length();
        b[0] = (byte) (n >>> 24); b[1] = (byte) (n >>> 16); b[2] = (byte) (n >>> 8); b[3] = (byte) n;
        b[4] = (byte) type; b[5] = 0; b[6] = 0; b[7] = 0;
        out.write(b, 0, n);
        out.flush();
    }

    /** Reads the next message. @return its type; the payload is in {@link #reader()} */
    public int read() throws IOException {
        readFully(header, 8);
        long total = ((header[0] & 0xFFL) << 24) | ((header[1] & 0xFF) << 16) | ((header[2] & 0xFF) << 8) | (header[3] & 0xFF);
        if (total < 8 || total - 8 > Integer.MAX_VALUE - 16)
            throw new IOException("wireline message header with length " + total);
        length = (int) (total - 8);
        if (payload.length < length || (payload.length > KEEP && length <= 8192))
            payload = new byte[Math.max(length, 8192)];
        readFully(payload, length);
        return header[4] & 0xFF;
    }

    public CompactReader reader() {
        return new CompactReader(payload, 0, length);
    }

    public boolean isClosed() {
        return socket.isClosed();
    }

    @Override public void close() {
        try { socket.close(); } catch (IOException ignored) { }
    }
}
