// The `bob` Python module (docs/python.md): read-only views over an analyzed unit.
// Every view holds the Session it came from, so it stays valid for as long as
// Python keeps it. Names are snake_case, as Python expects.

#include "ast/ast.h"
#include "core.h"
#include "explainDispatch.h"
#include "query.h"

#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace py = pybind11;

namespace {

using bob::query::Session;
using SessionPtr = std::shared_ptr<Session>;
namespace sema = bob::sema;

struct Location {
    uint32_t line = 0;
    uint32_t column = 0;
};

Location locate(const SessionPtr& session, uint32_t offset)
{
    bob::LineColumn at = session->position(offset);
    return Location{at.line, at.column};
}

// The file a message is declared in. An imported module's is its interface; bob's core has the path `bob:core/scalar.bob`.
struct Place {
    std::string path;
    uint32_t line = 0;
    uint32_t column = 0;
};

Place placeOf(const SessionPtr& session, const sema::MessageInfo* message)
{
    if (message->decl == nullptr) {
        return Place{};
    }
    const sema::ModuleInfo* module = message->origin.module != nullptr ? message->origin.module
                                     : message->owner != nullptr       ? message->owner->origin.module
                                                                       : nullptr;
    const auto in = [&](const bob::SourceFile& file) {
        const bob::LineColumn at = file.lineColumn(message->decl->selectorRange.begin);
        return Place{file.path(), at.line, at.column};
    };
    if (session->model().isFromCore(message->origin)) {
        return in(sema::containersFile());
    }
    if (module == nullptr) {
        return in(session->file());
    }
    if (session->model().core != nullptr && module == &session->model().core->module) {
        return in(sema::coreFile());
    }
    return in(bob::SourceFile(module->interfacePath, module->text));
}

struct Type {
    SessionPtr session;
    const sema::Type* type = nullptr;

    std::string name() const { return sema::typeName(type); }
    std::string kind() const
    {
        if (sema::isTuple(type)) {
            return "tuple";
        }
        return bob::query::typeKindName(sema::canonical(type)->kind);
    }
};

std::optional<Type> typeOf(const SessionPtr& session, const sema::Type* type)
{
    if (type == nullptr || sema::canonical(type)->kind == sema::TypeKind::voidType) {
        return std::nullopt;
    }
    return Type{session, type};
}

struct Class;

struct Message {
    SessionPtr session;
    const sema::MessageInfo* info = nullptr;
};

struct Parameter {
    std::string name;
    Type type;
};

struct Field {
    SessionPtr session;
    const sema::FieldInfo* info = nullptr;
};

struct Class {
    SessionPtr session;
    const sema::ClassInfo* info = nullptr;
};

struct Send {
    SessionPtr session;
    bob::query::SendSite site;
};

struct Record {
    SessionPtr session;
    const sema::RecordInfo* info = nullptr;
};

struct Enum {
    SessionPtr session;
    const sema::EnumInfo* info = nullptr;
};

struct Block {
    SessionPtr session;
    const sema::BlockInfo* info = nullptr;
};

struct Diagnostic {
    std::string severity;
    std::string code;
    std::string message;
    std::string path;
    uint32_t line = 0;
    uint32_t column = 0;
    // (begin, end, replacement): byte offsets into the source.
    std::vector<std::tuple<uint32_t, uint32_t, std::string>> fixIts;
};

struct Unit {
    SessionPtr session;
};

std::vector<Send> sendsOf(const SessionPtr& session, const std::vector<bob::query::SendSite>& sites)
{
    std::vector<Send> result;
    for (const bob::query::SendSite& site : sites) {
        result.push_back(Send{session, site});
    }
    return result;
}

std::vector<Message> messagesOf(const SessionPtr& session, const std::vector<sema::MessageInfo*>& list, bool instance)
{
    std::vector<Message> result;
    for (const sema::MessageInfo* message : list) {
        if (message->decl != nullptr && message->isInstance == instance) {
            result.push_back(Message{session, message});
        }
    }
    return result;
}

std::optional<Class> classOf(const SessionPtr& session, const sema::ClassInfo* info)
{
    if (info == nullptr) {
        return std::nullopt;
    }
    return Class{session, info};
}

const char* lockOf(const sema::FieldInfo* field)
{
    return field->isAtomic ? "atomic" : field->isMutex ? "mutex" : field->isSpinLock ? "spinLock" : nullptr;
}

const char* ownershipName(sema::Ownership ownership)
{
    return ownership == sema::Ownership::weak ? "weak" : ownership == sema::Ownership::unowned ? "unowned" : "strong";
}

const char* unitKindName(bob::ast::UnitKind kind)
{
    switch (kind) {
    case bob::ast::UnitKind::program:
        return "program";
    case bob::ast::UnitKind::module:
        return "module";
    case bob::ast::UnitKind::library:
        return "lib";
    case bob::ast::UnitKind::fragment:
        return "fragment";
    }
    return "fragment";
}

sema::AnalyzeOptions optionsFrom(std::vector<std::string> modulePaths, bool freestanding, std::string entry)
{
    sema::AnalyzeOptions options;
    options.modulePaths = std::move(modulePaths);
    options.freestanding = freestanding;
    options.entrySymbol = std::move(entry);
    options.assumedTarget = hostSystem;
    return options;
}

std::optional<std::string> executorName(const sema::ExecutorInfo* executor)
{
    return executor != nullptr ? std::optional<std::string>(executor->name) : std::nullopt;
}

}

PYBIND11_MODULE(bob, m)
{
    m.doc() = "Read-only access to bob's semantic model: analyze a unit, then walk its classes, messages, fields, types and send sites.";
    m.attr("__version__") = BOB_PYTHON_VERSION;

    py::class_<Type>(m, "Type", "A bob type")
        .def_property_readonly("name", &Type::name, "How bob spells it: 'int64', 'array of: string', 'Counter?'")
        .def_property_readonly("kind", &Type::kind, "Its kind: 'integer', 'classType', 'optional', 'array', 'tuple', …")
        .def_property_readonly("elements", [](const Type& t) {
            std::vector<std::pair<std::string, Type>> elements;
            if (sema::isTuple(t.type)) {
                const sema::RecordInfo* record = sema::canonical(t.type)->record;
                for (const sema::FieldInfo& field : record->fields) {
                    elements.emplace_back(record->labelled ? field.name : std::string(), Type{t.session, field.type});
                }
            }
            return elements;
        }, "A tuple's elements as (label, type); the label is '' when unnamed. Empty for other types")
        .def_property_readonly("parameters", [](const Type& t) {
            std::vector<std::pair<std::string, Type>> parameters;
            const sema::Type* type = sema::canonical(t.type);
            if (type != nullptr && (sema::isBlock(type) || sema::isCFunction(type))) {
                for (size_t i = 0; i < type->params.size(); ++i) {
                    parameters.emplace_back(i < type->labels.size() ? type->labels[i] : std::string(), Type{t.session, type->params[i]});
                }
            }
            return parameters;
        }, "A block or C function's parameters as (label, type); the label is '' when unlabelled. Empty for other types")
        .def_property_readonly("instance", [](const Type& t) {
            return sema::isClassValue(t.type) ? typeOf(t.session, sema::canonical(t.type)->inner) : std::nullopt;
        }, "For a 'Class of: C', the type C: what the class makes an instance of; None for other types")
        .def_property_readonly("core_messages", [](const Type& t) {
            std::vector<Message> result;
            for (const bool classSide : {false, true}) {
                for (const sema::MessageInfo* message : t.session->model().coreMessagesOf(t.type, classSide)) {
                    result.push_back(Message{t.session, message});
                }
            }
            return result;
        }, "What bob's core declares for a scalar type (int32, real64, bool, char, a distinct type or subrange of one); empty for others")
        .def("__str__", &Type::name)
        .def("__repr__", [](const Type& t) { return "<bob.Type " + t.name() + ">"; })
        .def("__eq__", [](const Type& a, const Type& b) { return sema::canonical(a.type) == sema::canonical(b.type); })
        .def("__hash__", [](const Type& t) { return std::hash<const void*>()(sema::canonical(t.type)); });

    py::class_<Parameter>(m, "Parameter", "A message parameter")
        .def_readonly("name", &Parameter::name)
        .def_readonly("type", &Parameter::type)
        .def("__repr__", [](const Parameter& p) { return "<bob.Parameter " + p.name + ": " + p.type.name() + ">"; });

    py::class_<Diagnostic>(m, "Diagnostic", "An error, warning or note")
        .def_readonly("severity", &Diagnostic::severity, "'error', 'warning' or 'note'")
        .def_readonly("code", &Diagnostic::code, "A stable id, such as 'sema.typeMismatch' (docs/tooling.md)")
        .def_readonly("message", &Diagnostic::message)
        .def_readonly("path", &Diagnostic::path)
        .def_readonly("line", &Diagnostic::line)
        .def_readonly("column", &Diagnostic::column)
        .def_readonly("fix_its", &Diagnostic::fixIts, "Suggested edits: (begin, end, replacement), byte offsets into the source")
        .def("__str__", [](const Diagnostic& d) {
            return d.path + ":" + std::to_string(d.line) + ":" + std::to_string(d.column) + ": " + d.severity + ": " + d.message + " [" + d.code + "]";
        })
        .def("__repr__", [](const Diagnostic& d) { return "<bob.Diagnostic " + d.severity + " " + d.code + ">"; });

    py::class_<Field>(m, "Field", "A field of a class")
        .def_property_readonly("name", [](const Field& f) { return f.info->name; })
        .def_property_readonly("type", [](const Field& f) { return Type{f.session, f.info->type}; })
        .def_property_readonly("owner", [](const Field& f) { return classOf(f.session, f.info->owner); }, "The class that declares it")
        .def_property_readonly("is_public", [](const Field& f) { return f.info->isPublic; })
        .def_property_readonly("is_read_only", [](const Field& f) { return f.info->onlyReadable; }, "In 'readable { }': public, but only its class changes it")
        .def_property_readonly("lock", [](const Field& f) -> std::optional<std::string> {
            const char* lock = lockOf(f.info);
            return lock != nullptr ? std::optional<std::string>(lock) : std::nullopt;
        }, "'atomic', 'mutex', 'spinLock' or None")
        .def_property_readonly("ownership", [](const Field& f) { return ownershipName(f.info->ownership); }, "'strong', 'weak' or 'unowned'")
        .def_property_readonly("line", [](const Field& f) { return f.info->decl != nullptr ? locate(f.session, f.info->decl->nameRange.begin).line : 0; })
        .def_property_readonly("column", [](const Field& f) { return f.info->decl != nullptr ? locate(f.session, f.info->decl->nameRange.begin).column : 0; })
        .def("__repr__", [](const Field& f) { return "<bob.Field " + f.info->name + ": " + sema::typeName(f.info->type) + ">"; });

    py::class_<Send>(m, "Send", "A send site: a message sent somewhere in the unit")
        .def_property_readonly("selector", [](const Send& s) { return s.site.selector; })
        .def_property_readonly("kind", [](const Send& s) { return bob::query::sendKindName(s.site.info->kind); },
                               "How the compiler implements it: 'directMethodCall', 'vtableCall', 'arithmetic', …")
        .def_property_readonly("dispatch", [](const Send& s) { return sema::describeDispatch(*s.site.info, s.session->model()); },
                               "The line bobc --explain-dispatch writes for it (empty for the ones it leaves out)")
        .def_property_readonly("target", [](const Send& s) -> std::optional<Message> {
            if (s.site.info->target == nullptr) {
                return std::nullopt;
            }
            return Message{s.session, s.site.info->target};
        }, "The message it calls, when it calls one")
        .def_property_readonly("core", [](const Send& s) -> std::optional<Message> {
            if (s.site.info->core == nullptr) {
                return std::nullopt;
            }
            return Message{s.session, s.site.info->core};
        }, "What bob's core declares for it, when it's a scalar type's message ('a + b', 'n min: 3'); target is None then")
        .def_property_readonly("result", [](const Send& s) {
            return typeOf(s.session, s.site.info->answers != nullptr ? s.site.info->answers : s.site.info->resultType);
        }, "Its type, or None")
        .def_property_readonly("answers_receiver", [](const Send& s) { return s.site.info->answers != nullptr; },
                               "True when the message has no result and the send's value is used, so it's the receiver")
        .def_property_readonly("operand", [](const Send& s) { return typeOf(s.session, s.site.info->operandType); },
                               "The type its operands are converted to (often the receiver's), or None")
        .def_property_readonly("line", [](const Send& s) { return locate(s.session, s.site.offset).line; })
        .def_property_readonly("column", [](const Send& s) { return locate(s.session, s.site.offset).column; })
        .def("__repr__", [](const Send& s) {
            return "<bob.Send '" + s.site.selector + "' " + bob::query::sendKindName(s.site.info->kind) + " at line " +
                   std::to_string(locate(s.session, s.site.offset).line) + ">";
        });

    py::class_<Message>(m, "Message", "A message (method): of a class, or of the program")
        .def_property_readonly("selector", [](const Message& x) { return x.info->selector; })
        .def_property_readonly("owner", [](const Message& x) { return classOf(x.session, x.info->owner); }, "Its class, or None for the program's")
        .def_property_readonly("is_instance", [](const Message& x) { return x.info->isInstance; }, "False for @[static] (class-side) messages")
        .def_property_readonly("is_private", [](const Message& x) { return x.info->isPrivate; })
        .def_property_readonly("is_open", [](const Message& x) { return x.info->isOpen; },
                               "Subclasses in other modules may override it: @[open], or open because its class is")
        .def_property_readonly("is_abstract", [](const Message& x) { return x.info->isRequired; },
                               "It has no body: a class's abstract message, or one a protocol requires")
        .def_property_readonly("is_mutating", [](const Message& x) { return x.info->isMutating; },
                               "@[mutating]: it changes the variable or field it's sent to")
        .def_property_readonly("is_async", [](const Message& x) { return x.info->isAsync; })
        .def_property_readonly("executor", [](const Message& x) { return executorName(x.info->executor); },
                               "The executor whose thread it runs on, from @[runsOn:] on it or its class, or None")
        .def_property_readonly("is_interrupt", [](const Message& x) { return x.info->isInterrupt; })
        .def_property_readonly("is_deferred", [](const Message& x) { return x.info->isDeferred; })
        .def_property_readonly("is_init", [](const Message& x) { return x.info->isInit; }, "Its class's 'init': runs once when an object is made")
        .def_property_readonly("is_destroy", [](const Message& x) { return x.info->isDestroy; }, "Its class's 'destroy': runs once when the object goes away")
        .def_property_readonly("is_extern", [](const Message& x) { return x.info->externC; }, "A C import or export (@[extern: \"C\"])")
        .def_property_readonly("is_noalloc", [](const Message& x) { return x.info->noalloc; },
                               "Promised never to allocate: @[noalloc] on it, its class or unit, or required (protocol, override, interrupt)")
        .def_property_readonly("may_allocate", [](const Message& x) { return x.info->mayAllocate; },
                               "What the effect analysis found, given blocks that don't allocate")
        .def_property_readonly("allocation_reason", [](const Message& x) { return bob::sema::allocationReasonOf(*x.info); },
                               "Why it may allocate ('a → b what'), or empty")
        .def_property_readonly("runs_blocks", [](const Message& x) {
            std::vector<std::string> names;
            for (size_t i = 0; i < x.info->runsBlockParam.size() && i < x.info->params.size(); ++i) {
                if (x.info->runsBlockParam[i]) {
                    names.push_back(x.info->params[i]->name);
                }
            }
            return names;
        }, "The block parameters it runs during the call (pass-through: it allocates if they do)")
        .def_property_readonly("parameters", [](const Message& x) {
            std::vector<Parameter> result;
            for (const sema::LocalInfo* param : x.info->params) {
                result.push_back(Parameter{param->name, Type{x.session, param->type}});
            }
            return result;
        })
        .def_property_readonly("result", [](const Message& x) { return typeOf(x.session, x.info->returnType); }, "Its result type, or None")
        .def_property_readonly("failure", [](const Message& x) { return typeOf(x.session, x.info->failureType); },
                               "What it fails with (inferred from its 'fail' statements), or None when it can't fail")
        .def_property_readonly("section_errors", [](const Message& x) {
            std::vector<Type> types;
            for (const sema::Type* type : x.info->sectionErrors) {
                types.push_back(Type{x.session, type});
            }
            return types;
        }, "The types that reach its 'error' section, empty when it has none or nothing in the body fails")
        .def_property_readonly("sends", [](const Message& x) { return sendsOf(x.session, x.session->sendsIn(x.info)); }, "The send sites in its body")
        .def_property_readonly("path", [](const Message& x) { return placeOf(x.session, x.info).path; },
                               "The file it's declared in: 'bob:core/scalar.bob' for a scalar type's message (core_source() is its text)")
        .def_property_readonly("line", [](const Message& x) { return placeOf(x.session, x.info).line; })
        .def_property_readonly("column", [](const Message& x) { return placeOf(x.session, x.info).column; })
        .def_property_readonly("extends", [](const Message& x) -> std::optional<Type> {
            return x.info->extension != nullptr ? typeOf(x.session, x.info->extension->type) : std::nullopt;
        }, "The type whose 'extends' declares it, or None")
        .def("__repr__", [](const Message& x) {
            return "<bob.Message " + (x.info->owner != nullptr ? x.info->owner->name + (x.info->isInstance ? " " : " class ")
                                       : x.info->extension != nullptr ? sema::typeName(x.info->extension->type) + (x.info->isInstance ? " " : " class ")
                                                                      : std::string()) +
                   x.info->selector + ">";
        })
        .def("__eq__", [](const Message& a, const Message& b) { return a.info == b.info; })
        .def("__hash__", [](const Message& x) { return std::hash<const void*>()(x.info); });

    py::class_<Class>(m, "Class", "A class or protocol the unit declares")
        .def_property_readonly("name", [](const Class& c) { return c.info->name; })
        .def_property_readonly("namespace", [](const Class& c) { return c.info->origin.space; }, "Its namespace path ('net.http'), '' at unit level")
        .def_property_readonly("is_protocol", [](const Class& c) { return c.info->isProtocol; })
        .def_property_readonly("is_open", [](const Class& c) { return c.info->isOpen; }, "@[open]: other modules may inherit it")
        .def_property_readonly("is_abstract", [](const Class& c) { return c.info->isAbstract(); },
                               "A class with abstract messages it doesn't define: it can't be constructed")
        .def_property_readonly("is_shareable", [](const Class& c) { return c.info->isShareable; }, "@[shareable], written or inherited")
        .def_property_readonly("executor", [](const Class& c) { return executorName(c.info->executor); },
                               "The executor whose thread uses its objects (@[runsOn:], written or inherited), or None")
        .def_property_readonly("is_synchronized", [](const Class& c) { return c.info->isSynchronized; },
                               "Shareable because every field is @[atomic], @[mutex] or @[spinLock]")
        .def_property_readonly("superclass", [](const Class& c) { return classOf(c.session, c.info->superclass); })
        .def_property_readonly("protocols", [](const Class& c) {
            std::vector<Class> result;
            for (const sema::ClassInfo* protocol : c.info->protocols) {
                result.push_back(Class{c.session, protocol});
            }
            return result;
        })
        .def_property_readonly("subclasses", [](const Class& c) {
            std::vector<Class> result;
            for (const sema::ClassInfo* subclass : c.info->subclasses) {
                result.push_back(Class{c.session, subclass});
            }
            return result;
        })
        .def_property_readonly("fields", [](const Class& c) {
            std::vector<Field> result;
            for (const sema::FieldInfo& field : c.info->fields) {
                if (!field.isHidden) {
                    result.push_back(Field{c.session, &field});
                }
            }
            return result;
        }, "Every field, inherited ones first (see Field.owner)")
        .def_property_readonly("init", [](const Class& c) -> std::optional<Message> {
            return c.info->initMessage != nullptr ? std::optional<Message>(Message{c.session, c.info->initMessage}) : std::nullopt;
        }, "Its own 'init', or None (not in messages: nothing sends it)")
        .def_property_readonly("destroy", [](const Class& c) -> std::optional<Message> {
            return c.info->destroyMessage != nullptr ? std::optional<Message>(Message{c.session, c.info->destroyMessage}) : std::nullopt;
        }, "Its own 'destroy', or None (not in messages: nothing sends it)")
        .def_property_readonly("messages", [](const Class& c) { return messagesOf(c.session, c.info->methodList, true); },
                               "Its own instance messages, in order")
        .def_property_readonly("class_messages", [](const Class& c) {
            std::vector<sema::MessageInfo*> list;
            for (const auto& message : c.session->model().messages) {
                if (message->owner == c.info && !message->isInstance) {
                    list.push_back(message.get());
                }
            }
            return messagesOf(c.session, list, false);
        }, "Its own @[static] messages, in order")
        .def("message", [](const Class& c, const std::string& selector) -> std::optional<Message> {
            sema::MessageInfo* found = c.info->lookup(selector);
            if (found == nullptr) {
                found = c.info->lookupClassSide(selector);
            }
            if (found == nullptr) {
                return std::nullopt;
            }
            return Message{c.session, found};
        }, py::arg("selector"), "The message it understands with this selector (inherited too), or None")
        .def_property_readonly("line", [](const Class& c) { return c.info->decl != nullptr ? locate(c.session, c.info->decl->nameRange.begin).line : 0; })
        .def_property_readonly("column", [](const Class& c) { return c.info->decl != nullptr ? locate(c.session, c.info->decl->nameRange.begin).column : 0; })
        .def("__repr__", [](const Class& c) { return "<bob.Class " + c.info->name + ">"; })
        .def("__eq__", [](const Class& a, const Class& b) { return a.info == b.info; })
        .def("__hash__", [](const Class& c) { return std::hash<const void*>()(c.info); });

    py::class_<Record>(m, "Record", "A record the unit declares")
        .def_property_readonly("name", [](const Record& r) { return r.info->name; })
        .def_property_readonly("namespace", [](const Record& r) { return r.info->origin.space; }, "Its namespace path, '' at unit level")
        .def_property_readonly("fields", [](const Record& r) {
            std::vector<Parameter> result;
            for (const sema::FieldInfo& field : r.info->fields) {
                result.push_back(Parameter{field.name, Type{r.session, field.type}});
            }
            return result;
        }, "Its fields as (name, type) pairs, in layout order")
        .def_property_readonly("line", [](const Record& r) { return r.info->decl != nullptr ? locate(r.session, r.info->decl->nameRange.begin).line : 0; })
        .def("__repr__", [](const Record& r) { return "<bob.Record " + r.info->name + ">"; });

    py::class_<Enum>(m, "Enum", "An enum the unit declares")
        .def_property_readonly("name", [](const Enum& e) { return e.info->name; })
        .def_property_readonly("namespace", [](const Enum& e) { return e.info->origin.space; }, "Its namespace path, '' at unit level")
        .def_property_readonly("members", [](const Enum& e) {
            std::vector<std::string> result;
            for (const sema::EnumMemberInfo& member : e.info->members) {
                result.push_back(member.name);
            }
            return result;
        })
        .def_property_readonly("has_payloads", [](const Enum& e) { return e.info->hasPayloads; },
                               "True when a member carries a payload (a tagged union, not an ordinal enum)")
        .def_property_readonly("payloads", [](const Enum& e) {
            std::vector<Parameter> result;
            for (const sema::EnumMemberInfo& member : e.info->members) {
                if (member.payload != nullptr) {
                    result.push_back(Parameter{member.name, Type{e.session, member.payload}});
                }
            }
            return result;
        }, "The members that carry a payload, as (name, type) pairs")
        .def_property_readonly("line", [](const Enum& e) { return e.info->decl != nullptr ? locate(e.session, e.info->decl->nameRange.begin).line : 0; })
        .def("__repr__", [](const Enum& e) { return "<bob.Enum " + e.info->name + ">"; });

    py::class_<Block>(m, "Block", "A block literal: the same answers as 'b meta …' (design §5.5)")
        .def_property_readonly("type", [](const Block& b) { return typeOf(b.session, b.info->type); }, "Its type; parameters and result are on it")
        .def_property_readonly("representation", [](const Block& b) {
            return std::string(sema::blockRepresentationName(sema::blockRepresentation(b.session->model(), b.info)));
        }, "'inlined', 'function', 'stackFunction', 'heapClosure' or 'cFunction'")
        .def_property_readonly("escapes", [](const Block& b) { return sema::blockEscapes(b.session->model(), b.info); },
                               "True when it outlives the frame that made it")
        .def_property_readonly("escape_reason", [](const Block& b) {
            std::string reason;
            sema::blockEscapes(b.session->model(), b.info, &reason);
            return reason;
        }, "Why it escapes, or ''")
        .def_property_readonly("context", [](const Block& b) {
            std::vector<std::pair<std::string, std::string>> result;
            for (const sema::LocalInfo* captured : b.info->captures) {
                result.emplace_back(sema::capturedName(captured),
                                    sema::captureHoldingName(sema::captureHolding(b.session->model(), b.info, captured)));
            }
            return result;
        }, "What it captures, as (name, held) pairs; held is 'reference', 'box' or 'copy'")
        .def_property_readonly("line", [](const Block& b) { return locate(b.session, b.info->node->range.begin).line; })
        .def_property_readonly("column", [](const Block& b) { return locate(b.session, b.info->node->range.begin).column; })
        .def("__repr__", [](const Block& b) {
            return "<bob.Block " + sema::typeName(b.info->type) + " at line " + std::to_string(locate(b.session, b.info->node->range.begin).line) + ">";
        });

    py::class_<Unit>(m, "Unit", "An analyzed program, module or lib")
        .def_property_readonly("path", [](const Unit& u) { return u.session->file().path(); })
        .def_property_readonly("name", [](const Unit& u) { return u.session->unit() != nullptr ? u.session->unit()->name : std::string(); })
        .def_property_readonly("kind", [](const Unit& u) { return u.session->unit() != nullptr ? unitKindName(u.session->unit()->unitKind) : "fragment"; },
                               "'program', 'module', 'lib' or 'fragment'")
        .def_property_readonly("ok", [](const Unit& u) { return u.session->diagnostics().errorCount() == 0; }, "True when it has no errors")
        .def_property_readonly("diagnostics", [](const Unit& u) {
            std::vector<Diagnostic> result;
            for (const bob::Diagnostic& d : u.session->diagnostics().diagnostics()) {
                Location at = locate(u.session, d.range.begin);
                Diagnostic diagnostic{bob::severityName(d.severity), d.code, d.message, u.session->file().path(), at.line, at.column};
                for (const bob::FixIt& fix : d.fixIts) {
                    diagnostic.fixIts.emplace_back(fix.range.begin, fix.range.end, fix.replacement);
                }
                result.push_back(std::move(diagnostic));
            }
            return result;
        })
        .def_property_readonly("imports", [](const Unit& u) {
            std::vector<std::string> result;
            if (u.session->unit() != nullptr) {
                for (const bob::ast::Import* import : u.session->unit()->imports) {
                    result.push_back(import->name);
                }
            }
            return result;
        }, "The names of the modules it imports")
        .def_property_readonly("classes", [](const Unit& u) {
            std::vector<Class> result;
            for (const sema::ClassInfo* info : u.session->classes()) {
                result.push_back(Class{u.session, info});
            }
            return result;
        }, "Its own classes and protocols, in declaration order")
        .def_property_readonly("records", [](const Unit& u) {
            std::vector<Record> result;
            for (const sema::RecordInfo* info : u.session->records()) {
                result.push_back(Record{u.session, info});
            }
            return result;
        })
        .def_property_readonly("enums", [](const Unit& u) {
            std::vector<Enum> result;
            for (const sema::EnumInfo* info : u.session->enums()) {
                result.push_back(Enum{u.session, info});
            }
            return result;
        })
        .def_property_readonly("messages", [](const Unit& u) {
            std::vector<Message> result;
            for (const sema::MessageInfo* info : u.session->programMessages()) {
                result.push_back(Message{u.session, info});
            }
            return result;
        }, "The program's own messages (msg at unit level)")
        .def_property_readonly("blocks", [](const Unit& u) {
            std::vector<Block> result;
            for (const sema::BlockInfo* info : u.session->blocks()) {
                result.push_back(Block{u.session, info});
            }
            return result;
        }, "Every block literal, in source order")
        .def_property_readonly("sends", [](const Unit& u) { return sendsOf(u.session, u.session->sends()); }, "Every send site, in source order")
        .def("class_named", [](const Unit& u, const std::string& name) -> std::optional<Class> {
            for (const sema::ClassInfo* info : u.session->classes()) {
                if (info->name == name) {
                    return Class{u.session, info};
                }
            }
            return std::nullopt;
        }, py::arg("name"), "One of its classes by name, or None")
        .def("__repr__", [](const Unit& u) {
            return std::string("<bob.Unit ") + (u.session->unit() != nullptr ? u.session->unit()->name : std::string("?")) + ">";
        });

    m.def("analyze", [](const std::string& path, std::vector<std::string> module_paths, bool freestanding, std::string entry) {
        std::string error;
        SessionPtr session = Session::analyzeFile(path, optionsFrom(std::move(module_paths), freestanding, std::move(entry)), error);
        if (session == nullptr) {
            throw py::value_error(error);
        }
        return Unit{session};
    }, py::arg("path"), py::arg("module_paths") = std::vector<std::string>{}, py::arg("freestanding") = false, py::arg("entry") = "",
          "Parse and analyze a .bob file. Imports are looked up next to it, then in module_paths. "
          "freestanding=True is --profile=freestanding (entry: the --entry symbol).");

    m.def("core_source", [](const std::string& path) {
        for (const bob::SourceFile* file : {&sema::coreFile(), &sema::containersFile()}) {
            if (file->path() == path) {
                return std::string(file->text());
            }
        }
        throw py::value_error("bob's core has no file '" + path + "'");
    }, py::arg("path") = "bob:core/scalar.bob",
          "The bob source of a file of the core, which Message.line and Message.column are about when Message.path is 'bob:core/scalar.bob' "
          "(the scalar types' messages) or 'bob:core/containers.bob' (the arrays')");

    m.def("analyze_source", [](std::string text, std::string path, std::vector<std::string> module_paths, bool freestanding, std::string entry) {
        return Unit{Session::analyzeSource(std::move(text), std::move(path), optionsFrom(std::move(module_paths), freestanding, std::move(entry)))};
    }, py::arg("text"), py::arg("path") = "<source>", py::arg("module_paths") = std::vector<std::string>{}, py::arg("freestanding") = false,
          py::arg("entry") = "", "Parse and analyze bob source text.");
}
