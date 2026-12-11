# ESP32 libwebsockets Port

This is a lightweight port of the libwebsockets library designed to run on the ESP32. It provides WebSocket client functionalities.

## Supported Options

The ESP-IDF port of libwebsockets supports a set of common WebSocket configurations for clients. These options can be configured through a structure passed to the `lws_create_context()` function.

Key features supported:
- WebSocket with optional SSL/TLS
- HTTP/1.1 client support

## Memory Footprint Considerations

The memory consumption primarily depends on the number of concurrent connections and the selected options for WebSocket frames, protocol handling, and SSL/TLS features. It consumes approximately 300 kB of program memory.

### Client:
The values bellow were extracted from the client example (./examples/client/main/lws-client.c)
- **Initial Memory Usage**: ~8 kB of heap on startup
- **Connected Memory Usage Over TLS**: ~35.3 kB of heap after connected to a server
- **Connected Memory Usage Over TCP (Plain)**: ~4.5 kB of heap after connected to a server

#### When configuring a WebSocket client, ensure that you have enough heap space to handle the desired number of concurrent client connections.
#### SSL/TLS configurations may require additional memory overhead, depending on the certificate size and cryptographic settings.

## Build Options

`menuconfig` → *Component config* → *libwebsockets* selects which parts of libwebsockets
are built. The defaults reproduce this component's previous build, so an application
that sets nothing gets the same library as before. An application that only makes
outgoing connections can turn off the server role, HTTP/2 and Secure Streams to save
flash; see `examples/client/sdkconfig.ci.client_only`.

Other libwebsockets options keep their defaults; set one as a CMake cache variable, for
example `idf.py -DLWS_WITH_CBOR=ON build`. If libwebsockets overrides one of the options
above, because the platform or another option requires it, the configure step prints a
warning naming it.

## Linux Target

The component also builds for the ESP-IDF `linux` target (the host). There, lws uses
the host's sockets instead of lwip, so it needs `CONFIG_LWIP_ENABLE=n`. That is
ESP-IDF's default on `linux`, and the build stops with an error if lwip is enabled.
See [examples/linux](examples/linux).
