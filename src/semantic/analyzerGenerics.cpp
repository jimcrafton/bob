// Generic blocks (docs/bob-proposal-generics.md): parsed, and not built yet.

#include "analyzerInternal.h"

namespace bob::sema::detail {

void Analyzer::declareGeneric(const GenericDecl* decl)
{
    constexpr const char* later = "a later step of generics";
    for (const Node* item : decl->items) {
        if (auto classDecl = nodeCast<ClassDecl>(item)) {
            unbuiltGenerics_.insert(classDecl->name);
        }
    }
    for (const Attribute* attribute : decl->attributes) {
        misplacedAttribute(attribute, "the attribute '@[" + attribute->name + "]' on a generic block");
    }
    // `generic [T: type]`, without the block.
    const SourceRange header{decl->range.begin, decl->params.empty() ? decl->range.end : decl->params.back()->range.end + 1};
    if (!space_.empty()) {
        error(header, "sema.invalidNamespace", "a generic block belongs at unit level or in a module's section, not in a namespace");
        return;
    }
    if (exporting_) {
        unsupported(header, "a generic block in a module's interface", later);
        return;
    }
    bool reported = false;
    for (const Node* node : decl->params) {
        auto param = static_cast<const GenericParam*>(node);
        if (param->valueType != nullptr) {
            unsupported(param, "a value parameter ('" + param->name + "')", later);
            reported = true;
            break;
        }
    }
    for (const Node* item : decl->items) {
        if (auto requirement = nodeCast<RequiresDecl>(item)) {
            unsupported({requirement->range.begin, requirement->paramRange.end}, "a 'requires' block", later);
            reported = true;
        }
        else if (auto extends = nodeCast<ExtendsDecl>(item)) {
            unsupported({extends->range.begin, extends->target->range.end}, "'extends' in a generic block", later);
            reported = true;
        }
    }
    if (!reported) {
        unsupported(header, "a generic block", later);
    }
}

}
