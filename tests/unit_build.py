"""Compile a linked document, then reopen it outside the compiler."""
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOL, VERIFY = (Path(sys.argv.pop(1)).resolve() for _ in range(2))
NATIVE = TOOL.parent / "cli" / ("nemoflow" + TOOL.suffix)
GAME = Path(os.environ.get("BALLANCE_DIR", Path.home() / "Work" / "Ballance"))
DATA = os.environ.get("NMO_DATA_DIR")
ENGINE = "--engine" in sys.argv
if ENGINE:
    sys.argv.remove("--engine")
REFRESH = None
if "--refresh" in sys.argv:
    index = sys.argv.index("--refresh")
    REFRESH = Path(sys.argv[index + 1]).resolve()
    del sys.argv[index:index + 2]


@unittest.skipUnless(DATA, 'requires native catalog in NMO_DATA_DIR')
class Build(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.library = Path(tmp.name)
        subprocess.run([TOOL, 'generate', DATA, cls.library], check=True)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.out = self.root / 'test.nmo'

    def put(self, name, source):
        (self.root / name).write_text(source)

    def build(self, source, error=None, *, check=False, output=None):
        self.put('main.nmf', source)
        args = ['check'] if check else ['compile', '-o', output or self.out]
        proc = subprocess.run([TOOL, *args, '--library', self.library, 'main.nmf'],
                              cwd=self.root, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 2 if error else 0, proc.stderr)
        if error:
            self.assertIn(error, proc.stderr)
            return proc.stderr
        if not check:
            return self.out.read_bytes()

    def effects(self):
        output = subprocess.check_output([TOOL, 'effects', '--library', self.library,
                                          self.root / 'main.nmf'], text=True)
        header, *rows = output.splitlines()
        self.assertRegex(header, r'^effects-v1 [0-9a-f]{64}$')
        return [line.split('\t') for line in rows]

    def expect_locals(self, script, **values):
        if ENGINE:
            args = [VERIFY, self.out, 'values', script]
            for name, value in values.items():
                args.extend([name, type(value).__name__, str(value)])
            subprocess.run(args, check=True)

    def test_boot_and_world(self):
        world = '''import "./scripts.nmf" as Boot;
export object level: Level { name: "Level"; scene: &intro; }
object intro: Scene { members: [{object: &Boot.defaultLevel}, {object: &displayModes}]; }
export object displayModes: DataArray {
    name: "ScreenModes";
    columns: [{name: "Mode", type: int}, {name: "Width", type: int}];
    rows: [[1, 1920]];
}'''
        script = '''import "./world.nmf" as World;
export script defaultLevel for &World.level {
    in start;
    out done;
    local displayModes: CKDataArray = &World.displayModes;
    local same: CKDataArray = &World.displayModes;
    start -> done;
}'''
        self.put('world.nmf', world)
        self.put('scripts.nmf', script)
        self.put('x.nmf', 'object unused: Group {}')
        self.put('y.nmf', 'block Helper {}')
        x, y = 'import "./x.nmf" as X;', 'import "./y.nmf" as Y;'
        boot, data = 'mount "./scripts.nmf" as Boot;', 'mount "./world.nmf" as World;'
        entry = boot + data + 'document {}'
        first = self.build(x + y + entry)
        self.native('compile', '--new', 'main.nmf', '-o', 'direct.nmo')
        self.assertEqual(first, (self.root / 'direct.nmo').read_bytes())
        subprocess.run([VERIFY, self.out, 'scripts'], check=True)
        self.put('scripts.nmf', script.replace('World', 'Assets'))
        self.assertEqual(first, self.build(y + x + entry.replace('Boot', 'Scripts')))
        reversed_bytes = self.build(data + boot + 'document {}')
        self.assertNotEqual(first, reversed_bytes)
        subprocess.run([VERIFY, self.out, 'world'], check=True)
        self.build(data.replace('mount', 'import') + boot + 'document {}', 'not mounted')
        self.put('scripts.nmf', script.replace('CKDataArray', 'CKCamera'))
        msg = self.build(entry, 'E_FLOW_OBJECT')
        self.assertIn('scripts.nmf:5:', msg)
        self.assertIn('displayModes', msg)
        self.put('scripts.nmf', script.replace('&World.displayModes', 'displayModes'))
        self.build(entry, 'E_FLOW_STATIC')
        self.assertEqual(reversed_bytes, self.out.read_bytes())

        # Two scripts can share both their spelling and their published name.
        # Only the first is a scene member. Each graph must see the same table.
        named = script.replace('export script', '@[name: "Default Level"] export script')
        named = named.replace('    local same: CKDataArray = &World.displayModes;\n', '')
        self.put('scripts.nmf', named)
        self.put('other.nmf', named)
        self.build(boot + data + 'mount "./other.nmf" as B; document {}')
        subprocess.run([VERIFY, self.out, 'shared'], check=True)

    def test_indexed_boot(self):
        # The display table uses the original column schema and noncontiguous
        # IDs. A level embeds its initial scene in both supported formats.
        self.put('scripts.nmf', '''import "./world.nmf" as World;
export script defaultLevel for &World.level {
    in start;
    out done;
    local modes: CKDataArray = &World.displayModes;
    local same: CKDataArray = &World.displayModes;
    start -> done;
}
''')
        self.put('world.nmf', '''import "./scripts.nmf" as Boot;
export object level: Level {
    id: 77; name: "Level"; scripts: [];
    activation: [268435456, 32000];
    settings: {places: [], scenes: [], objects: []};
    scenes: {current: none, level_scene: none, initial: {
        level: &level, members: [&Boot.defaultLevel, &displayModes], conditions: [[none, none], [none, none]],
        member_flags: [80, 80], flags: 3, background: 0, ambient: 0, fog_mode: 0, fog_color: 0,
        fog_start: 1, fog_end: 100, fog_density: 1, texture: none, camera: none
    }};
}
export object displayModes: DataArray {
    id: 6182;
    name: "ScreenModes";
    scripts: [];
    columns: [
        {name: "Mode", padding: 12272, type: int}, {name: "Width", type: int},
        {name: "Height", type: int}, {name: "Bpp", type: int}
    ];
    rows: [];
    sorting: {order: 0, column: 0, key_column: 0};
}
''')
        for version in (8, 9):
            with self.subTest(version=version):
                self.build('''mount "./scripts.nmf" as Boot;
mount "./world.nmf" as World;
document { format: %d; engine:318906370; mode:0; max_id:6200; product:0; build:0;
    compression:[0,0,0,0]; managers:[]; plugins:[]; files:[]; }''' % version)
                subprocess.run([VERIFY, self.out, 'indexed'], check=True)

    def test_lexical_definitions(self):
        self.put('math.nmf', '''const base: int = 3;
export const number: int = base + 1;
operation Private { (x: int) -> int = x + 1; }
export operation Inc { (x: int) -> int = Private(x); }
export operation Id<T> { (x: T) -> T = x; }
export block Pass { in i; out o; i -> o; }''')
        self.put('script.nmf', '''import "./math.nmf" as M;
const base: int = 9;
export script Boot {
    in go; out done;
    local number: int = M.number;
    node pass: M.Pass;
    go -> pass -> done;
}''')
        a = self.build('mount "./script.nmf" as B; document {}')
        self.assertEqual(a, self.build('script Boot { in go; out done; local number: int = 4; '
                                       'graph pass { in i; out o; i -> o; } go -> pass -> done; }'))
        behavior = '''import "./math.nmf" as T;
script S { in i; in start; in stop; lifecycle(start: start, stop: stop);
           out o; reg n: int = 0; on i as go { n = T.Inc(n); emit o; } }'''
        self.build(behavior)
        inferred = self.build(behavior.replace('T.Inc(n)', 'T.Id(n)'))
        self.assertEqual(inferred, self.build(behavior.replace('T.Inc(n)', 'T.Id::<int>(n)')))
        self.build(behavior.replace('T.Inc(n)', 'T.Private(n)'), 'private module member')
        self.build(behavior.replace('T.Inc(n)', 'T.number'), check=True)
        self.build('import operations as O; script S { in x; out y; local n: int = 1; '
                   'wire y2: float = O.Convert(n); x -> y; }')
        self.build('import "./math.nmf" as O; script S { in x; out y; local n: int = 1; '
                   'wire y2: float = O.Convert(n); x -> y; }', 'required kind')

    def test_class_interface_in_mounted_module(self):
        schema = '@[class: 33] export extern class Model: BeObject { local_position: vec3; }'
        self.put('models.nmf', schema)
        self.put('heroes.nmf', 'import "./models.nmf" as Types;\n'
                 'export object hero: Types.Model { local_position: vec3(1,2,3); }')
        entry = 'mount "./heroes.nmf" as H; document {}'
        first = self.build(entry)
        self.put('models.nmf', schema.replace('export ', ''))
        msg = self.build(entry, "private module member 'Model'")
        self.assertIn('heroes.nmf:2:', msg)
        self.assertEqual(self.out.read_bytes(), first)

    def test_distinct_private_instances_and_script_members(self):
        self.put('first.nmf', 'object dup: Group {} export script State { in i; out o; '
                 'export local n: int = 5; i -> o; }')
        self.put('second.nmf', 'object dup: Group {} export script State { in i; out o; '
                 'local n: int = 9; i -> o; }')
        source = '''mount "./first.nmf" as Player;
mount "./second.nmf" as Menu;
script Display { in k; out m;
    node x: "Identity" with { pin "pIn 0": int from Player.State.n; pout "pOut 0": int; }
    k -> x -> m;
}
document {}'''
        self.build(source)
        self.build(source.replace('Player.State', 'Menu.State'), 'private script member')
        self.build(source.replace('Player.State', 'State'), 'E_FLOW_STATIC')

    def test_namespaces_and_graph_boundaries(self):
        top = 'export object table: Group {}'
        const = 'export const table: int = 7;'
        use = ('mount "./provider.nmf" as D; script S { in start; out done; '
               'local table: int = D.table; local g: CKGroup = &D.table; start -> done; }')
        self.put('provider.nmf', top + const)
        first = self.build(use)
        self.put('provider.nmf', const + top)
        self.assertEqual(self.build(use), first)
        self.build(use.replace('&D.table', '&table'), 'required kind')
        self.put('provider.nmf', 'export object cam: Camera { fov: 270deg; }')
        msg = self.build('mount "./provider.nmf" as D;', "relationships in 'cam'")
        self.assertIn('provider.nmf:1:', msg)
        src = ('script S { in go; out done; local x: int = 1; graph kid { export local a: int = 4; } '
               'node n: Identity with { pin "pIn 0": int from kid.a; pout "pOut 0": int; } go -> n -> done; }')
        self.build(src)
        self.build(src.replace('export ', ''), 'private graph member')
        self.build(src.replace('= 4;', '= x;'), 'not a constant')
        self.build(src.replace('kid {', 'kid(read input: int = x) {'))
        self.build('object q: Group {} script S { graph kid { local g: CKGroup = &q; } }', 'captures')

    def test_fixed_script_and_host_roles(self):
        self.put('use.nmf', '''export block Use(object table: DataArray, script page, host owner: BeObject) {
    graph nested(host parent: BeObject = owner, script active = page, object modes: DataArray = table) {
        local data: CKDataArray = modes;
        local pageRef: Script = active;
        local here: CKBeObject = parent;
    }
}''')
        main = '''import "./use.nmf" as U;
object world: Level {}
object modes: DataArray {}
script Main for &world {
    local here: CKBeObject = self;
    node reader: U.Use(table: &modes, page: &Main, owner: self);
}'''
        self.build(main)
        subprocess.run([VERIFY, self.out, 'roles'], check=True)
        for old, new, reason in [
                ('page: &Main', 'page: &world', 'Expected script identity'),
                ('page: &Main', 'page: here', 'Expected script identity'),
                ('owner: self', 'owner: &world', 'Expected host identity'),
                ('table: &modes', 'table: &world', 'Incompatible object class'),
                ('table: &modes', 'table: here', 'Expected object identity'),
                ('table: &modes', 'table: &Main', 'Expected object identity'),
                ('for &world', '', 'hosted root'),
                ('page: &Main,', '', 'Missing required script'),
                ('owner: self', 'owner: self, owner: self', 'Duplicate dependency')]:
            with self.subTest(new=new):
                self.build(main.replace(old, new), reason)
        self.build(main.replace('node reader:', 'local current: Script = none; node reader:')
                   .replace('page: &Main', 'page: current'), 'Expected script identity')

    @unittest.skipUnless(ENGINE, 'requires native engine and Virtools prototypes')
    def test_live_and_captured_positions(self):
        source = '''block Sample(read observed: int, inout changed: int, inout answer: int) {
    in start; out done;
    node take: Identity(observed) as before;
    node put: Identity(9) writes changed;
    node send: Identity(before) writes answer;
    start -> take -> put -> send -> done;
}
script Main { in go; out done;
 local points: int = 4;
 local result: int = 0;
 graph relay(inout score: int = points, inout last: int = result) {
    in start; out done;
    node copy: Sample(observed: score, changed: inout score, answer: inout last);
    start -> copy -> done;
 }
 go -> relay -> done;
}'''
        self.build(source)
        subprocess.run([VERIFY, self.out, 'capture'], check=True)
        live = (source.replace('node take: Identity(observed) as before;', '').replace('take -> ', '')
                .replace('Identity(before)', 'Identity(observed)'))
        self.build(live)
        subprocess.run([VERIFY, self.out, 'live'], check=True)
        branch = (live.replace('read observed:', 'read flag: bool, read observed:')
                  .replace('put -> send -> done;', 'put -> choice; choice.True -> send -> done; '
                           'choice.False -> skip -> done; node choice: Test(flag == true); node skip: Identity(4) writes answer;')
                  .replace('node copy: Sample(', 'local enabled: bool = false; node copy: Sample(flag: enabled, '))
        self.build(branch)
        subprocess.run([VERIFY, self.out, 'skipped'], check=True)
        self.build(branch.replace('false', 'true'))
        subprocess.run([VERIFY, self.out, 'live'], check=True)
        for old, new, reason in [
                ('inout score:', 'read score:', "cannot publish through read-only 'score'"),
                ('inout answer', 'read answer', "read-only 'answer'"),
                ('score: int = points', 'score: int = points + 1', 'Expected a position'),
                ('last: int', 'last: bool', 'requires exactly bool'),
                ('local points', 'setting points', 'read-only view')]:
            with self.subTest(new=new):
                self.build(source.replace(old, new), reason)

    def test_role_slot_contracts(self):
        source = '''block Use(object modes: DataArray, script page, host owner: BeObject) {
    local a: CKDataArray = modes;
    local b: Script = page;
    local c: CKBeObject = owner;
}
object world: Level {}
object table: DataArray {}
script S for &world { node reader: Use(modes: &table, page: &S, owner: self); }'''
        self.build(source)
        for declared, wrong, role in [('CKBeObject', 'CKCamera', 'host'),
                                     ('CKDataArray', 'Script', 'object'),
                                     ('Script', 'CKCamera', 'script')]:
            with self.subTest(role=role):
                self.build(source.replace(declared, wrong), 'Incompatible ' + role)
        self.build(source.replace('CKBeObject', 'CKLevel'), 'Incompatible host')

    def test_same_class_does_not_imply_same_role(self):
        message = self.build('''block Page(script page) { local current: Script = page; }
object stub: Behavior {}
script Main { node put: Page(page: &stub); }''', 'Expected script identity')
        self.assertIn('main.nmf:3:36:', message)
        self.build('''block Page(object page: DataArray) { local current: CKDataArray = page; }
script Main { local data: CKDataArray = none; node put: Page(page: data); }''', 'Expected object identity')
        camera = '''script Main {
    local view: CKCamera = none;
    graph display(inout o: CKCamera = view) {}
}'''
        self.build(camera)
        self.build(camera.replace('o: CKCamera', 'o: CKBeObject'), 'requires exactly CKBeObject')

    def test_output_alias_is_a_readable_position(self):
        source = '''script S {
    in go; out done;
    local result: int = 0;
    node n: Identity(2) as value with { pout "pOut 0": int; }
    graph child(read x: int = value, inout y: int = result) {
        in start; out end;
        node cp: Identity(x) writes y;
        start -> cp -> end;
    }
    go -> n -> child -> done;
}'''
        self.build(source)
        self.build(source.replace('read x:', 'inout x:'), 'read-only view')

    def test_forwarded_interface(self):
        source = '''script Main {
    in go; out done;
    local selected: int = 0;
    graph picker {
        graph keyboard { export inout local activeRow: int = 2; export inout local oldRow: int = 0; }
        export read selectedRow: int = keyboard.activeRow;
        in start; out done;
        node remember: Identity(keyboard.activeRow) writes keyboard.oldRow;
        node select: Identity(4) writes keyboard.activeRow;
        start -> remember -> select -> done;
    }
    go -> picker;
    node copy: Identity(picker.selectedRow) writes selected;
    picker.out[0] -> copy -> done;
}'''
        first = self.build(source)
        self.expect_locals('Main', activeRow=4, oldRow=2, selected=4)
        self.assertEqual(first, self.build(source.replace('selectedRow', 'row')))
        self.build(source.replace('Identity(picker.selectedRow) writes selected', 'Identity(9) writes picker.selectedRow'),
                   "read-only 'picker'")
        self.build(source.replace('picker.selectedRow', 'picker.keyboard.activeRow'), 'private graph member')
        self.build(source.replace('= keyboard.activeRow;', '= selectedRow;', 1), 'cyclic alias')
        self.build(source.replace('export read', 'export inout').replace('inout local activeRow', 'local activeRow'),
                   "Cannot grant inout")
        self.build(source.replace('export read', 'export inout').replace('Identity(picker.selectedRow) writes selected',
                                                                      'Identity(9) writes picker.selectedRow'))

    def test_deferred_wire_operand(self):
        source = '''script Main {
    in go; out done;
    graph sample(read v: int = points, inout change: int = points, inout dest: int = result) {
        in start; out end;
        wire value: int = v % 10;
        node first: Identity(value) writes dest;
        node next: Identity(9) writes change;
        start -> first -> next -> end;
    }
    local points: int = 4;
    local result: int = 0;
    go -> sample -> done;
}'''
        self.build(source)
        if ENGINE:
            subprocess.run([VERIFY, self.out, 'wire'], check=True)
        self.build(source.replace('v % 10', 'v + 1'), 'can overflow int32')
        self.build(source.replace('v % 10', 'v'))
        remote = source.replace('read v: int = points', 'read v: int = Store.points')
        remote += 'script Store { export local points: int = 4; }'
        self.build(remote)
        self.build(remote.replace('v % 10', 'v + 1'), 'can overflow int32')

    def test_shared_publication_conflict(self):
        source = '''script Main { in go; out done;
 local points: int = 4;
 graph child(inout a: int = points, inout b: int = points) {
    in start; out done;
    node one: Identity(3) writes a;
    node two: Identity(2) writes b;
    start -> one;
    start -> two;
 }
 go -> child -> done;
}'''
        message = self.build(source, "Pulse conflict")
        self.assertIn("'points'", message)
        self.build(source.replace('start -> two;', 'one -> two;'))
        other = 'script Store { export inout local points: int = 4; }'
        remote = other + source.replace('= points', '= Store.points')
        conflict = self.build(remote, 'Pulse conflict')
        self.assertIn('a -> points', conflict)
        self.assertIn('b -> points', conflict)
        nested = source.replace('graph child(', 'graph child(inout score: int = points) { graph lower(')
        nested = nested.replace('= points,', '= score,').replace('= points) {\n', '= score) {\n')
        nested = nested.replace('go -> child -> done;', ' }')
        conflict = self.build(nested, 'Pulse conflict')
        self.assertIn('a -> score -> points', conflict)
        self.assertIn('b -> score -> points', conflict)
        self.build(remote.replace('start -> two;', 'one -> two;'))
        self.build(other.replace('Store', 'Other') + remote.replace('= Store.points', '= Other.points', 1))
        self.build('''script S {
 local n: int = 1;
 graph child(inout x: int = n) {
    in start; in stop; lifecycle(start: start, stop: stop);
    in go; out done;
    on go as set { x = 1; emit done; }
 }
}''', 'not a register')

    def test_cross_script_position(self):
        source = '''script Game { export inout local taken: bool = false; }
script Tutorial { in run; out done;
 graph lesson(inout curr: bool = Game.taken) { in arrive; out leave;
   graph step(inout flag: bool = curr) { in start; out end; node put: Identity(true) writes flag; start -> put -> end; }
   arrive -> step -> leave;
 }
 run -> lesson -> done;
}'''
        game, tutorial = source.split('\n', 1)
        self.put('game.nmf', 'export ' + game)
        entry = 'mount "./game.nmf" as G; document {}' + tutorial.replace('Game.taken', 'G.Game.taken')
        first = self.build(entry)
        via = entry.replace('graph lesson(inout curr: bool = G.Game.taken)', '''
 bundle lessonState: Progress = {picked: inout G.Game.taken};
 graph lesson(bundle curr: Progress = lessonState)''').replace('flag: bool = curr)', 'flag: bool = curr.picked)')
        grouped = 'bundle Progress { inout picked: bool; }' + via
        self.assertEqual(first, self.build(grouped))
        self.expect_locals('Tutorial', taken=1)
        self.build(grouped.replace('inout picked', 'read picked').replace('inout G.Game', 'G.Game'), 'read-only view')
        self.put('game.nmf', 'export ' + game.replace('inout ', ''))
        self.build(entry, 'read-only view')
        self.put('game.nmf', 'export ' + game.replace('export inout ', ''))
        self.build(entry, 'private script member')

    def test_six_physics_positions(self):
        source = '''script Main {
    in go; out done;
    graph birth {
        graph body {
            export inout local friction: float = 0;
            export inout local elasticity: float = 0;
            export inout local mass: float = 0;
            export inout local collisionGroup: string = "";
            export inout local linearDamping: float = 0;
            export inout local angularDamping: float = 0;
        }
        export inout friction: float = body.friction;
        export inout elasticity: float = body.elasticity;
        export inout mass: float = body.mass;
        export inout collisionGroup: string = body.collisionGroup;
        export inout linearDamping: float = body.linearDamping;
        export inout angularDamping: float = body.angularDamping;
    }
    graph apply(inout f: float = birth.friction, inout b: float = birth.elasticity, inout m: float = birth.mass,
                inout group: string = birth.collisionGroup, inout ld: float = birth.linearDamping, inout ad: float = birth.angularDamping) {
        in start; out done;
        node grip: Identity(0.5) writes f;
        node bounce: Identity(0.25) writes b;
        node weight: Identity(2.0) writes m;
        node category: Identity("Ball") writes group;
        node linear: Identity(0.125) writes ld;
        node angular: Identity(0.75) writes ad;
        start -> grip -> bounce -> weight -> category -> linear -> angular -> done;
    }
    go -> apply -> done;
}'''
        original = self.build(source)
        fields = [('f', 'friction'), ('b', 'elasticity'), ('m', 'mass'), ('group', 'collisionGroup'),
                  ('ld', 'linearDamping'), ('ad', 'angularDamping')]
        header = 'bundle Physics { ' + ' '.join(
            f'inout {k}: {"string" if k == "group" else "float"};' for k, _ in fields) + ' }'
        grouped = header + source[:source.index('graph apply(')]
        grouped += 'bundle plan: Physics = {' + ', '.join(f'{k}: inout birth.{v}' for k, v in fields) + '};'
        body = source[source.index('in start; out done;'):]
        for k, _ in fields:
            body = body.replace(f'writes {k};', f'writes values.{k};')
        grouped += 'graph apply(bundle values: Physics = plan) { ' + body
        self.assertEqual(original, self.build(grouped))
        # Moving the contract and renaming its import are independent of
        # grouping the six positions. Neither operation creates a slot.
        for alias in ('Material', 'Surface'):
            self.put('physics.nmf', 'export ' + header)
            use = f'import "./physics.nmf" as {alias};\n'
            self.assertEqual(original, self.build(use + source))
            external = use + grouped[len(header):].replace(': Physics', f': {alias}.Physics')
            self.assertEqual(original, self.build(external))
            self.put('physics.nmf', header)
            self.build(external, 'private')
        self.build(grouped)
        self.expect_locals('Main', mass=2.0, friction=0.5, elasticity=0.25, collisionGroup='Ball',
                           linearDamping=0.125, angularDamping=0.75)
        for field in ('mass', 'linearDamping', 'angularDamping', 'friction', 'elasticity', 'collisionGroup'):
            with self.subTest(field=field):
                for text in (source, grouped):
                    self.build(text.replace('export inout ' + field, 'export read ' + field),
                               'read-only view')

    def test_position_evidence_across_feedback(self):
        definitions = '''block A<T>(read later: T, read origin: T) { export local v: T; }
block B<T>(read input: T) { export local v: T; }
script S { local root: int = 2;'''
        a = 'node a: A(later: b.v, origin: root);'
        b = 'node b: B(input: a.v);'
        for first, second in ((a, b), (b, a)):
            with self.subTest(first=first):
                text = definitions + first + second + '}'
                explicit = text.replace('A(later:', 'A<int>(later:').replace('B(input:', 'B<int>(input:')
                self.assertEqual(self.build(text), self.build(explicit))
                literal = text.replace('read origin:', 'origin:').replace('origin: root', 'origin: 2')
                self.assertEqual(self.build(literal), self.build(explicit))
                self.build(text.replace('B(input:', 'B<bool>(input:'), 'Conflicting evidence')
        alias = '''block Use<T>(read x: T) { node cp: Identity(x); }
script S {
    node make: Identity(2) as value with { pout "pOut 0": int; }
    node child: Use(x: value);
}'''
        self.assertEqual(self.build(alias), self.build(alias.replace('Use(x:', 'Use<int>(x:')))

    def test_generic_supplier_evidence(self):
        source = '''block Supply<T>(seed: T) { export local value: T = seed; }
block Copy<T>(read src: T, inout dst: T) { in go; out done; node copy: Identity(src) writes dst; go -> copy -> done; }
script S { in go; out done; local result: int = 0;
 node cp: Copy(src: later.value, dst: inout result);
 node later: Supply(seed: 7);
 go -> cp -> done;
}'''
        binary = self.build(source)
        self.assertEqual(binary, self.build(source.replace('src: later.value, dst: inout result',
                                                           'dst: inout result, src: later.value')))
        self.assertEqual(binary, self.build(source.replace('Copy(src:', 'Copy<int>(src:')))
        self.put('lib.nmf', '''export block Supply<T>(seed: T) { export local value: T = seed; }
export block Copy<T>(read src: T, inout dst: T) { in go; out done; node copy: Identity(src) writes dst; go -> copy -> done; }''')
        self.assertEqual(binary, self.build('''import "./lib.nmf" as Lib;
script S { in go; out done; local result: int = 0;
 node cp: Lib.Copy(src: later.value, dst: inout result);
 node later: Lib.Supply(seed: 7);
 go -> cp -> done;
}'''))
        self.build('''import "./lib.nmf" as Lib;
script S { local result: int = 0; node copy: Lib.Copy(src: Other.value, dst: inout result); }
script Other { export local value: int = 1; }''')
        self.build('''block Supply<T> { pout value: T; }
block Copy<T>(read src: T, inout dst: T) { node copy: Identity(src) writes dst; }
script S { local result: int = 0;
 node cp: Copy(src: later.value, dst: inout result);
 node later: Supply with { pout value: int = 1; }
}''')
        self.build('''block Relay<T>(read x: T, inout outValue: T) {
 graph inner(read a: T = x, inout b: T = outValue) { node copy: Identity(a) writes b; }
}
script Main { local n: int = 1; local b: bool = true; node alpha: Relay(outValue: inout n, x: n); node bravo: Relay(x: b, outValue: inout b); }''')
        self.build('''block Send<T>(read src: T, seed: T) { local orig: T = seed; node a: Identity(src); }
script Main { local x: float = 3.0; node cp: Send(src: x, seed: 0); }''')
        self.build(source.replace('Copy(src:', 'Copy<bool>(src:'), 'Conflicting evidence')
        self.build(source.replace('seed: 7', 'seed: true'), 'Conflicting evidence')
        bad = source.replace('src: later.value', 'src: 2')
        message = self.build(bad, 'Expected a position')
        self.assertIn('main.nmf:4:21:', message)
        self.build('''block Cycle<T>(read src: T) { export local v: T; }
script S { node a: Cycle(src: b.v); node b: Cycle(src: a.v); }''', 'Undetermined type argument')
        missing = source.replace('(seed: T)', '').replace(' = seed;', ';').replace('(seed: 7)', '')
        for text in (missing, missing.replace('Copy(src:', 'Copy<int>(src:')):
            message = self.build(text, 'Undetermined type argument')
            self.assertIn('main.nmf:5:', message)
        ordered = source.replace('dst: T) {', 'dst: T) where Ordered<T> {')
        self.build(ordered)
        self.build(ordered.replace('seed: 7', 'seed: true').replace('int = 0', 'bool = false'),
                   'Unsatisfied type constraint')

    @unittest.skipUnless(ENGINE, 'requires native engine and Virtools prototypes')
    def test_specializations_do_not_share_bindings(self):
        self.build('''block Set<T>(read src: T, inout dst: T) { in go; out done; node set: Identity(src) writes dst; go -> set -> done; }
script Main { in go; out done; local points: int = 4; local result: int = 0; local nine: int = 9;
 node a: Set(src: points, dst: inout result);
 node b: Set(src: nine, dst: inout points);
 go -> a -> b -> done;
}''')
        subprocess.run([VERIFY, self.out, 'capture'], check=True)

    def test_bundle_contracts(self):
        schema = 'export bundle Pair { read x: int; inout y: int; }'
        self.put('left.nmf', schema)
        self.put('right.nmf', schema)
        source = '''import "./left.nmf" as L;
import "./right.nmf" as R;
script Main {
    local n: int = 4;
    bundle pair: L.Pair = { y: inout n, x: n };
    graph child(bundle args: L.Pair = pair) { node copy: Identity(args.x) writes args.y; }
}'''
        first = self.build(source)
        self.assertEqual(first, self.build(source.replace('y: inout n, x: n', 'x: n, y: inout n')))
        for old, new, error in [
                ('args: L.Pair', 'args: R.Pair', 'Expected Pair bundle'),
                ('y: inout n, x: n', 'x: n', 'missing bundle field'),
                ('y: inout n, x: n', 'x: n, y: inout n, z: n', 'unknown bundle field'),
                ('y: inout n, x: n', 'x: n, y: inout n, y: inout n', 'duplicate bundle initializer'),
                ('args.x', 'args.missing', 'unknown bundle member'),
                ('args.x', 'args.x.y', 'exactly one bundle member'),
                ('args.x', 'args', 'Select a member'),
                ('writes args.y', 'writes args.x', 'read-only'),
                ('y: inout n', 'y: inout pair.x', 'read-only view'),
                ('x: n', 'x: pair.x', 'Cyclic')]:
            with self.subTest(new=new):
                msg = self.build(source.replace(old, new), error)
                self.assertIn('main.nmf:', msg)
        self.build(source.replace('x: n', 'x: pair.y'))
        self.put('left.nmf', schema.replace('read x', 'read y'))
        self.build(source, 'duplicate bundle field')

    def test_bundle_forwarding_and_inference(self):
        source = '''bundle Data { read before: int; inout score: int; inout answer: int; }
block Copy<T>(read src: T, inout dst: T) {
    in start; out done;
    node cp: Identity(src) writes dst;
    start -> cp -> done;
}
script Main {
    in go; out done;
    graph relay(bundle data: Data = storage.pair) {
        in start; out done;
        node copy: Copy(src: data.before, dst: inout data.answer);
        node change: Identity(9) writes data.score;
        start -> copy -> change -> done;
    }
    graph storage {
        export bundle pair: Data = memory.pair;
        graph memory {
            local points: int = 4;
            local result: int = 0;
            export bundle pair: Data = {before: points, score: inout points, answer: inout result};
        }
    }
    go -> relay -> done;
}'''
        first = self.build(source)
        self.expect_locals('Main', points=9, result=4)
        explicit = source.replace('Copy(src:', 'Copy<int>(src:')
        regroup = 'bundle view: Data = {score: inout data.score, before: data.before, answer: inout data.answer};'
        for text in (source, explicit):
            self.assertEqual(first, self.build(text))
            self.assertEqual(first, self.build(text.replace('data.', 'view.').replace('node copy:', regroup + ' node copy:')))
            self.build(text.replace('inout answer', 'read answer'), 'read-only view')
            self.build(text.replace('local result: int = 0', 'local result: bool = false'), 'requires exactly int')
            self.build(text.replace('storage.pair', 'storage.memory.pair'), 'private graph member')
        self.build(source.replace('export bundle pair: Data = memory', 'bundle pair: Data = memory'),
                   'private graph member')
        self.build('bundle F {read x: int;} script S {bundle a: F = b; bundle b: F = a;}', 'Cyclic')

    def test_picker_dependencies(self):
        # The hover pin belongs to the picker, outside the 35 external inputs.
        levels = ['level%02d' % i for i in range(1, 13)]
        groups = {
            'controls': [(k, 'Entity2D', 'CK2dEntity') for k in levels + ['bonus', 'back']] +
                        [(k, 'Material', 'CKMaterial') for k in ('normal', 'hover', 'locked')] +
                        [('rows', 'DataArray', 'CKDataArray')],
            'titles': [(k, None, 'string') for k in levels + ['back']],
            'fonts': [(k, None, '"Font Type"') for k in ('normal', 'back', 'disabled')],
        }
        schemas, supplies, groups_in, singles, grouped, individual = [], [], [], [], [], []
        shared = ['local lastRow: int = 3;']
        objects = []
        for group, members in groups.items():
            fields, bindings = [], []
            for field, cls, t in members:
                name = group + '_' + field
                role = 'object' if cls else 'read'
                fields.append(f'{role} {field}: {cls or t};')
                if cls:
                    objects.append(f'object {name}: {cls} {{}}')
                    value = '&' + name
                    use = f'local view_{name}: {t} = %s;'
                else:
                    init = f' = "{name}"' if t == 'string' else ''
                    shared.append(f'local {name}: {t}{init};')
                    value = name
                    use = f'node view_{name}: Identity(%s) with {{ pout "pOut 0": {t}; }}'
                bindings.append(f'{field}: {value}')
                singles.append(f'{role} arg_{name}: {cls or t} = {value}')
                individual.append(use % ('arg_' + name))
                grouped.append(use % (group + '.' + field))
            schemas.append(f'bundle {group}Type {{ {" ".join(fields)} }}')
            supplies.append(f'bundle {group}Source: {group}Type = {{ {", ".join(bindings)} }};')
            groups_in.append(f'bundle {group}: {group}Type = {group}Source')
        self.assertEqual(len(singles) + 1, 35)
        def picker(arguments, body, bundles):
            return '\n'.join(objects + (schemas if bundles else []) + ['script Main {'] + shared +
                             (supplies if bundles else []) +
                             ['graph picker(' + ', '.join(arguments + ['read last: int = lastRow']) + ') {',
                              'pin hoveredRow: int;', 'node select: Identity(last);'] + body + ['} }'])
        original = self.build(picker(singles, individual, False))
        self.assertEqual(original, self.build(picker(groups_in, grouped, True)))
        self.assertEqual(original, self.build(picker(list(reversed(groups_in)), grouped, True)))
        sources = {row[3]: row[5] for row in self.effects() if row[2] == 'read'}
        self.assertEqual(len(sources), 35)
        for group, members in groups.items():
            for field, cls, _ in members:
                owner = 'main.nmf#' if cls else 'main.nmf#Main.'
                self.assertEqual(sources[group + '.' + field], owner + group + '_' + field)
        self.assertEqual(sources['last'], 'main.nmf#Main.lastRow')

    def test_inline_button_routes(self):
        self.put('ui.nmf', '''export inline block ArmButton(
    source draw, sink testButton, source playable, source locked,
    sink normal, sink inactive, source styled, sink paint,
    source painted, sink drawn, sink arm,
) {
    playable -> normal;
    locked -> inactive;
    draw -> testButton;
    styled -> paint;
    painted -> drawn;
    playable -> arm;
}''')
        route = '''inline route: Buttons.ArmButton(
    draw: draw, testButton: ifButtonInactive,
    playable: ifButtonInactive.False, locked: ifButtonInactive.True,
    normal: selectGameFont03a.normal, inactive: selectGameFont03a.inactive,
    styled: selectGameFont03a, paint: textSelected.On,
    painted: textSelected."Exit On", drawn: drawn, arm: arm,
);'''
        original = '''ifButtonInactive.False -> selectGameFont03a.normal;
    ifButtonInactive.True -> selectGameFont03a.inactive;
    draw -> ifButtonInactive;
    selectGameFont03a -> textSelected.On;
    textSelected."Exit On" -> drawn;
    ifButtonInactive.False -> arm;'''
        switch = 'node ifButtonInactive: "Binary Switch"(buttonInactive);'
        font = '''node selectGameFont03a: "Parameter Selector" with {
        in "In 0" as inactive; in "In 1" as normal;
        pin "pIn 0": "Font Type" from gameFont03a;
        pin "pIn 1": "Font Type" from gameFont03;
        pout Selected: "Font Type" = 0 as selectedOutput2;
    }'''
        label = '''node textSelected: "2D Text" with {
        target Target: CK2dEntity from widget;
        pin Font: "Font Type" from selectedOutput2;
        pin Text: string from caption;
        pin Alignment: Alignment = "Center";
        pin Margins: rect = rect(2, 2, 2, 2);
        pin Offset: vector2 = vector2(0, 0);
        pin "Paragraph Indentation": vector2 = vector2(0, 0);
        @[disabled: true] pin "Background Material": CKMaterial = none;
        @[disabled: true] pin "Caret Size": percentage = 0.099999994;
        @[disabled: true] pin "Caret Material": CKMaterial = none;
        pout "Text Extents": rect = rect(228.40588, 87.890625, 266.59436, 99.609375);
        pout "Line Count": int = 1;
        setting "Text Properties": "Virtools Type 0x4157001D-0x4CC82922" =
        "Screen Proportionnal";
    }'''
        header = '''import "./ui.nmf" as Buttons;
script Main {
    in draw; out arm; out drawn;
    pin widget: CK2dEntity = none;
    local buttonInactive: bool = false;
    local gameFont03a: "Font Type" = 0;
    local gameFont03: "Font Type" = 1;
'''
        # Three declaration orders in the ten levelList button graphs.
        for names, order in [(('02', '01'), [switch, font, label]),
                             (('05', '06'), [label, switch, font]),
                             (('07', '09', '10', '11', '12', 'Bonus'), [font, label, switch])]:
            for name in names:
                with self.subTest(name=name):
                    text = '  Twilight Zone' if name == 'Bonus' else 'Level ' + name
                    code = header + f'pin caption: string = "{text}";' + '\n'.join(order)
                    before = self.build(code + original + '}')
                    trace = self.trace()
                    self.assertEqual(before, self.build(code + route + '}'))
                    self.assertEqual(trace, self.trace())
        self.assertNotEqual(before, self.build(code.replace('  Twilight', 'Twilight') + route + '}'))
        self.build(code + route.replace('ifButtonInactive.False', 'ifButtonInactive') + '}',
                   'requires one pulse output')
        self.build(code + route.replace('selectGameFont03a.normal', 'selectGameFont03a.missing') + '}',
                   'out-of-range pulse input')

    def test_inline_forwarding(self):
        source = '''inline block Copy<T>(read src: T, inout dst: T, source begin, sink finish) {
    node cp: Identity(src) writes dst;
    begin -> cp -> finish;
}
inline block Wrap(read x: int, inout y: int, source start, sink end) {
    inline inside: Copy(src: x, dst: inout y, begin: start, finish: end);
}
script Main {
    in go; out done; local points: int = 4; local result: int = 0;
    inline copy: Wrap(x: points, y: inout result, start: go, end: done);
}'''
        direct = '''script Main {
    in go; out done; local points: int = 4; local result: int = 0;
    node cp: Identity(points) writes result;
    go -> cp -> done;
}'''
        self.assertEqual(self.build(direct), self.build(source))
        self.expect_locals('Main', points=4, result=4)
        self.build(source.replace('start: go', 'start: done'), 'Expected a graph pulse')
        self.build(source.replace('finish: end', 'finish: start'), 'Invalid pulse direction')
        self.build(source.replace('begin: start', 'begin: start.out[0]'), 'Invalid pulse direction')
        self.build(source.replace('inline copy:', 'node copy:'), 'use inline')
        self.build(source.replace('inline block Wrap', 'block Wrap').replace(
            'source start, sink end', 'read start: int, read end: int'), 'expected an inline block')

    def test_inline_instances(self):
        source = '''inline block Make {
    export inout local seed: int = 2;
    export node n: Identity(seed) with {export pout "pOut 0": int as value;}
}
script Main {
    in go; out done; local result: int = 0;
    inline one: Make;
    inline two: Make;
    node setSeed: Identity(7) writes one.seed;
    node cp: Identity(one.value) writes result;
    go -> setSeed -> one.n -> two.n -> cp -> done;
}'''
        self.build(source)
        self.expect_locals('Main', result=7)
        self.build(source.replace('Identity(one.value)', 'Identity(two.value)'))
        self.expect_locals('Main', result=2)
        self.build(source.replace('export node', 'node'), 'private graph member')
        self.build(source.replace('export pout', 'pout'), 'private inline member')
        self.build(source.replace('export inout local', 'export local'), 'read-only')
        self.build(source.replace('writes one.seed', 'writes one.value'), 'read-only')
        self.build(source.replace('inline two: Make;', 'inline two: Nop;'), 'expected an inline block')
        self.build('block B {} inline block X {node n: B;} script S {}', 'cannot create a physical graph')

    def test_inline_delay_and_unused_endpoint(self):
        code = '''inline block Later(source begin, sink finish) {
    begin -> finish delay visits(2) as pause;
}
script Main {in go;out done;inline later: Later(begin: go, finish: done);}'''
        self.assertEqual(self.build(code), self.build('script Main {in go;out done;'
            'go -> done delay visits(2) as pause;}'))
        self.build('inline block Ignore(source arg) {} script Main {out wrong;'
                   'inline test: Ignore(arg: wrong);}', 'Expected a graph pulse')
        self.build('inline block Bad(sink end) {node n: Nop; end -> n;} script S {}',
                   'Invalid pulse direction')
        self.build('inline block Bad(source start) {node n: Nop; start -> missing;} script S {}',
                   'not declared in this graph')
        self.build('inline block Bad(source start) {node n: Identity(start);}'
                   'script S {in go;inline bad: Bad(start: go);}', 'cannot be used as data')

    def trace(self):
        if ENGINE:
            return subprocess.check_output([VERIFY, self.out, 'trace'], text=True)

    def test_inline_activation_and_failure(self):
        for kind in ['Nop', '"Set Cell"']:
            with self.subTest(kind=kind):
                # An unbound Set Cell fails. Its continuation must not run.
                body = f'''node first: {kind}; node last: Nop;
    begin -> first.in[0] delay visits(2) as wait;
    first.out[0] -> last.in[0];
    last.out[0] -> finish;'''
                flat = 'script Main {in begin; out finish; ' + body + '}'
                before = self.build(flat)
                trace = self.trace()
                inline = 'inline block Pair(source begin, sink finish) {' + body + '}'
                after = self.build(inline + '''script Main {in begin;out finish;
    inline pair: Pair(begin: begin, finish: finish);}''')
                self.assertEqual(before, after)
                self.assertEqual(trace, self.trace())
                if ENGINE:
                    executions = [row.split() for row in trace.splitlines()
                                  if row.split()[1] == '3' and row.endswith(' 1')]
                    self.assertEqual(len(executions), 2 if kind == 'Nop' else 1)
                    self.assertEqual(executions[0][4] == '0', kind == 'Nop')
                    self.assertNotEqual(executions[0][0], '0')

    def test_inline_bundle_conflict(self):
        code = '''bundle State { inout a: int; inout b: int; }
inline block Write(bundle store: State, source start) {
    node one: Identity(3) writes store.a;
    node two: Identity(2) writes store.b;
    start -> one;
    start -> two;
}
script Main {
    in go; local points: int = 4;
    bundle pair: State = {a: inout points, b: inout points};
    inline publish: Write(store: pair, start: go);
}'''
        conflict = self.build(code, 'Pulse conflict')
        for path in ('a -> points', 'b -> points'):
            self.assertIn(path, conflict)
        self.build(code.replace('start -> two;', 'one -> two;'))
        self.expect_locals('Main', points=2)
        self.build(code.replace('inout b:', 'read b:'), 'read-only')

    def test_grouped_object_and_script_identity(self):
        source = '''bundle Roles { object table: DataArray; script page; }
object world: Level {}
object table: DataArray {}
script Main for &world {
    local here: CKBeObject = self;
    bundle assets: Roles = {page: &Main, table: &table};
    graph nested(host owner: BeObject = self, bundle args: Roles = assets) {
        local data: CKDataArray = args.table;
        local pageRef: Script = args.page;
        local here: CKBeObject = owner;
    }
}'''
        direct = source.replace('bundle args: Roles = assets', 'object modes: DataArray = &table, script active = &Main')
        direct = direct.replace('args.table', 'modes').replace('args.page', 'active')
        self.assertEqual(self.build(direct), self.build(source))
        subprocess.run([VERIFY, self.out, 'roles'], check=True)

    def test_resource_aliases_and_effect_contracts(self):
        scan = '''export bundle Inputs {object modes: DataArray;object settings: DataArray;}
export block ScanModes(bundle data: Inputs) {
    in go; out done;
    node remove: "Remove Row If" with {target Target: CKDataArray = data.modes;}
    node trim: "Remove Column" with {target Target: CKDataArray = data.modes;}
    node add: "Insert Column" with {target Target: CKDataArray = data.modes;}
    node save: "Set Cell" with {target Target: CKDataArray = data.settings;}
    go -> remove;
    remove.out[0] -> trim;
    trim.out[0] -> add;
    add.out[0] -> save;
    save.out[0] -> done;
}'''
        self.put('scan.nmf', scan)
        owner = '''import "./scan.nmf" as Read;
object table: DataArray {}
script Main { in go; out done;
    bundle view: Read.Inputs = {modes: &table, settings: &table};
    node scan: Read.ScanModes(data: view);
    go -> scan -> done;
}'''
        before = self.build(owner)
        rows = [row for row in self.effects() if row[0] == 'main.nmf#Main' and
                row[2] in ('resource-write', 'structure')]
        self.assertEqual([r[2] for r in rows], ['structure'] * 3 + ['resource-write'])
        self.assertEqual([r[3] for r in rows], ['data.modes'] * 3 + ['data.settings'])
        self.assertEqual([r[7].split('/')[0] for r in rows],
                         ['Remove Row If', 'Remove Column', 'Insert Column', 'Set Cell'])
        for row in rows:
            self.assertEqual(row[4:6], ['object', 'main.nmf#table'])
            self.assertTrue(scan[int(row[6].split('@')[1]):].startswith(row[3]))
        self.put('scan.nmf', scan.replace('bundle data: Inputs', 'object table: DataArray')
                 .replace('data.modes', 'table').replace('data.settings', 'table'))
        self.assertEqual(before, self.build(owner.replace('data: view', 'table: &table')))
        self.put('scan.nmf', scan.replace('trim.out[0] -> add;', 'go -> add;'))
        self.build(owner, 'conflict')

    @unittest.skipUnless(REFRESH, "requires the incremental plan driver")
    def test_transitive_body_refresh(self):
        self.put('mid.nmf', '''import "./leaf.nmf" as L;
export inline block Forward(bundle view: L.State, source begin, sink end) {
    inline pass: L.Copy(memory: view, start: begin, done: end);
}''')
        leaf = '''export bundle State { read x: int; inout a: int; inout b: int; }
export inline block Copy(bundle memory: State, source start, sink done) {
    node copy: Identity(memory.x) writes memory.a;
    start -> copy -> done;
}'''
        self.put('leaf.nmf', leaf)
        main = '''import "./mid.nmf" as M;
import "./leaf.nmf" as L;
script Main {
    in go; out done;
    local input: int = 7; local first: int = 0; local second: int = 0;
    bundle values: L.State = {x: input, a: inout first, b: inout second};
    inline send: M.Forward(view: values, begin: go, end: done);
}'''
        self.put('main.nmf', main)
        output = self.root / 'incremental.nmo'
        with subprocess.Popen([REFRESH, self.root / 'main.nmf', self.library, output],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
            def refresh(expected):
                proc.stdin.write('\n')
                proc.stdin.flush()
                result = proc.stdout.readline().strip()
                self.assertTrue(result.startswith(expected + ' '), result)
                return result.split(' ', 1)[1]
            key = refresh('reload')
            self.assertEqual(output.read_bytes(), self.build(main))
            self.expect_locals('Main', first=7, second=0)
            self.assertEqual(refresh('reuse'), key)
            self.put('leaf.nmf', leaf.replace('writes memory.a', 'writes memory.x'))
            self.assertIn('read-only', refresh('error'))
            self.assertEqual(output.read_bytes(), self.out.read_bytes())
            self.put('leaf.nmf', leaf.replace('writes memory.a', 'writes memory.b'))
            updated = refresh('reload')
            self.assertNotEqual(updated, key)
            self.assertEqual(output.read_bytes(), self.build(main))
            self.expect_locals('Main', first=0, second=7)
            self.assertEqual(refresh('reuse'), updated)
            proc.stdin.close()
            self.assertEqual(proc.wait(timeout=10), 0)

    @unittest.skipUnless(ENGINE, 'requires native engine and Virtools prototypes')
    def test_inline_group_sampling(self):
        grouped = '''bundle State {read prior: int; inout score: int; inout answer: int;}
inline block Sample(bundle store: State, source start, sink finish) {
    node take: Identity(store.prior) as keep;
    node put: Identity(9) writes store.score;
    node send: Identity(keep) writes store.answer;
    start -> take -> put -> send -> finish;
}
script Main {in go; out done; local points: int = 4; local result: int = 0;
    bundle data: State = {prior: points, score: inout points, answer: inout result};
    inline send: Sample(store: data, start: go, finish: done);
}'''
        direct = '''script Main {in go; out done; local points: int = 4; local result: int = 0;
    node take: Identity(points) as keep;
    node put: Identity(9) writes points;
    node send: Identity(keep) writes result;
    go -> take -> put -> send -> done;
}'''
        for mode in ['capture', 'live']:
            with self.subTest(mode=mode):
                if mode == 'live':
                    direct = direct.replace('node take: Identity(points) as keep;', '').replace('take -> ', '').replace('Identity(keep)', 'Identity(points)')
                    grouped = grouped.replace('node take: Identity(store.prior) as keep;', '').replace('take -> ', '').replace('Identity(keep)', 'Identity(store.prior)')
                for text in [direct, grouped]:
                    binary = self.build(text)
                    subprocess.run([VERIFY, self.out, mode], check=True)
                    if text == direct:
                        expected = binary
                    else:
                        self.assertEqual(binary, expected)
                        self.assertEqual([r[3] for r in self.effects() if r[0] == 'main.nmf#Main' and
                                          r[2] == 'read'], ['store.prior','keep'] if mode == 'capture' else ['store.prior'])

    def test_inline_forward_bundle_and_type_arguments(self):
        code = '''bundle Pair {read before: int; inout next: int; script page;}
inline block Bank(script page) {
    local value: int = 4; local saved: int = 0;
    export bundle data: Pair = {before: value, next: inout saved, page: page};
}
inline block Write<T>(read src: T, inout dst: T, source tick, sink end) {
    node save: Identity(src) writes dst;
    tick -> save -> end;
}
object level: Level {}
script Main {in go; out done;
    inline store: Write(src: bank.data.before, dst: inout bank.data.next, tick: go, end: done);
    inline bank: Bank(page: &Main);
}'''
        first = self.build(code)
        for text in [code, code.replace('Write(src:', 'Write<int>(src:')]:
            self.assertEqual(first, self.build(text))
            self.expect_locals('Main', saved=4)
            self.build(text.replace('page: &Main', 'page: &level'), 'Expected script identity')
            self.build(text.replace('saved: int = 0', 'saved: bool = false'), 'requires exactly int')
            self.build(text.replace('export bundle data', 'bundle data'), 'private graph member')

    def test_graph_interface_dependencies(self):
        source = '''import operations as O;
script Main {
    in start; out done;
    local shared: int = 5; local result: int = 0;
    graph inner(read sample: int = shared, inout dest: int = result) {
        in go; out finished;
        pin value: int from sample;
        wire next: int = O.Addition(sample, sample);
        node save: Identity(next) writes dest;
        go -> save -> finished;
    }
    start -> inner.go;
    inner.finished -> done;
}'''
        self.build(source)
        self.expect_locals('Main', result=10)
        self.build(source.replace('int from sample;', 'int from shared;'), 'is not declared in this graph')
        self.build(source.replace('inout dest:', 'read dest:'), 'read-only')

    def test_match_effects_visit_scrutinee_and_scoped_arms(self):
        self.build('''variant Box { B(int); }
script Main {
    in Run; pin x: int = 0; pout output: int = 0;
    on Run as run {
        let v = make Box::B(x);
        output = match v { B(n) => n };
    }
}''')
        self.assertEqual([(r[2], r[3]) for r in self.effects()], [('read', 'x'), ('assign', 'output')])

    def test_inline_exported_pulse_and_wire(self):
        source = '''inline block Open(source start, sink finish) {
    export node gate: "Binary Switch"(true);
    start -> gate;
    gate.False -> finish;
}
script Main {in go; out end; local value: int = 5; local result: int = 0;
    inline one: Open(start: go, finish: end);
    inline two: Save(val: value, dest: inout result, tick: one.gate.True);
}
inline block Save(read val: int, inout dest: int, source tick) {
    wire next: int = val % 3;
    node inc: Identity(next) writes dest;
    tick -> inc;
}'''
        self.build(source)
        self.expect_locals('Main', result=2)
        self.build(source.replace('one.gate.True', 'one.gate'), 'requires one pulse output')
        self.build(source.replace('one.gate.True', 'one.gate.in[0]'), 'Wrong lane')
        self.build(source.replace('one.gate.True', 'one.gate.Missing'), 'out-of-range pulse output')

    def test_inline_static_generation(self):
        direct = '''script Main {in go; out done;
    generate bank for i in 0..2 {node relay: Nop;}
    go -> bank[0].relay.in[0];
    bank[0].relay.out[0] -> bank[1].relay.in[0];
    bank[1].relay.out[0] -> done;
}'''
        inside = direct.replace('script Main {in go; out done;', 'inline block Pair(source go, sink done) {')
        inside += 'script Main {in go; out done; inline r: Pair(go: go, done: done);}'
        outside = 'inline block Part {export node relay: Nop;}' + direct.replace(
            'node relay: Nop;', 'inline r: Part;').replace('].relay.', '].r.relay.')
        before = self.build(direct)
        for code in [inside, outside]:
            self.assertEqual(before, self.build(code))
        self.build(outside.replace('export node', 'node'), 'private graph member')
        self.build('''inline block Part {node relay: Nop;}
script Main {in go; out done;
    generate bank for i in 0..1 {inline r: Part; go -> r.relay -> done;}
}''', 'private graph member')

    def native(self, *args, error=None):
        p = subprocess.run([NATIVE, '--data-dir', DATA, '--library', self.library, *args],
                           cwd=self.root, capture_output=True, text=True)
        self.assertEqual(p.returncode, 2 if error else 0, p.stderr[:800])
        if error:
            self.assertIn(error, p.stderr)
        return p.stdout

    def test_explicit_roots_and_graph_boundaries(self):
        self.put('parts.nmf', 'block Private {}')
        for text, reason in [
            ('import "./parts.nmf" as A; script Main = A.Private;', 'private module member'),
            ('import "./parts.nmf" as A; import "././parts.nmf" as B; script S {}', 'module already bound'),
            ('script S { local value: int = 1; graph G { pin x: int from value; } }', 'value'),
            ('script S { graph P { local x: int; } graph G { pin x: int from P.x; } }', 'P'),
            ('include "parts.nmf";', 'E_FLOW_SYNTAX'),
            ('template T() {}', 'E_FLOW_SYNTAX'),
            ('use "parts.nmf"();', 'E_FLOW_SYNTAX'),
        ]:
            with self.subTest(source=text):
                self.build(text, reason)
                self.native('compile', '--new', 'main.nmf', '-o', 'direct.nmo', error=reason)
                self.assertFalse((self.root / 'direct.nmo').exists())

    def test_detached_host(self):
        original = self.build('''object level: Level { name: "World"; }
script Boot for &level { in start; out done; local amount: int = 2; start -> done; }
document {}''')
        for flags in (['--objects'], ['--objects', '--lift']):
            source = self.native('decompile', self.out, '--no-import', *flags)
            self.assertIn('for &world' if '--lift' in flags else 'scripts: [&boot]', source)
            self.out.unlink()
            self.assertEqual(original, self.build(source))
            self.assertEqual(source, self.native('decompile', self.out, '--no-import', *flags))

    @unittest.skipUnless((GAME / 'base.cmo').is_file(), 'requires Ballance base.cmo')
    def test_saved_identity(self):
        base = GAME / 'base.cmo'
        original = base.read_bytes()
        def lifted(path):
            return self.native('decompile', path, '--no-import', '--objects', '--lift', '--bindings')
        text = lifted(base)
        self.assertNotIn('#value', text)
        pair = '{local: &defaultLevel.screenModes.installedMode, parameter: &installedMode}'
        self.assertIn(pair, text)
        self.assertIn('{packed: &installedModeOutput}', text)
        self.assertIn('as installedModeOutput writes installedMode;', text)
        self.assertEqual(text.count('source: &subStringOutput}'), 2)
        self.assertEqual(original, self.build(text))
        self.assertEqual(text, lifted(self.out))
        if REFRESH:
            result = subprocess.run([REFRESH, self.root / 'main.nmf', self.library, self.out],
                                    input='\n\n', capture_output=True, text=True, check=True)
            self.assertEqual([s.split()[0] for s in result.stdout.splitlines()], ['reload', 'reuse'], result.stdout)
            self.assertEqual(original, self.out.read_bytes())
        # Move the parameter records while retaining the explicit physical order.
        # The two consumers keep their own identities and one shared output.
        params = ['export saved result: ParameterOut;', 'export saved firstValue: ParameterLocal;']
        split = text
        for name, key, ident in [('subStringInput', 'left', 424), ('subStringInput2', 'right', 426),
                                 ('installedMode', '"mode.cell"', 486)]:
            obj = re.search(r'(?ms)^object ' + name + r': Parameter[^{}]*\{.*?\}\n(?=\n)', split)[0]
            self.assertIn(f'id: {ident};', obj)
            params.append('export ' + obj.replace('object ' + name, 'object ' + key)
                          .replace('&subStringOutput', '&result'))
            split = re.sub(r'&' + name + r'\b', '&P.' + key, split.replace(obj, ''))
        self.put('params.nmf', '\n'.join(params))
        split = split.replace('document {', 'mount "./params.nmf" as P;\ndocument {')
        split = split.replace('&subStringOutput}', '&P.result}')
        split = re.sub(r'&startingRow\b', '&P.firstValue', split)
        for alias in ('P', 'Cells'):
            named = split.replace('as P;', f'as {alias};').replace('&P.', f'&{alias}.')
            for saved in ('result', 'sharedOutput'):
                self.put('params.nmf', '\n'.join(params).replace('saved result:', f'saved {saved}:')
                         .replace('&result', '&' + saved))
                entry = named.replace(f'&{alias}.result', f'&{alias}.{saved}')
                self.assertEqual(original, self.build(entry))
        self.put('params.nmf', '\n'.join(params))
        renamed = (text.replace('local installedMode:', 'local selectedMode:')
                   .replace('writes installedMode;', 'writes selectedMode;')
                   .replace('screenModes.installedMode,', 'screenModes.selectedMode,'))
        for symbol in ('installedMode', '"mode.cell"'):
            edited = re.sub(r'&installedMode\b', '&' + symbol, renamed.replace(
                'object installedMode:', 'object ' + symbol + ':'))
            self.assertEqual(original, self.build(edited))
            again = self.native('decompile', self.out, '--no-import', '--objects', '--lift',
                                '--names-from', 'main.nmf')
            self.assertIn('local selectedMode: int', again)
            self.assertIn('writes selectedMode;', again)
            self.assertIn('screenModes.selectedMode, parameter: &' + symbol + '}', again)
            self.assertIn('from &' + symbol + ';', again)
            self.assertEqual(original, self.build(again))
        self.assertEqual(original, self.build(text.replace('graph screenModes {', 'graph scan {')
                                              .replace('screenModes.out[', 'scan.out[').replace('screenModes.in[', 'scan.in[')
                                              .replace('&defaultLevel.screenModes', '&defaultLevel.scan')))
        # A lexical instance or generator contributes no physical graph.
        # Only the two uses and the instance segment change, never the order.
        for helper, site, call, path in [
            ('inline block Helpers { export node relay: Nop; }',
             'inline helpers: Helpers;', 'helpers.relay', 'helpers.relay'),
            ('', 'generate bank for i in 0..1 { node relay: Nop; }',
             'bank[0].relay', '"bank[0]".relay'),
        ]:
            moved = text.replace('import operations as O;', 'import operations as O;\n' + helper)
            moved = moved.replace('    node nop: Nop;', '    ' + site, 1)
            moved = moved.replace('switchOnMessageStartMenu.out[5] -> nop.in',
                                  'switchOnMessageStartMenu.out[5] -> ' + call + '.in')
            moved = moved.replace('nop.out[0] -> pauseLevel', call + '.out[0] -> pauseLevel')
            self.build(moved, 'route port outside this graph')
            self.assertEqual(original, self.build(moved.replace('&eventHandler.nop,',
                                                               '&eventHandler.' + path + ',')))
        for old, new, error in [
            (pair + ',', '', 'missing storage pair'),
            (pair, pair + ', ' + pair, 'duplicate storage position'),
            (pair, pair.replace('local:', 'pin:'), 'wrong storage role'),
            (pair, pair.replace('&installedMode}', '&subStringInput}'), 'wrong storage parameter class'),
            (pair, pair.replace('&installedMode}', '&local22}'), 'absent from graph'),
            ('{packed: &installedModeOutput}', '&installedModeOutput', 'no declaration'),
            ('{packed: &subStringOutput}', '{packed: &installedModeOutput}', 'duplicate saved identity'),
            ('{packed: &startingRowInput, constant: &startingRow}', '&startingRowInput', 'no declaration'),
        ]:
            with self.subTest(error=error):
                self.build(text.replace(old, new), error)
                self.assertEqual(self.out.read_bytes(), original)

    def test_absolute_anchors(self):
        # Same-spelled script and child are legal in an anchored view only.
        seed = Path(__file__).with_name('outer-input.nmf.in').read_text()
        self.build(seed.replace('node OtherNode:', 'node Elsewhere:'), 'shadows a script root')
        self.build(seed.replace('node OtherNode:', 'node Shadow:'))
        fixture = TOOL.with_name('make_nmf_multiple_roots' + TOOL.suffix)
        base = self.root / 'outer.nms'
        subprocess.run([fixture, DATA, self.out, 'outer', base], check=True)
        original = base.read_bytes()
        imports = ['--import', 'Logics', '--import', 'Narratives', '--import', 'operations']
        self.native('decompile', base, *imports, '-o', 'pair.nmf')
        source = (self.root / 'pair.nmf').read_text()
        raw = self.root / 'pair.raw.nmf'
        sidecar = raw.read_bytes()
        for link in ('anchor(Ready.Wait) -> Pause.pin[0]', 'anchor(Ready.Total) -> Total.pin[0]',
                     'anchor(Ready.Other.Mark) -> Peek.pin[0]', 'anchor(Elsewhere.Shared) -> Echo.pin[0]',
                     'anchor(Elsewhere.Shared) -> Borrow.pin[0]', 'anchor(Ready.Borrow.pout[0]) -> Lend.pin[0]'):
            self.assertIn('link ' + link + ';', source)
        renamed = source.replace('Shadow', 'Elsewhere').replace('Wait', 'Sleep')
        self.put('pair.nmf', renamed)
        self.native('compile', 'pair.nmf', base, '-o', self.out)
        self.assertEqual(original, self.out.read_bytes())
        self.native('decompile', self.out, *imports, '--names-from', 'pair.nmf', '-o', 'back.nmf')
        back = (self.root / 'back.nmf').read_text()
        self.assertIn('anchor(Ready.Sleep)', back)
        self.assertIn('anchor(Elsewhere.Shared) -> Echo', back)
        self.native('compile', 'back.nmf', base, '-o', self.out)
        self.assertEqual(original, self.out.read_bytes())
        for change in ('Sleep', 'Ready.Sleep', 'anchor(Elsewhere.Shared)', 'anchor(Ready.Total)'):
            self.put('pair.nmf', renamed.replace('anchor(Ready.Sleep)', change))
            self.native('compile', 'pair.nmf', base, '-o', self.out, error='E_FLOW_')
            self.assertEqual(original, self.out.read_bytes())
        for port in ['pout[1]', 'pin[0]']:
            self.put('pair.nmf', renamed.replace('Borrow.pout[0]', 'Borrow.' + port))
            self.native('check', 'pair.nmf', base, error='E_FLOW_PRECONDITION')
        self.put('pair.nmf', renamed.replace('250ms', '300ms'))
        raw.write_bytes(sidecar + b' ')
        self.native('check', 'pair.nmf', base, error='SHA-256 mismatch')
        raw.write_bytes(sidecar)
        self.native('compile', 'pair.nmf', base, '-o', self.out)
        self.assertIn('300ms', self.native('decompile', self.out, *imports, '--inline-raw'))
        self.native('check', 'pair.nmf', self.out, error='E_FLOW_')
        self.assertEqual(original, base.read_bytes())

    def test_managed_module(self):
        original = self.build('''script Main {
    in Start;
    node Source: Nop { in In; out Out; }
    graph Target {
        in In; out Out;
        node inner: Nop { in In; out Out; }
        In -> inner.in[0]; inner.out[0] -> Out;
    }
    Start -> Source.in[0];
    Source.out[0] -> Target.in[0] delay visits(5) as timed;
    Source.out[0] -> Target.in[0] delay visits(5) as other;
}''')
        relay = '''export block Relay {
    in Activate; out Done;
    node relay: Nop { in In; out Out; }
    Activate -> relay.in[0]; relay.out[0] -> Done;
}'''
        overlay = '''import "./logic.nmf" as R;
overlay Edit for script("Main") {
    ref src: node<Nop> = path("Source"); ref dst: graph = path("Target");
    ref old: edge = edge(src.out[0], dst.in[0], initial_delay: 5, current_delay: -2); delete old;
    node bridge: R.Relay;
    src.out[0] -> bridge.in[0]; bridge.out[0] -> dst.in[0];
}'''
        self.put('edit.nmf', overlay)
        self.put('logic.nmf', relay)
        def patch(name, base):
            target = self.root / (name + '.nms')
            replay = self.root / (name + '.copy.nms')
            self.native('compile', 'edit.nmf', base, '--managed', '-o', target,
                        '--emit-patch', name + '.patch.json')
            self.native('apply-patch', name + '.patch.json', base, '-o', replay)
            self.assertEqual(target.read_bytes(), replay.read_bytes())
            self.native('compare', target, replay)
            return target

        # Unequal saved countdowns exist only in a physical document.
        raw = self.native('decompile', self.out, '--objects')
        self.assertEqual(raw.count('current_delay: 5, initial_delay: 5'), 2)
        raw = raw.replace('current_delay: 5,', 'current_delay: 65534,', 1).replace('current_delay: 5,', 'current_delay: 6,', 1)
        original = self.build(raw)
        changed = patch('first', self.out)
        first = changed.read_bytes()
        self.assertNotEqual(original, first)
        for mode in [[], ['--inline-raw']]:
            self.native('decompile', changed, '--no-import', *mode, '-o', 'back.nmf')
            path = self.root / ('inline.nms' if mode else 'side.nms')
            self.native('compile', 'back.nmf', changed, '--managed', '-o', path)
            self.assertEqual(first, path.read_bytes())
        self.put('edit.nmf', overlay.split('\n', 1)[1].replace('node bridge: R.Relay;',
                 relay.replace('export block Relay', 'graph bridge')))
        self.assertEqual(first, patch('direct', self.out).read_bytes())
        for body, definition, reason in [
            (overlay, relay.replace('export ', ''), 'private module member'),
            (overlay, relay.replace('relay.out[0]', 'Source.out[0]'), 'Source'),
            (overlay.replace('import', 'mount'), relay, 'cannot assemble'),
            (overlay.replace('current_delay: -2', 'current_delay: 2'), relay, 'edge'),
        ]:
            with self.subTest(reason=reason):
                self.put('logic.nmf', definition)
                self.put('edit.nmf', body)
                self.native('compile', 'edit.nmf', self.out, '--managed', '-o', 'bad.nms', error=reason)
                self.assertFalse((self.root / 'bad.nms').exists())
                self.assertEqual(self.out.read_bytes(), original)
        self.put('edit.nmf', 'overlay Edit for script("Main") { delete region "bridge"; }')
        self.assertEqual(original, patch('drop', changed).read_bytes())
        self.assertEqual(changed.read_bytes(), first)

    def test_exposed_identity(self):
        original = self.build('''script Main {
    in go; out done;
    node display: "Text Display";
    expose display.pin[0] as pin offset;
    go -> display.in[0];
    display.out[0] -> done;
}''')
        text = self.native('decompile', self.out, '--objects', '--lift', '--no-import')
        selector = 'display.pin["Offset"]'
        self.assertIn('expose ' + selector, text)
        for slot in (selector, 'display.pin[0]'):
            self.assertEqual(original, self.build(text.replace(selector, slot)))
        repeated = text.replace('expose display.', 'expose display.pin[0] as pin second;\n    expose display.')
        repeated = repeated.replace('storage: [', 'storage: [{expose: &main.second, parameter: &offsetInput},')
        self.build(repeated, 'duplicate storage parameter in one graph')
        for slot in ('missing.pin[0]', 'display.pout[0]', 'display.pin[1]', 'display.pin["Text"]'):
            with self.subTest(slot=slot):
                self.build(text.replace(selector, slot), 'expose must select the same saved parameter')
                self.assertEqual(original, self.out.read_bytes())

    def test_standalone_lift(self):
        original = self.build('''script Main {
    in go; in start; in stop; out done;
    reg n: int = 1;
    lifecycle(start: start, stop: stop);
    on go as tick { n = n + 1; emit done; }
}''')
        for flags in ([], ['--objects']):
            def export():
                self.native('decompile', self.out, '--lift', '--no-import', *flags, '-o', 'view.nmf')
                (self.root / 'view.raw.nmf').unlink(missing_ok=True)
                return (self.root / 'view.nmf').read_text()

            text = export()
            self.assertIn('on go as ', text)
            self.assertNotIn('script_bindings', text)
            self.out.unlink()
            self.assertEqual(original, self.build(text))
            self.assertEqual(text, export())

    def test_declared_identity(self):
        repo = Path(__file__).resolve().parents[1]
        for path, expected in [
            ('tests/bound_handler.nmf', ('script Compute for &host', '@[id: 4] node n:',
                                         '@[id: 5] in trigger;', 'on Run as ', 'emit n.in["trigger"];')),
            ('examples/native-document.nmf', ('script pass for &world', 'id: 23, name: "Start"',
                                              'id: 39, path: "delayFinish"', 'current_delay: 2, initial_delay: 7',
                                              'start -> finish delay visits(7) as delayFinish;')),
        ]:
            with self.subTest(path=path):
                source = (repo / path).read_text()
                original = self.build(source)
                lifted = self.native('decompile', self.out, '--objects', '--lift', '--no-import')
                for part in expected:
                    self.assertIn(part, lifted)
                self.assertNotIn('script_bindings', lifted)
                self.out.unlink()
                self.assertEqual(original, self.build(lifted))
                self.assertEqual(lifted, self.native('decompile', self.out, '--objects', '--lift', '--no-import'))

    def test_standalone_native_name(self):
        # A saved root and input can share a name. The lexical root must
        # still be fresh, including when the first proposed alias is taken.
        fixture = Path(__file__).with_name('scenarios') / 'case-selection.nmf'
        source = fixture.read_text().replace('out Low;', 'out pickScript; out Low;')
        self.build(source.replace('PickScript', 'Pick'), 'shadows a script root')
        renamed = source.replace('PickScript', 'Choose')
        self.build(renamed.replace('"Pick"', '""'), 'nonempty string')
        original = self.build(renamed)
        lifted = self.native('decompile', self.out, '--objects', '--lift', '--no-import')
        self.assertIn('@[name: "Pick"]', lifted)
        self.assertNotRegex(lifted, r'script (?:Pick|pickScript) \{')
        self.assertIn('in Pick;', lifted)
        self.assertIn('on Pick as ', lifted)
        self.assertEqual(original, self.build(lifted))

    @unittest.skipUnless((GAME / 'base.cmo').is_file(), 'requires Ballance base.cmo')
    def test_edit_saved_graph(self):
        def lift(path):
            return self.native('decompile', path, '--objects', '--lift', '--no-import', '--bindings')

        source = lift(GAME / 'base.cmo')
        edge = 'start -> iteratorRegisterNmo.in[0];'
        branch = 'on start as auditBranch { let limit = 4; if limit > 1 { emit iteratorRegisterNmo.in[0]; } }'
        self.assertIn(edge, source)
        counter = Path(__file__).with_name('document_counter.nmf').read_text()
        edited = source.replace(edge, branch + '\n    ' + edge, 1)
        edited += '\n' + counter.replace('script AuditCounter {', 'script AuditCounter for &level {')
        original = self.build(edited)
        again = lift(self.out)
        self.assertIn('script auditCounter for &level', again)
        self.assertGreater(again.split('script auditCounter', 1)[0].count('node flowGate'),
                           source.count('node flowGate'))
        self.out.unlink()
        self.assertEqual(original, self.build(again))

    def test_cycles_and_publication(self):
        self.put('b.nmf', 'import "./main.nmf" as A; export const y: int = A.x;')
        msg = self.build('import "./b.nmf" as B; export const x: int = B.y; script S {}',
                         'depends on itself')
        self.assertIn('b.nmf:1:', msg)
        self.put('a.nmf', 'import "./b.nmf" as B; export block A { node next: B.B; }')
        self.put('b.nmf', 'import "./a.nmf" as A; export block B { node next: A.A; }')
        self.build('import "./a.nmf" as A; script S { node a: A.A; }', 'instantiat')
        self.assertFalse(self.out.exists())
        self.build('script S {}', 'aliases an input', output='main.nmf')
        self.assertEqual((self.root / 'main.nmf').read_text(), 'script S {}')

    def test_fixed_object_disjointness_and_native_audit(self):
        world = '''export object level: Level { name: "Level"; scene: &scene; }
object scene: Scene { members: [{object: &boxA}, {object: &boxB}]; }
export object boxA: Entity3D { name: "BoxA"; }
export object boxB: Entity3D { name: "BoxB"; }
'''
        self.put('world.nmf', world)
        disjoint = '''import "./world.nmf" as World;
export script toggle for &World.level {
    in start;
    node showA: Show with { target Target: CK3dEntity = &World.boxA; pin Hierarchy: bool = false; }
    node hideB: Hide with { target Target: CK3dEntity = &World.boxB; pin Hierarchy: bool = false; }
    node seq: Sequencer with { pout Current: int = -1; }
    node prog: "Bezier Progression" with {
        pout "Elapsed Time": Time = 120ms;
        pout Value: float = 0.5 as v;
    }
    node readProg: Identity with {
        pin "pIn 0": float from v;
        pout "pOut 0": float;
    }
    start -> [showA.In, hideB.In];
    start -> prog.In;
    prog.Out -> readProg.In;
}'''
        self.put('scripts.nmf', disjoint)
        entry = 'mount "./scripts.nmf" as Scripts; mount "./world.nmf" as World; document {}'
        # Distinct fixed objects with Hierarchy: false require no activation ordering.
        self.build(entry, check=True)
        # Same fixed object conflicts on visibility without ordering.
        self.put('scripts.nmf', disjoint.replace('&World.boxB', '&World.boxA'))
        self.build(entry, 'entity visibility', check=True)
        # Hierarchy: true escalates scope and conflicts even on distinct root objects.
        self.put('scripts.nmf', disjoint.replace('Hierarchy: bool = false;', 'Hierarchy: bool = true;', 1))
        self.build(entry, 'entity visibility', check=True)

        # Audit classifies redundant activation on disjoint objects, preserves Sequencer state pout,
        # and reports unreferenced & dominated Bezier Progression snapshots.
        self.put('scripts.nmf', disjoint.replace('start -> [showA.In, hideB.In];',
                                                 'start -> [showA.In, hideB.In]; activation start: showA.In < hideB.In < prog.In;'))
        self.put('main.nmf', entry)
        proc = subprocess.run([TOOL, 'audit', '--library', self.library, 'main.nmf'],
                              cwd=self.root, capture_output=True, text=True, check=True)
        rows = [line.split('\t') for line in proc.stdout.splitlines()[1:]]
        verdicts = {(r[0], r[3]): r[1] for r in rows}
        self.assertEqual(verdicts[('activation', 'start')], 'COMMUTATIVE')
        self.assertEqual(verdicts[('pout-snapshot', 'prog.Elapsed Time')], 'UNREFERENCED')
        self.assertEqual(verdicts[('pout-snapshot', 'prog.Value')], 'DOMINATED')
        self.assertNotIn(('pout-snapshot', 'seq.Current'), verdicts)

    def test_role_banks_preset_override_and_dynamic_convex_pins(self):
        world = '''export object level: Level { name: "Level"; scene: &scene; }
object scene: Scene { members: [{object: &wall0}, {object: &wall1}, {object: &gate}]; }
export object wall0: Entity3D { name: "Wall0"; }
export object wall1: Entity3D { name: "Wall1"; }
export object gate: Entity3D { name: "Gate"; }
export object meshWall: Mesh { name: "MeshWall"; }
export object meshGate1: Mesh { name: "MeshGate1"; }
export object meshGate2: Mesh { name: "MeshGate2"; }
export object meshGate3: Mesh { name: "MeshGate3"; }
'''
        self.put('world.nmf', world)
        physics = '''export const WallPreset = {
    fixed: false,
    friction: 0.4,
    elasticity: 0.01,
    mass: 2,
    group: "",
    frozen: true,
    collision: true,
    autoCenter: false,
    linearDamp: 0.5,
    rotDamp: 1.5,
    surface: "Wood",
};

export bundle BodyPart {
    object entity: Entity3D;
    object mesh: Mesh;
}

export inline block RigidBody(
    object targetEntity: Entity3D,
    object convexes[]: Mesh,
    fixed: bool = false,
    friction: float = 0.4,
    elasticity: float = 0.01,
    mass: float = 2.0,
    surface: str = "Wood",
) {
    const count: int = len(convexes);
    export node body: Physicalize with {
        target Target: CK3dEntity = targetEntity;
        pin "Fixed ?": bool = fixed;
        pin Friction: float = friction;
        pin Elasticity: float = elasticity;
        pin Mass: float = mass;
        pin "Collision Group": str = "";
        pin "Start Frozen": bool = true;
        pin "Enable Collision": bool = true;
        pin "Automatic Calculate Mass Center": bool = false;
        pin "Linear Speed Dampening": float = 0.5;
        pin "Rot Speed Dampening": float = 1.5;
        pin "Collision Surface": str = surface;
        generate single for k in 0..(count == 1 ? 1 : 0) {
            pin Convex: CKMesh = convexes[0];
        }
        generate multiFirst for k in 0..(count > 1 ? 1 : 0) {
            @[raw_name: "convex 1"] pin Convex: CKMesh = convexes[0];
        }
        generate extra for i in 1..count {
            add pin ("convex " + str(i + 1)): CKMesh = convexes[i];
        }
        setting "Convex Count": int = count;
    }
}

export block RigidChain(
    bundle parts[]: BodyPart,
    mass: float = WallPreset.mass,
    friction: float = WallPreset.friction,
    elasticity: float = WallPreset.elasticity,
    surface: str = WallPreset.surface,
) {
    in physicalize;
    in unphysicalize;
    out physicalizeOut;
    out unphysicalizeOut;
    const n: int = len(parts);
    generate item for i in 0..n {
        node body: Physicalize with {
            target Target: CK3dEntity = parts[i].entity;
            pin "Fixed ?": bool = false;
            pin Friction: float = friction;
            pin Elasticity: float = elasticity;
            pin Mass: float = mass;
            pin "Collision Group": str = "";
            pin "Start Frozen": bool = true;
            pin "Enable Collision": bool = true;
            pin "Automatic Calculate Mass Center": bool = false;
            pin "Linear Speed Dampening": float = 0.5;
            pin "Rot Speed Dampening": float = 1.5;
            pin "Collision Surface": str = surface;
            pin Convex: CKMesh = parts[i].mesh;
        }
    }
    physicalize -> item[0].body.Physicalize;
    unphysicalize -> item[0].body.Unphysicalize;
    generate links for i in 0..(n - 1) {
        item[i].body.Out1 -> item[i + 1].body.Physicalize;
        item[i].body.Out2 -> item[i + 1].body.Unphysicalize;
    }
    item[n - 1].body.Out1 -> physicalizeOut;
    item[n - 1].body.Out2 -> unphysicalizeOut;
}'''
        self.put('physics.nmf', physics)
        authored = '''import "./world.nmf" as World;
import "./physics.nmf" as Phys;
const GatePreset = { Phys.WallPreset with mass: 4.5, friction: 0.8, elasticity: 0 };
export script gateWalls for &World.level {
    in start;
    out done;
    node walls: Phys.RigidChain(
        parts: [
            {entity: &World.wall0, mesh: &World.meshWall},
            {entity: &World.wall1, mesh: &World.meshWall},
        ],
    );
    inline gateBody: Phys.RigidBody(
        targetEntity: &World.gate,
        convexes: [&World.meshGate1, &World.meshGate2, &World.meshGate3],
        mass: GatePreset.mass,
        friction: GatePreset.friction,
        elasticity: GatePreset.elasticity,
        surface: GatePreset.surface,
    );
    start -> walls.physicalize;
    walls.physicalizeOut -> gateBody.body.Physicalize;
    gateBody.body.Out1 -> done;
}'''
        self.put('scripts.nmf', authored)
        entry = 'mount "./scripts.nmf" as Scripts; mount "./world.nmf" as World; document {}'
        bank_bytes = self.build(entry)

        unrolled = '''import "./world.nmf" as World;
export script gateWalls for &World.level {
    in start;
    out done;
    graph walls(
        object w0: Entity3D = &World.wall0,
        object w1: Entity3D = &World.wall1,
        object mw: Mesh = &World.meshWall,
    ) {
        in physicalize;
        in unphysicalize;
        out physicalizeOut;
        out unphysicalizeOut;
        node "item[0].body": Physicalize with {
            target Target: CK3dEntity = w0;
            pin "Fixed ?": bool = false;
            pin Friction: float = 0.4;
            pin Elasticity: float = 0.01;
            pin Mass: float = 2.0;
            pin "Collision Group": str = "";
            pin "Start Frozen": bool = true;
            pin "Enable Collision": bool = true;
            pin "Automatic Calculate Mass Center": bool = false;
            pin "Linear Speed Dampening": float = 0.5;
            pin "Rot Speed Dampening": float = 1.5;
            pin "Collision Surface": str = "Wood";
            pin Convex: CKMesh = mw;
        }
        node "item[1].body": Physicalize with {
            target Target: CK3dEntity = w1;
            pin "Fixed ?": bool = false;
            pin Friction: float = 0.4;
            pin Elasticity: float = 0.01;
            pin Mass: float = 2.0;
            pin "Collision Group": str = "";
            pin "Start Frozen": bool = true;
            pin "Enable Collision": bool = true;
            pin "Automatic Calculate Mass Center": bool = false;
            pin "Linear Speed Dampening": float = 0.5;
            pin "Rot Speed Dampening": float = 1.5;
            pin "Collision Surface": str = "Wood";
            pin Convex: CKMesh = mw;
        }
        physicalize -> "item[0].body".Physicalize;
        unphysicalize -> "item[0].body".Unphysicalize;
        "item[0].body".Out1 -> "item[1].body".Physicalize;
        "item[0].body".Out2 -> "item[1].body".Unphysicalize;
        "item[1].body".Out1 -> physicalizeOut;
        "item[1].body".Out2 -> unphysicalizeOut;
    }
    node body: Physicalize with {
        target Target: CK3dEntity = &World.gate;
        pin "Fixed ?": bool = false;
        pin Friction: float = 0.8;
        pin Elasticity: float = 0.0;
        pin Mass: float = 4.5;
        pin "Collision Group": str = "";
        pin "Start Frozen": bool = true;
        pin "Enable Collision": bool = true;
        pin "Automatic Calculate Mass Center": bool = false;
        pin "Linear Speed Dampening": float = 0.5;
        pin "Rot Speed Dampening": float = 1.5;
        pin "Collision Surface": str = "Wood";
        @[raw_name: "convex 1"] pin Convex: CKMesh = &World.meshGate1;
        add pin "convex 2": CKMesh = &World.meshGate2;
        add pin "convex 3": CKMesh = &World.meshGate3;
        setting "Convex Count": int = 3;
    }
    start -> walls.physicalize;
    walls.physicalizeOut -> body.Physicalize;
    body.Out1 -> done;
}'''
        self.put('scripts.nmf', unrolled)
        self.out.unlink()
        self.assertEqual(bank_bytes, self.build(entry))

    @unittest.skipUnless(ENGINE, 'requires native engine and Virtools prototypes')
    def test_role_bank_position_execution(self):
        prog = '''block Scatter(read srcs[]: int, write dsts[]: int) {
    in go; out done;
    const n: int = len(srcs);
    generate item for i in 0..n {
        node copy: Identity(srcs[i]) writes dsts[i];
    }
    go -> item[0].copy;
    generate links for i in 0..(n - 1) {
        item[i].copy -> item[i + 1].copy;
    }
    item[n - 1].copy -> done;
}
script Main {
    in go; out done;
    local s0: int = 11; local s1: int = 22; local s2: int = 33;
    local d0: int = 0; local d1: int = 0; local d2: int = 0;
    node scatter: Scatter(srcs: [s0, s1, s2], dsts: [write d0, write d1, write d2]);
    go -> scatter -> done;
}'''
        self.build(prog)
        self.expect_locals('Main', d0=11, d1=22, d2=33)

    def test_host_effect_isolation_compile(self):
        ok_prog = '''object world: Level {}
object btnA: Entity2D { name: "BtnA"; }
object btnB: Entity2D { name: "BtnB"; }
script Main for &world {
    in go;
    local targetA: CKBeObject = &btnA;
    local hierFalse: bool = false;
    node showA: Show with {
        target Target: CKBeObject from targetA;
        pin Hierarchy: bool from hierFalse;
    }
    graph sub(object b: Entity2D = &btnB) {
        in show;
        node showB: Show with { target Target: CKBeObject = b; }
        show -> showB.In;
    }
    go -> [showA.In, sub.show];
}'''
        self.build(ok_prog)

        mutated_prog = '''object world: Level {}
object btnA: Entity2D { name: "BtnA"; }
object btnB: Entity2D { name: "BtnB"; }
script Main for &world {
    in init; in go;
    local targetA: CKBeObject = &btnA;
    node mutate: Identity(&btnB) writes targetA;
    node showA: Show with { target Target: CKBeObject from targetA; }
    node showB: Show with { target Target: CKBeObject = &btnB; }
    init -> mutate.In;
    go -> [showA.In, showB.In];
}'''
        self.build(mutated_prog, 'Pulse conflict')

    def test_imported_block_record_literal(self):
        self.put('curve.nmf', '''export block FadeCurve {
    in go; out done;
    local curve: "2D Curve" = {
        keys: [
            {flags: 0x10000001, point: [0, 0], tcb: [0, 0, 0], ease: [0, 0], tangents: [0.0001, 0, 1, 0]},
            {flags: 0x10000001, point: [1, 1], tcb: [0, 0, 0], ease: [0, 0], tangents: [1, 0, 0.001, 0]}
        ],
        interpolation: 0
    };
    node prog: "Bezier Progression" with {
        pin Duration: Time = 100ms;
        pin A: float = 0;
        pin B: float = 1;
        pin "Progression Curve": "2D Curve" from curve;
    }
    go -> prog.In;
    prog.Out -> done;
}''')
        entry = '''import "./curve.nmf" as Curve;
object world: Level {}
script Main for &world {
    in go; out done;
    node fade: Curve.FadeCurve;
    go -> fade -> done;
}'''
        self.build(entry)


if __name__ == '__main__':
    unittest.main()
