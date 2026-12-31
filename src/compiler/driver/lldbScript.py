"""Shows bob's types in lldb (docs/debugging.md, "With lldb"). `bobc -g` puts a copy in the program's .dSYM, as Natvis is in a
Windows program's PDB. The types are those that src/compiler/codegen/codegenDebugTypes.cpp describes."""

import lldb

summaryFields = 6       # more in one line help nobody
longestText = 1024      # bytes
mostSlots = 1 << 24     # a variable that isn't set yet can hold any count


def raw(value):
    return value.GetNonSyntheticValue()


def field(value, name):
    return raw(raw(value).GetChildMemberWithName(name))


def number(value, name):
    return field(value, name).GetValueAsUnsigned(0)


def isObject(kind):
    """The struct of a class or protocol, which starts with the header, or the header."""
    return kind.GetTypeClass() == lldb.eTypeClassStruct and (
        kind.GetName() == "objectHeader" or kind.GetNumberOfDirectBaseClasses() == 1 and kind.GetDirectBaseClassAtIndex(0).GetName() == "objectHeader")


def shown(value):
    """A value in one line, inside another's."""
    kind = value.GetType().GetCanonicalType()
    if kind.GetName() in ("signed char", "unsigned char"):
        return str(value.GetValueAsSigned() if kind.GetName() == "signed char" else value.GetValueAsUnsigned())
    return value.GetSummary() or value.GetValue() or "?"


def quoted(data):
    return '"' + data.decode("utf8", "replace").replace("\n", "\\n").replace("\r", "\\r").replace("\0", "\\0") + '"'


def textOf(process, address, count):
    if count == 0:
        return '""'
    error = lldb.SBError()
    data = process.ReadMemory(address, min(count, longestText), error)
    if not error.Success() or data is None:
        return "?"
    return quoted(data) + ("..." if count > longestText else "")


# string: inside the value, or in a buffer when its last byte is below 128 (BobStr, src/runtime/include/bobRuntime.h).
def stringSummary(value, _):
    count = number(value, "info")
    if count >> 63:
        data = number(value, "buffer").to_bytes(8, "little") + count.to_bytes(8, "little")
        return quoted(data[:min(data[15] & 127, 15)])
    if count == 0:
        return '""'
    return textOf(value.GetProcess(), number(value, "buffer") + bufferOffset(value), count)


def bufferOffset(value):
    kind = field(value, "buffer").GetType().GetPointeeType()
    for i in range(kind.GetNumberOfFields()):
        if kind.GetFieldAtIndex(i).GetName() == "bytes":
            return kind.GetFieldAtIndex(i).GetOffsetInBytes()
    return 0


def recordSummary(value, _):
    value = raw(value)
    isUnnamed = value.GetTypeName().startswith("tuple<")
    parts = []
    for i in range(value.GetNumChildren()):
        if i == summaryFields:
            parts.append("...")
            break
        child = value.GetChildAtIndex(i)
        name = child.GetName() or ""
        parts.append(shown(child) if isUnnamed and name[1:].isdigit() else name + " = " + shown(child))
    return "(" + ", ".join(parts) + ")"


# Which lldb takes for text.
def bytesSummary(value, _):
    return "(" + ", ".join(shown(child) for child in list(raw(value))[:32]) + (", ..." if value.GetNumChildren() > 32 else "") + ")"


def optionalSummary(value, _):
    return shown(raw(value).GetChildMemberWithName("value")) if number(value, "hasValue") else "nil"


def payloadSummary(value, _):
    tag = raw(value).GetChildMemberWithName("tag").GetValue() or "?"
    payload = field(value, "payload").GetChildMemberWithName(tag)
    return tag + (": " + shown(payload) if payload.IsValid() else "")


def blockSummary(value, _):
    code = number(value, "code")
    name = value.GetTarget().ResolveLoadAddress(code).GetFunction().GetName()
    return name or hex(code)


def countSummary(value, _):
    return "{count = %d}" % (number(value, "count") if value.GetTypeName().startswith("slice<") else number(field(value, "storage"), "count"))


def entrySummary(value, _):
    value = raw(value)
    key = value.GetChildMemberWithName("key")
    return shown(key) + " = " + shown(value.GetChildMemberWithName("value"))


# The classes whose data is in the program, by its address, which is what an object's `isa` holds. `class<Shape>` is its type.
classes = {}


def classAt(value, address):
    target = value.GetTarget()
    key = (target.GetProcess().GetUniqueID(), target.GetNumModules())
    if key not in classes:
        found = {}
        for one in target.FindGlobalVariables("^class_", 1 << 20, lldb.eMatchTypeRegex):
            kind = one.GetType()
            if (kind.GetName() or "").startswith("class<"):
                found[one.GetLoadAddress()] = kind
        classes.clear()
        classes[key] = found
    return classes[key].get(address)


def objectParts(value):
    """The address of an object, given it or a reference to it, and the struct of its own class."""
    value = raw(value)
    kind = value.GetType().GetCanonicalType()
    if kind.IsPointerType():
        address = value.GetValueAsUnsigned(0)
        kind = kind.GetPointeeType()
    else:
        address = value.GetLoadAddress()
    if address in (0, lldb.LLDB_INVALID_ADDRESS):
        return 0, kind, None
    error = lldb.SBError()
    own = classAt(value, value.GetProcess().ReadPointerFromMemory(address, error))
    if own is None:
        return address, kind, None
    return address, own.GetTemplateArgumentType(0), own.GetName()[len("class<"):-1].strip()


def objectSummary(value, _):
    address, kind, name = objectParts(value)
    if address == 0:
        return "nil"
    if name is None:
        # Another library's: its class says what it's called, unless that was left out.
        header = value.GetTarget().FindFirstType("objectHeader")
        info = field(raw(value).CreateValueFromAddress("header", address, header), "isa").Dereference()
        text = field(info, "name")
        if text.GetValueAsUnsigned(0) == 0:
            return "(no name)"
        start = text.GetChildMemberWithName("bytes").GetLoadAddress()
        return textOf(value.GetProcess(), start, number(text, "byteCount")).strip('"')
    # The class's own name: `Socket` of `net.tcp.Socket`.
    return name[:name.find("<")].split(".")[-1] + name[name.find("<"):] if "<" in name else name.split(".")[-1]


class ObjectChildren:
    """The fields of the class the object has, whatever the variable's type."""

    def __init__(self, value, _):
        self.value = value
        self.children = []

    def update(self):
        self.children = []
        address, kind, _ = objectParts(self.value)
        if address == 0:
            return False
        whole = raw(self.value).CreateValueFromAddress("object", address, kind)
        whole = raw(whole)
        header = whole
        for i in range(whole.GetNumChildren()):
            child = whole.GetChildAtIndex(i)
            if child.GetName() == "objectHeader":
                header = child
            else:
                self.children.append(child)
        refs = raw(header).GetChildMemberWithName("refs")
        if refs.IsValid():
            self.children.append(refs.CreateValueFromAddress("[refs]", refs.GetLoadAddress(), refs.GetType()))
        return False

    def num_children(self):
        return len(self.children)

    def get_child_at_index(self, index):
        return self.children[index] if 0 <= index < len(self.children) else None

    def get_child_index(self, name):
        return next((i for i, child in enumerate(self.children) if child.GetName() == name), -1)

    def has_children(self):
        return True


class ListChildren:
    """The elements of an array or a slice."""

    def __init__(self, value, _):
        self.value = value
        self.count = 0

    def update(self):
        self.count = 0
        if self.value.GetTypeName().startswith("slice<"):
            data = field(self.value, "data")
            self.count = number(self.value, "count")
            self.start = data.GetValueAsUnsigned(0)
            self.kind = data.GetType().GetPointeeType()
        else:
            storage = field(self.value, "storage")
            if storage.GetValueAsUnsigned(0) == 0:
                return False
            elements = storage.GetChildMemberWithName("elements")
            self.count = number(storage, "count")
            self.start = elements.GetLoadAddress()
            self.kind = elements.GetType().GetArrayElementType()
        return False

    def num_children(self):
        return self.count

    def get_child_at_index(self, index):
        if not 0 <= index < self.count:
            return None
        return raw(self.value).CreateValueFromAddress("[%d]" % index, self.start + index * self.kind.GetByteSize(), self.kind)

    def get_child_index(self, name):
        return int(name[1:-1]) if name[1:-1].isdigit() else -1

    def has_children(self):
        return True


class TableChildren:
    """The entries of a dictionary or hashtable, or the values of a set. A slot's hash is 0 when it was never used and 1
    when its entry was removed (src/runtime/core/tables.cpp)."""

    def __init__(self, value, _):
        self.value = value
        self.count = 0
        self.slots = []

    def update(self):
        self.count = 0
        self.slots = []
        self.next = 0
        storage = field(self.value, "storage")
        if storage.GetValueAsUnsigned(0) == 0:
            return False
        items = field(storage, "entries").GetChildMemberWithName("items")
        self.kind = items.GetType().GetArrayElementType()
        self.start = items.GetLoadAddress()
        self.capacity = min(number(storage, "capacity"), mostSlots)
        self.count = min(number(storage, "count"), self.capacity)
        return False

    def num_children(self):
        return self.count

    def get_child_at_index(self, index):
        process = self.value.GetProcess()
        while len(self.slots) <= index and self.next < self.capacity:
            at = self.start + self.next * self.kind.GetByteSize()
            self.next += 1
            error = lldb.SBError()
            word = process.ReadUnsignedFromMemory(at, 8, error)
            if not error.Success():
                break
            if word > 1:
                self.slots.append(at)
        if not 0 <= index < len(self.slots):
            return None
        entry = raw(self.value).CreateValueFromAddress("[%d]" % index, self.slots[index], self.kind)
        if self.kind.GetName().startswith("tableEntry<"):
            return entry
        key = raw(entry).GetChildMemberWithName("key")
        return key.CreateValueFromAddress("[%d]" % index, key.GetLoadAddress(), key.GetType())

    def get_child_index(self, name):
        return int(name[1:-1]) if name[1:-1].isdigit() else -1

    def has_children(self):
        return True


class PayloadChildren:
    """What the case in use carries."""

    def __init__(self, value, _):
        self.value = value
        self.child = None

    def update(self):
        tag = raw(self.value).GetChildMemberWithName("tag").GetValue() or ""
        child = field(self.value, "payload").GetChildMemberWithName(tag)
        self.child = child if child.IsValid() else None
        return False

    def num_children(self):
        return 0 if self.child is None else 1

    def get_child_at_index(self, index):
        return self.child if index == 0 else None

    def get_child_index(self, name):
        return 0 if self.child is not None and self.child.GetName() == name else -1

    def has_children(self):
        return self.child is not None


def isBobObject(kind, _):
    kind = kind.GetCanonicalType()
    return isObject(kind.GetPointeeType() if kind.IsPointerType() else kind)


def isPayloadEnum(kind, _):
    kind = kind.GetCanonicalType()
    return (kind.GetTypeClass() == lldb.eTypeClassStruct and kind.GetNumberOfFields() == 2 and kind.GetFieldAtIndex(0).GetName() == "tag" and
            kind.GetFieldAtIndex(1).GetType().GetName() == (kind.GetName() or "") + ".payload")


def isTable(kind, _):
    # Not a set of an enum's members, which is an enum of flags.
    kind = kind.GetCanonicalType()
    return kind.GetTypeClass() == lldb.eTypeClassStruct and (kind.GetName() or "").startswith(("dictionary<", "hashtable<", "set<"))


def isRecord(kind, _):
    # Others' C++ types are in namespaces, or fine as they are: this only puts them on one line.
    kind = kind.GetCanonicalType()
    name = kind.GetName() or ""
    return (kind.GetTypeClass() == lldb.eTypeClassStruct and "::" not in name and name not in ("classInfo", "stringBuffer") and
            not name.startswith("class<") and not isObject(kind) and not isPayloadEnum(kind, _) and not isTable(kind, _))


def __lldb_init_module(debugger, _):
    category = debugger.GetCategory("bob")
    if category.IsValid():
        debugger.DeleteCategory("bob")
    category = debugger.CreateCategory("bob")
    open = lldb.eTypeOptionCascade
    closed = open | lldb.eTypeOptionHideChildren
    alone = lldb.eTypeOptionSkipPointers

    def byName(pattern):
        return lldb.SBTypeNameSpecifier(pattern, True)

    def byTest(function):
        return lldb.SBTypeNameSpecifier(__name__ + "." + function.__name__, lldb.eFormatterMatchCallback)

    def show(which, summary, options, children=None):
        category.AddTypeSummary(which, lldb.SBTypeSummary.CreateWithFunctionName(__name__ + "." + summary.__name__, options))
        if children is not None:
            category.AddTypeSynthetic(which, lldb.SBTypeSynthetic.CreateWithClassName(__name__ + "." + children.__name__, options & ~lldb.eTypeOptionHideChildren))

    for pattern, form in (("^int8$", lldb.eFormatDecimal), ("^uint8$", lldb.eFormatUnsigned)):
        category.AddTypeFormat(byName(pattern), lldb.SBTypeFormat(form, lldb.eTypeOptionCascade))
    show(byTest(isRecord), recordSummary, closed | alone)
    show(byTest(isPayloadEnum), payloadSummary, closed | alone, PayloadChildren)
    show(byTest(isBobObject), objectSummary, open, ObjectChildren)
    show(byName("^u?int8 ?\\[[0-9]+\\]$"), bytesSummary, closed | alone)
    show(byName("^string$"), stringSummary, closed | alone)
    show(byName("^optional<.*>$"), optionalSummary, closed | alone)
    show(byName("^block<.*>$"), blockSummary, closed | alone)
    show(byName("^tableEntry<.*>$"), entrySummary, closed | alone)
    show(byName("^(array|slice)<.*>$"), countSummary, open | alone, ListChildren)
    show(byTest(isTable), countSummary, open | alone, TableChildren)
    category.SetEnabled(True)
