#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <rte_ethdev.h>
#include <rte_telemetry.h>
#include "dppd/managed.h"
#include "dppd/runtime.h"
#include "flow_state_fixture.h"

static struct dppd_config nested_config;
static struct dppd_recovery_scope scope = {.fd = -1};
static bool retain_init, retain_stop, nested, check_storage;
static unsigned int inits, starts, registrations, unregistrations;

int __wrap_dppd_runtime_init(struct dppd_runtime *runtime, const struct dppd_config *config);
int __real_dppd_runtime_start(struct dppd_runtime *runtime);
int __wrap_dppd_runtime_start(struct dppd_runtime *runtime);
int __wrap_rte_eth_dev_callback_register(uint16_t port, enum rte_eth_event_type event, rte_eth_dev_cb_fn callback,
    void *context);
int __wrap_rte_eth_dev_callback_unregister(uint16_t port, enum rte_eth_event_type event, rte_eth_dev_cb_fn callback,
    void *context);
int __wrap_rte_telemetry_register_cmd(const char *name, telemetry_cb callback, const char *help);

int __wrap_rte_eth_dev_callback_register(uint16_t port, enum rte_eth_event_type event, rte_eth_dev_cb_fn callback,
    void *context)
{
    assert(port == 7 && callback != NULL && context != NULL);
    assert(event == RTE_ETH_EVENT_INTR_RMV || event == RTE_ETH_EVENT_INTR_RESET || event == RTE_ETH_EVENT_DESTROY);
    if (check_storage && registrations == 0) {
        /** 注册时上下文仍有效，核对它在当前 Linux 线程的栈范围之外。 */
        pthread_attr_t attributes;
        void *stack;
        size_t size;
        assert(pthread_getattr_np(pthread_self(), &attributes) == 0);
        assert(pthread_attr_getstack(&attributes, &stack, &size) == 0);
        assert(pthread_attr_destroy(&attributes) == 0);
        uintptr_t address = (uintptr_t)context, base = (uintptr_t)stack;
        assert(address < base || address - base >= size);
    }
    ++registrations;
    return 0;
}

int __wrap_rte_eth_dev_callback_unregister(uint16_t port, enum rte_eth_event_type event, rte_eth_dev_cb_fn callback,
    void *context)
{
    assert(port == 7 && callback != NULL && context != NULL);
    assert(event == RTE_ETH_EVENT_INTR_RMV || event == RTE_ETH_EVENT_INTR_RESET || event == RTE_ETH_EVENT_DESTROY);
    ++unregistrations;
    return retain_init || retain_stop ? -EIO : 0;
}

int __wrap_rte_telemetry_register_cmd(const char *name, telemetry_cb callback, const char *help)
{
    assert(name != NULL && callback != NULL && help != NULL);
    return 0;
}

int __wrap_dppd_runtime_init(struct dppd_runtime *runtime, const struct dppd_config *config)
{
    ++inits;
    if (inits > 1 && (retain_init || retain_stop || nested))
        return -EBUSY;
    memset(runtime, 0, sizeof(*runtime));
    runtime->config = *config;
    runtime->devices.nb_ports = 1;
    runtime->devices.ports[0].port_id = config->ports[0];
    atomic_init(&runtime->stop_requested, false);
    atomic_init(&runtime->devices.removal_requested, false);
    atomic_init(&runtime->devices.event_tracking_enabled, false);
    atomic_init(&runtime->devices.ports[0].removed, false);
    atomic_init(&runtime->devices.ports[0].link_state, DPPD_LINK_UP);
    if (nested)
        assert(dppd_managed_run(&nested_config, &scope) == EXIT_FAILURE);
    if (retain_init) {
        assert(dppd_devices_enable_event_tracking(&runtime->devices) == 0);
        assert(dppd_devices_stop(&runtime->devices) == -EIO && runtime->devices.nb_ports == 1);
        return -ENODEV;
    }
    return 0;
}

int __wrap_dppd_runtime_start(struct dppd_runtime *runtime)
{
    ++starts;
    int rc = __real_dppd_runtime_start(runtime);
    assert(rc == 0 && raise(SIGTERM) == 0);
    return rc;
}

static void make_config(struct dppd_config *config, const char *directory, char id)
{
    struct dppd_flow_state *state = flow_state_fixture(0);
    config->nb_ports = 1;
    config->ports[0] = state->config.port_id;
    snprintf(config->flow_state_path, sizeof(config->flow_state_path), "%s/state-%c", directory, id);
    snprintf(config->control_socket, sizeof(config->control_socket), "%s/control-%c", directory, id);
    assert(dppd_flow_state_save(config->flow_state_path, state) == 0);
    dppd_flow_state_free(&state);
}

static void remove_config(const struct dppd_config *config)
{
    char lock[sizeof(config->flow_state_path) + sizeof(".lock")];
    snprintf(lock, sizeof(lock), "%s.lock", config->flow_state_path);
    assert(unlink(config->flow_state_path) == 0);
    assert(unlink(lock) == 0 || errno == ENOENT);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    retain_init = strcmp(argv[1], "init-retained") == 0;
    retain_stop = strcmp(argv[1], "stop-retained") == 0;
    nested = strcmp(argv[1], "nested") == 0;
    check_storage = strcmp(argv[1], "storage") == 0;
    assert(retain_init || retain_stop || nested || check_storage || strcmp(argv[1], "reuse") == 0);
    char directory[] = "/tmp/dppd-owner-XXXXXX";
    struct dppd_config config = {0};
    assert(mkdtemp(directory) != NULL);
    make_config(&config, directory, 'a');
    if (nested)
        make_config(&nested_config, directory, 'b');

    if (retain_init || retain_stop) {
        assert(dppd_managed_run(&config, &scope) == EXIT_FAILURE);
        assert(inits == 1 && starts == (retain_stop ? 1U : 0U) && registrations == 3 && unregistrations == 1);
        assert(dppd_managed_run(&config, &scope) == EXIT_FAILURE);
        assert(inits == 1 && registrations == 3 && unregistrations == 1);
    } else {
        assert(dppd_managed_run(&config, &scope) == EXIT_SUCCESS);
        assert(inits == 1 && starts == 1 && registrations == 3 && unregistrations == 3);
        if (!nested && !check_storage) {
            assert(dppd_managed_run(&config, &scope) == EXIT_SUCCESS);
            assert(inits == 2 && starts == 2 && registrations == 6 && unregistrations == 6);
        }
    }
    if (nested)
        remove_config(&nested_config);
    remove_config(&config);
    assert(rmdir(directory) == 0);
    return 0;
}
