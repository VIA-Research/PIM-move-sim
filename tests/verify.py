#!/usr/bin/env python3
"""Replay CPU event logs against trace dependencies, then check memory routing/drain."""
import csv
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
EXE = Path(sys.argv[1]).resolve()
WORK = Path(sys.argv[2]).resolve()
WORK.mkdir(parents=True, exist_ok=True)
REPORT = []


def decode(text):
    result = []
    for line in text.splitlines():
        if not line.strip() or line.startswith('#') or line.strip() == 'end':
            continue
        op, deps = line.split(':')
        fields = op.split()
        address = int(fields[1], 0)
        dependencies = [int(d, 0) for d in deps.split()]
        if address != -1:
            result.append(('READ', address, []))
        if len(fields) == 3:
            result.append(('WRITE', int(fields[2], 0), dependencies))
    return result


def run_case(name, cores, forward=1, extra=None, expect_error=None, check=None):
    directory = WORK / name
    directory.mkdir(exist_ok=True)
    expected = {}
    for core, traces in enumerate(cores):
        config = [f'trace_num = {len(traces)}']
        for trace, (direction, content) in enumerate(traces):
            filename = f'{core}_{trace}.trace'
            (directory / filename).write_text(content)
            config += [f'name_id{trace} = {filename}', f'dir_id{trace} = {direction}']
            if expect_error is None:
                expected[core, trace] = (direction, decode(content))
        (directory / f'core{core}_trace.cfg').write_text('\n'.join(config) + '\n')
    options = dict(
        simulation_type='TRACE_CPU',
        dram_configs_file=ROOT / 'configs_mem/DDR4-ch4-rk8.cfg',
        pim_configs_file=ROOT / 'configs_mem/UPMEM-PIM-ch4-rk8.cfg',
        dram_mapping=ROOT / 'mappings/intel_ch4_rk8_1way.map',
        pim_mapping=ROOT / 'mappings/intel_ch4_rk8_1way.map',
        trace_directory='.', output_filename='result', event_log='events',
        num_cores=len(cores), data_forward_count=forward,
        cpu_tick=8, dram_tick=3, pim_tick=3,
        context_switch_interval=1000000, context_switch_overhead=5,
        max_cpu_cycles=2000000,
    )
    options.update(extra or {})
    config_path = directory / 'simulation.cfg'
    config_path.write_text(''.join(f'{k} = {v}\n' for k, v in options.items()))
    result = subprocess.run([str(EXE), str(config_path)], cwd=WORK,
                            text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=45)
    (directory / 'run.log').write_text(result.stdout)
    if expect_error is not None:
        assert result.returncode != 0 and expect_error in result.stdout, (name, result.stdout[-3000:])
        REPORT.append(dict(case=name, result='PASS', expected_error=expect_error))
        print(f'PASS {name} (expected rejection)')
        return
    assert result.returncode == 0, (name, result.returncode, result.stdout[-3000:])
    summary = json.loads((directory / 'result.json').read_text())
    issued = {key: {'READ': [], 'WRITE': []} for key in expected}
    completions = {}
    read_count = write_count = 0
    for core in range(len(cores)):
        rows = list(csv.DictReader((directory / f'events.core{core}.csv').open()))
        for row in rows:
            key = (core, int(row['trace']))
            direction, operations = expected[key]
            address, cycle = int(row['address']), int(row['cycle'])
            source = 'MEM' if direction in ('D2P', 'D2D') else 'PIM'
            destination = 'PIM' if direction in ('D2P', 'P2P') else 'MEM'
            kind = row['event']
            if kind == 'READ_ISSUE':
                assert row['destination'] == source, (name, row)
                issued[key]['READ'].append(address)
                completions[key + (address,)] = None
                read_count += 1
            elif kind == 'READ_COMPLETE':
                assert row['destination'] == source, (name, row)
                assert key + (address,) in completions, (name, 'unissued read', row)
                completions[key + (address,)] = cycle
            elif kind == 'WRITE_ISSUE':
                assert row['destination'] == destination, (name, row)
                dependencies = [int(d) for d in row['dependencies'].split(';')]
                for dependency in dependencies:
                    completed = completions.get(key + (dependency,))
                    assert completed is not None and completed <= cycle, (name, 'premature write', row, completed)
                issued[key]['WRITE'].append((address, sorted(dependencies)))
                write_count += 1
            else:
                raise AssertionError((name, 'unknown event', row))
    for key, (_, operations) in expected.items():
        assert sorted(issued[key]['READ']) == sorted(a for t, a, _ in operations if t == 'READ'), (name, key, 'missing reads')
        assert sorted(issued[key]['WRITE']) == sorted((a, sorted(d)) for t, a, d in operations if t == 'WRITE'), (name, key, 'missing writes')
    assert all(value is not None for value in completions.values()), (name, 'incomplete reads')
    assert summary['cpu_reads'] == read_count and summary['cpu_writes'] == write_count, (name, summary)
    assert summary['dram_pending'] == summary['pim_pending'] == summary['cache_pending'] == 0, (name, summary)
    if check:
        check(summary)
    REPORT.append(dict(case=name, result='PASS', **summary))
    print(f'PASS {name}: {summary["cpu_cycles"]} cycles, {read_count} reads, {write_count} writes')


def require_counts(**counts):
    def check(summary):
        for key, value in counts.items():
            assert summary[key] == value, (key, value, summary)
    return check


def d2p(groups=16):
    lines = []
    for group in range(groups):
        reads = [bank * 8192 + group * 8 for bank in range(8)]
        lines += [f'3 {addr} :' for addr in reads]
        lines += [f'5 -1 {group * 128} : ' + ' '.join(map(str, reads))]
    return '\n'.join(lines) + '\nend\n'


def p2d(groups=16, delay=2, stride=8192):
    lines = []
    for group in range(groups):
        lines += [f'0 {group * 128} :']
        lines += [f'{delay} -1 {bank * stride + group * 8} : {group * 128}' for bank in range(8)]
    return '\n'.join(lines) + '\nend\n'


run_case('d2p_gather', [[('D2P', d2p())]], check=require_counts(cpu_reads=128, cpu_writes=16, pim_reads=0, pim_writes=16))
run_case('p2d_scatter', [[('P2D', p2d())]], 8, check=require_counts(cpu_reads=16, cpu_writes=128, pim_reads=16, pim_writes=0))
run_case('read_finishes_before_write', [[('D2P', '0 4096 :\n2000 -1 0 : 4096\nend\n')]], check=require_counts(pim_writes=1))
run_case('p2d_delayed_consumers', [[('P2D', p2d(1, 2000))]], 8, check=require_counts(cpu_writes=8, pim_reads=1))
run_case('combined_records_two_cores', [
    [('D2P', '0 4096 0 : 4096\nend\n')],
    [('D2P', '0 8192 128 : 8192\nend\n')]], check=require_counts(cpu_reads=2, cpu_writes=2, pim_writes=2))
run_case('shared_llc_read_merge', [[('D2P', '0 4096 :\n0 -1 0 : 4096\nend\n')],
                                  [('D2P', '0 4096 :\n0 -1 128 : 4096\nend\n')]], check=require_counts(dram_reads=1, pim_writes=2))
run_case('separate_memory_domains', [[('D2P', '0 0 :\n0 -1 128 : 0\nend\n')],
                                   [('P2P', '0 0 :\n0 -1 256 : 0\nend\n')]], check=require_counts(dram_reads=1, pim_reads=1, pim_writes=2))
run_case('switch_preserves_write_destination', [[
    ('D2P', '0 4096 :\n0 -1 0 : 4096\nend\n'),
    ('D2D', '0 8192 :\n0 -1 128 : 8192\nend\n')]],
    extra={'context_switch_interval': 1, 'context_switch_overhead': 1}, check=require_counts(pim_writes=1, cpu_writes=2))
run_case('switch_scopes_forwarded_reads', [[
    ('D2P', '0 4096 :\n2000 -1 0 : 4096\nend\n'),
    ('D2P', '0 4096 :\n2000 -1 128 : 4096\nend\n')]],
    extra={'context_switch_interval': 1, 'context_switch_overhead': 1}, check=require_counts(pim_writes=2))
run_case('empty_core_assignment', [[('D2P', d2p(1))], []], check=require_counts(pim_writes=1))
run_case('eof_without_newline', [[('D2P', '0 4096 :\n0 -1 0 : 4096')]], check=require_counts(pim_writes=1))
run_case('hex_addresses', [[('D2P', '0 0x1000 :\n0 -1 0x80 : 0x1000\nend\n')]], check=require_counts(pim_writes=1))
backpressure = '\n'.join(f'0 {i * 8192} :\n0 -1 {i * 65536} : {i * 8192}' for i in range(1024)) + '\nend\n'
run_case('queue_backpressure', [[('D2P', backpressure)]], check=require_counts(cpu_reads=1024, cpu_writes=1024, pim_writes=1024))
# 32 distinct lines in one LLC set exceed its 16 ways and force dirty writeback.
eviction = []
for group in range(4):
    eviction.append(f'0 {group * 128} :')
    eviction += [f'2 -1 {(group * 8 + bank) * (1 << 19)} : {group * 128}' for bank in range(8)]
def check_eviction(summary):
    assert summary['dram_writes'] > 0 and summary['pim_reads'] == 4, summary
run_case('p2d_dirty_eviction', [[('P2D', '\n'.join(eviction) + '\nend\n')]], 8, check=check_eviction)
run_case('invalid_dependency_timeout', [[('D2P', '0 -1 0 : 9999\nend\n')]],
         extra={'max_cpu_cycles': 1000}, expect_error='max_cpu_cycles reached')
run_case('invalid_trace_rejected', [[('D2P', '0 4096\nend\n')]], expect_error='invalid CPU dependency trace')
run_case('unsupported_mode_rejected', [[('D2P', d2p(1))]],
         extra={'simulation_type': 'CYCLE_ACCEL'}, expect_error='Only TRACE_CPU is supported')

# Full, unmodified trace contents copied from the original simulator.
for direction, forwarding in ([] if '--small' in sys.argv[3:] else [('D2P', 1), ('P2D', 8)]):
    traces_dir = ROOT / 'traces' / direction / '1MB'
    full_cores = []
    for core in range(8):
        cfg = dict(line.split('=', 1) for line in (traces_dir / f'core{core}_trace.cfg').read_text().splitlines())
        cfg = {key.strip(): value.strip() for key, value in cfg.items()}
        full_cores.append([(cfg[f'dir_id{t}'], (traces_dir / cfg[f'name_id{t}']).read_text())
                           for t in range(int(cfg['trace_num']))])
    counts = (dict(cpu_reads=131072, cpu_writes=16384, pim_reads=0, pim_writes=16384)
              if direction == 'D2P' else dict(cpu_reads=16384, cpu_writes=131072, pim_reads=16384, pim_writes=0))
    run_case('original_1MB_' + direction.lower(), full_cores, forwarding,
             extra={'context_switch_interval': 5000000, 'context_switch_overhead': 10000},
             check=require_counts(**counts))

(WORK / 'report.json').write_text(json.dumps(REPORT, indent=2) + '\n')
print(f'All {len(REPORT)} scenarios passed. Report: {WORK / "report.json"}')
