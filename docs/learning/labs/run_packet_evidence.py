"""用内存中的 PCAP 核对普通 COUNT 和 worker 统计，全程不连接设备或流量对端"""

from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/unit"))
import test_m3_hardware as checks

TESTS = (
    "PacketEvidenceTests.test_exact_frames_and_hardware_count_delta",
    "PacketEvidenceTests.test_rewrite_duplicate_missing_and_stale_frame_are_rejected",
    "PacketEvidenceTests.test_private_count_cannot_fake_missing_packet_or_byte_evidence",
    "PacketEvidenceTests.test_cpu_processing_or_missing_worker_field_is_rejected",
    "PacketEvidenceTests.test_pcap_parser_rejects_truncation_unknown_link_and_trailing_bytes",
    "PciOnlyTests.test_delayed_service_counter_requires_exact_bounded_result_without_overshoot",
    "PlannedResetTests.test_count_response_from_another_generation_is_never_accepted",
)


def replay(copies, expected_bytes):
    frames = [b"\x01" * 96, b"\x02" * 128]
    records = [(1.1, frame) for frame in frames for _ in range(copies)]
    tx = checks.PEER.pcap(records)
    before = {"hits": 7, "bytes": 100}
    after = {"hits": before["hits"] + len(records), "bytes": before["bytes"] + expected_bytes}
    workers = {"rx_packets": 10, "rx_bytes": 400, "tx_packets": 9, "tx_bytes": 300}

    # 每次只改一项，让被拒绝的原因可以直接对应到源码
    cases = (
        ("reorder", records[::-1], after, workers, None),
        ("missing", records[:-1], after, workers, "PCAP"),
        ("extra-byte", records, dict(after, bytes=after["bytes"] + 1), workers, "COUNT"),
        ("worker-rx", records, after, dict(workers, rx_packets=workers["rx_packets"] + 1), "worker"),
    )
    for name, received, count, observed, reason in cases:
        rx = checks.PEER.pcap(received)
        try:
            result = checks.HARDWARE.verify_packet_evidence(tx, rx, frames, copies, before, count, workers, observed)
        except ValueError as error:
            if reason is None or reason not in str(error):
                raise
            print(f"synthetic copies={copies} {name} rejected by {reason}")
        else:
            if reason or result != {"packets": 2 * copies, "bytes": expected_bytes, "byte_exact": True}:
                raise RuntimeError(f"{name} 结果异常 {result}")
            print(f"synthetic copies={copies} {name} accepted packets={result['packets']} bytes={result['bytes']}")


if __name__ == "__main__":
    suite = unittest.defaultTestLoader.loadTestsFromNames(TESTS, checks)
    outcome = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(suite)
    if not outcome.wasSuccessful() or outcome.skipped or outcome.testsRun != len(TESTS):
        raise SystemExit(1)
    # 每组各一帧 96 字节和 128 字节，分别复现单测和实机脚本采用的数量
    replay(3, 672)
    replay(8, 1792)
