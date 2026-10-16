"""Extract text files from the supplied Zenodo archive without overwriting files."""

import argparse
from pathlib import Path
import shutil
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive')
    parser.add_argument('output')
    args = parser.parse_args()
    root = Path(args.output).resolve()
    root.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(args.archive) as archive:
        files = [item for item in archive.infolist() if not item.is_dir() and item.filename.endswith('.txt')]
        size = sum(item.file_size for item in files)
        if shutil.disk_usage(root).free < size:
            raise RuntimeError('Insufficient free disk space')
        for item in files:
            target = (root / item.filename).resolve()
            if not target.is_relative_to(root):
                raise ValueError('Archive path leaves the selected output directory')
            target.parent.mkdir(parents=True, exist_ok=True)
            if target.exists():
                raise FileExistsError(f'Refusing to overwrite {target}')
            with archive.open(item) as source, target.open('xb') as destination:
                shutil.copyfileobj(source, destination)
        print(f'Extracted {len(files)} documents, {size} bytes into {root}')


if __name__ == '__main__':
    main()
