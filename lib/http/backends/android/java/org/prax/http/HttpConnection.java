package org.prax.http;

import android.security.NetworkSecurityPolicy;
import android.system.ErrnoException;
import android.system.OsConstants;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.ConnectException;
import java.net.HttpURLConnection;
import java.net.NoRouteToHostException;
import java.net.ProtocolException;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.net.UnknownHostException;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.List;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLException;

/**
 * An exchange's connection, which the backend's native code runs on a thread of its own (http_android.cpp): each call
 * blocks until the system is through with it. Only cancel() is called from another thread.
 */
final class HttpConnection {
    // Why a call failed, with the values of PrNetError.
    private static final int NONE = 0;
    private static final int NAME_NOT_RESOLVED = 1;
    private static final int REFUSED = 2;
    private static final int UNREACHABLE = 3;
    private static final int TIMED_OUT = 4;
    private static final int RESET = 5;
    private static final int PROTOCOL = 6;
    private static final int BLOCKED = 7;
    private static final int IO = 8;

    /**
     * The longest content that the system keeps whole, so that it can send it again if a kept connection drops it. Longer
     * content goes out as it is written.
     */
    private static final int KEPT_CONTENT = 256 * 1024;

    // The fields that the system adds to a response to say how it came by it.
    private static final String SELECTED_PROTOCOL = "X-Android-Selected-Protocol";
    private static final String[] ADDED = {
        SELECTED_PROTOCOL, "X-Android-Response-Source", "X-Android-Sent-Millis", "X-Android-Received-Millis",
    };

    private final HttpURLConnection connection;
    private final boolean head;
    private OutputStream output;
    private InputStream input; // null for a response without content, or once it is read
    private volatile boolean finished;
    private volatile boolean cancelled;

    // What the last call did. Native code reads them.
    private final byte[] content = new byte[16 * 1024];
    private int status;
    private boolean http2;
    private int error = NONE;

    /**
     * Prepares a request with the `fields`, each a name and then its value, and `size` bytes of content, or -1 for a
     * request without. Nothing is sent yet. Throws for a request that the system does not send.
     */
    HttpConnection(HttpSource source, String url, String method, String[] fields, int size) throws IOException {
        connection = (HttpURLConnection) new URL(url).openConnection();
        if (source.factory != null && connection instanceof HttpsURLConnection) {
            ((HttpsURLConnection) connection).setSSLSocketFactory(source.factory);
        }
        head = method.equals("HEAD");
        connection.setRequestMethod(method);
        connection.setInstanceFollowRedirects(false);
        connection.setUseCaches(false);
        // The exchange times the rest itself, and cancels the connection, which a connection being made may not heed.
        connection.setConnectTimeout(source.timeout);
        // Unless the request says what it accepts, the system asks for gzip, and decodes it.
        connection.setRequestProperty("Accept-Encoding", "identity");
        boolean accepts = false;
        for (int i = 0; i < fields.length; i += 2) {
            if (!accepts && fields[i].equalsIgnoreCase("Accept-Encoding")) {
                accepts = true;
                connection.setRequestProperty(fields[i], fields[i + 1]);
            } else {
                connection.addRequestProperty(fields[i], fields[i + 1]);
            }
        }
        if (size >= 0) {
            connection.setDoOutput(true);
            if (size > KEPT_CONTENT) {
                connection.setFixedLengthStreamingMode(size);
            }
        }
    }

    /** Sends the bytes of `body` from `start` to `end` as the next of the request's content. Returns false on failure. */
    boolean write(ByteBuffer body, int start, int end) {
        try {
            if (!mayConnect()) {
                return false;
            }
            if (output == null) {
                output = connection.getOutputStream();
            }
            body.limit(end).position(start);
            while (body.hasRemaining()) {
                int size = Math.min(body.remaining(), content.length);
                body.get(content, 0, size);
                output.write(content, 0, size);
            }
            return true;
        } catch (IOException | RuntimeException failure) {
            error = errorOf(failure);
            return false;
        }
    }

    /**
     * Sends what is left of the request and waits for the response's head. Returns the response's fields, each a name and
     * then its value, or null on failure.
     */
    String[] respond() {
        try {
            if (!mayConnect()) {
                return null;
            }
            if (output != null) {
                output.close();
            }
            status = connection.getResponseCode();
            if (status < 100) {
                error = PROTOCOL;
                return null;
            }
            List<String> fields = new ArrayList<>();
            boolean empty = head || status == 204 || status == 304;
            // The status line is the field without a name.
            for (int i = 0; connection.getHeaderField(i) != null; ++i) {
                String name = connection.getHeaderFieldKey(i);
                String value = connection.getHeaderField(i);
                if (SELECTED_PROTOCOL.equals(name)) {
                    http2 = value.equals("h2");
                }
                if (name == null || isAdded(name)) {
                    continue;
                }
                empty |= name.equalsIgnoreCase("Content-Length") && value.trim().equals("0");
                fields.add(name);
                fields.add(value);
            }
            input = status >= 400 ? connection.getErrorStream() : connection.getInputStream();
            if (empty || input == null) {
                finish();
            }
            return fields.toArray(new String[0]);
        } catch (IOException | RuntimeException failure) {
            error = errorOf(failure);
            return null;
        }
    }

    /** Returns true if the response has content that read() has yet to end. */
    boolean hasContent() {
        return input != null;
    }

    /** Reads the next of the response's content into `content`. Returns its size, 0 at the end, or -1 on failure. */
    int read() {
        try {
            int size = input.read(content);
            if (size > 0) {
                return size;
            }
            finish();
            return 0;
        } catch (IOException | RuntimeException failure) {
            error = errorOf(failure);
            return -1;
        }
    }

    /** Closes the connection, from any thread, unless the response has ended, which left it for the next request. */
    void cancel() {
        cancelled = true;
        if (!finished) {
            connection.disconnect();
        }
    }

    /** Leaves the connection for the next request to its origin. */
    private void finish() throws IOException {
        finished = true;
        if (input != null) {
            input.close();
            input = null;
        }
    }

    /** Returns false once cancelled, and for a request in the clear that the application's configuration forbids. */
    private boolean mayConnect() {
        if (cancelled) {
            error = IO;
            return false;
        }
        URL url = connection.getURL();
        if (url.getProtocol().equals("http")
                && !NetworkSecurityPolicy.getInstance().isCleartextTrafficPermitted(url.getHost())) {
            error = BLOCKED;
            return false;
        }
        return true;
    }

    private static boolean isAdded(String name) {
        for (String added : ADDED) {
            if (added.equals(name)) {
                return true;
            }
        }
        return false;
    }

    /** Returns what `failure` means, by the system's error that caused it, if there is one. */
    private static int errorOf(Throwable failure) {
        for (Throwable cause = failure; cause != null; cause = cause.getCause()) {
            if (cause instanceof ErrnoException) {
                int number = ((ErrnoException) cause).errno;
                if (number == OsConstants.ECONNREFUSED) {
                    return REFUSED;
                }
                if (number == OsConstants.ENETUNREACH || number == OsConstants.EHOSTUNREACH) {
                    return UNREACHABLE;
                }
                if (number == OsConstants.ETIMEDOUT) {
                    return TIMED_OUT;
                }
                if (number == OsConstants.ECONNRESET || number == OsConstants.EPIPE
                        || number == OsConstants.ECONNABORTED) {
                    return RESET;
                }
            }
            if (cause instanceof EOFException) {
                return RESET;
            }
        }
        if (failure instanceof UnknownHostException) {
            return NAME_NOT_RESOLVED;
        }
        if (failure instanceof SocketTimeoutException) {
            return TIMED_OUT;
        }
        if (failure instanceof NoRouteToHostException) {
            return UNREACHABLE;
        }
        if (failure instanceof ConnectException) {
            return REFUSED;
        }
        // The system says so of a connection that ended before its content did, as of a message that is malformed.
        String message = failure.getMessage();
        if (message != null && message.startsWith("unexpected end of stream")) {
            return RESET;
        }
        return failure instanceof SSLException || failure instanceof ProtocolException ? PROTOCOL : IO;
    }
}
