# Security

This document is the threat model that the library defends against. A defense that answers no threat here is not
part of the library: it costs code and review, and protects nothing.

## Adversaries

- **Hostile content.** A message, a web page, an image, a font or any other document may be written to attack the
  library that reads it.
- **A hostile server.** A server that the user connects to, such as a mail or web server, may be malicious or
  compromised. It may send anything that its protocol allows and anything that it does not.
- **A network attacker.** Anyone between the user and a server may read, change, drop, replay or inject traffic.

Out of scope: a local attacker who can read the process's memory or the user's files. Such an attacker can already
read every secret while it is in use, so the library does not try to hide secrets from them, for example by
overwriting memory.

## Requirements

- **Parsing.** Every parser of input from an adversary reads any byte sequence. It fails with an error on malformed
  input. It never crashes, reads or writes out of bounds, or uses memory or time out of proportion to its input.
- **Transport.** A connection that is meant to be secure is secure before any secret or private data is sent over it.
  A server's certificate is verified for its name. A network attacker cannot make the library fall back to plaintext,
  for example by stripping STARTTLS, and cannot inject plaintext that is then read as if it came over TLS.
- **Commands and headers.** Data that the library places in a protocol command, a message header or a URL is encoded
  so that it cannot end the command or the header, or start another.
- **Content.** Content from an adversary runs no script that the user did not allow, and reaches the network only as
  the user allows. Requests that such content makes reach only public addresses, never the user's machine or private
  network.
- **Secrets.** Passwords and tokens go only to the servers that they belong to, over secure connections. They never
  appear in logs, traces or error messages.
- **Resources.** An adversary cannot make the library wait forever (`docs/net.md`, Peers), fill memory without bound,
  or fill the disk beyond the limits that the user set (`docs/storage.md`).
