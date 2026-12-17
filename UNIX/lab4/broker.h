#ifndef BROKER_H
#define BROKER_H

#include <amqp.h>
#include <amqp_framing.h>
#include <stdbool.h>

#define TASK_QUEUE "prime_tasks"
#define CHANNEL 1
#define MAX_NUMBER 10000000
#define REQUEST_TIMEOUT 120

bool rpc_ok(amqp_rpc_reply_t reply);
amqp_connection_state_t broker_connect(void);
bool broker_publish(amqp_connection_state_t connection, amqp_bytes_t queue,
                    const amqp_basic_properties_t *properties, const char *body);
bool parse_number(amqp_bytes_t body, int *number);

#endif
