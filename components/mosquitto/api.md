# API Reference

## Header files

- [mosq_broker.h](#file-mosq_brokerh)

## File mosq_broker.h





## Structures and Types

| Type | Name |
| ---: | :--- |
| struct | [**mosq\_broker\_config**](#struct-mosq_broker_config) <br>_Mosquitto configuration structure._ |
| typedef int(\* | [**mosq\_connect\_cb\_t**](#typedef-mosq_connect_cb_t)  <br> |
| typedef void(\* | [**mosq\_message\_cb\_t**](#typedef-mosq_message_cb_t)  <br> |

## Functions

| Type | Name |
| ---: | :--- |
|  int | [**mosq\_broker\_run**](#function-mosq_broker_run) (struct [**mosq\_broker\_config**](#struct-mosq_broker_config) \*config) <br>_Start mosquitto broker._ |
|  void | [**mosq\_broker\_stop**](#function-mosq_broker_stop) (void) <br>_Stops running broker._ |

## Macros

| Type | Name |
| ---: | :--- |
| define  | [**MOSQ\_MAX\_INFLIGHT\_MESSAGES\_DEFAULT**](#define-mosq_max_inflight_messages_default)  20<br> |
| define  | [**MOSQ\_MAX\_QUEUED\_MESSAGES\_DEFAULT**](#define-mosq_max_queued_messages_default)  1000<br> |

## Structures and Types Documentation

### struct `mosq_broker_config`

_Mosquitto configuration structure._

ESP port of mosquittto supports only the options in this configuration structure.

Variables:

-  mosq\_connect\_cb\_t handle_connect_cb  <br>On connect callback. If configured, user function is called whenever a client attempts to connect. The callback receives client\_id, username, password, and password length. Return 0 to accept the connection, non-zero to reject it.

-  void(\* handle_message_cb  <br>On message callback. If configured, user function is called whenever mosquitto processes a message.

-  const char \* host  <br>Address on which the broker is listening for connections

-  int max_inflight_messages  <br>Max unacknowledged QoS&gt;0 messages in flight per client. 0 means use MOSQ\_MAX\_INFLIGHT\_MESSAGES\_DEFAULT (20). Must be &lt; 65535, otherwise mosq\_broker\_run() fails with MOSQ\_ERR\_INVAL.

-  uint32\_t max_packet_size  <br>Maximum MQTT packet size in bytes advertised to clients. 0 means unlimited (Mosquitto default). When set, must be &gt;= 20, otherwise mosq\_broker\_run() fails with MOSQ\_ERR\_INVAL.

-  size\_t max_queued_bytes  <br>Per-client limit on queued message payload bytes. 0 means unlimited (Mosquitto default). Used together with max\_queued\_messages when both are set.

-  int max_queued_messages  <br>Per-client limit on messages waiting to be sent / ACKed. Caps memory growth when a subscriber stalls (e.g. QoS 1 without PUBACK). 0 means use MOSQ\_MAX\_QUEUED\_MESSAGES\_DEFAULT (1000).

-  uint32\_t message_size_limit  <br>Maximum PUBLISH/Will payload size in bytes. 0 means unlimited (Mosquitto default). Prefer max\_packet\_size for new code; this mirrors Mosquitto's legacy option. Must be &lt;= 268435455 (MQTT\_MAX\_PAYLOAD), otherwise mosq\_broker\_run() fails with MOSQ\_ERR\_INVAL.

-  int port  <br>Port number of the broker to listen to

-  esp\_tls\_cfg\_server\_t \* tls_cfg  <br>ESP-TLS configuration (if TLS transport used) Please refer to the ESP-TLS official documentation for more details on configuring the TLS options. You can open the respective docs with this idf.py command: `idf.py docs -sp api-reference/protocols/esp_tls.html`

### typedef `mosq_connect_cb_t`

```c
typedef int(* mosq_connect_cb_t) (const char *client_id, const char *username, const char *password, int password_len);
```

### typedef `mosq_message_cb_t`

```c
typedef void(* mosq_message_cb_t) (char *client, char *topic, char *data, int len, int qos, int retain);
```


## Functions Documentation

### function `mosq_broker_run`

_Start mosquitto broker._
```c
int mosq_broker_run (
    struct mosq_broker_config *config
)
```


This API runs the broker in the calling thread and blocks until the mosquitto exits.



**Parameters:**


* `config` Mosquitto configuration structure


**Returns:**

int Exit code (0 on success)
### function `mosq_broker_stop`

_Stops running broker._
```c
void mosq_broker_stop (
    void
)
```


**Note:**

After calling this API, function mosq\_broker\_run() unblocks and returns.

## Macros Documentation

### define `MOSQ_MAX_INFLIGHT_MESSAGES_DEFAULT`

```c
#define MOSQ_MAX_INFLIGHT_MESSAGES_DEFAULT 20
```


Default max\_inflight\_messages when [**mosq\_broker\_config::max\_inflight\_messages**](#variable-max_inflight_messages) is 0
### define `MOSQ_MAX_QUEUED_MESSAGES_DEFAULT`

```c
#define MOSQ_MAX_QUEUED_MESSAGES_DEFAULT 1000
```


Default max\_queued\_messages when [**mosq\_broker\_config::max\_queued\_messages**](#variable-max_queued_messages) is 0
