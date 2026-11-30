"""Legt Zertifikat und Schlüssel für den Messclient an (auf dem Desktop-Rechner ausführen).

Aufruf: python make_client_cert.py [--dir ~/gateway-client]

Schreibt in den Zielordner, außerhalb des Repositorys:
  client_cert.der   selbst signiertes Zertifikat (RSA 2048, SHA-256, 5 Jahre) mit der
                    ApplicationUri des Messclients im SAN (muss zu measure_client.py passen)
  client_key.pem    privater Schlüssel dazu

Das Zertifikat muss danach auf dem Pi in ~/gateway-pki/trusted/ liegen, sonst weist das
Gateway den Client mit BadSecurityChecksFailed ab. Vorhandene Dateien werden nicht überschrieben.
"""
import argparse
import datetime
import socket
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

# Muss mit APPLICATION_URI in measure_client.py übereinstimmen
APPLICATION_URI = "urn:ba-retrofit-gateway:measure-client"


def main():
    parser = argparse.ArgumentParser(description="Create the certificate of the measurement client")
    parser.add_argument("--dir", default=str(Path.home() / "gateway-client"),
                        help="target folder (default: ~/gateway-client)")
    args = parser.parse_args()

    folder = Path(args.dir).expanduser()
    cert_path = folder / "client_cert.der"
    key_path = folder / "client_key.pem"
    if cert_path.exists() or key_path.exists():
        raise SystemExit(f"{folder} already contains a certificate or key, nothing changed")
    folder.mkdir(parents=True, exist_ok=True)

    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    hostname = socket.gethostname()
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "Retrofit-Gateway measurement client"),
                      x509.NameAttribute(NameOID.ORGANIZATION_NAME, "BA Retrofit-Gateway")])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (
        x509.CertificateBuilder()
        .subject_name(name)
        .issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(minutes=5))
        .not_valid_after(now + datetime.timedelta(days=1825))
        .add_extension(x509.SubjectAlternativeName([
            x509.UniformResourceIdentifier(APPLICATION_URI), x509.DNSName(hostname)]), critical=False)
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(x509.KeyUsage(digital_signature=True, content_commitment=True,
                                     key_encipherment=True, data_encipherment=True,
                                     key_agreement=False, key_cert_sign=False, crl_sign=False,
                                     encipher_only=False, decipher_only=False), critical=True)
        .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CLIENT_AUTH,
                                              ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
        .sign(key, hashes.SHA256())
    )

    cert_path.write_bytes(cert.public_bytes(serialization.Encoding.DER))
    key_path.write_bytes(key.private_bytes(serialization.Encoding.PEM,
                                           serialization.PrivateFormat.PKCS8,
                                           serialization.NoEncryption()))
    print(f"wrote {cert_path}")
    print(f"wrote {key_path}")
    print("copy the certificate to the gateway, e.g.:")
    print(f'  scp "{cert_path}" oberndt@192.168.0.110:~/gateway-pki/trusted/measure_client.der')


if __name__ == "__main__":
    main()
