#include "broker.h"

#include <signal.h>
#include <stdio.h>
#include <sys/time.h>
#include <unistd.h>

static volatile sig_atomic_t stopped = 0;

static void stop_worker(int signal_number)
{
    (void)signal_number;
    stopped = 1;
}

static int count_primes(int limit)
{
    int count = limit >= 2 ? 1 : 0;
    for (int number = 3; number <= limit; number += 2) {
        bool prime = true;
        for (int divisor = 3; divisor * divisor <= number; divisor += 2) {
            if (number % divisor == 0) {
                prime = false;
                break;
            }
        }
        if (prime)
            ++count;
    }
    return count;
}

static bool process_task(amqp_connection_state_t connection,
                         const amqp_envelope_t *envelope, const char *worker)
{
    const amqp_basic_properties_t *properties = &envelope->message.properties;
    int limit, index;
    if (!(properties->_flags & AMQP_BASIC_REPLY_TO_FLAG) ||
        !(properties->_flags & AMQP_BASIC_CORRELATION_ID_FLAG) ||
        !parse_number(properties->correlation_id, &index) ||
        !parse_number(envelope->message.body, &limit)) {
        return amqp_basic_reject(connection, CHANNEL, envelope->delivery_tag, 0)
               == AMQP_STATUS_OK;
    }

    int count = count_primes(limit);
    char body[300];
    snprintf(body, sizeof(body), "%d %s", count, worker);

    amqp_basic_properties_t reply = {0};
    reply._flags = AMQP_BASIC_CORRELATION_ID_FLAG;
    reply.correlation_id = properties->correlation_id;

    if (!broker_publish(connection, properties->reply_to, &reply, body))
        return false;
    if (amqp_basic_ack(connection, CHANNEL, envelope->delivery_tag, 0) != AMQP_STATUS_OK)
        return false;

    printf("[%s] limit=%d, primes=%d\n", worker, limit, count);
    return true;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGTERM, stop_worker);
    signal(SIGINT, stop_worker);

    char worker[256];
    if (gethostname(worker, sizeof(worker)) != 0)
        return 1;
    worker[sizeof(worker) - 1] = '\0';

    amqp_connection_state_t connection = broker_connect();
    if (!connection)
        return 1;

    int status = 1;
    amqp_basic_qos(connection, CHANNEL, 0, 1, 0);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto finish;

    amqp_basic_consume(connection, CHANNEL, amqp_cstring_bytes(TASK_QUEUE),
                       amqp_empty_bytes, 0, 0, 0, amqp_empty_table);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto finish;

    printf("[%s] Ready to receive tasks\n", worker);
    while (!stopped) {
        amqp_maybe_release_buffers(connection);
        amqp_envelope_t envelope;
        struct timeval timeout = {1, 0};
        amqp_rpc_reply_t reply = amqp_consume_message(connection, &envelope, &timeout, 0);
        if (reply.reply_type == AMQP_RESPONSE_LIBRARY_EXCEPTION &&
            reply.library_error == AMQP_STATUS_TIMEOUT)
            continue;
        if (!rpc_ok(reply))
            goto finish;

        bool success = process_task(connection, &envelope, worker);
        amqp_destroy_envelope(&envelope);
        if (!success)
            goto finish;
    }
    status = 0;

finish:
    amqp_destroy_connection(connection);
    return status;
}
