package org.prax.tls;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;
import java.util.Collections;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SNIHostName;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.SSLEngineResult;
import javax.net.ssl.SSLException;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSession;
import javax.net.ssl.TrustManager;

/**
 * A session's SSLEngine, which the backend's native code moves bytes through (tls_android.cpp). The buffers are the
 * native code's memory: `incoming`, the session's own, holds what the transport received, `outgoing` takes what is to
 * go to it, and `plain` holds the plaintext of a call. The last two are the source's, and a call leaves nothing in them
 * for the next.
 */
final class TlsEngine {
    // What a call did, which tls_android.cpp names alike. AGAIN means that another call may do more without more bytes.
    private static final int AGAIN = 1;
    private static final int OPENED = 2;
    private static final int ENDED = 4;
    private static final int FAILED = 8;

    // Why the session failed, with the values of PrTlsFailure.
    private static final int NONE = 0;
    private static final int UNTRUSTED = 1;
    private static final int EXPIRED = 2;
    private static final int NAME_MISMATCH = 3;
    private static final int HANDSHAKE = 4;
    private static final int PROTOCOL = 6;

    private static final ByteBuffer EMPTY = ByteBuffer.allocate(0);

    private final SSLEngine engine;
    private final ByteBuffer incoming;
    private final ByteBuffer outgoing;
    private final ByteBuffer plain;
    private boolean opened;

    // What the last call read of its input, and wrote to `outgoing` and `plain`, in bytes. Native code reads them.
    private int consumed;
    private int sent;
    private int received;
    private int failure = NONE;

    /**
     * Makes the client's end of a session with the server `name`, which is sent to the server unless it is an address.
     * Throws for a name that is no domain name, and for an anchor that is no certificate.
     */
    TlsEngine(String name, boolean address, String[] protocols, byte[][] anchors, ByteBuffer incoming,
            ByteBuffer outgoing, ByteBuffer plain) throws GeneralSecurityException, IOException {
        this.incoming = incoming;
        this.outgoing = outgoing;
        this.plain = plain;
        SSLContext context = SSLContext.getInstance("TLS");
        context.init(null, new TrustManager[] {new Verifier(name, anchors)}, null);
        engine = context.createSSLEngine();
        engine.setUseClientMode(true);
        SSLParameters parameters = engine.getSSLParameters();
        parameters.setProtocols(new String[] {"TLSv1.2", "TLSv1.3"});
        parameters.setApplicationProtocols(protocols);
        if (!address) {
            // From bytes, a name may have an underscore, as a host's may.
            parameters.setServerNames(
                    Collections.singletonList(new SNIHostName(name.getBytes(StandardCharsets.UTF_8))));
        }
        engine.setSSLParameters(parameters);
    }

    /** Verifies the session's server, its chain and its name, during the handshake, and keeps why it refuses one. */
    private final class Verifier extends Trust {
        private final String name;

        Verifier(String name, byte[][] anchors) throws GeneralSecurityException, IOException {
            super(anchors);
            this.name = name;
        }

        @Override
        protected void checkServer(X509Certificate[] chain, String authType, SSLSession session)
                throws CertificateException {
            try {
                verify(chain, authType, name);
            } catch (CertificateException refusal) {
                failure = isExpired(refusal) ? EXPIRED : UNTRUSTED;
                throw refusal;
            }
            if (!HttpsURLConnection.getDefaultHostnameVerifier().verify(name, session)) {
                failure = NAME_MISMATCH;
                throw new CertificateException("the certificate does not name " + name);
            }
        }
    }

    /** Starts the handshake, whose first step a call of step() takes. Returns what it did. */
    int start() {
        begin();
        try {
            engine.beginHandshake();
            return AGAIN;
        } catch (SSLException | RuntimeException refusal) {
            return fail();
        }
    }

    /**
     * Takes the session's next step: a part of the handshake, or the next record of `incoming`'s bytes from `start` to
     * `end`. Returns what it did.
     */
    int step(int start, int end) {
        begin();
        try {
            switch (engine.getHandshakeStatus()) {
                case NEED_TASK:
                    for (Runnable task = engine.getDelegatedTask(); task != null; task = engine.getDelegatedTask()) {
                        task.run();
                    }
                    return AGAIN;
                case NEED_WRAP: {
                    SSLEngineResult result = engine.wrap(EMPTY, outgoing);
                    sent = outgoing.position();
                    int did = openedBy(result);
                    return result.getStatus() == SSLEngineResult.Status.CLOSED ? did : did | AGAIN;
                }
                default:
                    break;
            }
            incoming.limit(end).position(start);
            plain.clear();
            SSLEngineResult result = engine.unwrap(incoming, plain);
            consumed = incoming.position() - start;
            received = plain.position();
            int did = openedBy(result);
            // A status of CLOSED may mean the session's own close_notify, which leaves the server's bytes to read.
            if (engine.isInboundDone()) {
                return did | ENDED;
            }
            // Without a whole record, the engine waits for the transport, unless it is its own turn.
            boolean moved = consumed != 0 || received != 0
                    || result.getHandshakeStatus() == SSLEngineResult.HandshakeStatus.NEED_WRAP
                    || result.getHandshakeStatus() == SSLEngineResult.HandshakeStatus.NEED_TASK;
            return moved ? did | AGAIN : did;
        } catch (SSLException | RuntimeException refusal) {
            return fail();
        }
    }

    /** Encrypts a record of the first `size` bytes of `plain`, and returns what it did. */
    int write(int size) {
        begin();
        plain.clear().limit(size);
        try {
            engine.wrap(plain, outgoing);
            consumed = plain.position();
            sent = outgoing.position();
            return consumed != 0 || sent != 0 ? AGAIN : fail();
        } catch (SSLException | RuntimeException refusal) {
            return fail();
        }
    }

    /** Writes the close_notify alert, unless the session sent one. */
    void close() {
        begin();
        engine.closeOutbound();
        flush();
    }

    /** Returns true if the session runs TLS 1.3, and false for TLS 1.2. */
    boolean isTls13() {
        return engine.getSession().getProtocol().equals("TLSv1.3");
    }

    /** Returns the application protocol that the server chose, which is empty for none. */
    String protocol() {
        return engine.getApplicationProtocol();
    }

    private void begin() {
        consumed = 0;
        sent = 0;
        received = 0;
        outgoing.clear();
    }

    private int openedBy(SSLEngineResult result) {
        if (opened || result.getHandshakeStatus() != SSLEngineResult.HandshakeStatus.FINISHED) {
            return 0;
        }
        opened = true;
        return OPENED;
    }

    /** Fails the session, and writes the alert that tells the server why, if the engine has one. */
    private int fail() {
        if (failure == NONE) {
            failure = opened ? PROTOCOL : HANDSHAKE;
        }
        consumed = 0;
        received = 0;
        outgoing.clear();
        flush();
        return FAILED;
    }

    /** Writes what the engine has left to send. */
    private void flush() {
        try {
            for (int before = -1; before != outgoing.position() && !engine.isOutboundDone();) {
                before = outgoing.position();
                engine.wrap(EMPTY, outgoing);
            }
        } catch (SSLException | RuntimeException refusal) {
            // The session is over, and has nothing more to say.
        }
        sent = outgoing.position();
    }
}
