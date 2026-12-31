"""Shows bob's values in gdb and lldb (docs/debugging.md, "On Linux and macOS"), as Natvis does on Windows.

On Linux gdb reads this from the program itself, a `.debug_gdb_scripts` section (linuxStart.S), once it's told to trust
the program's folder. For lldb it's a file beside libbobrt.a: `command script import <folder>/bobDebug.py`. On macOS
`bobc -g` puts a copy in the program's .dSYM, where lldb finds it (driver/symbolBundle.cpp).

What a type is comes from its name and fields in the DWARF that bobc -g writes (codegen/codegenDebugTypes.cpp).
"""

import re
import sys

# More fields than this in one line help nobody: opening the value shows them all.
SUMMARY_FIELDS = 6
# A string's bytes that are read at most, and the numbers of a byte array that are shown.
TEXT_LIMIT = 4000
BYTES_LIMIT = 256
# Table slots that are looked at, at most: a variable that isn't set yet can say anything.
SLOT_LIMIT = 1 << 24

STORAGE = re.compile(r"^(array|table|set)(Storage|Entries)<")


class Unreadable(Exception):
    """Memory that can't be read: usually a variable that isn't set yet."""


# ---- What a value is and how it reads, for both debuggers. `v` is a GdbValue or an LldbValue. ----


def structKind(name, first, fields):
    """`first`: the name of the base class, or None. `fields`: the names of the fields."""
    if first == "objectHeader":
        return None if STORAGE.match(name) else "object"
    if name == "classInfo" or first == "classInfo":
        return "class"
    if first is not None or name.startswith("Bob") or "::" in name or name == "stringBuffer":
        return None
    if name == "string":
        return "string"
    for prefix in ("array", "slice", "optional", "dictionary", "hashtable", "set", "block", "tableEntry", "setEntry"):
        if name.startswith(prefix + "<"):
            return {"dictionary": "table", "hashtable": "table", "set": "set"}.get(prefix, prefix)
    if fields[:2] == ["tag", "payload"] and len(fields) == 2:
        return "payloadEnum"
    return "record" if fields and not name.endswith("Entry") else None


def stringBytes(v):
    """Inside the value, or in a buffer when its last byte is below 128 (BobStr, src/runtime/include/bobRuntime.h)."""
    info = v.field("info").number()
    if info >> 63:
        data = v.field("buffer").number().to_bytes(8, "little") + info.to_bytes(8, "little")
        return data[:min(data[15] & 127, 15)], False
    if info == 0:
        return b"", False
    return v.field("buffer").target().field("bytes").bytesAt(0, min(info, TEXT_LIMIT)), info > TEXT_LIMIT


def quoted(v):
    data, isCut = stringBytes(v)
    text = data.decode("utf-8", "replace")
    escapes = {"\\": "\\\\", '"': '\\"', "\n": "\\n", "\r": "\\r", "\t": "\\t", "\0": "\\0"}
    return '"' + "".join(escapes.get(c, c if c >= " " else "\\x%02x" % ord(c)) for c in text) + '"' + ("..." if isCut else "")


def countOf(v):
    if v.kind == "slice":
        return max(v.field("count").number(), 0)
    storage = v.field("storage")
    return storage.target().field("count").number() if storage.number() != 0 else 0


def elements(v):
    """An array's or a slice's: where they start, their type and how many there are."""
    count = countOf(v)
    if v.kind == "slice":
        data = v.field("data")
        start, kind = data.number(), data.targetType()
        if count > 0:
            v.at("", start, kind).bytesAt(0, 1)    # Unreadable, rather than as many errors as it says it has elements
        return start, kind, count
    if count == 0:
        return 0, None, 0
    items = v.field("storage").target().field("elements")
    return items.address(), items.elementType(), count


def entries(v):
    """The slots of a dictionary, hashtable or set that hold something."""
    if countOf(v) == 0:
        return
    storage = v.field("storage").target()
    count = storage.field("count").number()
    items = storage.field("entries").target().field("items")
    start, kind = items.address(), items.elementType()
    for i in range(min(storage.field("capacity").number(), SLOT_LIMIT)):
        if count == 0:
            return
        slot = v.at("[%d]" % i, start + i * kind.size(), kind)
        # 0: never used, 1: removed (src/runtime/core/tables.cpp).
        if slot.field("hash").number() > 1:
            count -= 1
            yield slot


def className(info):
    """A class's own name, `Socket` of `net.tcp.Socket`. Without `-g` for it, what the runtime calls it, or its symbol
    when the runtime doesn't know (`@[reflect: none]`)."""
    kind = info.classType()
    if kind is not None:
        name, bracket, arguments = kind.name().partition("<")
        return name.split(".")[-1] + bracket + arguments
    name = info.field("name")
    if name.number() != 0:
        text = name.target()
        return text.field("bytes").bytesAt(0, min(text.field("byteCount").number(), 500)).decode("utf-8", "replace")
    symbol = info.symbol()
    return symbol.split(".")[-1] if symbol.startswith("class.") else "(no name)"


def withoutTypes(name):
    """`[] in main` from C++'s `::[] in main(int64)`, as both debuggers have it on Linux."""
    return (name[2:] if name.startswith("::") else name).split("(")[0]


def enumText(name, members, number):
    """`spades`, and a set of an enum's members `clubs | hearts (0x5)`. `members`: names and values."""
    members = [(member.split("::")[-1], value) for member, value in members]
    if not name.startswith("set<"):
        return next((member for member, value in members if value == number), str(number))
    names = [member for member, value in members if number & value]
    return (" | ".join(names) + " " if names else "") + "(%#x)" % number


def asItself(v):
    """The object `v` as the class it is, which can be below the variable's. As it is if there's no `-g` for that class."""
    kind = v.field("isa").target().classType()
    return v.at(v.name, v.address(), kind) if kind is not None else v


def payloadOf(v):
    """What the case in use carries, or None."""
    return v.field("payload").fieldOrNone(v.field("tag").plain().split("::")[-1])


def show(v, depth=0):
    """A value in one line."""
    try:
        return SHOWN[v.kind](v, depth) if v.kind in SHOWN and depth < 6 else v.plain()
    except Unreadable:
        return "<not readable>"


def showRecord(v, depth):
    isUnnamed = v.typeName().startswith("tuple<")
    parts = []
    for name, field in v.fields():
        if len(parts) == SUMMARY_FIELDS:
            parts.append("...")
            break
        parts.append(("" if isUnnamed and re.match(r"_\d+$", name) else name + " = ") + show(field, depth + 1))
    return "(" + ", ".join(parts) + ")"


def showBytes(v, depth):
    items = v.items(BYTES_LIMIT + 1)
    return "(" + ", ".join(show(item) for item in items[:BYTES_LIMIT]) + (", ..." if len(items) > BYTES_LIMIT else "") + ")"


def showPayloadEnum(v, depth):
    payload = payloadOf(v)
    return v.field("tag").plain().split("::")[-1] + (": " + show(payload, depth + 1) if payload is not None else "")


def showPointer(v, depth):
    return "nil" if v.number() == 0 else className(v.target().field("isa").target())


SHOWN = {
    "string": lambda v, depth: quoted(v),
    "bytes": showBytes,
    "array": lambda v, depth: "{count = %d}" % countOf(v),
    "slice": lambda v, depth: "{count = %d}" % countOf(v),
    "table": lambda v, depth: "{count = %d}" % countOf(v),
    "set": lambda v, depth: "{count = %d}" % countOf(v),
    "optional": lambda v, depth: show(v.field("value"), depth + 1) if v.field("hasValue").number() else "nil",
    "tableEntry": lambda v, depth: show(v.field("key"), depth + 1) + " = " + show(v.field("value"), depth + 1),
    "setEntry": lambda v, depth: show(v.field("key"), depth + 1),
    "block": lambda v, depth: v.field("code").functionName(),
    "record": showRecord,
    "payloadEnum": showPayloadEnum,
    "class": lambda v, depth: className(v),
    "object": lambda v, depth: className(v.field("isa").target()),
    "objectPointer": showPointer,
}


# ---- gdb ----


class GdbType:
    def __init__(self, native):
        self.native = native

    def size(self):
        return self.native.sizeof

    def name(self):
        return self.native.name or ""


def gdbKind(native):
    kind = native.strip_typedefs()
    if kind.code == gdb.TYPE_CODE_PTR:
        target = kind.target().strip_typedefs()
        if target.code != gdb.TYPE_CODE_STRUCT:
            return None
        inner = gdbKind(target)
        return "objectPointer" if inner == "object" else None
    if kind.code == gdb.TYPE_CODE_ENUM:
        return "enum" if kind.name and "::" not in kind.name else None
    if kind.code == gdb.TYPE_CODE_ARRAY:
        return "bytes" if gdbKind(kind.target()) == "byte" else None
    if kind.code != gdb.TYPE_CODE_STRUCT or kind.name is None:
        # An int8 is a number, not a character. Through any type of bob's that is one.
        while native.code == gdb.TYPE_CODE_TYPEDEF:
            if native.name in ("int8", "uint8"):
                return "byte"
            native = native.target()
        return None
    fields = kind.fields()
    first = fields[0].type.name if fields and fields[0].is_base_class else None
    return structKind(kind.name, first, [field.name for field in fields])


class GdbValue:
    def __init__(self, native, name=""):
        self.native = native
        self.name = name
        self.kind = gdbKind(native.type)

    def typeName(self):
        return self.native.type.strip_typedefs().name or ""

    def field(self, name):
        return GdbValue(self.native[name], name)

    def fieldOrNone(self, name):
        return self.field(name) if any(field.name == name for field in self.native.type.strip_typedefs().fields()) else None

    def fields(self):
        return [(field.name, self.field(field.name)) for field in self.native.type.strip_typedefs().fields() if not field.is_base_class]

    def items(self, limit):
        low, high = self.native.type.strip_typedefs().range()
        return [GdbValue(self.native[i]) for i in range(low, min(high + 1, low + limit))]

    def number(self):
        try:
            return int(self.native)
        except gdb.error as error:
            raise Unreadable(str(error))

    def address(self):
        return int(self.native.address)

    def target(self):
        return GdbValue(self.native.dereference())

    def targetType(self):
        return GdbType(self.native.type.strip_typedefs().target())

    elementType = targetType

    def at(self, name, address, kind):
        return GdbValue(gdb.Value(address).cast(kind.native.pointer()).dereference(), name)

    def bytesAt(self, offset, count):
        try:
            return bytes(gdb.selected_inferior().read_memory(self.address() + offset, count)) if count > 0 else b""
        except gdb.error as error:
            raise Unreadable(str(error))

    def symbol(self):
        # `class.app.Shape in section .data`. As it is: some of these look like another language's mangled names to gdb.
        text = gdb.execute("with print demangle off -- info symbol %d" % self.address(), to_string=True)
        return text.split(" in section")[0] if " in section" in text else ""

    def classType(self):
        """The type of the class with this data: the argument of `classOf<Shape>`, the type of the variable that has the
        class's symbol for its name."""
        symbol = self.symbol()
        found = gdb.lookup_global_symbol(symbol) or gdb.lookup_static_symbol(symbol) if symbol.startswith("class.") else None
        try:
            return GdbType(found.type.template_argument(0)) if found is not None else None
        except (gdb.error, RuntimeError):
            return None

    def functionName(self):
        address = self.number()
        block = gdb.block_for_pc(address)
        while block is not None and block.function is None:
            block = block.superblock
        return withoutTypes(block.function.print_name) if block is not None else hex(address)

    def plain(self):
        try:
            kind = self.native.type.strip_typedefs()
            if self.kind == "byte":
                return str(int(self.native))
            if kind.code == gdb.TYPE_CODE_ENUM:
                return enumText(kind.name, [(field.name, field.enumval) for field in kind.fields()], int(self.native))
            return self.native.format_string(raw=True)
        except gdb.error as error:
            raise Unreadable(str(error))


class GdbPrinter:
    """One value for gdb: its line, and for a container or an object what's inside."""

    def __init__(self, value):
        self.value = value

    def to_string(self):
        v = self.value
        if v.kind in ("byte", "enum"):
            return v.plain()
        if v.kind == "objectPointer" and v.number() != 0:
            return "%s @ %#x" % (show(v), v.number())
        return show(v)


class GdbStringPrinter(GdbPrinter):
    def to_string(self):
        try:
            return stringBytes(self.value)[0].decode("utf-8", "replace")
        except Unreadable:
            return "<not readable>"

    def display_hint(self):
        return "string"


class GdbListPrinter(GdbPrinter):
    def children(self):
        v = self.value
        try:
            if v.kind == "set":
                for i, slot in enumerate(entries(v)):
                    yield "[%d]" % i, slot.field("key").native
                return
            start, kind, count = elements(v)
            for i in range(count):
                yield "[%d]" % i, v.at("", start + i * kind.size(), kind).native
        except Unreadable:
            return

    def display_hint(self):
        return "array"


class GdbBytesPrinter:
    def __init__(self, value):
        self.native = value.native

    def children(self):
        low, high = self.native.type.strip_typedefs().range()
        return (("[%d]" % i, self.native[i]) for i in range(low, high + 1))

    def display_hint(self):
        return "array"


class GdbTablePrinter(GdbPrinter):
    def children(self):
        try:
            for i, slot in enumerate(entries(self.value)):
                yield "k%d" % i, slot.field("key").native
                yield "v%d" % i, slot.field("value").native
        except Unreadable:
            return

    def display_hint(self):
        return "map"


class GdbObjectPrinter(GdbPrinter):
    def children(self):
        try:
            v = asItself(self.value)
            for name, field in v.fields():
                yield name, field.native
            yield "[refs]", v.field("refs").native
        except Unreadable:
            return


GDB_PRINTERS = {"string": GdbStringPrinter, "array": GdbListPrinter, "slice": GdbListPrinter, "set": GdbListPrinter,
                "table": GdbTablePrinter, "bytes": GdbBytesPrinter, "object": GdbObjectPrinter}


def gdbPrinter(native):
    try:
        value = GdbValue(native)
        # gdb's own way to show a record will do: `{w = 3, h = 4}`, with these printers for its fields.
        if value.kind in (None, "record"):
            return None
        return GDB_PRINTERS.get(value.kind, GdbPrinter)(value)
    except gdb.error:
        return None


gdbPrinter.name = "bob"
gdbPrinter.enabled = True


def addToGdb():
    # Newest first, and once, however many bob programs a session opens.
    gdb.pretty_printers[:] = [gdbPrinter] + [printer for printer in gdb.pretty_printers if getattr(printer, "name", "") != "bob"]


# ---- lldb ----


class LldbType:
    def __init__(self, native):
        self.native = native

    def size(self):
        return self.native.GetByteSize()

    def name(self):
        return self.native.GetName() or ""


def isLldbByte(native):
    return native.GetCanonicalType().GetBasicType() in (lldb.eBasicTypeSignedChar, lldb.eBasicTypeUnsignedChar)


def lldbKind(native):
    kind = native.GetCanonicalType()
    if kind.IsPointerType():
        return "objectPointer" if lldbKind(kind.GetPointeeType()) == "object" else None
    if kind.IsArrayType():
        return "bytes" if isLldbByte(kind.GetArrayElementType()) else None
    name = kind.GetName() or ""
    if kind.GetTypeClass() == lldb.eTypeClassEnumeration:
        return "enum" if "::" not in name else None
    if kind.GetTypeClass() not in (lldb.eTypeClassStruct, lldb.eTypeClassClass):
        return None
    first = kind.GetDirectBaseClassAtIndex(0).GetName() if kind.GetNumberOfDirectBaseClasses() > 0 else None
    fields = [kind.GetFieldAtIndex(i).GetName() for i in range(min(kind.GetNumberOfFields(), 8))]
    return structKind(name, first, fields)


# The classes whose data is in the program and its libraries, by its address, which is what an object's `isa` holds.
lldbClasses = {}


def lldbClassesOf(target):
    key = (target.GetProcess().GetUniqueID(), target.GetNumModules())
    if key not in lldbClasses:
        found = {}
        for one in target.FindGlobalVariables(r"^class\.", 1 << 20, lldb.eMatchTypeRegex):
            kind = one.GetType()
            if (kind.GetName() or "").startswith("classOf<"):
                found[one.GetLoadAddress()] = kind.GetTemplateArgumentType(0)
        lldbClasses.clear()
        lldbClasses[key] = found
    return lldbClasses[key]


class LldbValue:
    def __init__(self, native, name=""):
        self.native = native.GetNonSyntheticValue()
        self.name = name
        self.kind = lldbKind(native.GetType())

    def typeName(self):
        return self.native.GetType().GetCanonicalType().GetName() or ""

    def field(self, name):
        found = self.native.GetChildMemberWithName(name)
        if not found.IsValid():
            raise Unreadable(name)
        return LldbValue(found, name)

    def fieldOrNone(self, name):
        found = self.native.GetChildMemberWithName(name)
        return LldbValue(found, name) if found.IsValid() else None

    def fields(self):
        kind = self.native.GetType().GetCanonicalType()
        return [(kind.GetFieldAtIndex(i).GetName(), self.field(kind.GetFieldAtIndex(i).GetName())) for i in range(kind.GetNumberOfFields())]

    def items(self, limit):
        return [LldbValue(self.native.GetChildAtIndex(i)) for i in range(min(self.native.GetNumChildren(), limit))]

    def number(self):
        error = lldb.SBError()
        kind = self.native.GetType().GetCanonicalType()
        isSigned = kind.GetBasicType() in (lldb.eBasicTypeSignedChar, lldb.eBasicTypeShort, lldb.eBasicTypeInt, lldb.eBasicTypeLong,
                                           lldb.eBasicTypeLongLong)
        number = self.native.GetValueAsSigned(error, 0) if isSigned else self.native.GetValueAsUnsigned(error, 0)
        if error.Fail():
            raise Unreadable(str(error))
        return number

    def address(self):
        return self.native.GetLoadAddress()

    def target(self):
        return self.at("", self.native.GetValueAsUnsigned(), self.targetType())

    def ownType(self):
        # The canonical one has no bob names left inside: `unsigned char *`.
        kind = self.native.GetType()
        return kind.GetCanonicalType() if kind.IsTypedefType() else kind

    def targetType(self):
        return LldbType(self.ownType().GetPointeeType())

    def elementType(self):
        return LldbType(self.ownType().GetArrayElementType())

    def at(self, name, address, kind):
        return LldbValue(self.native.CreateValueFromAddress(name, address, kind.native), name)

    def named(self, name):
        """This value under another name."""
        return self.at(name, self.address(), LldbType(self.native.GetType()))

    def bytesAt(self, offset, count):
        if count <= 0:
            return b""
        error = lldb.SBError()
        data = self.native.GetProcess().ReadMemory(self.address() + offset, count, error)
        if error.Fail():
            raise Unreadable(str(error))
        return data

    def symbol(self):
        found = lldb.SBAddress(self.address(), self.native.GetTarget())
        return found.GetSymbol().GetName() or ""

    def classType(self):
        """The type of the class with this data: the argument of `classOf<Shape>`."""
        found = lldbClassesOf(self.native.GetTarget()).get(self.address())
        return LldbType(found) if found is not None and found.IsValid() else None

    def functionName(self):
        address = self.number()
        found = lldb.SBAddress(address, self.native.GetTarget())
        return withoutTypes(found.GetFunction().GetName() or found.GetSymbol().GetName() or hex(address))

    def plain(self):
        kind = self.native.GetType().GetCanonicalType()
        if isLldbByte(kind):
            return str(self.number())
        if self.kind == "enum":
            members = kind.GetEnumMembers()
            members = [members.GetTypeEnumMemberAtIndex(i) for i in range(members.GetSize())]
            return enumText(kind.GetName(), [(member.GetName(), member.GetValueAsUnsigned()) for member in members], self.number())
        text = self.native.GetValue() or self.native.GetSummary()
        if text is None:
            raise Unreadable(self.name)
        # `U+0x00000062 U'b'`
        return self.native.GetSummary() or text if kind.GetBasicType() == lldb.eBasicTypeChar32 else text


def lldbSummary(native, _):
    return show(LldbValue(native))


# Shown with what's inside on lines of its own: these, and an object, also by a variable's pointer to it.
CONTAINERS = ("array", "slice", "table", "set")
OBJECTS = ("object", "objectPointer")


def isLldbObject(native, _):
    return lldbKind(native) in OBJECTS


def isLldbContainer(native, _):
    return lldbKind(native) in CONTAINERS


def isLldbPayloadEnum(native, _):
    return lldbKind(native) == "payloadEnum"


def isLldbLine(native, _):
    kind = lldbKind(native)
    return kind not in (None, "enum", "payloadEnum") and kind not in CONTAINERS and kind not in OBJECTS


def isLldbEnumSet(native, _):
    return lldbKind(native) == "enum" and native.GetCanonicalType().GetName().startswith("set<")


class LldbChildren:
    """What's inside a container, an object or an enum with a payload, for lldb. It makes one for every value it hands out,
    also those asked for here, so nothing is read until it's needed."""

    def __init__(self, native, _):
        self.native = native
        self.isRead = False

    def update(self):
        self.isRead = False
        return False

    def read(self):
        if self.isRead:
            return
        self.isRead = True
        self.count, self.child, self.names = 0, None, []
        try:
            v = LldbValue(self.native)
            if v.kind == "objectPointer":
                if v.number() == 0:
                    return
                v = v.target()
            if v.kind == "object":
                v = asItself(v)
                self.fixed(v.fields() + [("[refs]", v.field("refs"))])
            elif v.kind == "payloadEnum":
                payload = payloadOf(v)
                self.fixed([(payload.name, payload)] if payload is not None else [])
            elif v.kind in ("table", "set"):
                self.slots, self.rest = [], entries(v)
                self.child = lambda i: self.entry(v, i)
                self.count = min(countOf(v), SLOT_LIMIT) if self.child(0) is not None else 0
            else:
                start, kind, self.count = elements(v)
                self.child = lambda i: v.at("[%d]" % i, start + i * kind.size(), kind)
        except Unreadable:
            self.count = 0

    def fixed(self, made):
        self.names = [name for name, _ in made]
        self.count = len(made)
        self.child = lambda i: made[i][1].named(made[i][0])

    def entry(self, v, index):
        """A table's slots are looked through only as far as they're asked for. A set's hold its values."""
        while len(self.slots) <= index:
            slot = next(self.rest, None)
            if slot is None:
                return None
            self.slots.append(slot.field("key") if v.kind == "set" else slot)
        return self.slots[index].named("[%d]" % index)

    def num_children(self):
        self.read()
        return self.count

    def has_children(self):
        return lldbKind(self.native.GetType()) != "payloadEnum" or self.num_children() > 0

    def get_child_index(self, name):
        self.read()
        if name in self.names:
            return self.names.index(name)
        return int(name[1:-1]) if re.match(r"\[\d+\]$", name) else -1

    def get_child_at_index(self, index):
        self.read()
        try:
            found = self.child(index) if 0 <= index < self.count else None
        except Unreadable:
            found = None
        return found.native if found is not None else None


def __lldb_init_module(debugger, _):
    # Once, however many programs and libraries bring a copy.
    if debugger.GetCategory("bob").IsValid():
        debugger.DeleteCategory("bob")
    category = debugger.CreateCategory("bob")
    opened = lldb.eTypeOptionCascade
    alone = opened | lldb.eTypeOptionSkipPointers
    line = alone | lldb.eTypeOptionHideChildren

    def add(recognizer, options, children=None):
        which = lldb.SBTypeNameSpecifier(__name__ + "." + recognizer.__name__, lldb.eFormatterMatchCallback)
        category.AddTypeSummary(which, lldb.SBTypeSummary.CreateWithFunctionName(__name__ + "." + lldbSummary.__name__, options))
        if children is not None:
            category.AddTypeSynthetic(which, lldb.SBTypeSynthetic.CreateWithClassName(__name__ + "." + children.__name__,
                                                                                      options & ~lldb.eTypeOptionHideChildren))

    for name, form in (("int8", lldb.eFormatDecimal), ("uint8", lldb.eFormatUnsigned)):
        category.AddTypeFormat(lldb.SBTypeNameSpecifier(name), lldb.SBTypeFormat(form, lldb.eTypeOptionCascade))
    add(isLldbObject, opened, LldbChildren)
    add(isLldbContainer, alone, LldbChildren)
    add(isLldbPayloadEnum, line, LldbChildren)
    add(isLldbLine, line)
    add(isLldbEnumSet, line | lldb.eTypeOptionHideValue)
    category.SetEnabled(True)


# Either can be installed for the Python of the other: the one that's running is there already.
if "gdb" in sys.modules:
    import gdb

    addToGdb()
elif "lldb" in sys.modules:
    import lldb
