# mbedTLS in Henge/MadOS

Vendored revision: **3.6.2** (`third_party/mbedtls/include/mbedtls/build_info.h`).

Used only by the iOS **restore** static library build (`tools/build_ios_restore.sh`), not by the guest network path on device. TLS for iOS restore still uses the platform URL stack (`host/curl_shim.m`).

**Refresh policy:** When bumping idevicerestore or addressing mbedTLS advisories, replace this tree from the upstream 3.6.x LTS tarball and re-run `make test-restore-bounds` on macOS. A full vendored bump is not done in the security PR (large diff); track [mbedTLS security advisories](https://mbedtls.readthedocs.io/en/latest/security-advisories/).