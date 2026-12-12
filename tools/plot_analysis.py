"""Draw speedup/efficiency/Karp-Flatt and request-time figures; print report table values."""

import argparse
import json
from pathlib import Path
import statistics

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

BLUE, ORANGE, GREY = '#164f70', '#c97b2c', '#9aabb9'


def num(value, digits):
    return f'{value:.{digits}f}'.replace('.', ',')


def karp_flatt(speedup, threads):
    return None if threads == 1 else (1 / speedup - 1 / threads) / (1 - 1 / threads)


def save(fig, folder, name):
    for extension in ('png', 'pdf'):
        fig.savefig(folder / f'{name}.{extension}', dpi=180)
    plt.close(fig)


def index_analysis(rows, folder):
    baseline = next(row['median_ms'] for row in rows if row['threads'] == 1)
    threads = [row['threads'] for row in rows]
    speedup = [baseline / row['median_ms'] for row in rows]
    efficiency = [s / n for s, n in zip(speedup, threads)]
    metric = [karp_flatt(s, n) for s, n in zip(speedup, threads)]

    print('Таблиця 4.4: потоки | повтори, с | медіана, с | S | E | e')
    for row, s, e, k in zip(rows, speedup, efficiency, metric):
        samples = '; '.join(num(x / 1000, 2) for x in row['samples_ms'])
        print(f"{row['threads']} | {samples} | {num(row['median_ms'] / 1000, 3)} | "
              f"{num(s, 3)} | {num(e, 3)} | {'—' if k is None else num(k, 3)}")

    fig, (left, right) = plt.subplots(1, 2, figsize=(10, 4.2), layout='constrained')
    left.plot(threads, threads, '--', color='grey', label='Ідеальне (лінійне)')
    left.plot(threads, speedup, 'o-', color=BLUE, label='Виміряне T1/Tn')
    for n, s in zip(threads, speedup):
        left.annotate(f'{s:.2f}', (n, s), textcoords='offset points', xytext=(4, -12), fontsize=8)
    left.set(title='а) прискорення', xlabel='Кількість потоків', ylabel='Прискорення S',
             xticks=threads)
    left.legend()
    left.grid(alpha=0.25)

    width = 0.38
    right.bar([n - width / 2 for n in threads], efficiency, width, color=BLUE,
              label='Ефективність S/n')
    measured = [(n, k) for n, k in zip(threads, metric) if k is not None]
    right.bar([n + width / 2 for n, _ in measured], [k for _, k in measured], width,
              color=ORANGE, label='Метрика Карпа–Флетта e')
    for n, value in zip(threads, efficiency):
        right.text(n - width / 2, value + 0.01, f'{value:.2f}', ha='center', fontsize=7)
    for n, value in measured:
        right.text(n + width / 2, value + 0.01, f'{value:.2f}', ha='center', fontsize=7)
    right.set(title='б) ефективність і частка накладних витрат', xlabel='Кількість потоків',
              ylabel='Значення', xticks=threads)
    right.legend()
    right.grid(alpha=0.25, axis='y')
    save(fig, folder, 'index-speedup')


def throughput_analysis(rows, folder):
    base_rps = rows[0]['median_rps']
    clients, server, client = [], [], []
    print('\nТаблиця 4.5: клієнти | запитів у повторі | медіана, запитів/с | зростання | '
          'серверний час, мс | час запиту у клієнта, с')
    for row in rows:
        per_client = row['runs'][0]['requests'] // row['clients']
        server_ms = statistics.median(run['mean_server_ms'] for run in row['runs'])
        client_s = statistics.median(run['seconds'] / per_client for run in row['runs'])
        clients.append(row['clients'])
        server.append(server_ms / 1000)
        client.append(client_s)
        print(f"{row['clients']} | {row['runs'][0]['requests']} | {num(row['median_rps'], 4)} | "
              f"{num(row['median_rps'] / base_rps, 2)} | {num(server_ms, 1)} | {num(client_s, 2)}")

    last = rows[-1]
    print(f"\nЗакон Літтла для {last['clients']} клієнтів: L = {num(last['median_rps'], 2)} × "
          f"{num(client[-1], 2)} ≈ {num(last['median_rps'] * client[-1], 1)}; серверна частина "
          f"L = {num(last['median_rps'] * server[-1], 1)}")

    fig, ax = plt.subplots(figsize=(7.2, 4.2), layout='constrained')
    positions = range(len(clients))
    ax.bar(positions, server, color=BLUE,
           label='Серверний time_ms (розширення + пошук + фрагменти)')
    ax.bar(positions, [c - s for c, s in zip(client, server)], bottom=server, color=GREY,
           label='Поза серверним вимірюванням (HTTP, клієнт)')
    for x, total in zip(positions, client):
        ax.text(x, total + 0.05, f'{total:.2f} с', ha='center', fontsize=8)
    ax.set(xticks=list(positions), xticklabels=clients, xlabel='Одночасні клієнти',
           ylabel='Середній час одного запиту, с')
    ax.legend(loc='upper left')
    ax.grid(alpha=0.25, axis='y')
    save(fig, folder, 'request-time')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('measurements', nargs='?', default='docs/results/measurements.json')
    args = parser.parse_args()
    path = Path(args.measurements)
    data = json.loads(path.read_text(encoding='utf-8'))
    if not data['index'] or not data['throughput']:
        raise ValueError('Finish measurements before plotting the analysis')
    index_analysis(data['index'], path.parent)
    throughput_analysis(data['throughput'], path.parent)


if __name__ == '__main__':
    main()
