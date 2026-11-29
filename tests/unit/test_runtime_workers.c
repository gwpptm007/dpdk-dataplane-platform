#include <assert.h>
#include <errno.h>
#include <string.h>
#include <rte_launch.h>
#include "dppd/runtime.h"
#include "dppd/software_backend.h"

static struct dppd_runtime runtime;
static unsigned int running_lcore, joins[3], device_stops;
static int results[3];
static bool expect_stop;

uint64_t __wrap_dppd_monotonic_ms(void);
enum rte_lcore_state_t __wrap_rte_eal_get_lcore_state(unsigned int lcore);
int __wrap_rte_eal_wait_lcore(unsigned int lcore);
int __wrap_dppd_devices_stop(struct dppd_device_set *devices);

uint64_t __wrap_dppd_monotonic_ms(void)
{
    static uint64_t now;
    now += 101;
    return now;
}

enum rte_lcore_state_t __wrap_rte_eal_get_lcore_state(unsigned int lcore)
{
    assert(lcore == 1 || lcore == 2);
    return lcore == running_lcore ? RUNNING : WAIT;
}

int __wrap_rte_eal_wait_lcore(unsigned int lcore)
{
    assert(lcore == 1 || lcore == 2);
    assert(lcore != running_lcore && joins[lcore] == 0);
    assert(atomic_load(&runtime.stop_requested) == expect_stop);
    ++joins[lcore];
    return results[lcore];
}

int __wrap_dppd_devices_stop(struct dppd_device_set *devices)
{
    assert(devices == &runtime.devices && !runtime.workers_started);
    assert(joins[1] == 1 && joins[2] == 1);
    ++device_stops;
    return 0;
}

static void setup(void)
{
    memset(&runtime, 0, sizeof(runtime));
    memset(joins, 0, sizeof(joins));
    memset(results, 0, sizeof(results));
    running_lcore = device_stops = 0;
    expect_stop = false;
    runtime.config.worker_timeout_ms = 100;
    runtime.nb_workers = 2;
    runtime.workers_started = true;
    atomic_init(&runtime.stop_requested, false);
    for (unsigned int i = 0; i < runtime.nb_workers; ++i) {
        runtime.workers[i].lcore_id = i + 1;
        runtime.workers[i].launched = true;
        atomic_init(&runtime.workers[i].state, DPPD_WORKER_RUNNING);
    }
}

static void partial_join_and_retry(void)
{
    struct dppd_software_backend backend = {0}, replacement = {0};
    struct dppd_conntrack *sessions = NULL;
    setup();
    runtime.software_backend = &backend;
    assert(dppd_conntrack_create(&sessions, 1, 60, NULL, NULL, 0) == 0);
    runtime.conntrack = sessions;
    runtime.conntrack_owned = true;
    running_lcore = 2;
    expect_stop = true;
    assert(dppd_runtime_stop_workers(&runtime) == -ETIMEDOUT);
    assert(runtime.workers_started && !runtime.workers[0].launched && runtime.workers[1].launched);
    assert(atomic_load(&runtime.workers[0].state) == DPPD_WORKER_STOPPED);
    assert(atomic_load(&runtime.workers[1].state) == DPPD_WORKER_RUNNING);
    assert(joins[1] == 1 && joins[2] == 0);

    dppd_runtime_set_software_backend(&runtime, &replacement);
    assert(runtime.software_backend == &backend);
    assert(dppd_runtime_destroy(&runtime) == -ETIMEDOUT);
    assert(runtime.workers_started && device_stops == 0);
    assert(runtime.conntrack == sessions && runtime.conntrack_owned);
    running_lcore = 0;
    assert(dppd_runtime_stop_workers(&runtime) == 0);
    assert(!runtime.workers_started && !runtime.workers[1].launched);
    assert(atomic_load(&runtime.workers[1].state) == DPPD_WORKER_STOPPED);
    assert(joins[1] == 1 && joins[2] == 1);
    dppd_runtime_set_software_backend(&runtime, &replacement);
    assert(runtime.software_backend == &replacement);
    assert(dppd_runtime_destroy(&runtime) == 0 && device_stops == 1);
    assert(runtime.conntrack == NULL && !runtime.conntrack_owned);
}

static void wait_after_worker_failure(void)
{
    setup();
    results[1] = -EIO;
    assert(dppd_runtime_wait(&runtime) == -EIO);
    assert(!atomic_load(&runtime.stop_requested) && !runtime.workers_started);
    assert(!runtime.workers[0].launched && !runtime.workers[1].launched);
    assert(atomic_load(&runtime.workers[0].state) == DPPD_WORKER_FAILED);
    assert(atomic_load(&runtime.workers[1].state) == DPPD_WORKER_STOPPED);
    assert(joins[1] == 1 && joins[2] == 1);
}

int main(void)
{
    setup();
    dppd_runtime_request_stop(&runtime);
    assert(atomic_load(&runtime.stop_requested) && runtime.workers_started);
    assert(runtime.workers[0].launched && runtime.workers[1].launched && joins[1] == 0 && joins[2] == 0);
    partial_join_and_retry();
    wait_after_worker_failure();
    return 0;
}
