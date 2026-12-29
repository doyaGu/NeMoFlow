"""Build a private observer from the U0 Ninja tree. Never replace the old CLI."""
import shlex
import subprocess
from pathlib import Path


def wrap(signature, actuals, trace):
    result, name = signature.split('(')[0].replace('*', '* ').rsplit(' ', 1)
    helper = signature.replace(name + '(', 'observed_' + name + '(')
    return signature, f"""{helper};
{signature}
{{
    {result.removeprefix('static ')} value = observed_{name}({actuals});
    {trace}
    return value;
}}
{helper}"""


# Only log decisions made by the old tool. Offsets are bytes in the file
# (before expansion) and in its compilation unit (after expansion).
HOOKS = {
    'files/raw_source.c': [
        ('use_line_t use;\n        if (!in_comment',
         'use_line_t use;\n        size_t start = out->size;\n        if (!in_comment'),
        ('status = find_template(fs, source_path, use->path, use->path_size, &path, &missing);',
         r'''\g<0>
    if (status == NMF_OK && !missing) fprintf(stderr, "U0\tuse\t%s\n", path.data);'''),
        ('nmf_status_t status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &data);',
         r'''\g<0>
    if (status == NMF_OK) fprintf(stderr, "U0\tbytes\t%s\n", path.data);'''),
        ('nmf_status_t status = nmf_file_read_buffer(fs, path.data, SIZE_MAX, &included);',
         r'''\g<0>
        if (status == NMF_OK) fprintf(stderr, "U0\tinclude\t%s\n", path.data);'''),
        *[(end, end + r'''
            fprintf(stderr, "U0\tend\t%s\t%zu\t%zu\t%zu\t%zu\n", source_path,
                    (size_t)(line-text), (size_t)(next-text), start, out->size);''')
          for end in ('expand_use(fs, source_path, line, &use, out, diagnostic);',
                      'rest, next,\n                                                    out, diagnostic);',
                      'free(included.data);')],
    ],
    'language/imports.c': [
        ('if (to < s->count) {', r'''fprintf(stderr, "U0\timport\t%s\t%s\t%s\t%d\n",
                unit->path, alias, key, library);
        \g<0>''')],
    'language/scope.c': [
        wrap('static const name_t *find(const nmf_scopes_t *s, size_t scope, name_kind_t kind, nmf_text_t text)',
             's, scope, kind, text',
             r'''if (value)
        fprintf(stderr, "U0\tname\t%zu\t%d\t%.*s\t%zu\t%zu\n", scope, kind,
                (int)text.size, text.data, value->to,
                value->item ? (size_t)value->item->span.begin : SIZE_MAX);''')],
    'language/static.c': [
        ('value = static_value_at(c, owner_of(scope, binding), binding, name.span, depth);',
         r'''fprintf(stderr, "U0\tconst\t%zu\t%.*s\t%s\t%zu\n", (size_t)name.span.begin,
            (int)name.text.size, name.text.data,
            binding->source && binding->source->path ? binding->source->path : "",
            (size_t)binding->span.begin);
    \g<0>''')],
    'language/connections.c': [
        wrap('static endpoint_t resolve(const graph_t *g, const nmf_ast_expr_t *e)', 'g, e',
             r'''binding_t *s = value.slot;
    if (s && s->item && e)
        fprintf(stderr, "U0\tslot\t%zu\t%zu\t%d\t%zu\t%.*s\t%zu\n", g->owner,
                (size_t)e->span.begin, value.kind, s->scope ? s->scope->owner : SIZE_MAX,
                (int)s->name.size, s->name.data, (size_t)s->item->span.begin);''')],
    'documents/document_scripts.c': [
        wrap('static size_t scoped_index(lowering *l, nmf_text_t name)', 'l, name',
             r'''if (value != SIZE_MAX) {
        nmf_text_t to = l->source->roots[value]->name.text;
        fprintf(stderr, "U0\tscope\t%.*s\t%.*s\t%zu\t%.*s\n",
                (int)l->scope.size, l->scope.data ? l->scope.data : "",
                (int)name.size, name.data, value, (int)to.size, to.data);
    }''')],
    'documents/objects.c': [
        wrap('size_t nmf_doc_index(const nmf_ast_t *a, nmf_text_t name)', 'a, name',
             r'''if (value != SIZE_MAX)
        fprintf(stderr, "U0\troot\t%.*s\t%zu\t%zu\n", (int)name.size, name.data, value,
                (size_t)a->roots[value]->span.begin);''')],
}


def build_probe(source, build, folder):
    commands = subprocess.check_output(['ninja', '-t', 'commands', 'cli/nemoflow'],
                                       cwd=build, text=True).splitlines()
    folder.mkdir(parents=True, exist_ok=True)
    objects = []
    for rel, hooks in HOOKS.items():
        path = source / 'src' / rel
        text = path.read_text()
        for before, after in hooks:
            if text.count(before) != 1:
                raise ValueError((path, before, text.count(before)))
            text = text.replace(before, after.replace(r'\g<0>', before))
        copy = folder / path.name
        copy.write_text('#include <stdio.h>\n' + text)
        obj = copy.with_suffix('.o')
        cmd, = [shlex.split(c) for c in commands if c.endswith(' -c ' + str(path))]
        subprocess.run([*cmd[:cmd.index('-MD')], '-iquote', path.parent,
                        '-c', copy, '-o', obj], cwd=build, check=True)
        objects.append(obj)
    link = shlex.split(commands[-1])[2:-2]
    cli = folder / 'observe'
    i = link.index('-o')
    link[i:i+2] = [*objects, '-o', cli]
    subprocess.run(link, cwd=build, check=True)
    return cli


def observe(command, cwd, root, log):
    """Pair each actual include/use/resource with its input and expansion span."""
    child = subprocess.run(command, cwd=cwd, capture_output=True, timeout=240)
    if child.returncode not in (0, 1, 2, 3):
        raise RuntimeError((command, child.returncode, child.stderr[-500:]))
    stack, sites, errors = [], {}, []
    with log.open('w') as stream:
        for raw in child.stderr.decode(errors='replace').splitlines():
            if not raw.startswith('U0\t'):
                errors.append(raw)
                continue
            kind, *fields = raw.split('\t')[1:]
            if kind in ('use', 'include', 'bytes'):
                stack.append((kind, str(Path(fields[0]).resolve().relative_to(root))))
                continue
            if kind == 'end':
                kind, target = stack.pop()
                path, *span = fields
                owner = str(Path(path).resolve().relative_to(root))
                start, end, lo, hi = map(int, span)
                key = owner, start, end
                binding = kind, target, lo, hi
                if start >= end or lo > hi or sites.setdefault(key, binding) != binding:
                    raise ValueError((key, sites.get(key), binding))
                continue
            print(raw[3:].replace(str(root) + '/', ''), file=stream)
        if stack and not child.returncode:
            raise ValueError(stack)
        for key, binding in sorted(sites.items()):
            print(*key, *binding, sep='\t', file=stream)
    return child.returncode, '\n'.join(errors).strip(), sites


def documents(bs, cli, output):
    root = Path(bs.ROOT)
    entries = {}
    for rel in bs.game_files([]):
        for lane, path in [('src', bs.source_of(rel)), ('game', bs.game_source(rel))]:
            folder = output / lane / rel
            folder.mkdir(parents=True, exist_ok=True)
            target = folder / Path(rel).name
            rc, error, sites = observe([cli, 'compile', '--new', path, '-o', target],
                                       folder, root, folder / 'bindings.tsv')
            original = Path(bs.OUT) / ('game' if lane == 'game' else '') / rel
            if rc or original.read_bytes() != target.read_bytes():
                raise ValueError((lane, rel, error))
            entry = str(Path(path).relative_to(root))
            entries[lane, rel] = entry, sites
    return entries
