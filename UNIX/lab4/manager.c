#include "broker.h"

#include <json-c/json.h>
#include <microhttpd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_TASKS 20
#define MAX_BODY 4096

struct request {
    char body[MAX_BODY + 1];
    size_t size;
    bool too_large;
};

struct result {
    int primes;
    char worker[256];
    bool received;
};

static volatile sig_atomic_t stopped = 0;

static void stop_manager(int signal_number)
{
    (void)signal_number;
    stopped = 1;
}

static double now(void)
{
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return time.tv_sec + time.tv_nsec / 1000000000.0;
}

static size_t read_numbers(const struct request *request, int numbers[MAX_TASKS])
{
    if (request->too_large || memchr(request->body, '\0', request->size))
        return 0;

    struct json_tokener *tokener = json_tokener_new();
    if (!tokener)
        return 0;
    json_tokener_set_flags(tokener, JSON_TOKENER_STRICT);
    struct json_object *object = json_tokener_parse_ex(tokener, request->body,
                                                       (int)request->size);
    bool valid = json_tokener_get_error(tokener) == json_tokener_success;
    json_tokener_free(tokener);

    struct json_object *array;
    size_t count = 0;
    if (valid && json_object_is_type(object, json_type_object) &&
        json_object_object_get_ex(object, "numbers", &array) &&
        json_object_is_type(array, json_type_array)) {
        count = json_object_array_length(array);
        if (count > MAX_TASKS)
            count = 0;

        for (size_t i = 0; i < count; ++i) {
            struct json_object *item = json_object_array_get_idx(array, i);
            int64_t number = json_object_get_int64(item);
            if (!json_object_is_type(item, json_type_int) || number < 0 || number > MAX_NUMBER) {
                count = 0;
                break;
            }
            numbers[i] = (int)number;
        }
    }
    json_object_put(object);
    return count;
}

static bool receive_result(const amqp_envelope_t *envelope, const int *numbers,
                           size_t count, struct result *results)
{
    const amqp_basic_properties_t *properties = &envelope->message.properties;
    int index;
    if (!(properties->_flags & AMQP_BASIC_CORRELATION_ID_FLAG) ||
        !parse_number(properties->correlation_id, &index) ||
        (size_t)index >= count || results[index].received)
        return false;

    char body[300];
    if (envelope->message.body.len >= sizeof(body))
        return false;
    memcpy(body, envelope->message.body.bytes, envelope->message.body.len);
    body[envelope->message.body.len] = '\0';

    struct result *result = &results[index];
    char extra;
    if (sscanf(body, "%d %255s %c", &result->primes, result->worker, &extra) != 2 ||
        result->primes < 0 || result->primes > numbers[index])
        return false;

    result->received = true;
    return true;
}

static unsigned int calculate(const int *numbers, size_t count, struct result *results)
{
    amqp_connection_state_t connection = broker_connect();
    if (!connection)
        return MHD_HTTP_SERVICE_UNAVAILABLE;

    unsigned int status = MHD_HTTP_SERVICE_UNAVAILABLE;
    amqp_queue_declare_ok_t *queue = amqp_queue_declare(connection, CHANNEL,
                                amqp_empty_bytes, 0, 0, 1, 1, amqp_empty_table);
    if (!rpc_ok(amqp_get_rpc_reply(connection)) || !queue)
        goto finish;

    char reply_queue[256];
    if (queue->queue.len >= sizeof(reply_queue))
        goto finish;
    memcpy(reply_queue, queue->queue.bytes, queue->queue.len);
    reply_queue[queue->queue.len] = '\0';

    for (size_t i = 0; i < count; ++i) {
        char body[16], correlation[16];
        snprintf(body, sizeof(body), "%d", numbers[i]);
        snprintf(correlation, sizeof(correlation), "%u", (unsigned int)i);

        amqp_basic_properties_t properties = {0};
        properties._flags = AMQP_BASIC_REPLY_TO_FLAG | AMQP_BASIC_CORRELATION_ID_FLAG |
                            AMQP_BASIC_EXPIRATION_FLAG;
        properties.reply_to = amqp_cstring_bytes(reply_queue);
        properties.correlation_id = amqp_cstring_bytes(correlation);
        properties.expiration = amqp_cstring_bytes("120000");
        if (!broker_publish(connection, amqp_cstring_bytes(TASK_QUEUE), &properties, body))
            goto finish;
    }

    amqp_basic_consume(connection, CHANNEL, amqp_cstring_bytes(reply_queue),
                       amqp_empty_bytes, 0, 1, 0, amqp_empty_table);
    if (!rpc_ok(amqp_get_rpc_reply(connection)))
        goto finish;

    double deadline = now() + REQUEST_TIMEOUT;
    size_t received = 0;
    while (received < count) {
        if (now() >= deadline) {
            status = MHD_HTTP_GATEWAY_TIMEOUT;
            goto finish;
        }

        amqp_maybe_release_buffers(connection);
        amqp_envelope_t envelope;
        struct timeval timeout = {1, 0};
        amqp_rpc_reply_t reply = amqp_consume_message(connection, &envelope, &timeout, 0);
        if (reply.reply_type == AMQP_RESPONSE_LIBRARY_EXCEPTION &&
            reply.library_error == AMQP_STATUS_TIMEOUT)
            continue;
        if (!rpc_ok(reply))
            goto finish;

        if (receive_result(&envelope, numbers, count, results))
            ++received;
        amqp_destroy_envelope(&envelope);
    }
    status = MHD_HTTP_OK;

finish:
    amqp_destroy_connection(connection);
    return status;
}

static struct json_object *make_response(const int *numbers, size_t count,
                                         const struct result *results, double elapsed)
{
    struct json_object *response = json_object_new_object();
    struct json_object *items = json_object_new_array();
    struct json_object *distribution = json_object_new_object();

    for (size_t i = 0; i < count; ++i) {
        struct json_object *item = json_object_new_object();
        json_object_object_add(item, "limit", json_object_new_int(numbers[i]));
        json_object_object_add(item, "primes", json_object_new_int(results[i].primes));
        json_object_object_add(item, "worker", json_object_new_string(results[i].worker));
        json_object_array_add(items, item);

        struct json_object *previous;
        int tasks = json_object_object_get_ex(distribution, results[i].worker, &previous)
                    ? json_object_get_int(previous) : 0;
        json_object_object_add(distribution, results[i].worker, json_object_new_int(tasks + 1));
    }

    json_object_object_add(response, "results", items);
    json_object_object_add(response, "distribution", distribution);
    json_object_object_add(response, "elapsed_seconds", json_object_new_double(elapsed));
    return response;
}

static enum MHD_Result send_json(struct MHD_Connection *connection,
                                 unsigned int status, const char *json)
{
    struct MHD_Response *response = MHD_create_response_from_buffer(strlen(json),
                                            (void *)json, MHD_RESPMEM_MUST_COPY);
    if (!response)
        return MHD_NO;

    MHD_add_response_header(response, "Content-Type", "application/json");
    enum MHD_Result result = MHD_queue_response(connection, status, response);
    MHD_destroy_response(response);
    return result;
}

static enum MHD_Result handle_request(void *cls, struct MHD_Connection *connection,
                                       const char *url, const char *method, const char *version,
                                       const char *upload_data, size_t *upload_data_size,
                                       void **context)
{
    (void)cls;
    (void)version;
    if (!*context) {
        *context = calloc(1, sizeof(struct request));
        return *context ? MHD_YES : MHD_NO;
    }

    struct request *request = *context;
    if (*upload_data_size != 0) {
        if (*upload_data_size > MAX_BODY - request->size)
            request->too_large = true;
        if (!request->too_large) {
            memcpy(request->body + request->size, upload_data, *upload_data_size);
            request->size += *upload_data_size;
        }
        *upload_data_size = 0;
        return MHD_YES;
    }

    if (strcmp(method, "GET") == 0 && strcmp(url, "/") == 0)
        return send_json(connection, MHD_HTTP_OK,
                         "{\"service\":\"Prime counter\",\"endpoint\":\"POST /primes\","
                         "\"example\":{\"numbers\":[100,1000,10000]}}");
    if (strcmp(method, "POST") != 0 || strcmp(url, "/primes") != 0)
        return send_json(connection, MHD_HTTP_NOT_FOUND, "{\"error\":\"Unknown endpoint\"}");

    int numbers[MAX_TASKS];
    size_t count = read_numbers(request, numbers);
    if (count == 0)
        return send_json(connection, MHD_HTTP_BAD_REQUEST,
                         "{\"error\":\"Send 1-20 integers from 0 to 10000000 in the numbers array\"}");

    double started = now();
    struct result results[MAX_TASKS] = {0};
    unsigned int status = calculate(numbers, count, results);
    if (status == MHD_HTTP_GATEWAY_TIMEOUT)
        return send_json(connection, status, "{\"error\":\"Workers did not finish in time\"}");
    if (status != MHD_HTTP_OK)
        return send_json(connection, status, "{\"error\":\"Broker unavailable\"}");

    struct json_object *response = make_response(numbers, count, results, now() - started);
    enum MHD_Result sent = send_json(connection, status,
                                     json_object_to_json_string_ext(response, JSON_C_TO_STRING_PRETTY));
    json_object_put(response);
    return sent;
}

static void request_completed(void *cls, struct MHD_Connection *connection,
                              void **context, enum MHD_RequestTerminationCode code)
{
    (void)cls;
    (void)connection;
    (void)code;
    free(*context);
    *context = NULL;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGINT, stop_manager);
    signal(SIGTERM, stop_manager);

    struct MHD_Daemon *server = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_THREAD_PER_CONNECTION, 8080,
        NULL, NULL, handle_request, NULL,
        MHD_OPTION_NOTIFY_COMPLETED, request_completed, NULL,
        MHD_OPTION_CONNECTION_LIMIT, 32u,
        MHD_OPTION_CONNECTION_TIMEOUT, 130u,
        MHD_OPTION_END);

    if (!server)
        return 1;
    printf("Manager listening on port 8080\n");

    while (!stopped)
        sleep(1);
    MHD_stop_daemon(server);
    return 0;
}
