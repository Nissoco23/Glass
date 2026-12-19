/* SPDX-License-Identifier: MIT */

#include "../AppleNvmeScsiPolicyCore.h"

#include <stdio.h>

static int failures;

static void
check(bool condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }
}

static void
test_parse(void)
{
    struct ntasi_apple_nvme_scsi_policy policy;

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "profile=modern;sart=2", false) ==
              NTASI_APPLE_NVME_POLICY_OK && !policy.read_only,
          "standard package remains writable");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "profile=modern;sart=2;readonly=1", true) ==
              NTASI_APPLE_NVME_POLICY_OK && policy.read_only &&
              policy.read_only_required,
          "validation package accepts exact read-only token");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "profile=modern;sart=2", true) ==
              NTASI_APPLE_NVME_POLICY_ERR_READ_ONLY_REQUIRED,
          "validation package fails closed without token");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "profile=modern;sart=2;readonly=0", true) ==
              NTASI_APPLE_NVME_POLICY_ERR_ARGUMENT,
          "readonly=0 is not accepted by validation package");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "xreadonly=1;profile=modern;sart=2", true) ==
              NTASI_APPLE_NVME_POLICY_ERR_READ_ONLY_REQUIRED,
          "read-only token must be a complete field");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "readonly=1;readonly=1", true) ==
              NTASI_APPLE_NVME_POLICY_ERR_ARGUMENT,
          "duplicate read-only tokens are rejected");
}

static void
test_actions(void)
{
    static const uint8_t writes[] = {0x0a, 0x2a, 0xaa, 0x8a};
    static const uint8_t flushes[] = {0x35, 0x91};
    struct ntasi_apple_nvme_scsi_policy policy;
    size_t index;

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "readonly=1", true) == NTASI_APPLE_NVME_POLICY_OK,
          "read-only policy initializes");
    for (index = 0; index < sizeof(writes); ++index) {
        check(ntasi_apple_nvme_scsi_policy_action(&policy, writes[index]) ==
                  NTASI_APPLE_NVME_SCSI_REJECT_WRITE,
              "all WRITE CDB widths are rejected");
    }
    for (index = 0; index < sizeof(flushes); ++index) {
        check(ntasi_apple_nvme_scsi_policy_action(&policy, flushes[index]) ==
                  NTASI_APPLE_NVME_SCSI_COMPLETE_NOOP,
              "synchronize-cache CDBs are no-op success");
    }
    check(ntasi_apple_nvme_scsi_policy_action(&policy, 0x28) ==
              NTASI_APPLE_NVME_SCSI_PASSTHROUGH,
          "READ(10) remains enabled");
    check(ntasi_apple_nvme_scsi_device_specific(&policy) == 0x80,
          "mode-sense write-protect bit is set");
    check(ntasi_apple_nvme_scsi_caching_flags(&policy) == 0,
          "mode-sense WCE bit is clear");

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, NULL, false) == NTASI_APPLE_NVME_POLICY_OK,
          "standard policy accepts absent argument string");
    check(ntasi_apple_nvme_scsi_policy_action(&policy, 0x2a) ==
              NTASI_APPLE_NVME_SCSI_PASSTHROUGH,
          "standard policy preserves the QEMU write proof");
    check(ntasi_apple_nvme_scsi_caching_flags(&policy) == 0x04,
          "standard policy continues to advertise WCE");
}

static void
test_range_parse(void)
{
    struct ntasi_apple_nvme_scsi_policy policy;

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "profile=modern;write_ranges=100-199,300-300", false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
              policy.write_range_count == 2u &&
              policy.write_ranges[0].first_lba == 100u &&
              policy.write_ranges[0].last_lba == 199u &&
              policy.write_ranges[1].first_lba == 300u &&
              policy.write_ranges[1].last_lba == 300u &&
              policy.read_range_count == 0u,
          "write ranges parse, single-LBA range allowed");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "read_ranges=0-18446744073709551615", false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
              policy.read_range_count == 1u &&
              policy.read_ranges[0].last_lba == UINT64_MAX,
          "read range accepts the full 64-bit LBA space");
    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "write_ranges=1-1,2-2,3-3,4-4,5-5,6-6,7-7,8-8", false) ==
              NTASI_APPLE_NVME_POLICY_OK && policy.write_range_count == 8u,
          "eight ranges are accepted");

    static const char *const bad[] = {
        "write_ranges=",
        "write_ranges=1-1,2-2,3-3,4-4,5-5,6-6,7-7,8-8,9-9",
        "write_ranges=200-100",
        "write_ranges=100",
        "write_ranges=-100",
        "write_ranges=100-",
        "write_ranges=100-200,",
        "write_ranges=,100-200",
        "write_ranges=100-200,,300-400",
        "write_ranges=0x10-0x20",
        "write_ranges= 1-2",
        "write_ranges=+1-2",
        "write_ranges=1-18446744073709551616",
        "write_ranges=1-2;write_ranges=3-4",
        "read_ranges=1-2;read_ranges=3-4",
    };
    size_t index;

    for (index = 0; index < sizeof(bad) / sizeof(bad[0]); ++index) {
        if (ntasi_apple_nvme_scsi_policy_init(&policy, bad[index], false) !=
            NTASI_APPLE_NVME_POLICY_ERR_ARGUMENT) {
            fprintf(stderr, "FAIL: malformed range accepted: %s\n", bad[index]);
            failures++;
        }
    }

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "write_ranges=100-199", false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
          ntasi_apple_nvme_scsi_policy_init(&policy, "profile=modern", false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
          policy.write_range_count == 0u,
          "re-init clears ranges from an earlier policy");
}

static void
test_range_fence(void)
{
    struct ntasi_apple_nvme_scsi_policy policy;
    const uint64_t total = 1000000u;

    check(ntasi_apple_nvme_scsi_policy_init(&policy, NULL, false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
              ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 5u, 8u, total) &&
              ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 999990u, 10u, total),
          "no ranges leaves all I/O allowed");

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "write_ranges=1000-1999,5000-5999;read_ranges=1000-1999", false) ==
              NTASI_APPLE_NVME_POLICY_OK,
          "fenced policy initializes");
    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 1000u, 1000u, total),
          "write filling a range exactly is allowed");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 999u, 2u, total),
          "write starting before a range is denied");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 1999u, 2u, total),
          "write running past a range is denied");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 1500u, 4000u, total),
          "write spanning two ranges is denied");
    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 5999u, 1u, total),
          "write to the last LBA of the second range is allowed");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 0u, 1u, total),
          "write to the primary GPT outside the ranges is denied");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(
              &policy, true, UINT64_MAX, 2u, total),
          "write whose end overflows the LBA space is denied");
    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 1000u, 0u, total),
          "zero-length transfer is not fenced");

    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 1200u, 8u, total),
          "read inside a read range is allowed");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 5000u, 8u, total),
          "read outside the read ranges is denied");
    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 0u, 34u, total),
          "primary GPT read is always allowed");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 0u, 35u, total),
          "read past the primary GPT is fenced");
    check(ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, total - 33u, 33u, total),
          "backup GPT read is always allowed");
    check(!ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, total - 34u, 1u, total),
          "read just before the backup GPT is fenced");

    check(ntasi_apple_nvme_scsi_policy_init(
              &policy, "readonly=1;write_ranges=1000-1999", false) ==
              NTASI_APPLE_NVME_POLICY_OK &&
              !ntasi_apple_nvme_scsi_policy_io_allowed(&policy, true, 1000u, 1u, total) &&
              ntasi_apple_nvme_scsi_policy_io_allowed(&policy, false, 5000u, 1u, total),
          "read-only wins over write ranges, reads stay open");
}

static void
test_queue_depth_argument(void)
{
    static const char *const ignored[] = {
        "", "profile=modern;sart=3", "qd=", "qd=0", "qd=65", "qd=-1", "qd=8x",
        "qd= 8", "QD=8", "xqd=8", "qd=4294967297", "qd=8;qd=4", "qd=8;qd=",
    };

    check(ntasi_apple_nvme_queue_depth_argument(NULL, 64) == 0,
          "no arguments requests no depth");
    for (size_t i = 0; i < sizeof(ignored) / sizeof(ignored[0]); ++i)
        check(ntasi_apple_nvme_queue_depth_argument(ignored[i], 64) == 0,
              ignored[i]);
    check(ntasi_apple_nvme_queue_depth_argument("qd=1", 64) == 1 &&
              ntasi_apple_nvme_queue_depth_argument(
                  "profile=modern;sart=3;qd=64", 64) == 64 &&
              ntasi_apple_nvme_queue_depth_argument(
                  "qd=8;write_ranges=1-2;hiber=1", 64) == 8,
          "qd= is read in any position next to the other tokens");
}

int
main(void)
{
    test_queue_depth_argument();
    test_parse();
    test_actions();
    test_range_parse();
    test_range_fence();
    if (failures != 0)
        return 1;
    puts("apple-nvme-scsi-policy: fail-closed read-only contract passed");
    return 0;
}
