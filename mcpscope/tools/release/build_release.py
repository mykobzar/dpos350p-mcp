#!/usr/bin/env python3
"""Release build of the ESP32-C5 module firmware: two builds of one commit, four sha256, release record.

T8 task A6, the T8 specification §5, model M8.

What it does:
  1. `git archive <commit> mcpscope/esp` is unpacked into two different, empty directories. Nothing outside the commit
     can enter: the working copy is not read at all.
  2. The unpacked tree is refused when it has a file `secrets.h`, the text `SECRET_`, a reference to `secrets.h` in the
     build inputs, or no committed `dependencies.lock`.
  3. ESP-IDF is refused when its version is not the pinned one, when tracked files or submodules are changed, or when
     it holds untracked files that the build could read.
  4. Both directories are built with one fixed command in an emptied environment.
  5. After the build every archived file must be unchanged and no new file may exist beside the known build outputs.
  6. sha256 of dposesp.bin, bootloader.bin, partition-table.bin, ota_data_initial.bin of the two builds are compared.
  7. Only when all four are equal: the four files, SHA256SUMS and release.json go to the release directory.

Exit code: 0 = record written; 1 = the builds differ; 2 = refusal before or after the build; 3 = a build failed.
"""
import argparse
import datetime
import hashlib
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys

PINNED_IDF = 'v5.5.6'
BOARD = 'c5'
TARGET = 'esp32c5'
UPD_WIFI_APPLY = '1'             # project decision of 2026-12-25: the Wi-Fi apply exception stays on
BUILD_DIR = 'build_' + BOARD
SDKCONFIG = 'sdkconfig.' + BOARD
BUILD_CMD = ('idf.py -B %s -D SDKCONFIG=%s -D IDF_TARGET=%s -D UPD_WIFI_APPLY=%s build'
             % (BUILD_DIR, SDKCONFIG, TARGET, UPD_WIFI_APPLY))
ESP_SUBDIR = 'mcpscope/esp'
ARTIFACTS = (                    # name in the release directory, path under the IDF build directory
    ('dposesp.bin', 'dposesp.bin'),
    ('bootloader.bin', 'bootloader/bootloader.bin'),
    ('partition-table.bin', 'partition_table/partition-table.bin'),
    ('ota_data_initial.bin', 'ota_data_initial.bin'),
)
EXTRA_COMPARED = (('dposesp.elf', 'dposesp.elf'), ('dposesp.map', 'dposesp.map'))   # recorded, not a gate
GENERATED = (BUILD_DIR, 'managed_components', SDKCONFIG, SDKCONFIG + '.old')        # what a build may add to the tree
# untracked files in the IDF tree with these endings could be read by a build; other strays (logs) are only recorded
IDF_INPUT_ENDINGS = ('.c', '.h', '.S', '.s', '.cpp', '.hpp', '.inc', '.cmake', '.txt', '.py', '.ld', '.lf', '.in',
                     '.yml', '.yaml', '.json', '.csv', '.a', '.o', '.rename', '.projbuild')
CLEAN_ENV_KEEP = ('HOME',)
CLEAN_PATH = '/usr/local/bin:/usr/bin:/bin'


class Refusal(Exception):
    pass


class BuildFailed(Exception):
    pass


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, **kw)


def git(repo, *args):
    r = run(['git', '-C', repo] + list(args))
    if r.returncode != 0:
        raise Refusal('git %s failed in %s: %s' % (args[0], repo, r.stderr.decode(errors='replace').strip()[:300]))
    return r.stdout


# ---------------------------------------------------------------- source

def resolve_commit(repo, commit):
    out = git(repo, 'rev-parse', '--verify', commit + '^{commit}').decode().strip()
    if not re.fullmatch(r'[0-9a-f]{40}', out):
        raise Refusal('cannot resolve commit %s' % commit)
    return out


def unpack(repo, commit, dest):
    """git archive of mcpscope/esp of the commit into the empty directory dest. Returns the esp directory."""
    if os.path.exists(dest) and os.listdir(dest):
        raise Refusal('build directory %s is not empty' % dest)
    os.makedirs(dest, exist_ok=True)
    ar = subprocess.Popen(['git', '-C', repo, 'archive', '--format=tar', commit, ESP_SUBDIR],
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    tar = run(['tar', '-x', '-C', dest], stdin=ar.stdout)
    ar.stdout.close()
    err = ar.stderr.read()
    if ar.wait() != 0 or tar.returncode != 0:
        raise Refusal('git archive %s %s failed: %s' % (commit, ESP_SUBDIR, (err + tar.stderr).decode(errors='replace')[:300]))
    esp = os.path.join(dest, ESP_SUBDIR)
    if not os.path.isfile(os.path.join(esp, 'CMakeLists.txt')):
        raise Refusal('commit %s has no %s/CMakeLists.txt' % (commit, ESP_SUBDIR))
    return esp


def tree_sums(esp):
    """{relative path: sha256} of every file under esp, build outputs left out."""
    out = {}
    for root, dirs, files in os.walk(esp):
        if root == esp:
            dirs[:] = [d for d in dirs if d not in GENERATED]
        dirs.sort()
        for f in files:
            rel = os.path.relpath(os.path.join(root, f), esp)
            if root == esp and f in GENERATED:
                continue
            p = os.path.join(root, f)
            out[rel] = 'link:' + os.readlink(p) if os.path.islink(p) else sha256_file(p)
    return out


def check_tree(esp, rehearsal=False):
    """Refusals of step 2. Returns the list of findings waived by a rehearsal (empty in a release run)."""
    bad = []
    for root, _dirs, files in os.walk(esp):
        for f in sorted(files):
            p = os.path.join(root, f)
            rel = os.path.relpath(p, esp)
            if f == 'secrets.h':
                bad.append('file %s' % rel)
                continue
            if os.path.islink(p):
                bad.append('symbolic link %s (its target is outside the commit)' % rel)
                continue
            data = open(p, 'rb').read()
            if b'SECRET_' in data:
                bad.append('text SECRET_ in %s' % rel)
            build_input = rel.startswith('main' + os.sep) or f == 'CMakeLists.txt' or f.endswith(('.sh', '.cmake'))
            if build_input and b'secrets.h' in data:
                bad.append('reference to secrets.h in %s' % rel)
    if not os.path.isfile(os.path.join(esp, 'dependencies.lock')):
        raise Refusal('the commit has no %s/dependencies.lock: the component versions would be an untracked input' % ESP_SUBDIR)
    for g in GENERATED:
        if os.path.exists(os.path.join(esp, g)):
            raise Refusal('the commit holds %s/%s, which the build must create itself' % (ESP_SUBDIR, g))
    if bad:
        if not rehearsal:
            raise Refusal('compiled-in secrets are still in the tree:\n  ' + '\n  '.join(bad))
        return bad
    return []


def project_version(esp):
    m = re.search(r'set\(\s*PROJECT_VER\s+"([^"]+)"', open(os.path.join(esp, 'CMakeLists.txt')).read())
    if not m:
        raise Refusal('CMakeLists.txt has no constant PROJECT_VER: IDF would take the version from git')
    return m.group(1)


def lock_facts(esp):
    text = open(os.path.join(esp, 'dependencies.lock')).read()
    m = re.search(r'^  espressif/mdns:\n((?:    .*\n|\s*\n)+)', text, re.M)
    block = m.group(1) if m else ''
    h = re.search(r'component_hash:\s*([0-9a-f]{64})', block)
    v = re.search(r'^    version:\s*(\S+)', block, re.M)
    if not h or not v:
        raise Refusal('dependencies.lock has no espressif/mdns entry with a component hash')
    return {'mdns_version': v.group(1), 'mdns_component_hash': h.group(1),
            'dependencies_lock_sha256': hashlib.sha256(text.encode()).hexdigest()}


# ---------------------------------------------------------------- ESP-IDF

def check_idf(idf, pinned=PINNED_IDF):
    """Version as IDF itself takes it (tools/cmake/build.cmake: version.txt, else git describe), and a clean tree."""
    if not os.path.isfile(os.path.join(idf, 'export.sh')):
        raise Refusal('%s is not an ESP-IDF directory (no export.sh)' % idf)
    info = {'path_note': 'not recorded (private)', 'commit': None, 'untracked_ignored': []}
    vt = os.path.join(idf, 'version.txt')
    is_git = os.path.exists(os.path.join(idf, '.git'))
    if os.path.isfile(vt):
        ver = open(vt).read().strip()
        info['version_source'] = 'version.txt'
    elif is_git:
        head = git(idf, 'rev-parse', 'HEAD').decode().strip()
        ver = git(idf, 'describe', head, '--match=v*.*').decode().strip()
        info['version_source'] = 'git describe'
    else:
        raise Refusal('cannot tell the ESP-IDF version: no version.txt and not a git clone')
    if ver != pinned:
        raise Refusal('ESP-IDF version is %s, the release is pinned to %s' % (ver, pinned))
    info['version'] = ver
    if is_git:
        info['commit'] = git(idf, 'rev-parse', 'HEAD').decode().strip()
        changed, inputs = [], []
        for ln in git(idf, 'status', '--porcelain', '--untracked-files=all').decode().splitlines():
            st, path = ln[:2], ln[3:]
            if st == '??':
                base = os.path.basename(path)
                if base.endswith(IDF_INPUT_ENDINGS) or base.startswith('Kconfig') or '.' not in base:
                    inputs.append(path)
                else:
                    info['untracked_ignored'].append(path)
            else:
                changed.append(ln)
        sub = [ln for ln in git(idf, 'submodule', 'status', '--recursive').decode().splitlines() if ln[:1] in '+-U']
        if changed or sub:
            raise Refusal('the ESP-IDF tree is changed against commit %s:\n  %s'
                          % (info['commit'], '\n  '.join((changed + sub)[:20])))
        if inputs:
            raise Refusal('the ESP-IDF tree holds untracked files a build could read:\n  ' + '\n  '.join(inputs[:20]))
    return info


def clean_env():
    env = {k: os.environ[k] for k in CLEAN_ENV_KEEP if k in os.environ}
    env.update(PATH=CLEAN_PATH, LANG='C.UTF-8', LC_ALL='C.UTF-8', TERM='dumb')
    return env


def in_idf(idf, script, cwd, **kw):
    """Run a shell line with the IDF environment loaded, in the emptied environment."""
    line = '. "$1/export.sh" >/dev/null 2>&1 || { echo "export.sh failed" >&2; exit 97; }; ' + script
    return subprocess.Popen(['bash', '-c', line, 'bash', idf], cwd=cwd, env=clean_env(), **kw)


def tool_versions(idf, cwd):
    out = {}
    for key, cmd in (('compiler', 'riscv32-esp-elf-gcc --version'), ('cmake', 'cmake --version'),
                     ('ninja', 'ninja --version'), ('python', 'python3 --version')):
        p = in_idf(idf, cmd, cwd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        o, _e = p.communicate()
        if p.returncode != 0 or not o.strip():
            raise Refusal('cannot read the version of the %s' % key)
        out[key] = o.decode(errors='replace').splitlines()[0].strip()
    return out


# ---------------------------------------------------------------- build and compare

def start_build(idf, esp, log_path):
    log = open(log_path, 'wb')
    return in_idf(idf, BUILD_CMD, esp, stdout=log, stderr=subprocess.STDOUT), log


def check_after_build(esp, before):
    """No archived file changed, nothing new beside the known outputs (step 5)."""
    after = tree_sums(esp)
    diffs = []
    for rel in sorted(set(before) | set(after)):
        if rel not in after:
            diffs.append('removed by the build: %s' % rel)
        elif rel not in before:
            diffs.append('created by the build outside the build directory: %s' % rel)
        elif before[rel] != after[rel]:
            diffs.append('changed by the build: %s' % rel)
    if diffs:
        raise Refusal('the build did not leave the source as committed:\n  ' + '\n  '.join(diffs[:20]))


def image_version(path):
    """Version string of esp_app_desc_t in an application image (magic 0xABCD5432 at offset 32, version at 48)."""
    b = open(path, 'rb').read(80)
    if len(b) < 80 or struct.unpack_from('<I', b, 32)[0] != 0xABCD5432:
        return None
    return b[48:80].split(b'\0')[0].decode(errors='replace')


def artifact_sums(esp, items):
    out = {}
    for name, rel in items:
        p = os.path.join(esp, BUILD_DIR, rel)
        if not os.path.isfile(p):
            raise BuildFailed('the build did not produce %s' % rel)
        out[name] = {'sha256': sha256_file(p), 'size': os.path.getsize(p)}
    return out


def main(argv=None):
    here = os.path.dirname(os.path.abspath(__file__))
    ap = argparse.ArgumentParser(description='Reproducible release build of the ESP32-C5 module firmware (T8 A6).')
    ap.add_argument('--commit', required=True, help='commit to release (the working copy is not used)')
    ap.add_argument('--repo', default=os.path.normpath(os.path.join(here, '..', '..', '..')),
                    help='git repository (default: the one this script is in)')
    ap.add_argument('--work', required=True, help='empty or new directory for the two builds')
    ap.add_argument('--out', required=True, help='release directory to create (must not exist or be empty)')
    ap.add_argument('--idf', default=os.path.expanduser('~/esp/esp-idf-v5.5'), help='ESP-IDF %s directory' % PINNED_IDF)
    ap.add_argument('--sequential', action='store_true', help='build one after the other instead of both at once')
    ap.add_argument('--rehearsal', action='store_true',
                    help='try the procedure on a commit that still has compiled-in secrets: writes '
                         'REHEARSAL-release.json, copies no image, the result is not a release')
    a = ap.parse_args(argv)
    try:
        repo, work, out, idf = (os.path.abspath(p) for p in (a.repo, a.work, a.out, a.idf))
        commit = resolve_commit(repo, a.commit)
        if os.path.exists(out) and os.listdir(out):
            raise Refusal('release directory %s is not empty' % out)
        if os.path.exists(work) and os.listdir(work):
            raise Refusal('work directory %s is not empty' % work)
        idf_info = check_idf(idf)
        # two different paths of different length and depth: a path that leaks into the image shows as a difference
        dirs = [os.path.join(work, 'a'), os.path.join(work, 'second-build-directory', 'nested', 'b')]
        esps = [unpack(repo, commit, d) for d in dirs]
        waived = check_tree(esps[0], a.rehearsal)
        check_tree(esps[1], a.rehearsal)
        before = [tree_sums(e) for e in esps]
        if before[0] != before[1]:
            raise Refusal('the two unpacked trees differ')
        version = project_version(esps[0])
        lock = lock_facts(esps[0])
        tools = tool_versions(idf, esps[0])

        print('commit %s, version %s, ESP-IDF %s' % (commit, version, idf_info['version']))
        print('command: %s' % BUILD_CMD)
        logs = [os.path.join(work, 'build-a.log'), os.path.join(work, 'build-b.log')]
        times, procs = [], []
        for i, esp in enumerate(esps):
            times.append(datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'))
            print('build %d in %s (log %s)' % (i + 1, esp, logs[i]))
            sys.stdout.flush()
            p, log = start_build(idf, esp, logs[i])
            procs.append((p, log))
            if a.sequential:
                p.wait()
        for i, (p, log) in enumerate(procs):
            rc = p.wait()
            log.close()
            if rc != 0:
                raise BuildFailed('build %d failed with code %d, see %s' % (i + 1, rc, logs[i]))
        for esp, b in zip(esps, before):
            check_after_build(esp, b)

        sums = [artifact_sums(e, ARTIFACTS) for e in esps]
        extra = [artifact_sums(e, EXTRA_COMPARED) for e in esps]
        differ = [n for n, _ in ARTIFACTS if sums[0][n] != sums[1][n]]
        for n, _ in ARTIFACTS:
            print('%-22s %s  %s' % (n, sums[0][n]['sha256'], 'equal' if n not in differ else 'DIFFERENT: ' + sums[1][n]['sha256']))
        extra_differ = [n for n, _ in EXTRA_COMPARED if extra[0][n] != extra[1][n]]
        for n in extra_differ:
            print('note: %s differs between the two builds (not one of the four released files)' % n)
        if differ:
            print('RESULT: the two builds differ in %s. The release is blocked; both build directories are kept in %s'
                  % (', '.join(differ), work), file=sys.stderr)
            return 1
        img_ver = image_version(os.path.join(esps[0], BUILD_DIR, 'dposesp.bin'))
        if img_ver != version:
            raise Refusal('the image says version %s, CMakeLists.txt says %s' % (img_ver, version))

        record = {
            'what': 'ESP32-C5 module firmware dposesp, release build record (T8 A6, spec §5 item 4)',
            'rehearsal': bool(a.rehearsal),
            'commit': commit,
            'source': 'git archive %s %s' % (commit, ESP_SUBDIR),
            'version': version,
            'board': BOARD, 'target': TARGET, 'upd_wifi_apply': int(UPD_WIFI_APPLY),
            'build_command': BUILD_CMD,
            'build_environment': 'emptied: PATH=%s, LANG=LC_ALL=C.UTF-8, HOME; then ESP-IDF export.sh' % CLEAN_PATH,
            'files': sums[0],
            'not_released_but_compared': {n: {'sha256': extra[0][n]['sha256'], 'equal_in_both_builds': n not in extra_differ}
                                          for n, _ in EXTRA_COMPARED},
            'two_builds': {'equal': True, 'started_utc': times, 'at_once': not a.sequential,
                           'directories_relative_to_work': [os.path.relpath(e, work) for e in esps]},
            'esp_idf': {'version': idf_info['version'], 'version_source': idf_info['version_source'],
                        'commit': idf_info['commit'], 'untracked_files_not_build_inputs': idf_info['untracked_ignored']},
            'tools': tools,
            'components': lock,
            'host': '%s %s' % (platform.system(), platform.machine()),
            'secret_scan': None,
        }
        if a.rehearsal:
            record['rehearsal_waived'] = waived
        os.makedirs(out, exist_ok=True)
        if a.rehearsal:
            rec_path = os.path.join(out, 'REHEARSAL-release.json')
        else:
            rec_path = os.path.join(out, 'release.json')
            with open(os.path.join(out, 'SHA256SUMS'), 'w') as f:
                for n, rel in ARTIFACTS:
                    shutil.copyfile(os.path.join(esps[0], BUILD_DIR, rel), os.path.join(out, n))
                    if sha256_file(os.path.join(out, n)) != sums[0][n]['sha256']:
                        raise Refusal('copy of %s does not match' % n)
                    f.write('%s  %s\n' % (sums[0][n]['sha256'], n))
        with open(rec_path, 'w') as f:
            json.dump(record, f, indent=2, sort_keys=True)
            f.write('\n')
        print('RESULT: four sha256 equal in both builds. Record: %s' % rec_path)
        if a.rehearsal:
            print('REHEARSAL: this is not a release (%d findings waived)' % len(waived))
        print('next: scan_secrets.py --build-dir %s --release-dir %s --record %s --values-file <private file>'
              % (os.path.join(esps[0], BUILD_DIR), out, rec_path))
        return 0
    except Refusal as e:
        print('REFUSED: %s' % e, file=sys.stderr)
        return 2
    except BuildFailed as e:
        print('BUILD FAILED: %s' % e, file=sys.stderr)
        return 3


if __name__ == '__main__':
    sys.exit(main())
