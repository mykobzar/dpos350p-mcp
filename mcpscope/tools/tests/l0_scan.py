"""An "allow-list" scanner for the L0-V modules: whatever is not named below is a violation.

Only what is listed is allowed: imports, references to modules (exact chains), names of built-in functions, methods,
modes of the built-in open, os.open flags, two reading ioctls. A new module or a new capability goes into this list first
(deliberately, with a review), otherwise the test fails.
"""
import ast
import builtins

ALLOWED_IMPORTS = {
    "l0_backup.py": {"argparse", "datetime", "hashlib", "json", "os", "sys", "time"},
    "l0/readio.py": {"fcntl", "mmap", "os", "struct", "stat"},
    "l0/safety.py": {"os", "stat"},
    "l0/fat16.py": {"struct"},
    "l0/known.py": set(),
    "l0/__init__.py": set(),
}
LOCAL_FROM = {"l0_backup.py": ("l0", {"fat16", "known", "readio", "safety"})}
LOCAL_MODULES = {"readio", "safety", "fat16", "known"}  # references to them — their own lists

DOTTED_OK = {
    "argparse.ArgumentParser", "argparse.RawDescriptionHelpFormatter",
    "datetime.datetime", "datetime.datetime.now", "hashlib.sha256", "json.dump", "json.dumps",
    "os.close", "os.listdir", "os.makedirs", "os.path", "os.sep", "os.stat", "os.statvfs", "os.readlink", "os.fstat",
    "os.open", "os.pread", "os.preadv", "os.posix_fadvise", "os.POSIX_FADV_DONTNEED",
    "os.O_ACCMODE", "os.O_CLOEXEC", "os.O_DIRECT", "os.O_RDONLY",
    "os.path.abspath", "os.path.commonpath", "os.path.dirname", "os.path.exists", "os.path.getsize", "os.path.isabs",
    "os.path.isfile", "os.path.join", "os.path.normpath", "os.path.basename", "os.path.isdir", "os.path.realpath",
    "sys.exit", "sys.path", "sys.path.insert", "sys.stderr", "sys.stdin", "sys.stdin.isatty",
    "time.monotonic", "struct.unpack", "struct.unpack_from", "stat.S_ISBLK",
    "fcntl.ioctl", "fcntl.fcntl", "fcntl.F_GETFL", "mmap.mmap",
}
CALL_ONLY = {"os.open", "fcntl.ioctl", "fcntl.fcntl", "mmap.mmap", "os.posix_fadvise", "os.pread", "os.preadv"}
METHOD_OK = {"add", "append", "index", "isdigit", "lower", "read", "split", "splitlines", "startswith", "strip", "rstrip",
             "decode", "join", "replace", "items", "values", "get", "update", "hexdigest", "write", "error", "add_argument",
             "parse_args", "isatty", "isoformat", "insert", "ask", "clock", "walk", "read_chain", "read_at", "free"}
BUILTIN_OK = {"Exception", "OSError", "TypeError", "ValueError", "AttributeError", "any", "all", "bool", "input", "int",
              "isinstance", "iter", "len", "open", "print", "round", "set", "sorted", "str", "sum", "bytearray", "bytes",
              "hasattr", "list", "range", "memoryview", "min", "max", "staticmethod", "__doc__", "__name__", "__file__"}
OPEN_MODES = {"r", "rb", "x", "xb"}
IOCTLS = {"BLKGETSIZE64", "BLKROGET"}
FLAG_ATTRS = {"os.O_RDONLY", "os.O_CLOEXEC", "os.O_DIRECT"}
DUNDER_OK = {"__doc__", "__name__", "__file__", "__init__"}


def _chain(n):
    parts = []
    while isinstance(n, ast.Attribute):
        parts.append(n.attr)
        n = n.value
    if isinstance(n, ast.Name):
        parts.append(n.id)
        return ".".join(reversed(parts)), n.id
    return None, None


def _flag_expr_ok(e, tree):
    """Expression of the os.open flags: only the Name flags, os.O_RDONLY/O_CLOEXEC/O_DIRECT and "|"; numbers are forbidden."""
    if isinstance(e, ast.Name):
        return e.id == "flags"
    if isinstance(e, ast.Attribute):
        return _chain(e)[0] in FLAG_ATTRS
    if isinstance(e, ast.BinOp):
        return isinstance(e.op, ast.BitOr) and _flag_expr_ok(e.left, tree) and _flag_expr_ok(e.right, tree)
    return False


def scan_source(src, rel):
    bad = []
    tree = ast.parse(src)
    rel = rel.replace("\\", "/")
    for n in ast.walk(tree):
        for c in ast.iter_child_nodes(n):
            c._parent = n
    imports = ALLOWED_IMPORTS.get(rel)
    if imports is None:
        return [f"{rel}: module not in the allow-list (tests/l0_scan.py)"]
    defs = {n.name for n in ast.walk(tree) if isinstance(n, (ast.FunctionDef, ast.ClassDef))}
    params = {a.arg for n in ast.walk(tree) if isinstance(n, (ast.FunctionDef, ast.Lambda))
              for a in n.args.args + n.args.kwonlyargs}
    modnames = set(imports) | LOCAL_MODULES

    def err(n, msg):
        bad.append(f"{rel}:{getattr(n, 'lineno', '?')} {msg}")

    for n in ast.walk(tree):
        if isinstance(n, ast.Import):
            for a in n.names:
                if a.asname or a.name not in imports:
                    err(n, f"import {a.name} as {a.asname}")
        elif isinstance(n, ast.ImportFrom):
            lf = LOCAL_FROM.get(rel)
            if not (lf and n.module == lf[0] and n.level == 0 and {a.name for a in n.names} <= lf[1]
                    and not any(a.asname for a in n.names)):
                err(n, f"from {n.module} import {[a.name for a in n.names]}")
        elif isinstance(n, ast.ClassDef):
            if [ast.unparse(b) for b in n.bases] not in ([], ["Exception"]) or n.decorator_list:
                err(n, f"class {n.name}: base/decorator")
        elif isinstance(n, ast.FunctionDef):
            if any(ast.unparse(d) != "staticmethod" for d in n.decorator_list):
                err(n, f"decorator on {n.name}")
        elif isinstance(n, ast.Attribute):
            d, root = _chain(n)
            if n.attr.startswith("__") and n.attr not in DUNDER_OK:
                err(n, f"attribute {n.attr}")
            if d and root in modnames and root not in LOCAL_MODULES:
                if d not in DOTTED_OK or (d in imports and False):
                    err(n, f"reference not allowed {d}")
                if d in CALL_ONLY and not (isinstance(n._parent, ast.Call) and n._parent.func is n):
                    err(n, f"{d} not in a call (alias)")
        elif isinstance(n, ast.Name) and isinstance(n.ctx, ast.Load):
            if n.id in dir(builtins) and n.id not in defs | params:
                if n.id not in BUILTIN_OK:
                    err(n, f"built-in {n.id}")
                if n.id == "open" and not (isinstance(n._parent, ast.Call) and n._parent.func is n):
                    err(n, "open not in a call (alias)")
        elif isinstance(n, ast.Call):
            f = n.func
            star_ok = isinstance(n.func, ast.Attribute) and _chain(n.func)[0] == "os.path.join"
            if (any(isinstance(a, ast.Starred) for a in n.args) and not star_ok) or any(k.arg is None for k in n.keywords):
                err(n, "call with * or **")
            d, root = _chain(f) if isinstance(f, ast.Attribute) else (None, None)
            if isinstance(f, ast.Name):
                if not (f.id in defs or f.id in BUILTIN_OK or f.id in params):
                    err(n, f"call of a name not allowed {f.id}")
                if f.id == "open":
                    if len(n.args) > 2 or n.keywords:
                        err(n, "open: extra arguments")
                    if len(n.args) == 2 and not (isinstance(n.args[1], ast.Constant) and n.args[1].value in OPEN_MODES):
                        err(n, f"open: mode {ast.unparse(n.args[1])}")
                if f.id == "print":
                    for k in n.keywords:
                        if not ((k.arg == "file" and ast.unparse(k.value) == "sys.stderr")
                                or (k.arg == "flush" and ast.unparse(k.value) == "True")):
                            err(n, f"print: {k.arg}")
            elif isinstance(f, ast.Attribute):
                if d and root in modnames:
                    if d == "os.open":
                        if rel != "l0/readio.py" or len(n.args) != 2 or len(n.keywords) or not _flag_expr_ok(n.args[1], tree):
                            err(n, "os.open: only in readio, flags only O_RDONLY|O_CLOEXEC|O_DIRECT")
                    elif d == "fcntl.ioctl":
                        if len(n.args) != 3 or not (isinstance(n.args[1], ast.Name) and n.args[1].id in IOCTLS):
                            err(n, "ioctl: only BLKGETSIZE64/BLKROGET")
                    elif d == "fcntl.fcntl":
                        if len(n.args) != 2 or ast.unparse(n.args[1]) != "fcntl.F_GETFL":
                            err(n, "fcntl: only F_GETFL")
                    elif d == "mmap.mmap":
                        if len(n.args) != 2 or n.keywords or ast.unparse(n.args[0]) != "-1":
                            err(n, "mmap: only anonymous (-1, size)")
                    elif d == "os.posix_fadvise":
                        if ast.unparse(n.args[-1]) != "os.POSIX_FADV_DONTNEED":
                            err(n, "posix_fadvise: only DONTNEED")
                elif root is None or root not in modnames:
                    if f.attr not in METHOD_OK and f.attr not in defs:
                        err(n, f"method .{f.attr}() not in the allow-list")
    # flags: all assignments of flags and no AugAssign
    for n in ast.walk(tree):
        if isinstance(n, ast.AugAssign) and isinstance(n.target, ast.Name) and n.target.id == "flags":
            err(n, "change of flags")
        if isinstance(n, ast.Assign) and any(isinstance(t, ast.Name) and t.id == "flags" for t in n.targets):
            if not _flag_expr_ok(n.value, tree):
                err(n, "flags: expression not allowed")
    return bad
