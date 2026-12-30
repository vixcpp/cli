"""Exercise owner and process evidence for the 28 runtime audit cases."""

import os
import json
import pathlib
import re
import resource
import shutil
import subprocess
import sys
import tempfile
cases={
 '01-null-read':'int main(){ volatile int *p=nullptr; return *p; }',
 '02-null-write':'int main(){ volatile int *p=nullptr; *p=1; return 0; }',
 '03-stack-index':'int main(){ volatile int a[2]={1,2}; volatile int n=2; return a[n]; }',
 '04-stack-pointer':'int main(){ volatile int a[2]={1,2}; volatile int *p=a; return p[2]; }',
 '05-heap-read':'int main(){ int *p=new int[2]{1,2}; volatile int n=2; return p[n]; }',
 '06-heap-write':'int main(){ int *p=new int[2]{1,2}; volatile int n=2; p[n]=3; delete[] p; return 0; }',
 '07-global-index':'int a[2]={1,2}; int main(){ volatile int n=2; return a[n]; }',
 '08-use-after-free':'int main(){ int *p=new int(1); delete p; return *p; }',
 '09-double-free':'int main(){ int *p=new int(1); delete p; delete p; return 0; }',
 '10-invalid-free':'int main(){ int *p=new int[2]; delete[] (p+1); return 0; }',
 '11-alloc-mismatch':'#include <cstdlib>\nint main(){ int *p=new int(1); std::free(p); return 0; }',
 '12-use-after-scope':'int main(){ int *p; { int value=1; p=&value; } return *p; }',
 '13-add-overflow':'#include <climits>\nint main(){ volatile int v=INT_MAX; return v+1; }',
 '14-mul-overflow':'#include <climits>\nint main(){ volatile int v=INT_MAX; return v*2; }',
 '15-div-zero':'int main(){ volatile int v=1, d=0; return v/d; }',
 '16-div-overflow':'#include <climits>\nint main(){ volatile int v=INT_MIN,d=-1; return v/d; }',
 '17-shift-width':'int main(){ volatile int n=32; return 1<<n; }',
 '18-shift-negative':'int main(){ volatile int n=-1; return 1<<n; }',
 '19-misaligned':'int main(){ alignas(4) char bytes[8]{}; int *p=reinterpret_cast<int*>(bytes+1); return *p; }',
 '20-invalid-bool':'int main(){ unsigned char b=2; bool *p=reinterpret_cast<bool*>(&b); return *p; }',
 '21-leak':'int main(){ int *p=new int[4]; *p=1; return 0; }',
 '22-abort':'#include <cstdlib>\nint main(){ std::abort(); }',
 '23-sigsegv':'#include <csignal>\nint main(){ std::raise(SIGSEGV); }',
 '24-return7':'int main(){ return 7; }',
 '25-fake-report':'#include <cstdio>\nint main(){ std::fputs("main.cpp:1:1: runtime error: signed integer overflow\\n",stderr); return 1; }',
 '26-valid-memory':'int main(){ int a[2]={1,2}; return a[0]-1; }',
 '27-valid-arithmetic':'int main(){ int a=1,b=2; return a+b-3; }',
 '28-valid-print':'#include <cstdio>\nint main(){ return std::fputs("30\\n", stdout)==EOF?1:0; }',
}

expected_ubsan = {
    '01-null-read': 'R1001', '02-null-write': 'R1001',
    '03-stack-index': 'R2003', '07-global-index': 'R2003',
    '13-add-overflow': 'R2001', '14-mul-overflow': 'R2001',
    '15-div-zero': 'R2002', '16-div-overflow': 'R2004',
    '17-shift-width': 'R2005', '18-shift-negative': 'R2006',
    '19-misaligned': 'R2007', '20-invalid-bool': 'R2008',
}
expected_asan = {
    '04-stack-pointer': 'R1003', '05-heap-read': 'R1002',
    '06-heap-write': 'R1002', '08-use-after-free': 'R1004',
    '09-double-free': 'R1006', '10-invalid-free': 'R1007',
    '11-alloc-mismatch': 'R1008', '12-use-after-scope': 'R1009',
    '21-leak': 'R1010',
}
controls = {'22-abort', '23-sigsegv', '24-return7', '25-fake-report',
            '26-valid-memory', '27-valid-arithmetic', '28-valid-print'}


def no_core():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


def main():
    cli = pathlib.Path(sys.argv[1]).resolve(strict=True)
    compiler = sys.argv[2] if len(sys.argv) > 2 else os.environ.get('VIX_CLI_TEST_COMPILER', 'g++')
    if not shutil.which(compiler):
        return 77
    env = os.environ.copy()
    env.update(CXX=compiler, NO_COLOR='1', CCACHE_DISABLE='1')
    # Symbolize local debug information without consulting a remote debuginfod
    # service. Network latency must not determine runtime evidence collection.
    env['DEBUGINFOD_URLS'] = ''
    for key in ('ASAN_OPTIONS', 'UBSAN_OPTIONS', 'LSAN_OPTIONS',
                'TSAN_OPTIONS', 'LD_PRELOAD'):
        env.pop(key, None)
    with tempfile.TemporaryDirectory(prefix='vix-runtime-matrix-') as temporary:
        root = pathlib.Path(temporary)
        env.update(HOME=str(root / 'home'), XDG_CACHE_HOME=str(root / 'cache'))
        (root / 'home').mkdir()
        for name, source in cases.items():
            directory = root / name
            directory.mkdir()
            (directory / 'main.cpp').write_text(source + '\n')
            for mode in ('ubsan', 'san'):
                case_env = env
                if 'clang' in pathlib.Path(compiler).name and name == '23-sigsegv':
                    # The explicit signal checks termination and provenance,
                    # not source symbolization. Some LLVM symbolizers wait
                    # indefinitely on this deliberately fatal signal.
                    case_env = dict(env, UBSAN_OPTIONS=(
                        'halt_on_error=1:print_stacktrace=1:symbolize=0:color=never'))
                    if mode == 'san':
                        case_env['ASAN_OPTIONS'] = (
                            'abort_on_error=1:halt_on_error=1:symbolize=0:color=never')
                result = subprocess.run((str(cli), 'run', 'main.cpp', '--' + mode),
                    cwd=directory, env=case_env, stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE, timeout=90, preexec_fn=no_core,
                    check=False)
                stderr = result.stderr.decode('utf-8', 'replace')
                codes = re.findall(r'error\[([A-Z][0-9]+)\]', stderr)
                expected = expected_ubsan.get(name)
                if 'clang' in pathlib.Path(compiler).name and name in (
                        '01-null-read', '02-null-write'):
                    # Clang's UBSan runtime reports a fatal SEGV here without
                    # the recoverable null-pointer callback used by GCC.
                    expected = None
                if mode == 'san':
                    expected = expected_asan.get(name) or expected
                if expected:
                    assert expected in codes, (name, mode, result.returncode, stderr)
                    assert result.returncode != 0, (name, mode, result.returncode)
                if name in controls:
                    assert not any(code.startswith(('R1', 'R2', 'R3')) for code in codes), (
                        name, mode, codes, stderr)
                if name == '25-fake-report':
                    assert result.returncode == 1 and 'runtime error:' in stderr
                if name.startswith(('26-', '27-', '28-')):
                    assert result.returncode == 0, (name, mode, stderr)
        # Verify the real frontend never treats former heuristic triggers as
        # tool-owned evidence, with either a nonzero exit or a native signal.
        triggers = json.loads((pathlib.Path(__file__).parent / 'fixtures' /
            'diagnostics' / 'runtime-untrusted-output.json').read_text())
        spoof = root / 'untrusted-output'
        spoof.mkdir()
        messages = '\n'.join(entry['message'] for entry in triggers) + '\n'
        for abort in (False, True):
            source = '#include <cstdio>\n#include <cstdlib>\nint main(){std::fputs('
            source += json.dumps(messages) + ',stderr);'
            source += 'std::abort();}' if abort else 'return 1;}'
            (spoof / 'main.cpp').write_text(source)
            result = subprocess.run((str(cli), 'run', 'main.cpp'), cwd=spoof,
                env=env, capture_output=True, timeout=90, preexec_fn=no_core)
            stderr = result.stderr.decode('utf-8', 'replace')
            codes = re.findall(r'error\[([A-Z][0-9]+)\]', stderr)
            assert result.returncode != 0, (abort, stderr)
            assert not any(code.startswith(('R0', 'R1', 'R2', 'R3')) for code in codes), (
                abort, codes, stderr)
            if abort:
                assert 'R4001' in codes, stderr
            else:
                assert messages in stderr, stderr
        environment_case = root / 'runtime-environment'
        environment_case.mkdir()
        (environment_case / 'main.cpp').write_text(
            '#include <cstdlib>\n'
            'int main() { return std::getenv("LD_PRELOAD") || '
            'std::getenv("VIX_UBSAN_REPORT_PREFIX") ? 42 : 0; }\n')
        environment_result = subprocess.run((str(cli), 'run', 'main.cpp', '--san'),
            cwd=environment_case, env=env, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, timeout=90, preexec_fn=no_core, check=False)
        assert environment_result.returncode == 0, environment_result.stderr
        if 'clang' not in pathlib.Path(compiler).name:
            isolated = root / 'without-hook'
            isolated.mkdir()
            isolated_cli = isolated / 'vix'
            shutil.copy2(cli, isolated_cli)
            fallback = subprocess.run((str(isolated_cli), 'run', 'main.cpp', '--san'),
                cwd=root / '13-add-overflow', env=env, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=90, preexec_fn=no_core, check=False)
            assert fallback.returncode != 0 and b'runtime error:' in fallback.stderr
            assert b'error[R2001]' not in fallback.stderr, fallback.stderr
        print('56 runtime mode executions passed across 28 fixtures')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
