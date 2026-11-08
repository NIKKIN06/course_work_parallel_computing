"""Create the required figures from recorded measurements (requires matplotlib)."""

import argparse
import json
from pathlib import Path
import statistics

import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('measurements', nargs='?', default='docs/results/measurements.json')
    args = parser.parse_args()
    path = Path(args.measurements)
    data = json.loads(path.read_text(encoding='utf-8'))
    for key, xkey, ykey, xlabel, ylabel, filename in [
        ('index', 'threads', 'median_ms', 'Кількість потоків', 'Час побудови, с', 'index-scaling'),
        ('throughput', 'clients', 'median_rps', 'Одночасні клієнти', 'Запитів / с', 'throughput'),
    ]:
        rows = data[key]
        if not rows:
            raise ValueError(f'No completed {key} measurements')
        xs = [row[xkey] for row in rows]
        ys = [row[ykey] / (1000 if key == 'index' else 1) for row in rows]
        fig, ax = plt.subplots(figsize=(7.2, 4.2), layout='constrained')
        samples = [[sample / 1000 for sample in row['samples_ms']] if key == 'index'
                   else [run['requests_per_second'] for run in row['runs']] for row in rows]
        lower = [median - min(values) for median, values in zip(ys, samples)]
        upper = [max(values) - median for median, values in zip(ys, samples)]
        ax.errorbar(xs, ys, yerr=[lower, upper], fmt='o-', color='#164f70', capsize=4,
                    label='Медіана; діапазон повторів')
        ax.legend()
        ax.set(xlabel=xlabel, ylabel=ylabel, xticks=xs)
        ax.grid(alpha=0.25)
        ax.set_ylim(bottom=0)
        for extension in ('png', 'pdf'):
            fig.savefig(path.parent / f'{filename}.{extension}', dpi=180)
        plt.close(fig)
    baseline = next((row['median_ms'] for row in data['index'] if row['threads'] == 1), None)
    lines = ['# Фактичні результати', '',
             f"Корпус: {data['dataset']['documents']} документів, {data['dataset']['bytes']} байтів.",
             f"Час запису UTC: {data['recorded_at_utc']}.", f"Методика: {data['method']}.", '',
             '| Потоки | Медіана, с | Прискорення T1/Tn | Ефективність S/n |',
             '|---|---|---|---|']
    for row in data['index']:
        speedup = baseline / row['median_ms'] if baseline else 0
        lines.append(f"| {row['threads']} | {row['median_ms']/1000:.3f} | {speedup:.3f} | "
                     f"{speedup/row['threads']:.3f} |")
    lines += ['', '![Час побудови](index-scaling.png)', '',
              '| Клієнти | Медіана запитів/с | Медіана середнього серверного часу, мс |',
              '|---|---|---|']
    lines += [f"| {r['clients']} | {r['median_rps']:.4f} | "
              f"{statistics.median(run['mean_server_ms'] for run in r['runs']):.1f} |"
              for r in data['throughput']]
    lines += ['', '![Пропускна здатність](throughput.png)', '',
              'Сирі повтори й тривалості збережено в measurements.json та CSV.', '']
    (path.parent / 'README.md').write_text('\n'.join(lines), encoding='utf-8')


if __name__ == '__main__':
    main()
