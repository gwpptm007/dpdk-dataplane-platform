#include <assert.h>
#include <errno.h>
#include <string.h>
#include <sys/random.h>
#include <rte_common.h>
#include "dppd/arp.h"
#include "dppd/nd6.h"

struct read_step {
    size_t requested;
    int result;
    uint8_t fill;
};

static const struct read_step *next_read, *end_reads;

ssize_t __wrap_getrandom(void *buffer, size_t size, unsigned int flags);
ssize_t __wrap_getrandom(void *buffer, size_t size, unsigned int flags)
{
    assert(next_read != end_reads && flags == 0);
    const struct read_step *step = next_read++;
    assert(size == step->requested);
    if (step->result < 0) {
        errno = -step->result;
        return -1;
    }
    assert((size_t)step->result <= size);
    memset(buffer, step->fill, (size_t)step->result);
    return step->result;
}

static void check_reads(const struct read_step *steps, size_t count, int expected_rc)
{
    const uint8_t expected_epoch[] = {0x12, 0x12, 0x12, 0x34, 0x34, 0x34, 0x34, 0x34};
    const struct dppd_arp_policy arp_policy = {0};
    const struct dppd_arp_port arp_port = {.mac = {2, 0, 0, 0, 0, 1}};
    struct dppd_arp *arp = NULL;
    next_read = steps;
    end_reads = steps + count;
    assert(dppd_arp_create_policy(&arp, &arp_policy, &arp_port, 1, 0) == expected_rc);
    assert(next_read == end_reads && (arp != NULL) == (expected_rc == 0));
    if (arp != NULL) {
        struct dppd_arp_status status;
        dppd_arp_status(arp, &status);
        assert(memcmp(&status.epoch, expected_epoch, sizeof(expected_epoch)) == 0);
        dppd_arp_destroy(arp);
    }

    const struct dppd_nd6_policy nd6_policy = {0};
    const struct dppd_nd6_port nd6_port = {.mac = {2, 0, 0, 0, 0, 1}};
    struct dppd_nd6 *nd6 = NULL;
    next_read = steps;
    assert(dppd_nd6_create_policy(&nd6, &nd6_policy, &nd6_port, 1, 0) == expected_rc);
    assert(next_read == end_reads && (nd6 != NULL) == (expected_rc == 0));
    if (nd6 != NULL) {
        struct dppd_nd6_status status;
        dppd_nd6_status(nd6, &status);
        assert(memcmp(&status.epoch, expected_epoch, sizeof(expected_epoch)) == 0);
        dppd_nd6_destroy(nd6);
    }
}

int main(void)
{
    /** 零种子可用，零 epoch 必须重取。部分 epoch 遇 EINTR 后保留前缀。 */
    const struct read_step success[] = {{4, 1, 0}, {3, 3, 0}, {8, 8, 0}, {8, 3, 0x12}, {5, -EINTR, 0}, {5, 5, 0x34}};
    const struct read_step empty_seed[] = {{4, 1, 1}, {3, 0, 0}};
    const struct read_step denied_epoch[] = {{4, 4, 1}, {8, 1, 1}, {7, -EACCES, 0}};
    check_reads(success, RTE_DIM(success), 0);
    check_reads(empty_seed, RTE_DIM(empty_seed), -EIO);
    check_reads(denied_epoch, RTE_DIM(denied_epoch), -EACCES);
    return 0;
}
