"""Check existing v9 project files with shared texture references."""
import argparse
from hashlib import sha256
from pathlib import Path
import re
import subprocess
import tempfile


DECL = re.compile(r'^object (\w+): (\w+) \{\n    id: (\d+);.*?^\}\n', re.M | re.S)
SYMBOL = re.compile(r'"(?:[^"\\]|\\.)*"|(^object |&)(\w+)', re.M)


def check(cli, path):
    original = path.read_bytes()
    if original[:8] != b'Nemo Fi\0' or int.from_bytes(original[16:20], 'little') != 9:
        raise ValueError(f'{path}: not a v9 document')
    digest = sha256(original).hexdigest()
    with tempfile.TemporaryDirectory(prefix='nmf-v9-') as tmp:
        root = Path(tmp)

        def run(*args, cwd=root, reject=False):
            result = subprocess.run([*cli, *args], cwd=cwd, capture_output=True, text=True,
                                    errors='replace', timeout=300)
            if result.returncode != (2 if reject else 0) or (reject and 'E_FLOW_DELETE' not in result.stderr):
                raise RuntimeError(f'{path}: {args}: {result.stdout}{result.stderr}')

        def rebuild(lane, text, expected):
            detached = root / lane
            detached.mkdir()
            (detached / 'input.nmf').write_text(text, encoding='utf-8')
            run('compile', '--new', 'input.nmf', '-o', 'result.nmo', cwd=detached)
            run('compare', expected, detached / 'result.nmo')
            if (detached / 'result.nmo').read_bytes() != expected.read_bytes():
                raise ValueError(f'{path}: {lane} not byte-identical')

        def project(file, lane, *options):
            dest = root / (lane + '.nmf')
            run('decompile', '--objects', *options, file, '-o', dest)
            source = dest.read_text(encoding='utf-8')
            if 'format: 9;' not in source or re.search(r'base_sha256|file_id:|records:|chunk:', source, re.M):
                raise ValueError(f'{path}: expected independent indexed declarations')
            rebuild(lane, source, file)
            return source

        typed = project(path, 'objects', '--compact')
        project(path, 'lift', '--lift')
        rows = list(DECL.finditer(typed))
        if len(rows) != int.from_bytes(original[44:48], 'little'):
            raise ValueError(f'{path}: incomplete object table')
        names = {m[1]: f'item{i}' for i, m in enumerate(reversed(rows))}
        renamed = SYMBOL.sub(lambda m: m[1] + names[m[2]] if m[1] else m[0], typed)
        rebuild('renamed', renamed, path)
        run('decompile', '--records', path, '-o', 'records.nmf')
        rebuild('records', (root / 'records.nmf').read_text(encoding='utf-8'), path)

        # Select a shared texture. Move all of its users to another texture
        # and remove the original. This shifts the indices of later records.
        textures = [m for m in rows if m[2] == 'Texture']
        for target in textures:
            needle = 'texture: &' + target[1] + ','
            users = [m for m in rows if m[2] == 'Material' and needle in m[0]]
            if len(users) > 1 and len(re.findall('&' + target[1] + r'\b', typed)) == len(users):
                break
        else:
            raise ValueError(f'{path}: no shared texture to exercise')
        other = next(m for m in textures if m[3] != target[3])
        prefix = f'@[base_sha256: "{digest}"] overlay '
        drop = prefix + f'Drop for object(file_id: {target[3]}) {{delete;}}\n'
        changes = [prefix + f'Mat{m[3]} for object(file_id: {m[3]}) '
                   f'{{set surface.texture=object(file_id: {other[3]});}}\n' for m in users]
        patch = root / 'edit.nmf'
        out = root / 'edited.nmo'
        patch.write_text(drop + ''.join(changes[:-1]), encoding='utf-8')
        out.write_bytes(b'keep')
        run('compile', patch, path, '-o', out, reject=True)
        if out.read_bytes() != b'keep':
            raise ValueError('partial redirection published an artifact')
        patch.write_text(drop + ''.join(changes), encoding='utf-8')
        run('compile', patch, path, '-o', out)
        direct = typed[:target.start()] + typed[target.end():]
        rebuild('direct', direct.replace(needle, 'texture: &' + other[1] + ','), out)
        edited = project(out, 'edited', '--compact')
        ids = [(m[2], m[3]) for m in DECL.finditer(edited)]
        if ids != [(m[2], m[3]) for m in rows if m != target] or path.read_bytes() != original:
            raise ValueError(f'{path}: identity or base mismatch')
        print(f'{path} {digest[:12]} objects={len(rows)} redirected={len(users)} '
              f'texture={target[3]}->{other[3]} remaining={len(ids)}', flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for opt in ('cli', 'library', 'data-dir'):
        parser.add_argument('--' + opt, type=Path, required=True)
    parser.add_argument('files', nargs='+', type=Path)
    args = parser.parse_args()
    for file in args.files:
        check([args.cli.resolve(), '--library', args.library.resolve(),
               '--data-dir', args.data_dir.resolve()], file.resolve())
