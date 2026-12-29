"""Run the independent standalone prerequisites concurrently, without skipping failures."""
from concurrent.futures import ThreadPoolExecutor
import subprocess
import sys


def main():
    tasks = {
        'Core boundary checks': [
            sys.executable, '-I', '-B', 'tests/test_core_boundary.py', '--parallel',
        ],
        'Configure standalone build': [
            'cmake', '-S', '.', '-B', 'build', '-DBUILD_TESTING=ON',
            '-DCMAKE_BUILD_TYPE=Release', *sys.argv[1:],
        ],
    }

    def run(command):
        return subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              text=True, errors='backslashreplace')

    # The boundary fixtures create private temporary Git repos and do not read
    # or modify the build directory owned by CMake. Preserve each exit status.
    with ThreadPoolExecutor(max_workers=2) as pool:
        results = list(pool.map(run, tasks.values()))
    for name, result in zip(tasks, results):
        print(f'{name} (exit {result.returncode}):')
        print(result.stdout, end='')
    return int(any(result.returncode != 0 for result in results))


if __name__ == '__main__':
    sys.exit(main())
