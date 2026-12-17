#pragma once
/**
 *   PsychicMqttClient
 *
 *   Fully featured async MQTT 3.1.1 client for ESP32 with support for SSL/TLS
 *   and MQTT over WS. Uses the ESP-IDF MQTT client library under the hood and
 *   adds a powerful but easy to use API on top of it. Supports MQTT over TCP,
 *   SSL with mbedtls, MQTT over Websocket and MQTT over Websocket Secure.
 *   https://github.com/theelims/PsychicMqttClient
 *
 *   MIT License
 *
 *   Copyright (c) 2024 elims
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy
 *   of this software and associated documentation files (the "Software"), to deal
 *   in the Software without restriction, including without limitation the rights
 *   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *   copies of the Software, and to permit persons to whom the Software is
 *   furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all
 *   copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 *   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 *   SOFTWARE.
 */

#include <functional>

#include "Arduino.h"
#include "mqtt_client.h"
#include "esp_crt_bundle.h"

#define PSYCHIC_MQTT_CLIENT_VERSION_STR "0.2.2"
#define PSYCHIC_MQTT_CLIENT_VERSION_MAJOR 0
#define PSYCHIC_MQTT_CLIENT_VERSION_MINOR 2
#define PSYCHIC_MQTT_CLIENT_VERSION_PATCH 2

#ifndef ARDUINO_ARCH_ESP32
#error "This library only supports boards with an ESP32 processor."
#endif

// user callbacks
typedef std::function<void(bool sessionPresent)> OnConnectUserCallback;
typedef std::function<void(bool sessionPresent)> OnDisconnectUserCallback;
typedef std::function<void(int msgId)> OnSubscribeUserCallback;
typedef std::function<void(int msgId)> OnUnsubscribeUserCallback;
typedef std::function<void(char *topic, char *payload, int retain, int qos, bool dup)> OnMessageUserCallback;
typedef std::function<void(int msgId)> OnPublishUserCallback;
typedef std::function<void(esp_mqtt_error_codes_t error)> OnErrorUserCallback;

// Fixed caps sized for MeshCore's usage patterns. All callback and subscription
// storage is inline in the client object — zero dynamic allocation on register.
#ifndef PSYCHIC_MAX_CONNECT_CB
#define PSYCHIC_MAX_CONNECT_CB 4
#endif
#ifndef PSYCHIC_MAX_DISCONNECT_CB
#define PSYCHIC_MAX_DISCONNECT_CB 4
#endif
#ifndef PSYCHIC_MAX_SUBSCRIBE_CB
#define PSYCHIC_MAX_SUBSCRIBE_CB 2
#endif
#ifndef PSYCHIC_MAX_UNSUBSCRIBE_CB
#define PSYCHIC_MAX_UNSUBSCRIBE_CB 2
#endif
#ifndef PSYCHIC_MAX_MESSAGE_CB
#define PSYCHIC_MAX_MESSAGE_CB 4
#endif
#ifndef PSYCHIC_MAX_PUBLISH_CB
#define PSYCHIC_MAX_PUBLISH_CB 2
#endif
#ifndef PSYCHIC_MAX_ERROR_CB
#define PSYCHIC_MAX_ERROR_CB 4
#endif
#ifndef PSYCHIC_MAX_TOPIC_LEN
#define PSYCHIC_MAX_TOPIC_LEN 128
#endif

typedef struct
{
    char topic[PSYCHIC_MAX_TOPIC_LEN];
    int qos;
    OnMessageUserCallback callback;
    bool has_topic; // false = match all topics (onMessage)
    bool used;
} OnMessageUserCallback_t;

/**
 * @class PsychicMqttClient
 * @brief A class that wraps the ESP-IDF MQTT client and provides a more user friendly interface.
 * The API is very similar to AsyncMqttClient for the ESP32 by Marvin Roger, so that this library can
 * be used as a almost drop-in replacement.
 */
class PsychicMqttClient
{
public:
    /**
     * @brief Constructs a new instance of the PsychicMqttClient class.
     */
    PsychicMqttClient();

    /**
     * @brief Destroys the instance of the PsychicMqttClient class.
     */
    ~PsychicMqttClient();

    /**
     * @brief Sets the keep alive interval in seconds for the MQTT connection.
     *
     * @param keepAlive The keep alive interval in seconds. Defaults to 120.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setKeepAlive(int keepAlive = 120);

    /**
     * @brief Sets the auto reconnect flag for the MQTT connection.
     *
     * @param reconnect The auto reconnect flag. Defaults to true.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setAutoReconnect(bool reconnect = true);

    /**
     * @brief Sets the network operation timeout in milliseconds. esp-mqtt aborts a
     * network read/write (including a synchronous publish's socket write) if it does
     * not complete within this window. A lower value bounds how long a synchronous
     * QoS0 publish can block on a stalled/half-open socket before failing and letting
     * the slot flip to disconnected. esp-mqtt's default is 10000.
     *
     * @param timeoutMs Network timeout in milliseconds.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setNetworkTimeout(int timeoutMs);

    /**
     * @brief Sets the retransmit timeout for unacknowledged QoS 1/2 messages.
     * esp-mqtt resends an unacked PUBLISH (DUP flag set) every time this
     * timeout elapses, so a value shorter than the broker's ack latency
     * produces byte-identical duplicates on the wire.
     *
     * @param timeoutMs Retransmit timeout in milliseconds. esp-mqtt's default is 1000.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setMessageRetransmitTimeout(int timeoutMs);

    /**
     * @brief Sets the client ID for the MQTT connection.
     *
     * @param clientId The client ID. Defaults to ESP32_%CHIPID% where
     * %CHIPID% are the last 3 bytes of MAC address in hex format.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setClientId(const char *clientId);

    /**
     * @brief Sets the clean session flag for the MQTT connection.
     *
     * @param cleanSession The clean session flag. Defaults to true.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setCleanSession(bool cleanSession = true);

    /**
     * @brief Sets the size for the MQTT send/receive buffer. If messages exceed
     * the buffer size, the message will be split into multiple chunks. Received m
     * essages will be assembled into the original message.
     *
     * @param bufferSize The buffer size in bytes. Defaults to 1024.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setBufferSize(int bufferSize = 1024);

    /**
     * @brief Sets the task stack size and priority for the MQTT client task.
     *
     * @param stackSize The task stack size in bytes. Defaults to 6144.
     * @param prio The task priority. Defaults to 5.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setTaskStackAndPriority(int stackSize, int prio);

    /**
     * @brief Sets the CA root certificate for the MQTT server.
     *
     * @param cert The certificate in PEM or DER format.
     * @param certLen optional length of the certificate shouldn't cert be null-terminated.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setCACert(const char *rootCA, size_t rootCALen = 0);

    /**
     * @brief Sets a CA root certificate bundle for the MQTT server. Use this
     * method if you have multiple CA root certificates and this is the only place
     * using SSL/TLS. Otherwise use attachArduinoCACertBundle() to attach an existing
     * certificate bundle.
     *
     * @param bundle The certificate bundle in PEM or DER format.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setCACertBundle(const uint8_t *bundle, size_t bundleLen = 0);

    /**
     * @brief Attaches an existing CA root certificate bundle for the MQTT server. Like if you
     * already use WiFiClientSecure and want to use the same CA root certificate bundle for MQTT.
     *
     * @param attach Whether to attach or detach the CA root certificate bundle. Defaults to true.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &attachArduinoCACertBundle(bool attach = true);

    /**
     * @brief Sets the credentials for the MQTT connection.
     *
     * @param username The username for the MQTT connection. Defaults to nullptr.
     * @param password The password for the MQTT connection. Defaults to nullptr.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setCredentials(const char *username, const char *password = nullptr);

    /**
     * @brief Authenticate via mutual X.509 certificate.
     *
     * @param clientCert The X.509 certificate issued from the same CA as the server cert.
     * @param clientKey The private key for the X.509 certificate.
     * @param clientCertLen Optional length of the client certificate. If the certificate is not null-terminated.
     * @param clientKeyLen Optional length of the client key. If the key is not null-terminated.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setClientCertificate(const char *clientCert, const char *clientKey, size_t clientCertLen = 0,
        size_t clientKeyLen = 0);

    /**
     * @brief Sets the last will and testament for the MQTT connection.
     *
     * @param topic The topic for the last will and testament.
     * @param qos The QoS level for the last will and testament.
     * @param retain The retain flag for the last will and testament.
     * @param payload The payload for the last will and testament. Defaults to nullptr.
     * @param length The length of the payload for the last will and testament. Defaults to 0.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setWill(const char *topic, uint8_t qos, bool retain, const char *payload = nullptr, int length = 0);

    /**
     * @brief Sets the MQTT server URI. Supports mqtt://, mqtts:// and ws://, wss:// as
     * transport protocols. Fully supports SSL/TLS.
     *
     * Example: mqtt://162.168.10.1
     *          mqtt://mqtt.eclipseprojects.io
     *          mqtt://mqtt.eclipseprojects.io:1884
     *          mqtt://username:password@mqtt.eclipseprojects.io:1884
     *          mqtts://mqtt.eclipseprojects.io
     *          mqtts://mqtt.eclipseprojects.io:8884
     *          ws://mqtt.eclipseprojects.io:80/mqtt
     *          wss://mqtt.eclipseprojects.io:443/mqtt
     *
     * @param uri The MQTT server URI.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setServer(const char *uri);

    /**
     * @brief Registers a callback function to be called when the MQTT client is connected.
     *
     * @param callback The callback function with the signature void(bool sessionPresent) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onConnect(OnConnectUserCallback callback);

    /**
     * @brief Registers a callback function to be called when the MQTT client is disconnected.
     *
     * @param callback The callback function with the signature void(bool sessionPresent) to
     * be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onDisconnect(OnDisconnectUserCallback callback);

    /**
     * @brief Registers a callback function to be called when a topic is subscribed.
     *
     * @param callback The callback function with the signature void(int msgId) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onSubscribe(OnSubscribeUserCallback callback);

    /**
     * @brief Registers a callback function to be called when a topic is unsubscribed.
     *
     * @param callback The callback function with the signature void(int msgId) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onUnsubscribe(OnUnsubscribeUserCallback callback);

    /**
     * @brief Registers a callback function to be called when a message is received.
     * Multipart messages will be reassembled into the original message.
     *
     * @param callback The callback function with the signature void(char *topic,
     * char *payload, int msgId, int retain, int qos, bool dup) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onMessage(OnMessageUserCallback callback);

    /**
     * @brief Registers a callback function to be called when a message is
     * received on a specific topic. Multipart messages will be
     * reassembled into the original message. Fully supports MQTT Wildcards.
     * Will automatically subscribe to all topics once the client is connected.
     *
     * @param topic The topic to listen for. MQTT Wildcards are fully supported.
     * @param qos The QoS level to listen for.
     * @param callback The callback function with the signature void(char *topic,
     * char *payload, int msgId, int retain, int qos, bool dup) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onTopic(const char *topic, int qos, OnMessageUserCallback callback);

    /**
     * @brief Registers a callback function to be called when a message is published.
     *
     * @param callback The callback function with the signature void(int msgId) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onPublish(OnPublishUserCallback callback);

    /**
     * @brief Registers a callback function to be called when an error occurs.
     *
     * @param callback The callback function with the signature void(esp_mqtt_error_codes_t error) to be registered.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &onError(OnErrorUserCallback callback);

    /**
     * @brief Checks if the MQTT client is connected.
     *
     * @return True if the client is connected, false otherwise.
     */
    bool connected();

    /**
     * @brief Commits the pending configuration to the SDK client, creating it
     *        if it does not exist yet, WITHOUT starting it.
     *
     * Exists so a caller can tell "the configuration is now what I asked for"
     * from "the client started": esp_mqtt_client_start() can fail after the
     * configuration has been committed, and a caller that cannot distinguish
     * those records a stale view of what the SDK actually holds.
     *
     * @return ESP_OK when the SDK client holds this configuration.
     *         ESP_ERR_INVALID_STATE if no URI is set, ESP_ERR_NO_MEM if the
     *         client could not be allocated, or the error from
     *         esp_mqtt_set_config() (which leaves the update pending).
     */
    esp_err_t applyConfig();

    /**
     * @brief Connects the MQTT client to the server.
     *
     * @note All parameters must be set before calling this method.
     *
     * @return ESP_OK when esp_mqtt_client_start() accepted the client.
     *         ESP_ERR_INVALID_STATE if no URI is set, ESP_ERR_NO_MEM if the
     *         client or its reassembly buffer could not be allocated, or the
     *         error from esp_mqtt_set_config()/esp_mqtt_client_start().
     *
     * A failed configuration update does NOT start the client: starting with a
     * half-updated config is how a slot ends up connected with the previous
     * broker's credentials.
     */
    esp_err_t connect();

    /**
     * @brief Reconnects a previously started MQTT client.
     *
     * Uses esp_mqtt_client_reconnect() which is the correct API for
     * re-initiating a connection on an already-started client, especially
     * when auto-reconnect is disabled. Updates config before reconnecting
     * so credential changes (e.g., refreshed JWT tokens) take effect.
     *
     * @return ESP_OK when the reconnect was requested, ESP_ERR_INVALID_STATE on
     *         an uninitialised client, or the error from esp_mqtt_set_config().
     *         A failed config update aborts the reconnect rather than
     *         reconnecting with the previous configuration.
     */
    esp_err_t reconnect();

    /**
     * @brief Disconnects the MQTT client and stops its task.
     *
     * Blocks until the DISCONNECTED event arrives or timeout_ms elapses, then
     * stops the client either way. The wait used to be unbounded, which turned
     * a lost event into a wedged caller — and that caller is the MQTT task
     * whose acknowledgement the bridge's shutdown waits on.
     *
     * @return ESP_OK when the client stopped after a clean disconnect,
     *         ESP_ERR_TIMEOUT when the DISCONNECTED event never arrived (the
     *         stop still ran), ESP_ERR_INVALID_STATE on an uninitialised
     *         client, or the error from esp_mqtt_client_stop().
     */
    esp_err_t disconnect(unsigned long timeout_ms = 10000);

    /**
     * @brief Closes the transport but leaves the client task running.
     *
     * disconnect() ends with esp_mqtt_client_stop(), which ends the client task
     * and returns its 6 KiB stack to the heap right as a TLS handshake vacates
     * two 16 KiB mbedTLS record buffers — the stack then lands in that hole and
     * the largest free block ratchets down. This variant omits the stop, so the
     * task and its stack stay put. Pair it with reconnect().
     *
     * @param timeout_ms how long to wait for the DISCONNECTED event before
     *                   giving up. Bounded on purpose: disconnect()'s wait is
     *                   unbounded and a lost event would wedge the caller.
     *
     * @return ESP_OK when the DISCONNECTED event arrived, ESP_ERR_TIMEOUT if it
     *         did not (the transport may still be open), ESP_ERR_INVALID_STATE
     *         on an uninitialised client, ESP_OK when already disconnected.
     */
    esp_err_t softDisconnect(unsigned long timeout_ms = 5000);

    // Request transport closure without waiting on the caller's task.
    // ESP_OK only means accepted. Wait for onDisconnect before reconnecting.
    esp_err_t requestSoftDisconnect() {
        return _client && _connected ? esp_mqtt_client_disconnect(_client) : ESP_ERR_INVALID_STATE;
    }

    /**
     * @brief True once esp_mqtt_client_start() has succeeded and no stop has run.
     *
     * reconnect() silently does nothing on a stopped client, so callers that
     * want to avoid stop/start must check this and fall back to connect().
     */
    bool isStarted() const { return _started; }

    /**
     * @brief Stops the MQTT client without waiting for a DISCONNECTED event.
     * This does not trigger the onDisconnect callbacks.
     *
     * @return the result of esp_mqtt_client_stop(), or ESP_ERR_INVALID_STATE on
     *         an uninitialised client. A non-OK result means the SDK task was
     *         NOT joined: the caller must not destroy the client after it.
     */
    esp_err_t forceStop();

    /**
     * @brief Subscribes to a topic. Server must be connected
     * for a subscription to succeed.
     *
     * @param topic The topic to subscribe to.
     * @param qos The QoS level for the subscription.
     * @return Message ID on success, -1 on failure.
     */
    int subscribe(const char *topic, int qos);

    /**
     * @brief Unsubscribes from a topic. Server must be connected
     * for an unsubscription to succeed.
     *
     * @param topic The topic to unsubscribe from.
     * @return Message ID on success, -1 on failure.
     */
    int unsubscribe(const char *topic);

    /**
     * @brief Publishes a message to a topic.
     *
     * @param topic The topic to publish to.
     * @param qos The QoS level (0-2) for the message.
     * @param retain The retain flag for the message.
     * @param payload The payload for the message. Defaults to nullptr.
     * @param length The length of the payload. Defaults to 0.
     * @param async Whether to enqueue the message for asynchronous publishing.
     * Defaults to true. False means blocking until the message is published.
     * @return Message ID on success, -1 on failure.
     */
    int publish(const char *topic, int qos, bool retain, const char *payload = nullptr, int length = 0, bool async = true);

    /**
     * @brief Gets the client ID of the MQTT client.
     *
     * @return The client ID.
     */
    const char *getClientId();

    /**
     * @brief Returns the ESP-IDF MQTT client config object of the MQTT client in case
     * lower level access is needed.
     *
     * @return The config object.
     */
    esp_mqtt_client_config_t *getMqttConfig();

    /**
     * @brief Caps the size of the esp-mqtt outbox for async QoS 0 publishes.
     *
     * QoS 0 async publishes are forced into the esp-mqtt outbox (store=true) so
     * packet topics keep flowing, but the outbox has no size bound of its own —
     * it only frees entries on send-ack or time-based expiry. On a stalled uplink
     * the entries accumulate on internal heap without limit. When the current
     * outbox size is at/over this cap, publish() drops the new QoS 0 message
     * (returns -2) instead of enqueuing it, applying backpressure. 0 disables the
     * cap. QoS 1/2 publishes are never gated by this.
     *
     * @param bytes Maximum outbox size in bytes, or 0 to disable.
     * @return A reference to the PsychicMqttClient instance.
     */
    PsychicMqttClient &setOutboxLimit(size_t bytes);

    /**
     * @brief Returns the current esp-mqtt outbox size in bytes (0 if the client
     * is not initialized). Useful for diagnostics/backpressure monitoring.
     *
     * @return Current outbox size in bytes.
     */
    size_t getOutboxSize();

    /**
     * @brief Returns the configured outbox cap in bytes (0 = disabled). Lets
     * callers confirm the cap is actually applied to this client.
     */
    size_t getOutboxLimit();

    /**
     * @brief Returns the cumulative count of QoS0 messages dropped because the
     * outbox was at/over the cap. Monotonic; useful for backpressure diagnostics.
     */
    unsigned long getOutboxDrops();

    /**
     * @brief Cumulative count of publishes that were accepted (enqueued or written
     * successfully). Monotonic. Pair with getPublishErr() for delivery-health stats.
     */
    unsigned long getPublishOk();

    /**
     * @brief Cumulative count of publishes that failed (negative return from the
     * synchronous write or async enqueue — socket error / network timeout). Monotonic.
     * A rising value indicates the uplink is dropping publishes.
     */
    unsigned long getPublishErr();

private:
    esp_mqtt_client_handle_t _client = nullptr;
    esp_mqtt_client_config_t _mqtt_cfg;
    esp_mqtt_error_codes_t _lastError;
    bool _connected = false;
    bool _stopMqttClient = false;
    bool _config_dirty = true;
    bool _started = false;

    // Runtime cap on the esp-mqtt outbox for QoS 0 async publishes (bytes).
    // 0 = disabled. Enforced in publish(); not an esp-mqtt config field.
    size_t _outbox_limit = 0;
    // Cumulative count of QoS0 publishes dropped because the outbox hit the cap.
    unsigned long _outbox_drops = 0;
    // Cumulative publish accept/fail counts (any QoS, sync or async path).
    unsigned long _publish_ok = 0;
    unsigned long _publish_err = 0;

    // Multipart message reassembly. _buffer is lazily allocated at connect() time
    // to match the configured buffer size, then reused for the client's lifetime.
    // _topic is inline storage, never heap-allocated.
    char *_buffer = nullptr;
    size_t _buffer_capacity = 0;
    char _topic[PSYCHIC_MAX_TOPIC_LEN];

    static void _onMqttEventStatic(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data);
    void _onMqttEvent(esp_event_base_t base, int32_t event_id, void *event_data);
    bool _isTopicMatch(const char *topic, const char *subscription);

    // Fixed-size callback storage. Each slot is "used" once registered; we never
    // unregister so we only ever append. Iteration uses the count, not sizeof.
    OnConnectUserCallback _onConnectUserCallbacks[PSYCHIC_MAX_CONNECT_CB];
    uint8_t _onConnectUserCallbackCount = 0;

    OnDisconnectUserCallback _onDisconnectUserCallbacks[PSYCHIC_MAX_DISCONNECT_CB];
    uint8_t _onDisconnectUserCallbackCount = 0;

    OnSubscribeUserCallback _onSubscribeUserCallbacks[PSYCHIC_MAX_SUBSCRIBE_CB];
    uint8_t _onSubscribeUserCallbackCount = 0;

    OnUnsubscribeUserCallback _onUnsubscribeUserCallbacks[PSYCHIC_MAX_UNSUBSCRIBE_CB];
    uint8_t _onUnsubscribeUserCallbackCount = 0;

    OnMessageUserCallback_t _onMessageUserCallbacks[PSYCHIC_MAX_MESSAGE_CB];
    uint8_t _onMessageUserCallbackCount = 0;

    OnPublishUserCallback _onPublishUserCallbacks[PSYCHIC_MAX_PUBLISH_CB];
    uint8_t _onPublishUserCallbackCount = 0;

    OnErrorUserCallback _onErrorUserCallbacks[PSYCHIC_MAX_ERROR_CB];
    uint8_t _onErrorUserCallbackCount = 0;

    void _onBeforeConnect(esp_mqtt_event_handle_t &event_data, esp_mqtt_client_handle_t &client);
    void _onConnect(esp_mqtt_event_handle_t &event_data);
    void _onDisconnect(esp_mqtt_event_handle_t &event_data);
    void _onSubscribe(esp_mqtt_event_handle_t &event_data);
    void _onUnsubscribe(esp_mqtt_event_handle_t &event_data);
    void _onMessage(esp_mqtt_event_handle_t &event_data);
    void _onPublish(esp_mqtt_event_handle_t &event_data);
    void _onError(esp_mqtt_event_handle_t &event_data);
};
