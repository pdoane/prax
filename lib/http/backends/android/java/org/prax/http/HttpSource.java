package org.prax.http;

import java.io.IOException;
import java.security.GeneralSecurityException;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocketFactory;
import javax.net.ssl.TrustManager;
import org.prax.tls.Trust;

/** What the connections of a source share, which the system also shares its kept connections by. */
final class HttpSource {
    /** The factory of connections that trust the source's anchors, or null for the system's. */
    final SSLSocketFactory factory;

    final int timeout;

    /** Trusts `anchors`, DER certificates, besides the application's roots. Throws for one that is no certificate. */
    HttpSource(byte[][] anchors, int timeout) throws GeneralSecurityException, IOException {
        this.timeout = timeout;
        if (anchors.length == 0) {
            factory = null;
            return;
        }
        SSLContext context = SSLContext.getInstance("TLS");
        context.init(null, new TrustManager[] {new Trust(anchors)}, null);
        factory = context.getSocketFactory();
    }
}
