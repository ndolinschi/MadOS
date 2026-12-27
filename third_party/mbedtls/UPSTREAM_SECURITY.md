# mbedTLS in Henge/MadOS

Vendored revision: **3.6.2** (`third_party/mbedtls/include/mbedtls/build_info.h`).

Used only by the iOS **restore** static library build (`tools/build_ios_restore.sh`), not by the guest network path on device. TLS for iOS restore still uses the platform URL stack (`host/curl_shim.m`); keep this tree updated when refreshing idevicerestore or restore tooling.