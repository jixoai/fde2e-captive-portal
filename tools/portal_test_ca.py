"""Create a disposable CA and a short-lived HTTPS identity for portal.test only."""
import json
from pathlib import Path
from datetime import datetime, timedelta, timezone
from tempfile import TemporaryDirectory
import ssl
import subprocess

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build' / 'venue-test'
HOST = 'portal.test'
HEADER = OUT / 'portal-test.h'
PUBLIC = OUT / 'Portal-Test-CA.cer'


def identity():
    now = datetime.now(timezone.utc)
    def builder(name, key, issuer, days):
        return (x509.CertificateBuilder().subject_name(name).issuer_name(issuer)
                .public_key(key.public_key()).serial_number(x509.random_serial_number())
                .not_valid_before(now - timedelta(hours=12))
                .not_valid_after(now + timedelta(days=days)))

    ca_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    ca_name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME,
                          'ESP32 Portal Test CA ' + now.strftime('%Y%m%d-%H%M'))])
    ca = (builder(ca_name, ca_key, ca_name, 31)
          .add_extension(x509.BasicConstraints(ca=True, path_length=0), True)
          .add_extension(x509.KeyUsage(False, False, False, False, False, True, True, False, False), True)
          .add_extension(x509.SubjectKeyIdentifier.from_public_key(ca_key.public_key()), False)
          .add_extension(x509.NameConstraints([x509.DNSName(HOST)], None), True)
          .sign(ca_key, hashes.SHA256()))
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, HOST)])
    leaf = (builder(name, key, ca_name, 30)
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), True)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName(HOST)]), False)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), False)
            .add_extension(x509.KeyUsage(True, False, True, False, False, False, False, False, False), True)
            .add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()), False)
            .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), False)
            .sign(ca_key, hashes.SHA256()))
    # The CA signing key never leaves this function.
    return ca, leaf.public_bytes(serialization.Encoding.PEM), key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.TraditionalOpenSSL,
        serialization.NoEncryption())


def verify(ca, cert, key):
    server = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    with TemporaryDirectory(dir=OUT) as tmp:
        combined = Path(tmp) / 'identity.pem'
        combined.write_bytes(cert + key)
        server.load_cert_chain(str(combined))
    client = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    client.load_verify_locations(cadata=ca.public_bytes(serialization.Encoding.DER))
    def handshake(host):
        ci, co, si, so = [ssl.MemoryBIO() for _ in range(4)]
        c = client.wrap_bio(ci, co, server_hostname=host)
        s = server.wrap_bio(si, so, server_side=True)
        for _ in range(12):
            complete = True
            for side, outgoing, incoming in [(c, co, si), (s, so, ci)]:
                try:
                    side.do_handshake()
                except ssl.SSLWantReadError:
                    complete = False
                if outgoing.pending:
                    incoming.write(outgoing.read())
            if complete:
                return
        raise RuntimeError('TLS handshake did not finish')
    handshake(HOST)
    try:
        handshake('different.test')
    except ssl.SSLCertVerificationError:
        return
    raise RuntimeError('Unexpected certificate name match')


def main():
    for path in [HEADER, PUBLIC, OUT / 'sdkconfig', OUT / 'fde2e_portal.bin']:
        subprocess.run(['git', 'check-ignore', '--quiet', str(path.relative_to(ROOT))],
                       cwd=ROOT, check=True)
    OUT.mkdir(parents=True, exist_ok=True)
    if HEADER.exists() or PUBLIC.exists():
        if not HEADER.exists() or not PUBLIC.exists():
            raise SystemExit('Missing part of the test identity. Move the previous test directory before regenerating.')
        ca = x509.load_der_x509_certificate(PUBLIC.read_bytes())
        data = [json.loads(line.split(' = ', 1)[1].rstrip(';')).encode('ascii')
                for line in HEADER.read_text('ascii').splitlines() if line.startswith('static const')]
        cert, key = data
    else:
        ca, cert, key = identity()
        verify(ca, cert, key)
        contents = ['#pragma once']
        for name, value in [('test_server_cert', cert), ('test_server_key', key)]:
            contents.append('static const unsigned char ' + name + '[] = ' + json.dumps(value.decode('ascii')) + ';')
        with HEADER.open('x', encoding='ascii') as f:
            f.write('\n'.join(contents) + '\n')
        with PUBLIC.open('xb') as f:
            f.write(ca.public_bytes(serialization.Encoding.DER))
    verify(ca, cert, key)
    leaf = x509.load_pem_x509_certificate(cert)
    expires = (leaf.not_valid_after_utc if hasattr(leaf, 'not_valid_after_utc')
               else leaf.not_valid_after.replace(tzinfo=timezone.utc))
    print('TLS test OK, distinct hostname rejected. Valid until', expires.isoformat())
    print('Public CA file', PUBLIC)
    print('CA SHA256', ca.fingerprint(hashes.SHA256()).hex(':').upper())


if __name__ == '__main__':
    main()
