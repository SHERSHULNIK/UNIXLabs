#include "broker.h"

#include <amqp_tcp_socket.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>

bool rpc_ok(amqp_rpc_reply_t reply)
{
    if (reply.reply_type == AMQP_RESPONSE_NORMAL)
        return true;

    if (reply.reply_type == AMQP_RESPONSE_LIBRARY_EXCEPTION)
        fprintf(stderr, "RabbitMQ: %s\n", amqp_error_string2(reply.library_error));
    else
        fprintf(stderr, "RabbitMQ RPC error: %d\n", (int)reply.reply_type);
    return false;
}

amqp_connection_state_t broker_connect(void)
{
    const char *host = getenv("RABBITMQ_HOST");
    const char *user = getenv("RABBITMQ_USER");
    const char *password = getenv("RABBITMQ_PASS");
    if (!host || !user || !password)
        return NULL;

    amqp_connection_state_t connection = amqp_new_connection();
    if (!connection)
        return NULL;

    amqp_socket_t *socket = amqp_tcp_socket_new(connection);
    struct timeval timeout = {10, 0};
    if (!socket || amqp_socket_open_noblock(socket, host, 5672, &timeout) != AMQP_STATUS_OK)
        goto failed;

    amqp_set_rpc_timeout(connection, &timeout);
    if (!rpc_ok(amqp_login(connection, "/", 0, 131072, 30,
                           AMQP_SASL_METHOD_PLAIN, user, password)))
        goto failed;

    amqp_channel_open(connection, CHANNEL);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto failed;

    amqp_queue_declare(connection, CHANNEL, amqp_cstring_bytes(TASK_QUEUE),
                       0, 1, 0, 0, amqp_empty_table);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto failed;

    amqp_confirm_select(connection, CHANNEL);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto failed;

    return connection;

failed:
    amqp_destroy_connection(connection);
    return NULL;
}

bool broker_publish(amqp_connection_state_t connection, amqp_bytes_t queue,
                    const amqp_basic_properties_t *properties, const char *body)
{
    int status = amqp_basic_publish(connection, CHANNEL, amqp_empty_bytes, queue,
                                    0, 0, properties, amqp_cstring_bytes(body));
    if (status != AMQP_STATUS_OK)
        return false;

    amqp_frame_t frame;
    struct timeval timeout = {10, 0};
    status = amqp_simple_wait_frame_noblock(connection, &frame, &timeout);
    return status == AMQP_STATUS_OK && frame.frame_type == AMQP_FRAME_METHOD &&
           frame.channel == CHANNEL && frame.payload.method.id == AMQP_BASIC_ACK_METHOD;
}

bool parse_number(amqp_bytes_t body, int *number)
{
    if (body.len == 0 || body.len > 8)
        return false;

    const unsigned char *bytes = body.bytes;
    int value = 0;
    for (size_t i = 0; i < body.len; ++i) {
        if (bytes[i] < '0' || bytes[i] > '9')
            return false;
        value = value * 10 + bytes[i] - '0';
    }
    if (value > MAX_NUMBER)
        return false;

    *number = value;
    return true;
}
