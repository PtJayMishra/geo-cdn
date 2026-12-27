#!/bin/sh
# Creates a self-signed certificate in /certs unless there is one already.
set -eu
if [ -e /certs/server.crt ] && [ -e /certs/server.key ]; then
    echo "using the certificate in /certs"
    exit 0
fi
umask 077
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc -days 365 \
    -subj /CN=localhost -addext subjectAltName=DNS:localhost,IP:127.0.0.1 \
    -keyout /certs/server.key -out /certs/server.crt 2>/dev/null
echo "created a self-signed certificate"
