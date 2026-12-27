// ast_printer.cpp: implements ASTPrinter, a visitor that prints the AST in a Lisp-like parenthesized format
#include "ast_printer.h"

std::string ASTPrinter::print(Expr& expr) {
    expr.accept(*this);
    return result;
}

std::string ASTPrinter::print(const std::vector<StmtPtr>& statements) {
    std::ostringstream out;
    for (const auto& stmt : statements) {
        if (!stmt) continue; // a failed declaration() can leave a null entry
        stmt->accept(*this);
        out << result << "\n";
    }
    return out.str();
}

void ASTPrinter::visitBinaryExpr(Binary& expr) {
    result = parenthesize(expr.op.lexeme, *expr.left, *expr.right);
}

void ASTPrinter::visitGroupingExpr(Grouping& expr) {
    result = parenthesize("group", *expr.expression);
}

void ASTPrinter::visitLiteralExpr(Literal& expr) {
    std::visit([this](auto&& v) {
        using T = std::decay_t<decltype(v)>;
        std::ostringstream out;
        if constexpr (std::is_same_v<T, std::monostate>) out << "nil";
        else if constexpr (std::is_same_v<T, bool>) out << (v ? "true" : "false");
        else if constexpr (std::is_same_v<T, double>) out << v;
        else out << v; // std::string
        result = out.str();
    }, expr.value);
}

void ASTPrinter::visitUnaryExpr(Unary& expr) {
    result = parenthesize(expr.op.lexeme, *expr.right);
}

void ASTPrinter::visitVariableExpr(Variable& expr) {
    result = expr.name.lexeme;
}

void ASTPrinter::visitAssignExpr(Assign& expr) {
    result = parenthesize("= " + expr.name.lexeme, *expr.value);
}

void ASTPrinter::visitLogicalExpr(Logical& expr) {
    result = parenthesize(expr.op.lexeme, *expr.left, *expr.right);
}

void ASTPrinter::visitConditionalExpr(Conditional& expr) {
    result = parenthesize("?:", *expr.condition, *expr.thenBranch, *expr.elseBranch);
}

void ASTPrinter::visitCallExpr(Call& expr) {
    std::ostringstream out;
    out << "(call " << print(*expr.callee);
    for (size_t i = 0; i < expr.arguments.size(); i++) {
        out << " " << (!expr.isSpread.empty() && expr.isSpread[i] ? "..." : "") << print(*expr.arguments[i]);
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitGetExpr(Get& expr) {
    result = "(get " + print(*expr.object) + " " + expr.name.lexeme + ")";
}

void ASTPrinter::visitSetExpr(Set& expr) {
    result = "(set " + print(*expr.object) + " " + expr.name.lexeme + " " + print(*expr.value) + ")";
}

void ASTPrinter::visitThisExpr(This&) {
    result = "this";
}
void ASTPrinter::visitFunctionExpr(FunctionExpr& expr) {
    std::ostringstream out;
    out << "(fn (";
    for (size_t i = 0; i < expr.declaration->params.size(); i++) {
        if (i > 0) out << " ";
        out << expr.declaration->params[i].lexeme;
    }
    out << "))";
    result = out.str();
}

void ASTPrinter::visitSuperExpr(Super& expr) {
    result = "(super " + expr.method.lexeme + ")";
}

void ASTPrinter::visitArrayLiteralExpr(ArrayLiteral& expr) {
    std::ostringstream out;
    out << "(array";
    for (size_t i = 0; i < expr.elements.size(); i++) {
        out << " " << (!expr.isSpread.empty() && expr.isSpread[i] ? "..." : "") << print(*expr.elements[i]);
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitIndexExpr(Index& expr) {
    result = parenthesize("index", *expr.object, *expr.indexExpr);
}

void ASTPrinter::visitSliceExpr(Slice& expr) {
    std::string text = "(slice " + print(*expr.object) + " ";
    text += expr.start ? print(*expr.start) : "_";
    text += " ";
    text += expr.end ? print(*expr.end) : "_";
    result = text + ")";
}

void ASTPrinter::visitIndexSetExpr(IndexSet& expr) {
    result = parenthesize("index-set", *expr.object, *expr.indexExpr, *expr.value);
}

void ASTPrinter::visitMapLiteralExpr(MapLiteral& expr) {
    std::ostringstream out;
    out << "(map";
    for (size_t i = 0; i < expr.entries.size(); i++) {
        auto& [keyExpr, valueExpr] = expr.entries[i];
        if (!expr.isSpread.empty() && expr.isSpread[i]) out << " ..." << print(*valueExpr);
        else out << " " << print(*keyExpr) << ":" << print(*valueExpr);
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitCompoundSetExpr(CompoundSet& expr) {
    result = parenthesize(expr.op.lexeme + "= " + expr.name.lexeme, *expr.object, *expr.value);
}

void ASTPrinter::visitCompoundIndexSetExpr(CompoundIndexSet& expr) {
    result = parenthesize(std::string(expr.op.lexeme) + "=[]", *expr.object, *expr.indexExpr, *expr.value);
}

void ASTPrinter::visitExpressionStmt(ExpressionStmt& stmt) {
    result = parenthesize("expr", *stmt.expression);
}

void ASTPrinter::visitPrintStmt(PrintStmt& stmt) {
    result = parenthesize("print", *stmt.expression);
}

void ASTPrinter::visitVarStmt(VarStmt& stmt) {
    if (stmt.initializer) {
        result = parenthesize("var " + stmt.name.lexeme, *stmt.initializer);
    } else {
        result = "(var " + stmt.name.lexeme + ")";
    }
}

void ASTPrinter::visitBlockStmt(BlockStmt& stmt) {
    std::ostringstream out;
    out << "(block ";
    for (auto& s : stmt.statements) {
        if (!s) continue;
        s->accept(*this);
        out << result << " ";
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitIfStmt(IfStmt& stmt) {
    std::ostringstream out;
    out << "(if " << print(*stmt.condition);
    stmt.thenBranch->accept(*this);
    out << " " << result;
    if (stmt.elseBranch) {
        stmt.elseBranch->accept(*this);
        out << " " << result;
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitWhileStmt(WhileStmt& stmt) {
    std::ostringstream out;
    out << (stmt.runBodyFirst ? "(do-while " : "(while ") << print(*stmt.condition);
    stmt.body->accept(*this);
    out << " " << result;
    if (stmt.increment) out << " (increment " << print(*stmt.increment) << ")";
    out << ")";
    result = out.str();
}
void ASTPrinter::visitSwitchStmt(SwitchStmt& stmt) {
    std::ostringstream out;
    out << "(switch " << print(*stmt.subject);
    for (const SwitchClause& clause : stmt.clauses) {
        out << (clause.isDefault ? " (default" : " (case");
        for (const ExprPtr& value : clause.values) out << " " << print(*value);
        for (const StmtPtr& body : clause.body) {
            if (!body) continue;
            body->accept(*this);
            out << " " << result;
        }
        out << ")";
    }
    out << ")";
    result = out.str();
}
void ASTPrinter::visitBreakStmt(BreakStmt&) {
    result = "(break)";
}
void ASTPrinter::visitContinueStmt(ContinueStmt&) {
    result = "(continue)";
}
void ASTPrinter::visitTryStmt(TryStmt& stmt) {
    std::ostringstream out;
    stmt.tryBody->accept(*this);
    out << "(try " << result;
    for (CatchClause& clause : stmt.catches) {
        clause.body->accept(*this);
        out << " catch " << clause.name.lexeme;
        if (clause.type) out << ": " << print(*clause.type);
        if (clause.infoName) out << " " << clause.infoName->lexeme;
        out << " " << result;
    }
    if (stmt.finallyBody) {
        stmt.finallyBody->accept(*this);
        out << " finally " << result;
    }
    out << ")";
    result = out.str();
}
void ASTPrinter::visitThrowStmt(ThrowStmt& stmt) {
    result = "(throw " + print(*stmt.value) + ")";
}

void ASTPrinter::visitForInStmt(ForInStmt& stmt) {
    std::ostringstream out;
    out << "(for-in " << stmt.name.lexeme << (stmt.valueName ? " " + stmt.valueName->lexeme : "") << " " << print(*stmt.iterable);
    stmt.body->accept(*this);
    out << " " << result << ")";
    result = out.str();
}

void ASTPrinter::visitFunctionStmt(FunctionStmt& stmt) {
    std::ostringstream out;
    out << "(def " << stmt.name.lexeme << " (";
    for (size_t i = 0; i < stmt.params.size(); i++) {
        if (i > 0) out << " ";
        if (stmt.hasRest && static_cast<int>(i) == stmt.fixedCount()) out << "...";
        out << stmt.params[i].lexeme;
        if (stmt.defaults[i]) out << "=" << print(*stmt.defaults[i]);
    }
    out << ") ";
    for (auto& s : stmt.body) {
        if (!s) continue;
        s->accept(*this);
        out << result << " ";
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitReturnStmt(ReturnStmt& stmt) {
    if (stmt.value) {
        result = parenthesize("return", *stmt.value);
    } else {
        result = "(return)";
    }
}

void ASTPrinter::visitClassStmt(ClassStmt& stmt) {
    std::ostringstream out;
    out << "(class " << stmt.name.lexeme << " ";
    for (auto& method : stmt.methods) {
        out << "(method " << method->name.lexeme << ") ";
    }
    for (auto& method : stmt.staticMethods) {
        out << "(static " << method->name.lexeme << ") ";
    }
    for (auto& method : stmt.setters) {
        out << "(setter " << method->name.lexeme << ") ";
    }
    for (auto& field : stmt.staticFields) {
        out << "(static-field " << field.name.lexeme << ") ";
    }
    out << ")";
    result = out.str();
}

void ASTPrinter::visitImportStmt(ImportStmt& stmt) {
    result = "(import \"" + stmt.path.lexeme + "\" as " + stmt.alias.lexeme + ")";
}