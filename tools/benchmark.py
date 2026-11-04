"""Measure the running system; JSON/CSV retain raw samples and environment metadata."""

import argparse
import concurrent.futures
import csv
from datetime import datetime, timezone
import json
from pathlib import Path
import platform
import statistics
import time
import urllib.request


def request(base, path, body=None):
    payload = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(base + path, data=payload,
                                 headers={'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, timeout=1800) as response:
        return json.load(response)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base', default='http://localhost:8080')
    parser.add_argument('--threads', type=int, nargs='+', default=[1, 2, 3, 4])
    parser.add_argument('--clients', type=int, nargs='+', default=[1, 2, 4, 8])
    parser.add_argument('--repeats', type=int, default=3)
    parser.add_argument('--requests-per-client', type=int, default=2)
    parser.add_argument('--query', default='astronomy telescope')
    parser.add_argument('--dataset', required=True, help='Host path, used only for corpus metadata')
    parser.add_argument('--output', default='docs/results')
    args = parser.parse_args()
    if args.repeats < 1 or args.requests_per_client < 1 or min(args.threads + args.clients) < 1:
        parser.error('Counts must be positive')
    out = Path(args.output)
    out.mkdir(parents=True, exist_ok=True)
    files = list(Path(args.dataset).rglob('*.txt'))
    if not files:
        parser.error('Dataset has no .txt files')
    health = request(args.base, '/api/health')
    if not health.get('ollama'):
        raise RuntimeError('A real Ollama model must be ready before end-to-end measurements')
    report = {
        'recorded_at_utc': datetime.now(timezone.utc).isoformat(),
        'client_platform': platform.platform(), 'query': args.query,
        'dataset': {'documents': len(files), 'bytes': sum(p.stat().st_size for p in files)},
        'method': 'Warm-up before measurement; warm filesystem cache; real Ollama; no cache reset',
        'index': [], 'throughput': [],
    }
    # Include all counts from one to N when requested by the experiment.
    request(args.base, '/api/index', {'threads': 1})
    for count in args.threads:
        samples = []
        for repeat in range(args.repeats):
            result = request(args.base, '/api/index', {'threads': count})
            if result['documents_indexed'] != len(files):
                raise RuntimeError('Server corpus differs from the measured host corpus')
            samples.append(result['time_ms'])
            print(f'index threads={count} repeat={repeat + 1} time_ms={samples[-1]:.2f}', flush=True)
        report['index'].append({'threads': count, 'samples_ms': samples,
                                'median_ms': statistics.median(samples)})
        (out / 'measurements.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    request(args.base, '/api/search', {'query': args.query, 'mode': 'keyword'})
    for count in args.clients:
        runs = []
        for repeat in range(args.repeats):
            total = count * args.requests_per_client
            start = time.perf_counter()
            def search(_):
                return request(args.base, '/api/search', {'query': args.query, 'mode': 'keyword'})
            with concurrent.futures.ThreadPoolExecutor(max_workers=count) as executor:
                responses = list(executor.map(search, range(total)))
            seconds = time.perf_counter() - start
            runs.append({'requests': total, 'seconds': seconds, 'requests_per_second': total / seconds,
                         'mean_server_ms': statistics.mean(r['time_ms'] for r in responses)})
            print(f'clients={count} repeat={repeat + 1} rps={total / seconds:.3f}', flush=True)
        report['throughput'].append({'clients': count, 'runs': runs,
                                    'median_rps': statistics.median(r['requests_per_second'] for r in runs)})
        (out / 'measurements.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    with (out / 'index.csv').open('w', newline='', encoding='utf-8') as handle:
        writer = csv.writer(handle)
        writer.writerow(['threads', 'repeat', 'time_ms'])
        for row in report['index']:
            writer.writerows((row['threads'], i + 1, sample) for i, sample in enumerate(row['samples_ms']))
    with (out / 'throughput.csv').open('w', newline='', encoding='utf-8') as handle:
        writer = csv.writer(handle)
        writer.writerow(['clients', 'repeat', 'requests', 'seconds', 'requests_per_second'])
        for row in report['throughput']:
            writer.writerows((row['clients'], i + 1, run['requests'], run['seconds'],
                              run['requests_per_second']) for i, run in enumerate(row['runs']))


if __name__ == '__main__':
    main()
