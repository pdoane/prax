package org.prax.tls;

import android.net.http.X509TrustManagerExtensions;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.net.Socket;
import java.security.GeneralSecurityException;
import java.security.KeyStore;
import java.security.cert.CertPathValidatorException;
import java.security.cert.CertificateException;
import java.security.cert.CertificateExpiredException;
import java.security.cert.CertificateFactory;
import java.security.cert.CertificateNotYetValidException;
import java.security.cert.X509Certificate;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import javax.net.ssl.SSLEngine;
import javax.net.ssl.SSLSession;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509ExtendedTrustManager;
import javax.net.ssl.X509TrustManager;

/**
 * Verifies a server's certificates against the roots that the application trusts, which are the system's unless its
 * network security configuration says otherwise, and against further roots, its anchors. It verifies the chain alone:
 * whether the certificate names the server is for the connection to check.
 */
public class Trust extends X509ExtendedTrustManager {
    private final X509TrustManager platform;
    private final X509TrustManagerExtensions platformByHost;
    private final X509TrustManager anchored; // null without anchors

    /** Trusts `anchors`, DER certificates, besides the application's roots. Throws for one that is no certificate. */
    public Trust(byte[][] anchors) throws GeneralSecurityException, IOException {
        platform = managerOf(null);
        platformByHost = new X509TrustManagerExtensions(platform);
        if (anchors.length == 0) {
            anchored = null;
            return;
        }
        CertificateFactory factory = CertificateFactory.getInstance("X.509");
        KeyStore store = KeyStore.getInstance(KeyStore.getDefaultType());
        store.load(null, null);
        for (int i = 0; i < anchors.length; ++i) {
            store.setCertificateEntry("anchor" + i, factory.generateCertificate(new ByteArrayInputStream(anchors[i])));
        }
        anchored = managerOf(store);
    }

    /** Returns the system's manager of the roots in `store`, or of the application's roots for null. */
    private static X509TrustManager managerOf(KeyStore store) throws GeneralSecurityException {
        TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        factory.init(store);
        for (TrustManager manager : factory.getTrustManagers()) {
            if (manager instanceof X509TrustManager) {
                return (X509TrustManager) manager;
            }
        }
        throw new GeneralSecurityException("the system verifies no certificates");
    }

    /**
     * Verifies the chain of the server `host`, whose name the application's configuration may have roots of its own for.
     * Throws a CertificateException, the one that isExpired() is true of if either the application's roots or the
     * anchors give one.
     */
    protected final void verify(X509Certificate[] chain, String authType, String host) throws CertificateException {
        try {
            platformByHost.checkServerTrusted(chain, authType, host);
        } catch (CertificateException refusal) {
            if (anchored == null) {
                throw refusal;
            }
            try {
                anchored.checkServerTrusted(chain, authType);
            } catch (CertificateException second) {
                throw isExpired(refusal) ? refusal : second;
            }
        }
    }

    /** Returns true if a verification failed since a certificate of the chain is outside its validity. */
    public static boolean isExpired(Throwable failure) {
        for (Throwable cause = failure; cause != null; cause = cause.getCause()) {
            if (cause instanceof CertificateExpiredException || cause instanceof CertificateNotYetValidException) {
                return true;
            }
            if (cause instanceof CertPathValidatorException) {
                CertPathValidatorException.Reason reason = ((CertPathValidatorException) cause).getReason();
                if (reason == CertPathValidatorException.BasicReason.EXPIRED
                        || reason == CertPathValidatorException.BasicReason.NOT_YET_VALID) {
                    return true;
                }
            }
        }
        return false;
    }

    /** Verifies the chain of the server that `session`, which is in its handshake, connects to. */
    protected void checkServer(X509Certificate[] chain, String authType, SSLSession session)
            throws CertificateException {
        verify(chain, authType, session.getPeerHost());
    }

    @Override
    public void checkServerTrusted(X509Certificate[] chain, String authType, SSLEngine engine)
            throws CertificateException {
        checkServer(chain, authType, engine.getHandshakeSession());
    }

    @Override
    public void checkServerTrusted(X509Certificate[] chain, String authType, Socket socket)
            throws CertificateException {
        if (!(socket instanceof SSLSocket)) {
            throw new CertificateException("the connection is not one of TLS");
        }
        checkServer(chain, authType, ((SSLSocket) socket).getHandshakeSession());
    }

    @Override
    public void checkServerTrusted(X509Certificate[] chain, String authType) throws CertificateException {
        throw new CertificateException("a server's certificates are verified for its connection");
    }

    @Override
    public void checkClientTrusted(X509Certificate[] chain, String authType, SSLEngine engine)
            throws CertificateException {
        checkClientTrusted(chain, authType);
    }

    @Override
    public void checkClientTrusted(X509Certificate[] chain, String authType, Socket socket)
            throws CertificateException {
        checkClientTrusted(chain, authType);
    }

    @Override
    public void checkClientTrusted(X509Certificate[] chain, String authType) throws CertificateException {
        throw new CertificateException("a client verifies servers alone");
    }

    @Override
    public X509Certificate[] getAcceptedIssuers() {
        List<X509Certificate> issuers = new ArrayList<>(Arrays.asList(platform.getAcceptedIssuers()));
        if (anchored != null) {
            issuers.addAll(Arrays.asList(anchored.getAcceptedIssuers()));
        }
        return issuers.toArray(new X509Certificate[0]);
    }
}
